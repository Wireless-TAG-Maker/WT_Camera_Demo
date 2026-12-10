/** @file panel_video_view.c
 *  @brief Present video frames and translate touch controls into playback requests.
 */
#include "panel_video_view.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "assets/camera/camera_assets.h"
#include "panel_language.h"
#include "panel_media_style.h"
#include "panel_playback.h"
#include "panel_video_reader.h"
#include "panel_widgets.h"

enum { WIDTH = PANEL_VIDEO_FRAME_WIDTH, HEIGHT = PANEL_VIDEO_FRAME_HEIGHT, SEEK_STEPS = 1000, WHITE = 0xffffff };

static struct {
    lv_obj_t *browser, *screen, *image, *controls, *transport;
    lv_obj_t *format, *message, *symbol, *slider, *elapsed, *total;
    lv_timer_t *poll;
    lv_image_dsc_t frame;
    panel_playback_t *player;
    panel_playback_state_t state;
    bool dragging;
} s;

static void set_time(lv_obj_t *label, int64_t ms, bool subsecond)
{
    uint64_t seconds = ms > 0 ? (uint64_t)ms / 1000 : 0;
    char text[32];
    if (seconds >= 3600) {
        snprintf(text, sizeof(text), "%" PRIu64 ":%02u:%02u", seconds / 3600,
                 (unsigned)(seconds / 60 % 60), (unsigned)(seconds % 60));
    } else if (subsecond) {
        snprintf(text, sizeof(text), "0:00.%u", (unsigned)(ms / 100));
    } else {
        snprintf(text, sizeof(text), "%u:%02u", (unsigned)(seconds / 60), (unsigned)(seconds % 60));
    }
    panel_set_text(label, text);
}

static int64_t slider_time(void)
{
    return (int64_t)(lv_slider_get_value(s.slider) / (double)SEEK_STEPS * s.state.duration_ms);
}

static void scrub(lv_event_t *event)
{
    if (!s.player || s.state.duration_ms <= 0) return;
    switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
        s.dragging = true;
        break;
    case LV_EVENT_VALUE_CHANGED:
        set_time(s.elapsed, slider_time(), s.state.duration_ms < 1000);
        break;
    case LV_EVENT_RELEASED:
        panel_playback_seek(s.player, slider_time());
        s.dragging = false;
        break;
    case LV_EVENT_PRESS_LOST:
        s.dragging = false;
        break;
    default:
        break;
    }
}

static void toggle_playback(lv_event_t *event)
{
    (void)event;
    if (s.player) panel_playback_toggle(s.player);
}

static void toggle_controls(lv_event_t *event)
{
    (void)event;
    if (s.state.phase == PANEL_PLAYBACK_PLAYING || s.state.phase == PANEL_PLAYBACK_PAUSED) {
        lv_obj_set_flag(s.controls, LV_OBJ_FLAG_HIDDEN, !lv_obj_has_flag(s.controls, LV_OBJ_FLAG_HIDDEN));
    }
}

static void back(lv_event_t *event)
{
    (void)event;
    panel_video_view_close();
}

static lv_obj_t *shade(lv_obj_t *parent, int y, int height, lv_opa_t top, lv_opa_t bottom)
{
    lv_obj_t *obj = panel_box(parent, 0, y, WIDTH, height, 0, 0);
    lv_obj_set_style_bg_grad_color(obj, lv_color_black(), 0);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_main_opa(obj, top, 0);
    lv_obj_set_style_bg_grad_opa(obj, bottom, 0);
    return obj;
}

static void create_controls(const char *name)
{
    s.controls = panel_box(s.screen, 0, 0, WIDTH, HEIGHT, 0, 0);
    lv_obj_set_style_bg_opa(s.controls, LV_OPA_TRANSP, 0);
    shade(s.controls, 0, 128, 222, 0);
    lv_obj_t *button = panel_box(s.controls, 20, 20, 48, 48, MEDIA_GLASS, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(button, MEDIA_GLASS_OPA, 0);
    lv_obj_set_style_bg_image_src(button, &camera_icon_back, 0);
    lv_obj_set_style_bg_image_recolor(button, lv_color_white(), 0);
    lv_obj_set_style_bg_image_recolor_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_ext_click_area(button, 8);
    panel_bind_click(button, back);
    lv_obj_t *title = panel_label(s.controls, name, 84, 18, &lv_font_montserrat_20, WHITE);
    lv_obj_set_width(title, 368);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    s.format = panel_label(s.controls, "AVI", 85, 49, LV_FONT_DEFAULT, WHITE);
    s.message = panel_label(s.controls, panel_text("正在读取 SD 卡…", "Reading SD card..."), 0, 0,
                            &lv_font_montserrat_20, WHITE);
    lv_obj_set_style_bg_color(s.message, lv_color_hex(MEDIA_GLASS), 0);
    lv_obj_set_style_bg_opa(s.message, MEDIA_GLASS_OPA, 0);
    lv_obj_set_style_pad_hor(s.message, 16, 0);
    lv_obj_set_style_pad_ver(s.message, 8, 0);
    lv_obj_set_style_radius(s.message, LV_RADIUS_CIRCLE, 0);
    lv_obj_center(s.message);

    s.transport = shade(s.controls, 500, 140, 0, 238);
    button = panel_box(s.transport, 24, 55, 62, 62, MEDIA_AMBER, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_color(button, lv_color_hex(0xffe6a3), LV_STATE_PRESSED);
    panel_bind_click(button, toggle_playback);
    s.symbol = panel_label(button, LV_SYMBOL_PAUSE, 0, 0, &lv_font_montserrat_20, MEDIA_GLASS);
    lv_obj_center(s.symbol);
    s.elapsed = panel_label(s.transport, "0:00", 108, 57, &lv_font_montserrat_20, WHITE);
    s.total = panel_label(s.transport, "0:00", 304, 57, &lv_font_montserrat_20, 0xd7dad6);
    lv_obj_set_width(s.total, 148);
    lv_obj_set_style_text_align(s.total, LV_TEXT_ALIGN_RIGHT, 0);
    s.slider = lv_slider_create(s.transport);
    lv_obj_remove_style_all(s.slider);
    lv_slider_set_range(s.slider, 0, SEEK_STEPS);
    lv_obj_set_pos(s.slider, 108, 93);
    lv_obj_set_size(s.slider, 344, 6);
    lv_obj_set_ext_click_area(s.slider, 18);
    lv_obj_set_style_bg_color(s.slider, lv_color_hex(0x69716b), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s.slider, lv_color_hex(MEDIA_AMBER), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s.slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s.slider, 4, LV_PART_KNOB);
    const lv_style_selector_t parts[] = {LV_PART_MAIN, LV_PART_INDICATOR, LV_PART_KNOB};
    for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        lv_obj_set_style_bg_opa(s.slider, LV_OPA_COVER, parts[i]);
        lv_obj_set_style_radius(s.slider, LV_RADIUS_CIRCLE, parts[i]);
    }
    lv_obj_add_event_cb(s.slider, scrub, LV_EVENT_ALL, NULL);
    lv_obj_add_flag(s.transport, LV_OBJ_FLAG_HIDDEN);
}

static void show_phase(const panel_playback_state_t *state)
{
    bool ready = state->phase != PANEL_PLAYBACK_LOADING && state->phase != PANEL_PLAYBACK_ERROR;
    lv_obj_set_flag(s.transport, LV_OBJ_FLAG_HIDDEN, !ready);
    lv_obj_set_flag(s.message, LV_OBJ_FLAG_HIDDEN, ready);
    if (!ready || state->phase == PANEL_PLAYBACK_ENDED) lv_obj_remove_flag(s.controls, LV_OBJ_FLAG_HIDDEN);
    if (ready) {
        panel_set_text(s.format, "MJPEG AVI");
        const char *symbol = state->phase == PANEL_PLAYBACK_PLAYING ? LV_SYMBOL_PAUSE :
                             state->phase == PANEL_PLAYBACK_ENDED ? LV_SYMBOL_REFRESH : LV_SYMBOL_PLAY;
        panel_set_text(s.symbol, symbol);
    } else if (state->phase == PANEL_PLAYBACK_ERROR) {
        const char *message = panel_text("无法播放视频", "Cannot play this video");
        if (state->error == ESP_ERR_NOT_SUPPORTED) message = panel_text("不支持此视频格式", "Unsupported video format");
        if (state->error == ESP_ERR_NO_MEM) message = panel_text("内存不足", "Not enough memory");
        panel_set_text(s.message, message);
    }
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    panel_playback_state_t state;
    panel_playback_poll(s.player, &state);
    if (state.pixels && state.pixels != s.state.pixels) {
        lv_image_cache_drop(&s.frame);
        s.frame.data = (const uint8_t *)state.pixels;
        if (!s.state.pixels) lv_image_set_src(s.image, &s.frame);
        lv_obj_invalidate(s.image);
    }
    if (state.phase != s.state.phase) show_phase(&state);
    if (!s.dragging && state.duration_ms > 0) {
        int value = (int)(state.position_ms / (double)state.duration_ms * SEEK_STEPS);
        lv_slider_set_value(s.slider, value, LV_ANIM_OFF);
        set_time(s.elapsed, state.position_ms, state.duration_ms < 1000);
        set_time(s.total, state.duration_ms, state.duration_ms < 1000);
    }
    s.state = state;
}

void panel_video_view_open(lv_obj_t *browser, const char *path)
{
    if (s.screen) return;
    s.browser = browser;
    s.screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s.screen);
    lv_obj_remove_flag(s.screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s.screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s.screen, LV_OPA_COVER, 0);
    panel_bind_click(s.screen, toggle_controls);
    s.image = lv_image_create(s.screen);
    lv_obj_remove_flag(s.image, LV_OBJ_FLAG_CLICKABLE);
    s.frame = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                   .w = WIDTH, .h = HEIGHT, .stride = WIDTH * 2},
        .data_size = WIDTH * HEIGHT * 2,
    };
    const char *name = strrchr(path, '/');
    create_controls(name ? name + 1 : path);
    lv_screen_load(s.screen);
    s.state.phase = PANEL_PLAYBACK_LOADING;
    s.poll = lv_timer_create(refresh, 16, NULL);
    esp_err_t error = s.poll ? panel_playback_open(path, &s.player) : ESP_ERR_NO_MEM;
    if (error != ESP_OK) {
        if (s.poll) lv_timer_pause(s.poll);
        s.state = (panel_playback_state_t){.phase = PANEL_PLAYBACK_ERROR, .error = error};
        show_phase(&s.state);
    }
}

bool panel_video_view_active(void)
{
    return s.screen != NULL;
}

void panel_video_view_close(void)
{
    if (!s.screen) return;
    if (s.poll) lv_timer_delete(s.poll);
    lv_screen_load(s.browser);
    lv_obj_delete(s.screen);
    lv_image_cache_drop(&s.frame);
    if (s.player) panel_playback_close(s.player);
    memset(&s, 0, sizeof(s));
}
