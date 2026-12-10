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
#define SECOND_US INT64_C(1000000)
#define CAMERA_WAIT_MS 5000

typedef enum { JOB_START, JOB_FRAME, JOB_STOP, JOB_LOST } capture_action_t;

typedef struct {
    capture_action_t action;
    panel_capture_file_kind_t kind;
    uint32_t interval_s;
    uint8_t *pixels;
    int64_t sampled_us;
} capture_job_t;

typedef struct {
    bool active;
    panel_capture_file_kind_t kind;
    TickType_t frame_timeout;
    jpeg_encoder_handle_t encoder;
    uint8_t *jpeg;
    size_t jpeg_capacity;
    panel_capture_file_t file;
} capture_session_t;

static const char *TAG = "panel_capture";
static QueueHandle_t s_jobs;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static panel_capture_status_t s_status;
/* The CSI/UI task alone owns the schedule and posts all queue messages. */
static int64_t s_period_us, s_limit_us, s_stop_at_us;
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

static esp_err_t open_session(capture_session_t *session, const capture_job_t *job)
{
    session->active = true;
    session->kind = job->kind;
    session->frame_timeout = pdMS_TO_TICKS(CAMERA_WAIT_MS + job->interval_s * 1000U);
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
    return err == ESP_OK ? panel_capture_file_open(&session->file, job->kind, session->jpeg_capacity) : err;
}

static esp_err_t publish(panel_capture_file_t *file, int64_t end_us)
{
    esp_err_t err = panel_capture_file_close(file, true, end_us);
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
        int64_t end_us = err == ESP_OK ? panel_capture_status().stopped_us : 0;
        esp_err_t closed = keep_frames ? publish(&session->file, end_us) :
                                         panel_capture_file_close(&session->file, false, 0);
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
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_status.error = err;
    if (!s_status.stopped_us) {
        s_status.stopped_us = now;
    }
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

static void write_frame(capture_session_t *session, const capture_job_t *job)
{
    uint32_t size = 0;
    esp_err_t err = encode(session, job->pixels, &size);
    if (err == ESP_OK && session->kind == PANEL_FILE_VIDEO) {
        /* JPEG owns its output now. CSI can queue the next raw frame while
           this worker is still writing the previous JPEG to the card. */
        atomic_store(&s_offer, job->pixels);
    }
    if (err == ESP_OK && panel_capture_file_rollover(&session->file, size)) {
        err = publish(&session->file, job->sampled_us);
        if (err == ESP_OK) {
            err = panel_capture_file_open(&session->file, session->kind, session->jpeg_capacity);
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
    err = panel_capture_file_write(&session->file, session->jpeg, size, job->sampled_us);
    if (err != ESP_OK) {
        /* A short write can leave a partial chunk. Never publish that segment. */
        end_session(session, err, false);
        return;
    }
    portENTER_CRITICAL(&s_lock);
    ++s_status.frames;
    portEXIT_CRITICAL(&s_lock);
    if (session->kind == PANEL_FILE_PHOTO) {
        end_session(session, ESP_OK, true);
    } else if (session->kind == PANEL_FILE_TIMELAPSE) {
        atomic_store(&s_offer, job->pixels);
    }
}

static void capture_worker(void *arg)
{
    (void)arg;
    capture_session_t session = {0};
    for (;;) {
        capture_job_t job;
        TickType_t wait = session.active ? session.frame_timeout : portMAX_DELAY;
        if (xQueueReceive(s_jobs, &job, wait) != pdTRUE) {
            if (atomic_exchange(&s_offer, NULL) && panel_capture_status().state != PANEL_CAPTURE_STOPPING) {
                end_session(&session, ESP_ERR_TIMEOUT, session.file.mux.frames > 0);
            }
            /* A frame handover or stop request may already be in the queue. */
            continue;
        }
        if (job.action == JOB_START) {
            esp_err_t err = open_session(&session, &job);
            if (err != ESP_OK) {
                end_session(&session, err, false);
            } else {
                atomic_store(&s_offer, s_spare);
            }
        } else if (job.action == JOB_FRAME) {
            /* A write failure may close a video after CSI has queued one
               more frame. Reclaim its USERPTR before processing a new START. */
            s_spare = job.pixels;
            if (session.active) {
                write_frame(&session, &job);
            }
        } else if (session.active) {
            end_session(&session, job.action == JOB_LOST ? ESP_ERR_TIMEOUT : ESP_OK, session.file.mux.frames > 0);
        }
    }
}

static esp_err_t request_capture(panel_capture_file_kind_t kind, uint32_t interval_s, uint32_t limit_s)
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
    s_period_us = kind == PANEL_FILE_VIDEO ? SECOND_US / PANEL_CAPTURE_VIDEO_FPS : interval_s * SECOND_US;
    s_limit_us = limit_s * SECOND_US;
    s_stop_at_us = 0;
    portENTER_CRITICAL(&s_lock);
    s_status = (panel_capture_status_t){
        .state = kind == PANEL_FILE_PHOTO ? PANEL_CAPTURE_PHOTO : PANEL_CAPTURE_STARTING,
    };
    portEXIT_CRITICAL(&s_lock);
    const capture_job_t job = {.action = JOB_START, .kind = kind, .interval_s = interval_s};
    /* Single producer: at most one start, one frame and one stop can coexist. */
    if (xQueueSend(s_jobs, &job, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        s_status = (panel_capture_status_t){.error = ESP_ERR_INVALID_STATE};
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t panel_capture_photo(void)
{
    return request_capture(PANEL_FILE_PHOTO, 0, 0);
}

esp_err_t panel_capture_start_movie(bool timelapse, uint32_t interval_s, uint32_t limit_s)
{
    if (timelapse ? interval_s != 1 && interval_s != 2 && interval_s != 5 && interval_s != 10 : interval_s != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    return request_capture(timelapse ? PANEL_FILE_TIMELAPSE : PANEL_FILE_VIDEO, interval_s, limit_s);
}

static void request_stop(capture_action_t action, int64_t now)
{
    bool due = s_stop_at_us && now >= s_stop_at_us;
    portENTER_CRITICAL(&s_lock);
    bool movie = s_status.state == PANEL_CAPTURE_RECORDING || s_status.state == PANEL_CAPTURE_STARTING;
    bool stop = movie || (action == JOB_LOST && s_status.state == PANEL_CAPTURE_PHOTO);
    if (stop) {
        s_status.state = PANEL_CAPTURE_STOPPING;
        s_status.limit_reached = due;
        s_status.stopped_us = due ? s_stop_at_us : now;
    }
    portEXIT_CRITICAL(&s_lock);
    s_stop_at_us = 0;
    if (stop) {
        const capture_job_t job = {.action = due ? JOB_STOP : action};
        /* There is always room for this control message in the four-item
           queue. STOPPING prevents a second request from queuing another. */
        xQueueSend(s_jobs, &job, portMAX_DELAY);
    }
}

void panel_capture_stop(void)
{
    request_stop(JOB_STOP, esp_timer_get_time());
}

void panel_capture_camera_lost(void)
{
    request_stop(JOB_LOST, esp_timer_get_time());
}

void panel_capture_poll(void)
{
    if (s_stop_at_us) {
        int64_t now = esp_timer_get_time();
        if (now >= s_stop_at_us) {
            request_stop(JOB_STOP, now);
        }
    }
}

void panel_capture_frame(void **csi_pixels)
{
    if (!atomic_load(&s_offer)) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    const panel_capture_status_t status = panel_capture_status();
    if (s_stop_at_us && now >= s_stop_at_us) {
        request_stop(JOB_STOP, now);
        return;
    }
    if (status.state == PANEL_CAPTURE_STOPPING || status.state == PANEL_CAPTURE_IDLE || now < status.next_sample_us) {
        return;
    }
    uint8_t *replacement = atomic_exchange(&s_offer, NULL);
    if (!replacement) {
        return;
    }
    const capture_job_t job = {.action = JOB_FRAME, .pixels = *csi_pixels, .sampled_us = now};
    if (xQueueSend(s_jobs, &job, 0) != pdTRUE) {
        atomic_store(&s_offer, replacement);
        return;
    }
    *csi_pixels = replacement;
    const int64_t start = status.accepted_frames ? status.started_us : now;
    const int64_t next = s_period_us ? now + s_period_us - (now - start) % s_period_us : 0;
    if (!status.accepted_frames && s_limit_us) {
        s_stop_at_us = now + s_limit_us;
    }
    portENTER_CRITICAL(&s_lock);
    ++s_status.accepted_frames;
    if (s_period_us) {
        /* A busy writer skips slots while preserving the original sampling grid. */
        s_status.started_us = start;
        s_status.last_sample_us = now;
        s_status.next_sample_us = next;
        if (s_status.state == PANEL_CAPTURE_STARTING) {
            s_status.state = PANEL_CAPTURE_RECORDING;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}
