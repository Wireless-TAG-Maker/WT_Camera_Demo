/** @file panel_playback.c
 *  @brief Schedule recorded frames on the AVI clock and decode them off the UI task.
 */
#include "panel_playback.h"
#include "panel_video_reader.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

struct panel_playback {
    unsigned references;
    panel_playback_phase_t phase;
    esp_err_t error;
    uint32_t frame_us, frames, wanted, shown, decoded, generation;
    int front, ready;
    uint16_t *buffers[2];
    int64_t duration_us, position_us, origin_us;
    char path[];
};

/* A single decoder also serializes a quick close/reopen. The UI can return to
   the list while an SD read completes; the worker retains the old session. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static panel_playback_t *s_requested;
static TaskHandle_t s_worker;

static void release(panel_playback_t *p)
{
    portENTER_CRITICAL(&s_lock);
    bool last = --p->references == 0;
    portEXIT_CRITICAL(&s_lock);
    if (last) {
        free(p->buffers[0]);
        free(p->buffers[1]);
        free(p);
    }
}

static esp_err_t decode_session(panel_playback_t *p, panel_video_reader_t *reader,
                                const panel_video_info_t *info)
{
    const size_t bytes = PANEL_VIDEO_FRAME_WIDTH * PANEL_VIDEO_FRAME_HEIGHT * sizeof(uint16_t);
    for (unsigned i = 0; i < 2; ++i) {
        p->buffers[i] = heap_caps_aligned_alloc(128, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p->buffers[i]) return ESP_ERR_NO_MEM;
    }
    portENTER_CRITICAL(&s_lock);
    p->frames = info->frames;
    p->frame_us = info->frame_us;
    p->duration_us = (int64_t)info->frames * info->frame_us;
    portEXIT_CRITICAL(&s_lock);

    for (;;) {
        portENTER_CRITICAL(&s_lock);
        bool closed = s_requested != p;
        bool needed = p->ready < 0 && p->wanted != p->shown;
        uint32_t frame = p->wanted, generation = p->generation;
        int slot = p->front == 0 ? 1 : 0;
        portEXIT_CRITICAL(&s_lock);
        if (closed) return ESP_OK;
        if (!needed) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        esp_err_t err = panel_video_reader_frame(reader, frame, p->buffers[slot]);
        if (err != ESP_OK) return err;
        portENTER_CRITICAL(&s_lock);
        if (p->generation == generation) {
            p->decoded = frame;
            p->ready = slot;
        }
        portEXIT_CRITICAL(&s_lock);
    }
}

static void playback_worker(void *arg)
{
    (void)arg;
    for (;;) {
        portENTER_CRITICAL(&s_lock);
        panel_playback_t *p = s_requested;
        if (p && p->phase != PANEL_PLAYBACK_ERROR) ++p->references;
        else p = NULL;
        portEXIT_CRITICAL(&s_lock);
        if (!p) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        panel_video_reader_t *reader = NULL;
        panel_video_info_t info;
        esp_err_t err = panel_video_reader_open(p->path, &reader, &info);
        if (err == ESP_OK) err = decode_session(p, reader, &info);
        if (reader) panel_video_reader_close(reader);
        if (err != ESP_OK) {
            portENTER_CRITICAL(&s_lock);
            p->error = err;
            p->phase = PANEL_PLAYBACK_ERROR;
            portEXIT_CRITICAL(&s_lock);
        }
        release(p);
    }
}

esp_err_t panel_playback_open(const char *path, panel_playback_t **out)
{
    if (!path || !out) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    /* Open and close originate from the single LVGL task. */
    if (s_requested) return ESP_ERR_INVALID_STATE;
    size_t len = strlen(path) + 1;
    panel_playback_t *p = calloc(1, sizeof(*p) + len);
    if (!p) return ESP_ERR_NO_MEM;
    memcpy(p->path, path, len);
    p->front = p->ready = -1;
    p->shown = UINT32_MAX;
    p->references = 1;
    p->phase = PANEL_PLAYBACK_LOADING;
    if (!s_worker && xTaskCreatePinnedToCore(playback_worker, "sd_player", 6144, NULL, 2, &s_worker,
                                             CONFIG_FREERTOS_NUMBER_OF_CORES - 1) != pdPASS) {
        free(p);
        return ESP_ERR_NO_MEM;
    }
    portENTER_CRITICAL(&s_lock);
    s_requested = p;
    portEXIT_CRITICAL(&s_lock);
    *out = p;
    xTaskNotifyGive(s_worker);
    return ESP_OK;
}

void panel_playback_close(panel_playback_t *p)
{
    if (!p) return;
    portENTER_CRITICAL(&s_lock);
    s_requested = NULL;
    portEXIT_CRITICAL(&s_lock);
    xTaskNotifyGive(s_worker);
    release(p);
}

static int64_t position(const panel_playback_t *p, int64_t now)
{
    int64_t elapsed = p->phase == PANEL_PLAYBACK_PLAYING ? now - p->origin_us : p->position_us;
    return elapsed < p->duration_us ? elapsed : p->duration_us;
}

static uint32_t frame_at(const panel_playback_t *p, int64_t pos)
{
    return pos == p->duration_us ? p->frames - 1 : (uint32_t)(pos / p->frame_us);
}

/* Drop a pending result from before a seek, including an in-flight decode. */
static void change_target(panel_playback_t *p, uint32_t frame)
{
    ++p->generation;
    p->ready = -1;
    p->wanted = frame;
}

void panel_playback_toggle(panel_playback_t *p)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (p->phase == PANEL_PLAYBACK_PLAYING) {
        p->position_us = position(p, now);
        p->phase = PANEL_PLAYBACK_PAUSED;
        change_target(p, frame_at(p, p->position_us));
    } else if (p->phase == PANEL_PLAYBACK_PAUSED) {
        p->origin_us = now - p->position_us;
        p->phase = PANEL_PLAYBACK_PLAYING;
    } else if (p->phase == PANEL_PLAYBACK_ENDED) {
        change_target(p, 0);
        p->position_us = 0;
        p->phase = PANEL_PLAYBACK_LOADING;
    }
    portEXIT_CRITICAL(&s_lock);
    xTaskNotifyGive(s_worker);
}

void panel_playback_seek(panel_playback_t *p, int64_t position_ms)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (p->frames && p->phase != PANEL_PLAYBACK_ERROR && p->phase != PANEL_PLAYBACK_LOADING) {
        int64_t pos = position_ms <= 0 ? 0 :
                      position_ms >= (p->duration_us + 999) / 1000 ? p->duration_us : position_ms * 1000;
        if (p->phase == PANEL_PLAYBACK_ENDED) p->phase = PANEL_PLAYBACK_PAUSED;
        p->position_us = pos;
        p->origin_us = now - pos;
        change_target(p, frame_at(p, pos));
    }
    portEXIT_CRITICAL(&s_lock);
    xTaskNotifyGive(s_worker);
}

void panel_playback_poll(panel_playback_t *p, panel_playback_state_t *out)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (p->ready >= 0) {
        p->front = p->ready;
        p->shown = p->decoded;
        p->ready = -1;
    }
    if (p->phase == PANEL_PLAYBACK_LOADING && p->shown == 0) {
        p->origin_us = now;
        p->phase = PANEL_PLAYBACK_PLAYING;
    }
    int64_t pos = position(p, now);
    bool wake = false;
    if (p->phase == PANEL_PLAYBACK_PLAYING) {
        uint32_t frame = frame_at(p, pos);
        if (frame != p->wanted) {
            p->wanted = frame;
            wake = true;
        }
        if (pos == p->duration_us && p->shown == p->frames - 1) {
            p->position_us = pos;
            p->phase = PANEL_PLAYBACK_ENDED;
        }
    }
    int64_t duration_ms = (p->duration_us + 999) / 1000;
    *out = (panel_playback_state_t){
        .phase = p->phase, .error = p->error, .duration_ms = duration_ms,
        .position_ms = pos == p->duration_us ? duration_ms : pos / 1000,
        .pixels = p->front < 0 ? NULL : p->buffers[p->front],
    };
    /* A late decode can be ready after the clock already requested a later
       frame. Consuming it releases the other slot for that waiting request. */
    wake |= p->front >= 0 && p->wanted != p->shown && p->phase != PANEL_PLAYBACK_ERROR;
    portEXIT_CRITICAL(&s_lock);
    if (wake) xTaskNotifyGive(s_worker);
}
