/**
 * @file main.c
 * @brief Own DVP capture, offline recording and the S31 factory state on CPU0.
 */
#include "factory.h"

#include <stdatomic.h>
#include <string.h>
#include "ff.h"
#include "diskio_sdmmc.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "wt_bsp.h"

static const char *TAG = "s31_factory";
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static factory_status_t s_snapshot;
static atomic_bool s_storage_fault;

static StaticTimer_t s_button_timer;
static atomic_bool s_button_ok;
static atomic_uint s_presses;
#if CONFIG_WT_FACTORY_ENABLE_SD_RECORDING
static atomic_uint s_offline_presses;
#endif

/* Poll outside the writer task: a FAT flush can outlast an entire SW2 press.
   The timer only samples GPIO. The capture task owns LEDs and file transitions. */
static void sample_button(TimerHandle_t timer)
{
    wt_bsp_button_event_t event;
    bool ok = wt_bsp_button_poll(pvTimerGetTimerID(timer), &event) == ESP_OK;
    atomic_store(&s_button_ok, ok);
    if (ok && (event.flags & WT_BSP_BUTTON_EVENT_PRESS)) {
        atomic_fetch_add(&s_presses, 1);
#if CONFIG_WT_FACTORY_ENABLE_SD_RECORDING
        if (!factory_usb_seen_host()) {
            atomic_fetch_add(&s_offline_presses, 1);
        }
#endif
    }
}

factory_status_t factory_status_read(void)
{
    portENTER_CRITICAL(&s_lock);
    factory_status_t copy = s_snapshot;
    portEXIT_CRITICAL(&s_lock);
    return copy;
}

void factory_storage_fault(void)
{
    atomic_store(&s_storage_fault, true);
}

static wt_bsp_rgb_color_t indicator(const factory_status_t *state, bool lit, bool controls)
{
    if (!lit) {
        return (wt_bsp_rgb_color_t){0};
    }
    if (!state->sd_ok && !state->camera_ok) {
        return (wt_bsp_rgb_color_t){24, 24, 0};
    }
    if (!state->sd_ok) {
        return (wt_bsp_rgb_color_t){24, 0, 0};
    }
    if (!state->camera_ok) {
        return (wt_bsp_rgb_color_t){0, 0, 24};
    }
    return controls ? (wt_bsp_rgb_color_t){0, 24, 0} : (wt_bsp_rgb_color_t){24, 24, 24};
}

static bool check_disk(void)
{
    factory_disk_t disk;
    if (factory_disk_mount(&disk) != ESP_OK) {
        return false;
    }
    /* This firmware mounts one FAT volume. Enable real card status commands so
       f_getfree cannot report a cached capacity after the card stops responding. */
    FATFS *fs;
    DWORD clusters;
    if (f_getfree("", &clusters, &fs) != FR_OK) {
        return false;
    }
    ff_sdmmc_set_disk_status_check(fs->pdrv, true);
    return factory_disk_info(&disk) == ESP_OK;
}

static esp_err_t read_frame(wt_bsp_dvp_t dvp, bool encoder, bool record, factory_jpeg_t *jpeg)
{
    wt_bsp_dvp_frame_t frame;
    /* Wake on DVP completion; a missing frame must still let the factory
       loop service the button, card status and recording transitions. */
    const unsigned frame_wait_ms = (1000U + FACTORY_VIDEO_FPS - 1U) / FACTORY_VIDEO_FPS;
    esp_err_t err = wt_bsp_dvp_acquire_frame(dvp, &frame, frame_wait_ms);
    if (err != ESP_OK) {
        return err;
    }
    if (frame.size != FACTORY_VIDEO_WIDTH * FACTORY_VIDEO_HEIGHT * 2) {
        err = ESP_ERR_INVALID_SIZE;
    } else if (encoder && (record || factory_usb_wants_frame())) {
        err = factory_video_encode(frame.data, frame.size, jpeg);
    }
    esp_err_t released = wt_bsp_dvp_release_frame(dvp);
    return released == ESP_OK ? err : released;
}

void app_main(void)
{
    ESP_RETURN_VOID_ON_ERROR(wt_bsp_init(), TAG, "Initialize board");
    ESP_LOGI(TAG, "%s factory", wt_bsp_board_get_name(wt_bsp_get_board()));
    ESP_ERROR_CHECK_WITHOUT_ABORT(factory_led_set((wt_bsp_rgb_color_t){24, 0, 0}));
    factory_status_t state = {.sd_ok = check_disk()};
    wt_bsp_dvp_t dvp = wt_bsp_get_handle(WT_BSP_DEVICE_DVP);
    wt_bsp_button_t button = wt_bsp_get_handle(WT_BSP_DEVICE_BUTTON);
    const bool capture = factory_camera_start(dvp) == ESP_OK;
    if (!capture) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(wt_bsp_dvp_close(dvp));
    }
    const bool encoder = capture && factory_video_encoder_open() == ESP_OK;
    const bool usb = factory_usb_start() == ESP_OK;
    const bool console = usb && factory_console_start() == ESP_OK;
    TimerHandle_t timer = xTimerCreateStatic("factory_button", pdMS_TO_TICKS(10), pdTRUE, button,
                                             sample_button, &s_button_timer);
    if (!timer || xTimerStart(timer, 0) != pdPASS) {
        ESP_LOGE(TAG, "Button polling unavailable");
    }
#if CONFIG_WT_FACTORY_ENABLE_SD_RECORDING
    unsigned previous_offline_presses = 0;
#endif
    wt_bsp_rgb_color_t previous = {255, 255, 255};
    int64_t last_frame = 0, next_disk_check = 0, next_camera_log = 0;
    for (;;) {
        int64_t now = esp_timer_get_time();
        bool was_usb = state.usb;
        state.usb = usb && factory_usb_seen_host();
        bool lit = (atomic_load(&s_presses) & 1U) == 0;
        if (atomic_exchange(&s_storage_fault, false)) {
            state.sd_ok = false;
        }
        if (state.sd_ok && now >= next_disk_check) {
            factory_disk_t disk;
            state.sd_ok = factory_disk_info(&disk) == ESP_OK;
            next_disk_check = now + 2000000;
        }
        bool record = false;
#if CONFIG_WT_FACTORY_ENABLE_SD_RECORDING
        unsigned presses = atomic_load(&s_offline_presses);
        bool changed = presses != previous_offline_presses;
        previous_offline_presses = presses;
        state.paused = (presses & 1U) != 0;
        record = !state.usb && !state.paused && state.sd_ok;
        if ((!record || changed) && factory_record_finish(&state) != ESP_OK) {
            state.sd_ok = false;
            record = false;
        }
        if (changed) {
            ESP_LOGI(TAG, "Offline recording %s", state.paused ? "paused" : "resumed");
        }
#endif
        if (!was_usb && state.usb) {
            ESP_LOGI(TAG, "USB configured; completed recordings available on CDC");
        }
        esp_err_t frame_err = ESP_ERR_INVALID_STATE;
        if (capture) {
            factory_jpeg_t jpeg = {0};
            frame_err = read_frame(dvp, encoder, record, &jpeg);
            now = esp_timer_get_time();
            if (frame_err == ESP_OK) {
                last_frame = now;
            } else if (frame_err != ESP_ERR_TIMEOUT && now >= next_camera_log) {
                ESP_LOGW(TAG, "Capture or JPEG: %s", esp_err_to_name(frame_err));
                next_camera_log = now + 2000000;
            }
            state.camera_ok = encoder && (frame_err == ESP_OK || frame_err == ESP_ERR_TIMEOUT) && last_frame &&
                              now - last_frame < 1500000;
            if (jpeg.data && state.usb) {
                factory_usb_publish(&jpeg);
            }
#if CONFIG_WT_FACTORY_ENABLE_SD_RECORDING
            if (jpeg.data && record && !factory_usb_seen_host() &&
                presses == atomic_load(&s_offline_presses)) {
                esp_err_t write_err = factory_record_append(&jpeg, &state);
                if (write_err != ESP_OK) {
                    ESP_LOGE(TAG, "Stop recording: %s", esp_err_to_name(write_err));
                    state.sd_ok = false;
                }
            }
            if (!state.camera_ok && factory_record_finish(&state) != ESP_OK) {
                state.sd_ok = false;
            }
#endif
        }
        wt_bsp_rgb_color_t color = indicator(&state, lit, atomic_load(&s_button_ok) && console);
        if (memcmp(&previous, &color, sizeof(color)) != 0) {
            ESP_LOGI(TAG, "Camera=%d SD=%d USB=%d RGB=%u/%u/%u", state.camera_ok, state.sd_ok, state.usb,
                     color.r, color.g, color.b);
            if (factory_led_set(color) == ESP_OK) {
                previous = color;
            }
        }
        portENTER_CRITICAL(&s_lock);
        s_snapshot = state;
        portEXIT_CRITICAL(&s_lock);
        if (frame_err != ESP_OK && frame_err != ESP_ERR_TIMEOUT) {
            vTaskDelay(pdMS_TO_TICKS(8));
        }
    }
}
