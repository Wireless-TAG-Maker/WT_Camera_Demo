/** @file panel_shutter.c
 *  @brief Connect the full-screen camera controls to real capture and storage.
 */
#include "panel_shutter.h"

#include <string.h>
#include "esp_timer.h"
#include "panel_language.h"
#include "panel_camera_prefs.h"
#include "panel_camera_view.h"
#include "panel_capture.h"
#include "panel_preview_mode.h"

#define SECOND_US INT64_C(1000000)
#define FLASH_US INT64_C(120000)
#define NOTICE_US INT64_C(1500000)

static camera_view_state_t s_view, s_drawn;
static bool s_active, s_first_draw, s_camera_ready, s_mounted, s_capture_pending, s_exit_after_save;
static int64_t s_countdown_end, s_notice_end, s_flash_end;
static void (*s_leave)(void);

static void render(void)
{
    if (!s_active) return;
    camera_view_state_t visible = s_view;
    if (!visible.ready && visible.page == CAMERA_FINDER && visible.phase == CAMERA_IDLE &&
        visible.notice == CAMERA_NOTICE_NONE) {
        visible.notice = s_mounted ? CAMERA_NOTICE_NO_SIGNAL : CAMERA_NOTICE_NO_CARD;
    }
    if (s_first_draw || memcmp(&s_drawn, &visible, sizeof(visible)) != 0) {
        s_first_draw = false;
        s_drawn = visible;
        panel_camera_view_update(&visible);
    }
}

static void notify(camera_notice_t notice, int64_t now)
{
    s_view.notice = notice;
    s_notice_end = now + NOTICE_US;
}

static bool capture_available(int64_t now)
{
    if (!s_mounted || !s_camera_ready) {
        notify(!s_mounted ? CAMERA_NOTICE_NO_CARD : CAMERA_NOTICE_NO_SIGNAL, now);
        return false;
    }
    return true;
}

static void begin_capture(int64_t now)
{
    s_countdown_end = 0;
    s_view.phase = CAMERA_IDLE;
    if (!capture_available(now)) return;
    bool photo = s_view.mode == CAMERA_PHOTO;
    esp_err_t err = photo ? panel_capture_photo() :
        panel_capture_start_movie(s_view.mode == CAMERA_TIMELAPSE, s_view.prefs.interval_s, s_view.prefs.limit_s);
    if (err != ESP_OK) {
        notify(CAMERA_NOTICE_CAPTURE_FAILED, now);
        return;
    }
    s_capture_pending = true;
    s_exit_after_save = false;
    s_view.elapsed_s = 0;
    s_view.frames = 0;
    s_view.sweep_deg = 0;
    s_view.remaining_tenths = s_view.prefs.interval_s * 10U;
    s_view.phase = photo ? CAMERA_SAVING : CAMERA_STARTING;
    s_flash_end = photo ? now + FLASH_US : 0;
}

static void update_recording(const panel_capture_status_t *capture, int64_t now)
{
    int64_t elapsed = now - capture->started_us;
    s_view.elapsed_s = (uint32_t)(elapsed / SECOND_US);
    if (s_view.mode != CAMERA_TIMELAPSE) return;

    s_view.frames = capture->accepted_frames;
    int64_t period = s_view.prefs.interval_s * SECOND_US;
    int64_t remaining = capture->next_sample_us - now;
    if (remaining < 0) remaining = 0;
    if (remaining > period) remaining = period;
    s_view.sweep_deg = (unsigned)((period - remaining) * 360 / period);
    s_view.remaining_tenths = (unsigned)((remaining + 99999) / 100000);
}

void panel_shutter_poll(void)
{
    if (!s_active) return;
    int64_t now = esp_timer_get_time();
    if (s_view.notice != CAMERA_NOTICE_NONE && now >= s_notice_end) s_view.notice = CAMERA_NOTICE_NONE;
    if (s_view.phase == CAMERA_COUNTDOWN) {
        if (now < s_countdown_end) {
            s_view.countdown_s = (unsigned)((s_countdown_end - now + SECOND_US - 1) / SECOND_US);
        } else {
            begin_capture(now);
        }
    }
    if (s_capture_pending) {
        panel_capture_status_t cap = panel_capture_status();
        if (cap.state == PANEL_CAPTURE_RECORDING) {
            s_view.phase = CAMERA_RECORDING;
            update_recording(&cap, now);
        } else if (cap.state == PANEL_CAPTURE_STOPPING) {
            s_view.page = CAMERA_FINDER;
            s_view.phase = CAMERA_SAVING;
        } else if (cap.state == PANEL_CAPTURE_IDLE && now >= s_flash_end) {
            bool saved = cap.error == ESP_OK && cap.filename[0] != '\0';
            bool return_home = saved && s_exit_after_save && !cap.limit_reached;
            s_capture_pending = false;
            s_flash_end = 0;
            s_exit_after_save = false;
            s_view.page = CAMERA_FINDER;
            s_view.phase = CAMERA_IDLE;
            if (return_home && s_leave) {
                s_leave();
                return;
            }
            if (saved || cap.error != ESP_OK) notify(saved ? CAMERA_NOTICE_SAVED : CAMERA_NOTICE_CAPTURE_FAILED, now);
        }
    }
    render();
}

static void finish_movie(bool exit_after_save)
{
    s_exit_after_save = exit_after_save;
    panel_capture_stop();
    s_view.page = CAMERA_FINDER;
    s_view.phase = CAMERA_SAVING;
}

static void camera_action(camera_action_t action, int key, unsigned value)
{
    if (!s_active) return;
    /* Honor a simultaneous automatic stop before interpreting the touch as a manual one. */
    camera_phase_t old_phase = s_view.phase;
    panel_capture_poll();
    panel_shutter_poll();
    if (!s_active || (old_phase != s_view.phase && s_view.phase != CAMERA_RECORDING)) return;
    if (s_view.phase == CAMERA_SAVING) return;
    int64_t now = esp_timer_get_time();
    if (s_view.page == CAMERA_SETTINGS) {
        if (action == CAMERA_ACT_BACK || action == CAMERA_ACT_DISMISS) {
            s_view.page = CAMERA_FINDER;
        } else if (action == CAMERA_ACT_OPTION && value <= UINT16_MAX) {
            esp_err_t err = panel_camera_prefs_set(s_view.mode, key, (uint16_t)value);
            s_view.prefs = panel_camera_prefs_get(s_view.mode);
            if (err != ESP_OK) notify(CAMERA_NOTICE_PREFS_FAILED, now);
        } else if (action == CAMERA_ACT_PREVIEW_MODE && s_view.preview_selectable && value <= 1 &&
                   s_view.phase == CAMERA_IDLE && ((bool)value != s_view.preview_high_speed || !s_camera_ready)) {
            esp_err_t err = panel_preview_switch((bool)value);
            s_view.preview_high_speed = panel_preview_high_speed();
            if (err == ESP_OK) {
                s_view.page = CAMERA_FINDER;
                s_view.notice = CAMERA_NOTICE_NONE;
            } else {
                notify(CAMERA_NOTICE_PREVIEW_FAILED, esp_timer_get_time());
            }
        }
    } else if (s_view.page == CAMERA_CONFIRM) {
        if (action == CAMERA_ACT_FINISH) finish_movie(true);
        else if (action == CAMERA_ACT_BACK || action == CAMERA_ACT_DISMISS) s_view.page = CAMERA_FINDER;
    } else if (s_view.phase == CAMERA_COUNTDOWN) {
        if (action == CAMERA_ACT_BACK || action == CAMERA_ACT_SHUTTER) {
            s_countdown_end = 0;
            s_view.phase = CAMERA_IDLE;
        }
    } else if (s_view.phase == CAMERA_STARTING || s_view.phase == CAMERA_RECORDING) {
        if (action == CAMERA_ACT_BACK) s_view.page = CAMERA_CONFIRM;
        else if (action == CAMERA_ACT_SHUTTER) finish_movie(false);
    } else if (action == CAMERA_ACT_MODE && value < CAMERA_MODE_COUNT) {
        s_view.mode = value;
        s_view.prefs = panel_camera_prefs_get(s_view.mode);
        s_view.page = CAMERA_FINDER;
        s_view.notice = CAMERA_NOTICE_NONE;
    } else if (action == CAMERA_ACT_BACK) {
        if (s_leave) s_leave();
        return;
    } else if (action == CAMERA_ACT_SETTINGS) {
        s_view.page = CAMERA_SETTINGS;
        s_view.notice = CAMERA_NOTICE_NONE;
    } else if (action == CAMERA_ACT_SHUTTER && capture_available(now)) {
        s_view.notice = CAMERA_NOTICE_NONE;
        if (s_view.prefs.delay_s) {
            s_view.countdown_s = s_view.prefs.delay_s;
            s_countdown_end = now + s_view.prefs.delay_s * SECOND_US;
            s_view.phase = CAMERA_COUNTDOWN;
        } else {
            begin_capture(now);
        }
    }
    render();
}

void panel_shutter_create(lv_obj_t *screen, bool storage_present, void (*leave)(void))
{
    s_mounted = storage_present;
    s_leave = leave;
    panel_camera_prefs_load();
    panel_camera_view_create(screen, camera_action);
}

void panel_shutter_enter(void)
{
    s_active = true;
    s_first_draw = true;
    s_view = (camera_view_state_t){
        .mode = CAMERA_PHOTO, .prefs = panel_camera_prefs_get(CAMERA_PHOTO),
        .ready = s_camera_ready && s_mounted,
        .english = panel_language_english(),
        .preview_selectable = PANEL_PREVIEW_SELECTABLE,
        .preview_high_speed = panel_preview_high_speed(),
    };
    render();
}

void panel_shutter_update(bool camera_ready, bool storage_present)
{
    s_camera_ready = camera_ready;
    s_mounted = storage_present;
    s_view.ready = s_camera_ready && s_mounted;
    panel_shutter_poll();
}

bool panel_shutter_blackout(void)
{
    return s_active && s_flash_end != 0;
}

void panel_shutter_leave(void)
{
    s_active = false;
    s_countdown_end = 0;
    s_notice_end = 0;
}
