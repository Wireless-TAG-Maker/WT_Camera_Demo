/** @file panel_playback.h
 *  @brief Nonblocking SD video playback controls for the LVGL owner task.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef struct panel_playback panel_playback_t;
typedef enum {
    PANEL_PLAYBACK_LOADING, PANEL_PLAYBACK_PLAYING, PANEL_PLAYBACK_PAUSED,
    PANEL_PLAYBACK_ENDED, PANEL_PLAYBACK_ERROR,
} panel_playback_phase_t;

typedef struct {
    panel_playback_phase_t phase;
    esp_err_t error;
    int64_t position_ms, duration_ms;
    /* Clockwise portrait RGB565. The frame remains stable until poll returns
       different pixels or close is called. Only the UI task may poll. */
    const uint16_t *pixels;
} panel_playback_state_t;

esp_err_t panel_playback_open(const char *path, panel_playback_t **out);
void panel_playback_close(panel_playback_t *player);
void panel_playback_toggle(panel_playback_t *player);
void panel_playback_seek(panel_playback_t *player, int64_t position_ms);
void panel_playback_poll(panel_playback_t *player, panel_playback_state_t *out);
