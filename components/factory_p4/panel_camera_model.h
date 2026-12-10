/** @file panel_camera_model.h
 *  @brief State presented by the full-screen P4 camera controls.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { CAMERA_PHOTO, CAMERA_VIDEO, CAMERA_TIMELAPSE, CAMERA_MODE_COUNT } camera_mode_t;
typedef enum { CAMERA_DELAY, CAMERA_LIMIT, CAMERA_INTERVAL } camera_option_t;
typedef enum {
    CAMERA_IDLE, CAMERA_COUNTDOWN, CAMERA_STARTING, CAMERA_RECORDING, CAMERA_SAVING,
} camera_phase_t;
typedef enum { CAMERA_FINDER, CAMERA_SETTINGS, CAMERA_CONFIRM } camera_page_t;
typedef enum {
    CAMERA_NOTICE_NONE, CAMERA_NOTICE_SAVED, CAMERA_NOTICE_CAPTURE_FAILED,
    CAMERA_NOTICE_NO_CARD, CAMERA_NOTICE_NO_SIGNAL, CAMERA_NOTICE_PREFS_FAILED,
    CAMERA_NOTICE_PREVIEW_FAILED,
} camera_notice_t;
typedef enum {
    CAMERA_ACT_BACK, CAMERA_ACT_SETTINGS, CAMERA_ACT_SHUTTER, CAMERA_ACT_MODE,
    CAMERA_ACT_OPTION, CAMERA_ACT_DISMISS, CAMERA_ACT_FINISH, CAMERA_ACT_PREVIEW_MODE,
} camera_action_t;

typedef struct {
    uint16_t delay_s, limit_s, interval_s;
} camera_prefs_t;

typedef struct {
    camera_mode_t mode;
    camera_page_t page;
    camera_phase_t phase;
    camera_prefs_t prefs;
    camera_notice_t notice;
    bool english, ready, preview_selectable, preview_high_speed;
    uint32_t elapsed_s, frames;
    unsigned countdown_s, sweep_deg, remaining_tenths;
} camera_view_state_t;

/* MODE uses value=mode. OPTION uses key=camera_option_t, value=seconds.
 * PREVIEW_MODE uses value=1 for high speed or 0 for wide view. */
typedef void (*camera_action_cb_t)(camera_action_t action, int key, unsigned value);

/* Four selectable values per row, in presentation order. */
const uint16_t *panel_camera_options(camera_mode_t mode, camera_option_t key);
