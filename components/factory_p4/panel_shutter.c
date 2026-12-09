/**
 * @file panel_shutter.c
 * @brief Full-screen photo and time-lapse controls for the P4 viewfinder.
 */
#include "panel_shutter.h"

#include <inttypes.h>
#include <stdio.h>
#include "esp_timer.h"
#include "panel_capture.h"
#include "panel_geometry.h"
#include "panel_widgets.h"

enum { SWIPE_DISTANCE = 44, RECORD_RED = 0xDE544B, CLOCK_REFRESH_MS = 50, SHUTTER_BLACK_MS = 120 };

static lv_obj_t *s_photo, *s_lapse, *s_shutter, *s_core, *s_status;
static lv_obj_t *s_ring, *s_elapsed;
static lv_timer_t *s_clock_timer;
static bool s_time_lapse, s_camera_ready, s_storage_present, s_show_result;
static bool s_blackout;
static uint32_t s_blackout_tick;
static lv_point_t s_press;
static esp_err_t s_request_error;

static void draw_clock(const panel_capture_status_t *capture)
{
    const int64_t now = esp_timer_get_time();
    uint64_t seconds = (uint64_t)(now - capture->started_us) / 1000000;
    char text[40];
    snprintf(text, sizeof(text), "%02" PRIu64 ":%02u:%02u", seconds / 3600,
             (unsigned)(seconds / 60 % 60), (unsigned)(seconds % 60));
    panel_set_text(s_elapsed, text);
    snprintf(text, sizeof(text), "REC   %" PRIu32 " frames", capture->frames);
    panel_set_text(s_status, text);

    /* A slow encoder or SD card can miss a slot. Stay at zero until CSI
       hands off a new frame and publishes its next sampling deadline. */
    int degrees = 0;
    if (capture->last_sample_us && capture->next_sample_us > now) {
        int64_t interval = capture->next_sample_us - capture->last_sample_us;
        degrees = (int)((capture->next_sample_us - now) * 360 / interval);
    }
    lv_arc_set_value(s_ring, degrees);
}

static void clock_tick(lv_timer_t *timer)
{
    (void)timer;
    panel_capture_status_t capture = panel_capture_status();
    if (capture.state == PANEL_CAPTURE_RECORDING) {
        draw_clock(&capture);
    } else {
        panel_shutter_update(s_camera_ready, s_storage_present);
    }
}

void panel_shutter_update(bool camera_ready, bool storage_present)
{
    s_camera_ready = camera_ready;
    s_storage_present = storage_present;
    panel_capture_status_t capture = panel_capture_status();
    const bool idle = capture.state == PANEL_CAPTURE_IDLE;
    const bool recording = capture.state == PANEL_CAPTURE_RECORDING;
    const bool available = (camera_ready && storage_present && idle) || recording;
    lv_obj_set_state(s_photo, LV_STATE_CHECKED, !s_time_lapse);
    lv_obj_set_state(s_lapse, LV_STATE_CHECKED, s_time_lapse);
    lv_obj_set_state(s_shutter, LV_STATE_DISABLED, !available);
    lv_obj_set_state(s_core, LV_STATE_DISABLED, !available);
    lv_obj_set_state(s_core, LV_STATE_CHECKED, s_time_lapse);
    lv_obj_set_state(s_core, LV_STATE_USER_1, recording);
    if (recording == lv_obj_has_flag(s_ring, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_flag(s_ring, LV_OBJ_FLAG_HIDDEN, !recording);
        lv_obj_set_flag(s_elapsed, LV_OBJ_FLAG_HIDDEN, !recording);
        lv_obj_align(s_status, recording ? LV_ALIGN_BOTTOM_MID : LV_ALIGN_CENTER, 0, recording ? 1 : 0);
        lv_obj_set_state(s_status, LV_STATE_USER_1, recording);
        if (s_clock_timer) {
            if (recording) lv_timer_resume(s_clock_timer);
            else lv_timer_pause(s_clock_timer);
        }
    }
    if (recording) {
        draw_clock(&capture);
        return;
    }

    const char *status;
    char text[48];
    if (capture.state == PANEL_CAPTURE_STOPPING) {
        status = "Saving video...";
    } else if (capture.state == PANEL_CAPTURE_PHOTO) {
        status = "Saving photo...";
    } else if (!storage_present) {
        status = LV_SYMBOL_SD_CARD "   SD unavailable";
    } else if (!camera_ready) {
        status = "No camera signal";
    } else if (s_show_result && (s_request_error != ESP_OK || capture.error != ESP_OK)) {
        esp_err_t error = s_request_error != ESP_OK ? s_request_error : capture.error;
        status = error == ESP_ERR_NO_MEM ? "Out of memory" : "Capture failed";
    } else if (s_show_result && capture.filename[0]) {
        snprintf(text, sizeof(text), LV_SYMBOL_OK "   %s", capture.filename);
        status = text;
    } else if (s_time_lapse) {
        status = "1s interval   /   10 fps";
    } else {
        snprintf(text, sizeof(text), "%u x %u   /   4:3", (unsigned)PANEL_CROP_W, (unsigned)PANEL_CAPTURE_H);
        status = text;
    }
    panel_set_text(s_status, status);
}

bool panel_shutter_blackout(void)
{
    if (s_blackout && lv_tick_elaps(s_blackout_tick) >= SHUTTER_BLACK_MS &&
            panel_capture_status().state == PANEL_CAPTURE_IDLE) {
        s_blackout = false;
        panel_shutter_update(s_camera_ready, s_storage_present);
    }
    return s_blackout;
}

static void select_mode(bool time_lapse)
{
    if (!s_blackout && s_time_lapse != time_lapse && panel_capture_status().state == PANEL_CAPTURE_IDLE) {
        s_time_lapse = time_lapse;
        s_show_result = false;
        panel_shutter_update(s_camera_ready, s_storage_present);
    }
}

static void mode_clicked(lv_event_t *event)
{
    select_mode(lv_event_get_target(event) == s_lapse);
}

static void shoot(lv_event_t *event)
{
    (void)event;
    if (s_blackout) return;
    s_show_result = true;
    if (panel_capture_status().state == PANEL_CAPTURE_RECORDING) {
        panel_capture_stop();
        s_request_error = ESP_OK;
    } else if (s_time_lapse) {
        s_request_error = panel_capture_start();
    } else {
        s_request_error = panel_capture_photo();
        if (s_request_error == ESP_OK) {
            s_blackout_tick = lv_tick_get();
            s_blackout = true;
        }
    }
    panel_shutter_update(s_camera_ready, s_storage_present);
}

/* Read total displacement so gradual swipes still work at the panel's touch rate.
   Consuming the release prevents a mode swipe from also firing a shutter or exit tap. */
static void track_swipe(lv_event_t *event)
{
    lv_indev_t *input = lv_event_get_indev(event);
    if (!input) return;
    if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
        lv_indev_get_point(input, &s_press);
        return;
    }
    lv_point_t point;
    lv_indev_get_point(input, &point);
    int dx = point.x - s_press.x;
    int dy = point.y - s_press.y;
    if (LV_MAX(LV_ABS(dx), LV_ABS(dy)) >= SWIPE_DISTANCE) {
        if (LV_ABS(dx) > LV_ABS(dy)) select_mode(dx < 0);
        lv_indev_wait_release(input);
    }
}

static void allow_swipe(lv_obj_t *obj)
{
    lv_obj_add_flag(obj, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(obj, track_swipe, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(obj, track_swipe, LV_EVENT_PRESSING, NULL);
}

static void icon_outline(lv_obj_t *parent, int x, int y, int w, int h, int radius)
{
    lv_obj_t *outline = panel_box(parent, x, y, w, h, PAPER, radius);
    lv_obj_set_style_bg_opa(outline, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(outline, 2, 0);
    lv_obj_set_style_border_color(outline, lv_color_hex(PAPER), 0);
}

static lv_obj_t *mode_button(lv_obj_t *strip, int x, int w, bool time_lapse)
{
    lv_obj_t *obj = panel_box(strip, x, 3, w, PANEL_MODES_H - 6, INK, (PANEL_MODES_H - 6) / 2);
    lv_obj_set_style_bg_color(obj, lv_color_hex(BRAND_BLUE), LV_STATE_CHECKED);
    if (time_lapse) {
        /* Stopwatch with a crown and two hands. */
        panel_box(obj, 20, 9, 6, 3, PAPER, 1);
        icon_outline(obj, 14, 12, 18, 18, LV_RADIUS_CIRCLE);
        panel_box(obj, 22, 16, 2, 7, PAPER, 1);
        panel_box(obj, 22, 21, 5, 2, PAPER, 1);
    } else {
        /* Camera body, viewfinder and lens. */
        panel_box(obj, 19, 11, 10, 4, PAPER, 2);
        icon_outline(obj, 13, 14, 22, 15, 3);
        icon_outline(obj, 20, 17, 8, 8, LV_RADIUS_CIRCLE);
    }
    lv_obj_t *label = panel_label(obj, time_lapse ? "Time-lapse" : "Photo", 0, 0, LV_FONT_DEFAULT, PAPER);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, time_lapse ? 40 : 43, 0);
    panel_bind_click(obj, mode_clicked);
    allow_swipe(obj);
    return obj;
}

void panel_shutter_create(lv_obj_t *screen, bool storage_present, lv_event_cb_t leave)
{
    allow_swipe(screen);
    lv_obj_t *back = panel_box(screen, PANEL_BACK_X, PANEL_BACK_Y, PANEL_BACK_SIZE, PANEL_BACK_SIZE,
                               INK, PANEL_BACK_SIZE / 2);
    lv_obj_center(panel_label(back, LV_SYMBOL_LEFT, 0, 0, &lv_font_montserrat_20, PAPER));
    panel_bind_click(back, leave);
    allow_swipe(back);

    lv_obj_t *info = panel_box(screen, PANEL_CAPTURE_INFO_X, PANEL_CAPTURE_INFO_Y,
                               PANEL_CAPTURE_INFO_W, PANEL_CAPTURE_INFO_H, INK, PANEL_CAPTURE_INFO_H / 2);
    lv_obj_add_flag(info, LV_OBJ_FLAG_CLICKABLE);
    allow_swipe(info);
    s_status = panel_label(info, "", 0, 0, LV_FONT_DEFAULT, PAPER);
    lv_obj_set_style_text_color(s_status, lv_color_hex(ALERT), LV_STATE_USER_1);
    lv_obj_center(s_status);
    s_elapsed = panel_label(info, "", 0, 0, &lv_font_montserrat_20, PAPER);
    lv_obj_align(s_elapsed, LV_ALIGN_TOP_MID, 0, -1);
    lv_obj_add_flag(s_elapsed, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *modes = panel_box(screen, PANEL_MODES_X, PANEL_MODES_Y, PANEL_MODES_W, PANEL_MODES_H,
                                INK, PANEL_MODES_H / 2);
    lv_obj_add_flag(modes, LV_OBJ_FLAG_CLICKABLE);
    allow_swipe(modes);
    s_photo = mode_button(modes, 3, 99, false);
    s_lapse = mode_button(modes, 102, PANEL_MODES_W - 105, true);

    s_shutter = panel_box(screen, PANEL_SHUTTER_X, PANEL_SHUTTER_Y, PANEL_SHUTTER_SIZE, PANEL_SHUTTER_SIZE,
                          INK, PANEL_SHUTTER_SIZE / 2);
    lv_obj_set_style_border_width(s_shutter, 3, 0);
    lv_obj_set_style_border_color(s_shutter, lv_color_hex(PAPER), 0);
    lv_obj_set_style_border_color(s_shutter, lv_color_hex(MUTED), LV_STATE_DISABLED);
    s_core = panel_box(s_shutter, 0, 0, 58, 58, PAPER, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_color(s_core, lv_color_hex(RECORD_RED), LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(s_core, lv_color_hex(EDGE), LV_STATE_DISABLED);
    lv_obj_set_style_width(s_core, 28, LV_STATE_USER_1);
    lv_obj_set_style_height(s_core, 28, LV_STATE_USER_1);
    lv_obj_set_style_radius(s_core, 6, LV_STATE_USER_1);
    lv_obj_center(s_core);
    s_ring = lv_arc_create(s_shutter);
    lv_obj_remove_style_all(s_ring);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(s_ring, PANEL_SHUTTER_SIZE - 12, PANEL_SHUTTER_SIZE - 12);
    lv_obj_center(s_ring);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(EDGE), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring, lv_color_hex(RECORD_RED), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_ring, 5, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring, 5, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring, true, LV_PART_INDICATOR);
    lv_arc_set_rotation(s_ring, 270);
    lv_arc_set_bg_angles(s_ring, 0, 360);
    lv_arc_set_range(s_ring, 0, 360);
    lv_arc_set_value(s_ring, 0);
    s_clock_timer = lv_timer_create(clock_tick, CLOCK_REFRESH_MS, NULL);
    if (s_clock_timer) lv_timer_pause(s_clock_timer);
    panel_bind_click(s_shutter, shoot);
    allow_swipe(s_shutter);
    panel_shutter_update(false, storage_present);
}

void panel_shutter_leave(void)
{
    if (panel_capture_status().state == PANEL_CAPTURE_RECORDING) {
        panel_capture_stop();
    }
    s_show_result = false;
    s_request_error = ESP_OK;
}
