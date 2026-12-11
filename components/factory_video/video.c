/**
 * @file video.c
 * @brief Encode borrowed camera frames and hand USB a separately owned frame.
 */
#include "factory_video.h"

#include <stdatomic.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_private/usb_phy.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "jpeg_encoder.h"
#include "tusb.h"

static const char *TAG = "factory_video";
static EXT_RAM_BSS_ATTR uint8_t s_encoded[FACTORY_JPEG_CAPACITY] __attribute__((aligned(128)));
static EXT_RAM_BSS_ATTR uint8_t s_transfer[FACTORY_JPEG_CAPACITY] __attribute__((aligned(128)));
static media_jpeg_encoder_t s_encoder = {
    .width = FACTORY_VIDEO_WIDTH,
    .height = FACTORY_VIDEO_HEIGHT,
#if CONFIG_IDF_TARGET_ESP32P4
    .quality = 80,
    .target_frame_bytes = 224U * 1024U,
    .timeout_ms = 250,
#else
    .quality = 65,
    .timeout_ms = 200,
#endif
    .output_buffer = s_encoded,
    .output_capacity = sizeof(s_encoded),
};
static wt_pipeline_processor_t s_node;
/* The producer owns the transfer buffer from take until publication. The USB
   task returns it after completion, cancellation or discarding a queued frame. */
static StaticSemaphore_t s_transfer_storage;
static SemaphoreHandle_t s_transfer_free;
static atomic_bool s_ready;
static bool s_in_flight; /* Only accessed from the TinyUSB task and its callbacks. */
static atomic_bool s_mounted_once;
static atomic_bool s_streaming;
static size_t s_length;
static usb_phy_handle_t s_phy;
static StaticTask_t s_task;
static StackType_t s_stack[4096 / sizeof(StackType_t)];
#if CFG_TUD_CDC
static atomic_uint s_cdc_session;
static unsigned s_cdc_generation;
#endif

esp_err_t factory_video_encoder_open(void)
{
    ESP_RETURN_ON_ERROR(media_jpeg_encoder_open(&s_encoder), TAG, "Open JPEG");
    s_node = media_jpeg_encoder_node(&s_encoder);
    esp_err_t err = s_node.node.open(&s_encoder);
    if (err != ESP_OK) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(media_jpeg_encoder_close(&s_encoder));
        s_node = (wt_pipeline_processor_t){0};
    }
    return err;
}

esp_err_t factory_video_encode(const void *data, size_t size, factory_jpeg_t *jpeg)
{
    if (!data || !jpeg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_node.stream) {
        return ESP_ERR_INVALID_STATE;
    }
    wt_pipeline_data_t raw = {.data = data, .size = size};
    wt_pipeline_data_t encoded;
    wt_pipeline_stream_result_t result;
    esp_err_t err = s_node.stream->push(&s_encoder, &raw);
    if (err != ESP_OK) {
        return err;
    }
    err = s_node.stream->pull(&s_encoder, &encoded, &result);
    if (err != ESP_OK) {
        return err;
    }
    if (result != WT_PIPELINE_STREAM_OUTPUT) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *jpeg = (factory_jpeg_t){.data = encoded.data, .size = encoded.size};
    return ESP_OK;
}

static void retire_transfer(void)
{
    if (s_in_flight) {
        s_in_flight = false;
        xSemaphoreGive(s_transfer_free);
    }
}

void tud_mount_cb(void)
{
#if CFG_TUD_CDC
    atomic_store(&s_cdc_session, 0);
#endif
    retire_transfer();
    atomic_store(&s_mounted_once, true);
}

void tud_umount_cb(void)
{
    atomic_store(&s_streaming, false);
    retire_transfer();
#if CFG_TUD_CDC
    atomic_store(&s_cdc_session, 0);
#endif
}

void tud_video_frame_xfer_complete_cb(uint_fast8_t control, uint_fast8_t stream)
{
    (void)control;
    (void)stream;
    retire_transfer();
}

int tud_video_commit_cb(uint_fast8_t control, uint_fast8_t stream,
                        const video_probe_and_commit_control_t *parameters)
{
    (void)control;
    (void)stream;
    (void)parameters;
    /* TinyUSB discards any previous transfer when accepting the new commit. */
    retire_transfer();
    return VIDEO_ERROR_NONE;
}

static void usb_task(void *arg)
{
    (void)arg;
#if CONFIG_IDF_TARGET_ESP32P4
    int64_t next_frame = 0;
#endif
    for (;;) {
        tud_task_ext(2, false);
        bool active = tud_mounted() && tud_video_n_streaming(0, 0);
        atomic_store(&s_streaming, active);
        if (!active) {
            if (atomic_exchange(&s_ready, false)) {
                xSemaphoreGive(s_transfer_free);
            }
            continue;
        }
#if CONFIG_IDF_TARGET_ESP32P4
        int64_t now = esp_timer_get_time();
        if (now < next_frame) {
            continue;
        }
#endif
        if (atomic_exchange(&s_ready, false)) {
            s_in_flight = true;
            if (!tud_video_n_frame_xfer(0, 0, s_transfer, s_length)) {
                retire_transfer();
                continue;
            }
#if CONFIG_IDF_TARGET_ESP32P4
            next_frame = now + 1000000 / FACTORY_VIDEO_FPS;
#endif
        }
    }
}

esp_err_t factory_usb_start(void)
{
    const usb_phy_config_t phy = {
        .controller = USB_PHY_CTRL_OTG,
        .target = USB_PHY_TARGET_UTMI,
        .otg_mode = USB_OTG_MODE_DEVICE,
        .otg_speed = USB_PHY_SPEED_HIGH,
    };
    ESP_RETURN_ON_ERROR(usb_new_phy(&phy, &s_phy), TAG, "Open high-speed PHY");
    const tusb_rhport_init_t port = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_HIGH};
    const uint8_t index = TUD_OPT_RHPORT;
    if (!tusb_init(index, &port)) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(usb_del_phy(s_phy));
        return ESP_FAIL;
    }
    s_transfer_free = xSemaphoreCreateBinaryStatic(&s_transfer_storage);
    xSemaphoreGive(s_transfer_free);
    /* A static task and buffers live as long as TinyUSB's device callbacks. */
    if (!xTaskCreateStaticPinnedToCore(usb_task, "factory_usb", sizeof(s_stack), NULL, 5, s_stack, &s_task,
                                       0)) {
        tusb_deinit(index);
        ESP_ERROR_CHECK_WITHOUT_ABORT(usb_del_phy(s_phy));
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool factory_usb_seen_host(void)
{
    return atomic_load(&s_mounted_once);
}

bool factory_usb_wants_frame(void)
{
#if CONFIG_IDF_TARGET_ESP32S31
    /* A DVP frame can be encoded while USB is sending the previous JPEG. */
    return atomic_load(&s_streaming);
#else
    return atomic_load(&s_streaming) && uxSemaphoreGetCount(s_transfer_free) != 0;
#endif
}

void factory_usb_publish(const factory_jpeg_t *jpeg)
{
#if CONFIG_IDF_TARGET_ESP32S31
    const TickType_t wait = pdMS_TO_TICKS(1000U / FACTORY_VIDEO_FPS);
#else
    const TickType_t wait = 0;
#endif
    if (!jpeg || !jpeg->data || !jpeg->size || jpeg->size > sizeof(s_transfer) ||
        !atomic_load(&s_streaming) || !xSemaphoreTake(s_transfer_free, wait)) {
        return;
    }
    if (!atomic_load(&s_streaming)) {
        xSemaphoreGive(s_transfer_free);
        return;
    }
    memcpy(s_transfer, jpeg->data, jpeg->size);
    s_length = jpeg->size;
    atomic_store(&s_ready, true);
}

#if CFG_TUD_CDC
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts)
{
    (void)itf;
    (void)rts;
    if (!dtr) {
        atomic_store(&s_cdc_session, 0);
        tud_cdc_read_flush();
        tud_cdc_write_clear();
    } else if (!atomic_load(&s_cdc_session)) {
        if (++s_cdc_generation == 0) {
            ++s_cdc_generation;
        }
        atomic_store(&s_cdc_session, s_cdc_generation);
    }
}

uint32_t factory_cdc_session(void)
{
    return atomic_load(&s_cdc_session);
}

size_t factory_cdc_read(void *data, size_t capacity)
{
    return tud_cdc_read(data, capacity);
}

bool factory_cdc_write(uint32_t session, const void *data, size_t size)
{
    const uint8_t *bytes = data;
    int64_t last_progress = esp_timer_get_time();
    while (size && session && session == factory_cdc_session()) {
        size_t written = tud_cdc_write(bytes, size);
        tud_cdc_write_flush();
        if (written) {
            bytes += written;
            size -= written;
            last_progress = esp_timer_get_time();
        } else if (esp_timer_get_time() - last_progress > 3000000) {
            return false;
        } else {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
    return size == 0;
}
#endif
