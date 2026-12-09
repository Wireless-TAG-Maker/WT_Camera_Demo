/** @file panel_capture.c
 *  @brief Sample the RGB565 viewfinder and move JPEG encoding and FAT writes off the camera task.
 */
#include "panel_capture.h"
#include "panel_capture_file.h"
#include "panel_geometry.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "driver/jpeg_encode.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define RAW_BYTES ((size_t)PANEL_CROP_W * PANEL_CAPTURE_H * 2)
#define CSI_BYTES ((size_t)PANEL_CAPTURE_W * PANEL_CAPTURE_H * 2)
#define SAMPLE_INTERVAL_US INT64_C(1000000)
#define CAMERA_WAIT_MS 5000

typedef enum { JOB_PHOTO, JOB_MOVIE, JOB_FRAME, JOB_STOP, JOB_LOST } capture_action_t;

typedef struct {
    capture_action_t action;
    uint8_t *pixels;
} capture_job_t;

typedef struct {
    bool active;
    bool movie;
    jpeg_encoder_handle_t encoder;
    uint8_t *jpeg;
    size_t jpeg_capacity;
    panel_capture_file_t file;
} capture_session_t;

static const char *TAG = "panel_capture";
static QueueHandle_t s_jobs;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static panel_capture_status_t s_status;
/* Three buffers stay with CSI, and the worker owns the fourth. All four live
   for the lifetime of the camera because their addresses rotate through USERPTR. */
static uint8_t *s_spare;
static _Atomic(uint8_t *) s_offer;

panel_capture_status_t panel_capture_status(void)
{
    portENTER_CRITICAL(&s_lock);
    panel_capture_status_t result = s_status;
    portEXIT_CRITICAL(&s_lock);
    return result;
}

static esp_err_t open_session(capture_session_t *session, bool movie)
{
    session->active = true;
    session->movie = movie;
    factory_disk_t disk;
    esp_err_t err = factory_disk_info(&disk);
    if (err != ESP_OK) {
        return err;
    }
    const jpeg_encode_memory_alloc_cfg_t out = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    if (!s_spare) {
        s_spare = heap_caps_aligned_alloc(128, CSI_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    session->jpeg = jpeg_alloc_encoder_mem(RAW_BYTES / 2, &out, &session->jpeg_capacity);
    if (!s_spare || !session->jpeg) {
        return ESP_ERR_NO_MEM;
    }
    const jpeg_encode_engine_cfg_t config = {.timeout_ms = 1000};
    err = jpeg_new_encoder_engine(&config, &session->encoder);
    return err == ESP_OK ? panel_capture_file_open(&session->file, movie, session->jpeg_capacity) : err;
}

static esp_err_t publish(panel_capture_file_t *file)
{
    esp_err_t err = panel_capture_file_close(file, true);
    if (err == ESP_OK) {
        portENTER_CRITICAL(&s_lock);
        memcpy(s_status.filename, file->name, sizeof(s_status.filename));
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGI(TAG, "Saved %s", file->final_path);
    }
    return err;
}

static void end_session(capture_session_t *session, esp_err_t err, bool keep_frames)
{
    atomic_store(&s_offer, NULL);
    if (session->file.stream) {
        esp_err_t closed = keep_frames ? publish(&session->file) : panel_capture_file_close(&session->file, false);
        if (closed != ESP_OK) {
            err = closed;
        }
    }
    if (session->encoder) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(jpeg_del_encoder_engine(session->encoder));
    }
    free(session->jpeg);
    *session = (capture_session_t){0};
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Capture ended: %s", esp_err_to_name(err));
    }
    portENTER_CRITICAL(&s_lock);
    s_status.error = err;
    s_status.state = PANEL_CAPTURE_IDLE;
    portEXIT_CRITICAL(&s_lock);
}

static esp_err_t encode(capture_session_t *session, uint8_t *pixels, uint32_t *size)
{
#if PANEL_CAPTURE_W != PANEL_CROP_W
    /* On the original P4 the sensor delivers uncropped rows. This buffer is
       exclusively ours until the worker offers it to CSI for a later sample. */
    for (unsigned row = 0; row < PANEL_CAPTURE_H; ++row) {
        memmove(pixels + row * PANEL_CROP_W * 2, pixels + (row * PANEL_CAPTURE_W + PANEL_CAPTURE_CROP_X) * 2,
                PANEL_CROP_W * 2);
    }
#endif
    const jpeg_encode_cfg_t config = {
        .width = PANEL_CROP_W, .height = PANEL_CAPTURE_H,
        .src_type = JPEG_ENCODE_IN_FORMAT_RGB565, .sub_sample = JPEG_DOWN_SAMPLING_YUV422, .image_quality = 80,
    };
    esp_err_t err = jpeg_encoder_process(session->encoder, &config, pixels, RAW_BYTES,
                                         session->jpeg, session->jpeg_capacity, size);
    if (err == ESP_OK && (*size < 4 || *size > session->jpeg_capacity ||
                          session->jpeg[0] != 0xff || session->jpeg[1] != 0xd8 ||
                          session->jpeg[*size - 2] != 0xff || session->jpeg[*size - 1] != 0xd9)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

static void write_frame(capture_session_t *session, uint8_t *pixels)
{
    uint32_t size = 0;
    esp_err_t err = encode(session, pixels, &size);
    if (err == ESP_OK && panel_capture_file_rollover(&session->file, size)) {
        err = publish(&session->file);
        if (err == ESP_OK) {
            err = panel_capture_file_open(&session->file, true, session->jpeg_capacity);
        }
    }
    if (err == ESP_OK) {
        /* Reserve room for the AVI index and the last FAT cluster before filling the card. */
        factory_disk_t disk;
        err = factory_disk_info(&disk);
        uint64_t required = (uint64_t)size + 65536U + (session->file.mux.frames + 1U) * 16U;
        if (err == ESP_OK && disk.free_bytes < required) {
            err = ESP_ERR_INVALID_SIZE;
        }
    }
    if (err != ESP_OK) {
        end_session(session, err, session->file.mux.frames > 0);
        return;
    }
    err = panel_capture_file_write(&session->file, session->jpeg, size);
    if (err != ESP_OK) {
        /* A short write can leave a partial chunk. Never publish that segment. */
        end_session(session, err, false);
        return;
    }
    portENTER_CRITICAL(&s_lock);
    ++s_status.frames;
    portEXIT_CRITICAL(&s_lock);
    if (!session->movie) {
        end_session(session, ESP_OK, true);
    }
}

static void capture_worker(void *arg)
{
    (void)arg;
    capture_session_t session = {0};
    for (;;) {
        capture_job_t job;
        TickType_t wait = session.active ? pdMS_TO_TICKS(CAMERA_WAIT_MS) : portMAX_DELAY;
        if (xQueueReceive(s_jobs, &job, wait) != pdTRUE) {
            if (atomic_exchange(&s_offer, NULL)) {
                end_session(&session, ESP_ERR_TIMEOUT, session.file.mux.frames > 0);
            }
            /* The producer may already be handing over a sampled buffer. */
            continue;
        }
        if (job.action == JOB_PHOTO || job.action == JOB_MOVIE) {
            esp_err_t err = open_session(&session, job.action == JOB_MOVIE);
            if (err != ESP_OK) {
                end_session(&session, err, false);
            }
        } else if (session.active && job.action == JOB_FRAME) {
            s_spare = job.pixels;
            write_frame(&session, job.pixels);
        } else if (session.active) {
            end_session(&session, job.action == JOB_LOST ? ESP_ERR_TIMEOUT : ESP_OK, session.file.mux.frames > 0);
        }
        if (session.active) {
            atomic_store(&s_offer, s_spare);
        }
    }
}

static esp_err_t request_capture(capture_action_t action)
{
    if (panel_capture_status().state != PANEL_CAPTURE_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_jobs) {
        s_jobs = xQueueCreate(4, sizeof(capture_job_t));
        if (s_jobs && xTaskCreatePinnedToCore(capture_worker, "photo_sd", 6144, NULL, 1, NULL,
                                              CONFIG_FREERTOS_NUMBER_OF_CORES - 1) != pdPASS) {
            vQueueDelete(s_jobs);
            s_jobs = NULL;
        }
        if (!s_jobs) {
            portENTER_CRITICAL(&s_lock);
            s_status = (panel_capture_status_t){.error = ESP_ERR_NO_MEM};
            portEXIT_CRITICAL(&s_lock);
            return ESP_ERR_NO_MEM;
        }
    }
    const int64_t start = action == JOB_MOVIE ? esp_timer_get_time() : 0;
    portENTER_CRITICAL(&s_lock);
    s_status = (panel_capture_status_t){
        .state = action == JOB_PHOTO ? PANEL_CAPTURE_PHOTO : PANEL_CAPTURE_RECORDING,
        .started_us = start,
    };
    portEXIT_CRITICAL(&s_lock);
    const capture_job_t job = {.action = action};
    xQueueSend(s_jobs, &job, portMAX_DELAY);
    return ESP_OK;
}

esp_err_t panel_capture_photo(void)
{
    return request_capture(JOB_PHOTO);
}

esp_err_t panel_capture_start(void)
{
    return request_capture(JOB_MOVIE);
}

static void request_stop(capture_action_t action)
{
    portENTER_CRITICAL(&s_lock);
    bool active = s_status.state == PANEL_CAPTURE_RECORDING ||
                  (action == JOB_LOST && s_status.state == PANEL_CAPTURE_PHOTO);
    if (active) {
        s_status.state = PANEL_CAPTURE_STOPPING;
    }
    portEXIT_CRITICAL(&s_lock);
    if (active) {
        const capture_job_t job = {.action = action};
        xQueueSend(s_jobs, &job, portMAX_DELAY);
    }
}

void panel_capture_stop(void)
{
    request_stop(JOB_STOP);
}

void panel_capture_camera_lost(void)
{
    request_stop(JOB_LOST);
}

void panel_capture_frame(void **csi_pixels)
{
    if (!atomic_load(&s_offer)) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    const panel_capture_status_t status = panel_capture_status();
    if (now < status.next_sample_us || status.state == PANEL_CAPTURE_STOPPING) {
        return;
    }
    uint8_t *replacement = atomic_exchange(&s_offer, NULL);
    if (!replacement) {
        return;
    }
    const capture_job_t job = {.action = JOB_FRAME, .pixels = *csi_pixels};
    if (xQueueSend(s_jobs, &job, 0) != pdTRUE) {
        atomic_store(&s_offer, replacement);
        return;
    }
    *csi_pixels = replacement;
    if (status.state == PANEL_CAPTURE_RECORDING) {
        /* Use the same deadline for the sampler and the countdown. If the card
           was slow, skip missed slots only after a frame actually changes hands. */
        const int64_t due = status.next_sample_us ? status.next_sample_us : now;
        const int64_t next = due + ((now - due) / SAMPLE_INTERVAL_US + 1) * SAMPLE_INTERVAL_US;
        portENTER_CRITICAL(&s_lock);
        s_status.last_sample_us = now;
        s_status.next_sample_us = next;
        portEXIT_CRITICAL(&s_lock);
    }
}
