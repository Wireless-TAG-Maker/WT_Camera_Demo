/** @file panel_camera_view.c
 *  @brief Bilingual viewfinder and capture settings.
 */
#include "panel_camera_view.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "panel_media_style.h"
#include "assets/camera/camera_assets.h"

enum {
    WIDTH = 480, HEIGHT = 640,
    WHITE = 0xffffff, BLACK = 0, RED = 0xff554d,
    INK = 0x191a18, SWIPE_DISTANCE = 44,
};

typedef struct {
    camera_action_t action;
    int key;
    unsigned value;
} control_t;

static struct {
    lv_obj_t *root, *badge, *time, *frame_separator, *frames;
    lv_obj_t *arc, *tip, *remaining_chip, *remaining, *countdown;
    lv_point_t press;
    camera_action_cb_t action;
    camera_view_state_t state;
    bool drawn;
    /* At most 14 settings options plus the underlying buttons and dismiss targets. */
    control_t controls[32];
    unsigned control_count;
} view;

static const char *copy(const char *zh, const char *en)
{
    return view.state.english ? en : zh;
}

static const char *mode_name(camera_mode_t mode)
{
    static const char *const names[][2] = {
        [CAMERA_PHOTO] = {"拍照", "Photo"},
        [CAMERA_VIDEO] = {"录像", "Video"},
        [CAMERA_TIMELAPSE] = {"延时摄影", "Time-lapse"},
    };
    return names[mode][view.state.english];
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h,
                     unsigned color, int radius, lv_opa_t opacity)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, opacity, 0);
    if (radius) lv_obj_set_style_radius(obj, radius, 0);
    return obj;
}

static void outline(lv_obj_t *obj, unsigned color, int width, lv_opa_t opacity)
{
    lv_obj_set_style_border_width(obj, width, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_border_opa(obj, opacity, 0);
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int mid_y,
                       int width, lv_text_align_t align, const lv_font_t *font, unsigned color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(obj, align, 0);
    lv_obj_set_pos(obj, x, mid_y - font->line_height / 2);
    lv_obj_set_size(obj, width, font->line_height);
    lv_label_set_text(obj, text);
    return obj;
}

static int text_width(const char *text, const lv_font_t *font)
{
    return lv_text_get_width(text, (uint32_t)strlen(text), font, 0);
}

static lv_obj_t *icon(lv_obj_t *parent, const lv_image_dsc_t *art, int x, int y, unsigned color)
{
    lv_obj_t *obj = lv_image_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(obj, art);
    lv_obj_set_style_image_recolor(obj, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_pos(obj, x, y);
    return obj;
}

static void click(lv_event_t *event)
{
    const control_t target = *(const control_t *)lv_event_get_user_data(event);
    view.action(target.action, target.key, target.value);
}

static void bind(lv_obj_t *obj, camera_action_t action, int key, unsigned value)
{
    LV_ASSERT(view.control_count < sizeof(view.controls) / sizeof(view.controls[0]));
    control_t *target = &view.controls[view.control_count++];
    *target = (control_t){.action = action, .key = key, .value = value};
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(obj, click, LV_EVENT_CLICKED, target);
}

static void swipe(lv_event_t *event)
{
    lv_indev_t *input = lv_event_get_indev(event);
    if (!input) return;
    if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
        lv_indev_get_point(input, &view.press);
        return;
    }
    lv_point_t at;
    lv_indev_get_point(input, &at);
    int dx = at.x - view.press.x, dy = at.y - view.press.y;
    if (LV_MAX(LV_ABS(dx), LV_ABS(dy)) < SWIPE_DISTANCE) return;
    lv_indev_wait_release(input);
    int next = (int)view.state.mode + (dx < 0 ? 1 : -1);
    if (LV_ABS(dx) > LV_ABS(dy) && next >= 0 && next < CAMERA_MODE_COUNT) {
        view.action(CAMERA_ACT_MODE, 0, (unsigned)next);
    }
}

static void enable_swipe(lv_obj_t *obj)
{
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(obj, swipe, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(obj, swipe, LV_EVENT_PRESSING, NULL);
}

static void gradient(int y, int height, lv_opa_t top, lv_opa_t bottom)
{
    lv_obj_t *obj = box(view.root, 0, y, WIDTH, height, BLACK, 0, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(obj, lv_color_hex(BLACK), 0);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_main_opa(obj, top, 0);
    lv_obj_set_style_bg_grad_opa(obj, bottom, 0);
}

static void round_button(lv_obj_t *parent, int x, int y, int size, unsigned color,
                         lv_opa_t opacity, const lv_image_dsc_t *art, camera_action_t action)
{
    lv_obj_t *obj = box(parent, x, y, size, size, color, LV_RADIUS_CIRCLE, opacity);
    icon(obj, art, (size - (int)art->header.w) / 2, (size - (int)art->header.h) / 2, WHITE);
    int pad_y = size == 46 ? 9 : 8;
    int pad_x = action == CAMERA_ACT_SETTINGS ? 10 : pad_y;
    lv_obj_t *hit = box(parent, x - pad_x, y - pad_y, size + 2 * pad_x, size + 2 * pad_y,
                        BLACK, 0, LV_OPA_TRANSP);
    bind(hit, action, 0, 0);
}

static void draw_back(camera_action_t action)
{
    round_button(view.root, 20, 20, 48, MEDIA_GLASS, MEDIA_GLASS_OPA, &camera_icon_back, action);
}

static void format_option(char *text, size_t size, camera_option_t key, uint16_t value)
{
    if (!value) {
        snprintf(text, size, "%s", key == CAMERA_DELAY ? copy("关", "Off") : copy("不限", "No limit"));
    } else {
        const char *unit = value < 60 ? copy("秒", "s") : copy("分", "min");
        snprintf(text, size, "%u %s", value < 60 ? value : value / 60, unit);
    }
}

static int parameter(lv_obj_t *chip, const lv_image_dsc_t *art, const char *text, int x)
{
    if (x != 13) {
        box(chip, x + 11, 9, 1, 20, WHITE, 0, 66);
        x += 23;
    }
    icon(chip, art, x, 10, WHITE);
    int width = text_width(text, &camera_font_16);
    label(chip, text, x + 24, 19, width + 1, LV_TEXT_ALIGN_LEFT, &camera_font_16, WHITE);
    return x + 24 + width;
}

static void draw_parameters(void)
{
    const camera_view_state_t *s = &view.state;
    lv_obj_t *chip = box(view.root, 84, 25, 300, 38, MEDIA_GLASS, 20, MEDIA_GLASS_OPA);
    char value[24], text[48];
    int x = 13;
    if (s->mode == CAMERA_PHOTO || s->prefs.delay_s) {
        format_option(value, sizeof(value), CAMERA_DELAY, s->prefs.delay_s);
        const char *prefix = s->mode == CAMERA_PHOTO ? copy("倒计时 ", "Timer ") : "";
        snprintf(text, sizeof(text), "%s%s", prefix, s->english && !s->prefs.delay_s ? "off" : value);
        x = parameter(chip, &camera_icon_timer, text, x);
    }
    if (s->mode == CAMERA_TIMELAPSE) {
        format_option(value, sizeof(value), CAMERA_INTERVAL, s->prefs.interval_s);
        snprintf(text, sizeof(text), "%s%s", copy("间隔 ", "Every "), value);
        x = parameter(chip, &camera_icon_interval, text, x);
    }
    if (s->mode != CAMERA_PHOTO) {
        format_option(value, sizeof(value), CAMERA_LIMIT, s->prefs.limit_s);
        x = parameter(chip, &camera_icon_duration, s->prefs.limit_s ? value : copy("不限时", "No limit"), x);
    }
    lv_obj_set_width(chip, x + 13);
}

static void draw_tabs(void)
{
    lv_obj_t *bar = box(view.root, 41, 574, 398, 52, MEDIA_GLASS, 26, 189);
    outline(bar, WHITE, 1, 32);
    for (int i = 0; i < CAMERA_MODE_COUNT; i++) {
        const bool selected = i == (int)view.state.mode;
        const int x = 45 + i * 130;
        lv_obj_t *button = box(view.root, x, 578, 130, 44, MEDIA_AMBER, 22,
                               selected ? LV_OPA_COVER : LV_OPA_TRANSP);
        label(button, mode_name(i), 0, 22, 130, LV_TEXT_ALIGN_CENTER, &camera_font_18,
              selected ? INK : WHITE);
        /* Increase the tap height without overlapping the adjacent mode. */
        lv_obj_t *hit = box(view.root, x, 568, 130, 64, BLACK, 0, LV_OPA_TRANSP);
        bind(hit, CAMERA_ACT_MODE, 0, i);
        enable_swipe(hit);
    }
}

static void draw_shutter(void)
{
    const camera_view_state_t *s = &view.state;
    bool countdown = s->phase == CAMERA_COUNTDOWN;
    bool recording = s->phase == CAMERA_RECORDING;
    int core = countdown ? 32 : recording ? 38 : 78;
    unsigned color = countdown ? MEDIA_AMBER : s->mode == CAMERA_PHOTO ? WHITE : RED;
    lv_obj_t *outer = box(view.root, 192, 469, 96, 96, 0x121513, LV_RADIUS_CIRCLE, 85);
    outline(outer, WHITE, 4, LV_OPA_COVER);
    box(view.root, 240 - core / 2, 517 - core / 2, core, core, color,
        countdown || recording ? 6 : LV_RADIUS_CIRCLE, LV_OPA_COVER);
    bind(outer, CAMERA_ACT_SHUTTER, 0, 0);
}

static void draw_countdown(void)
{
    view.countdown = label(view.root, "", 20, 253, 440, LV_TEXT_ALIGN_CENTER, &camera_font_96, WHITE);
    const char *hint = copy("再次按快门取消", "Press shutter to cancel");
    int w = text_width(hint, &camera_font_16) + 30;
    lv_obj_t *chip = box(view.root, (WIDTH - w) / 2, 314, w, 34, MEDIA_GLASS, 18, 191);
    label(chip, hint, 0, 17, w, LV_TEXT_ALIGN_CENTER, &camera_font_16, WHITE);
}

static void draw_badge(void)
{
    view.badge = box(view.root, 84, 22, 100, 45, MEDIA_GLASS, 24, MEDIA_GLASS_OPA);
    box(view.badge, 16, 17, 11, 11, RED, LV_RADIUS_CIRCLE, LV_OPA_COVER);
    view.time = label(view.badge, "", 36, 22, 72, LV_TEXT_ALIGN_LEFT, &camera_font_20, WHITE);
    if (view.state.mode == CAMERA_TIMELAPSE) {
        view.frame_separator = box(view.badge, 0, 12, 1, 21, WHITE, 0, 85);
        view.frames = label(view.badge, "", 0, 22, 92, LV_TEXT_ALIGN_LEFT, &camera_font_16, WHITE);
    }
}

static void update_badge(void)
{
    const camera_view_state_t *s = &view.state;
    char time[24], count[36];
    uint32_t sec = s->elapsed_s, hours = sec / 3600;
    if (hours) {
        snprintf(time, sizeof(time), "%" PRIu32 ":%02" PRIu32 ":%02" PRIu32,
                 hours, sec / 60 % 60, sec % 60);
    } else {
        snprintf(time, sizeof(time), "%02" PRIu32 ":%02" PRIu32, sec / 60, sec % 60);
    }
    int w = text_width(time, &camera_font_20);
    lv_label_set_text(view.time, time);
    lv_obj_set_width(view.time, w + 1);
    int x = 36 + w;
    if (view.frames) {
        snprintf(count, sizeof(count), "%" PRIu32 "%s", s->frames,
                 copy(" 帧", s->frames == 1 ? " frame" : " frames"));
        lv_obj_set_x(view.frame_separator, x + 9);
        x += 20;
        w = text_width(count, &camera_font_16);
        lv_obj_set_x(view.frames, x);
        lv_obj_set_width(view.frames, w + 1);
        lv_label_set_text(view.frames, count);
        x += w;
    }
    lv_obj_set_width(view.badge, x + 16);
}

/* Draw the 12 fixed minute marks once. Coordinates are relative to the 140px dial. */
static const lv_point_precise_t dial_ticks[12][2] = {
    {{70,20},{70,26}}, {{95,27},{94,29}}, {{113,45},{111,47}}, {{120,70},{114,70}},
    {{113,95},{111,94}}, {{95,113},{94,111}}, {{70,120},{70,114}}, {{45,113},{47,111}},
    {{27,95},{29,94}}, {{20,70},{26,70}}, {{27,45},{29,47}}, {{45,27},{47,29}},
};

static void draw_dial(void)
{
    lv_obj_t *dial = box(view.root, 170, 447, 140, 140, MEDIA_GLASS, LV_RADIUS_CIRCLE, 214);
    lv_obj_t *arc = lv_arc_create(dial);
    lv_obj_remove_style_all(arc);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(arc, 9, 9);
    lv_obj_set_size(arc, 122, 122);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_angles(arc, 0, 0);
    lv_obj_set_style_arc_color(arc, lv_color_hex(WHITE), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(arc, 56, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 5, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(MEDIA_AMBER), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(arc, 5, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    view.arc = arc;
    for (int i = 0; i < 12; i++) {
        lv_obj_t *mark = lv_line_create(dial);
        lv_obj_remove_style_all(mark);
        lv_obj_remove_flag(mark, LV_OBJ_FLAG_CLICKABLE);
        lv_line_set_points(mark, dial_ticks[i], 2);
        lv_obj_set_style_line_color(mark, lv_color_hex(WHITE), 0);
        lv_obj_set_style_line_width(mark, i % 3 ? 1 : 2, 0);
        lv_obj_set_style_line_opa(mark, i % 3 ? 107 : 173, 0);
        lv_obj_set_style_line_rounded(mark, true, 0);
    }
    view.tip = box(dial, 67, 8, 7, 7, 0xfff4d4, LV_RADIUS_CIRCLE, LV_OPA_COVER);
    lv_obj_t *ring = box(dial, 32, 32, 76, 76, BLACK, LV_RADIUS_CIRCLE, LV_OPA_TRANSP);
    outline(ring, WHITE, 2, 85);
    box(dial, 51, 51, 38, 38, RED, 6, LV_OPA_COVER);
    bind(dial, CAMERA_ACT_SHUTTER, 0, 0);
    view.remaining_chip = box(view.root, 0, 598, 140, 24, MEDIA_GLASS, 12, 214);
    view.remaining = label(view.remaining_chip, "", 0, 12, 140, LV_TEXT_ALIGN_CENTER, &camera_font_15, WHITE);
}

static void update_sweep(void)
{
    unsigned angle = LV_MIN(view.state.sweep_deg, 360u);
    lv_arc_set_end_angle(view.arc, angle);
    int x = 70 + (lv_trigo_sin(angle) * 59 >> LV_TRIGO_SHIFT);
    int y = 70 - (lv_trigo_sin((int)angle + 90) * 59 >> LV_TRIGO_SHIFT);
    lv_obj_set_pos(view.tip, x - 3, y - 3);
}

static void update_remaining(void)
{
    unsigned tenths = view.state.remaining_tenths;
    char text[48];
    snprintf(text, sizeof(text), copy("下一帧 %u.%u 秒", "Next frame %u.%u s"), tenths / 10, tenths % 10);
    int w = text_width(text, &camera_font_15) + 24;
    lv_label_set_text(view.remaining, text);
    lv_obj_set_width(view.remaining, w);
    lv_obj_set_width(view.remaining_chip, w);
    lv_obj_set_x(view.remaining_chip, (WIDTH - w) / 2);
}

static void toast(const char *text, bool saved)
{
    int w = text_width(text, &camera_font_17) + 32 + (saved ? 28 : 0);
    lv_obj_t *chip = box(view.root, (WIDTH - w) / 2, 388, w, 40, MEDIA_GLASS, 22, MEDIA_GLASS_OPA);
    int x = 16;
    if (saved) {
        icon(chip, &camera_icon_saved_check, x, 10, MEDIA_AMBER);
        x += 28;
    }
    label(chip, text, x, 20, w - x, LV_TEXT_ALIGN_LEFT, &camera_font_17, WHITE);
}

static void draw_notice(void)
{
    const camera_view_state_t *s = &view.state;
    const char *text;
    switch (s->notice) {
    case CAMERA_NOTICE_SAVED: {
        static const char *const saved[][2] = {
            [CAMERA_PHOTO] = {"照片已保存", "Photo saved"},
            [CAMERA_VIDEO] = {"录像已保存", "Video saved"},
            [CAMERA_TIMELAPSE] = {"延时摄影已保存", "Time-lapse saved"},
        };
        text = saved[s->mode][s->english];
        break;
    }
    case CAMERA_NOTICE_CAPTURE_FAILED: text = copy("拍摄失败", "Capture failed"); break;
    case CAMERA_NOTICE_NO_CARD: text = copy("请插入存储卡", "Insert SD card"); break;
    case CAMERA_NOTICE_NO_SIGNAL: text = copy("相机未就绪", "Camera unavailable"); break;
    case CAMERA_NOTICE_PREFS_FAILED: text = copy("设置保存失败", "Could not save settings"); break;
    case CAMERA_NOTICE_PREVIEW_FAILED: text = copy("取景档位切换失败", "Could not switch preview mode"); break;
    default: return;
    }
    toast(text, s->notice == CAMERA_NOTICE_SAVED);
}

static void draw_scrim(void)
{
    lv_obj_t *dim = box(view.root, 0, 0, WIDTH, HEIGHT, BLACK, 0, 136);
    bind(dim, CAMERA_ACT_DISMISS, 0, 0);
}

static lv_obj_t *sheet(int x, int y, int w, int h, bool floating)
{
    lv_obj_t *body = box(view.root, x, y, w, h, MEDIA_SHEET, 28, LV_OPA_COVER);
    lv_obj_add_flag(body, LV_OBJ_FLAG_CLICKABLE);
    if (!floating) {
        /* Only the two upper corners of a docked sheet are rounded. */
        box(body, 0, h - 28, w, 28, MEDIA_SHEET, 0, LV_OPA_COVER);
    }
    return body;
}

static uint16_t selected_value(camera_option_t key)
{
    switch (key) {
    case CAMERA_DELAY: return view.state.prefs.delay_s;
    case CAMERA_LIMIT: return view.state.prefs.limit_s;
    case CAMERA_INTERVAL: return view.state.prefs.interval_s;
    default: return 0;
    }
}

static void draw_settings_row(lv_obj_t *body, camera_option_t key, int top)
{
    static const char *const group_names[][2] = {
        [CAMERA_DELAY] = {"开始倒计时", "Start timer"},
        [CAMERA_LIMIT] = {"拍摄时长", "Duration"},
        [CAMERA_INTERVAL] = {"拍摄间隔", "Interval"},
    };
    label(body, group_names[key][view.state.english], 24, top + 12, 432,
          LV_TEXT_ALIGN_LEFT, &camera_font_17_group, 0xd7dad6);
    const uint16_t *choices = panel_camera_options(view.state.mode, key);
    for (int i = 0; i < 4; i++) {
        int x = 24 + i * 438 / 4;
        int w = 24 + (i + 1) * 438 / 4 - 6 - x;
        bool selected = choices[i] == selected_value(key);
        lv_obj_t *button = box(body, x, top + 33, w, 60, selected ? MEDIA_AMBER : MEDIA_BUTTON, 13, LV_OPA_COVER);
        char value[24];
        format_option(value, sizeof(value), key, choices[i]);
        label(button, value, 0, 30, w, LV_TEXT_ALIGN_CENTER, &camera_font_17, selected ? INK : WHITE);
        bind(button, CAMERA_ACT_OPTION, key, choices[i]);
    }
}

static void draw_preview_row(lv_obj_t *body, int top)
{
    label(body, copy("取景档位", "Preview mode"), 24, top + 12, 432,
          LV_TEXT_ALIGN_LEFT, &camera_font_17_group, 0xd7dad6);
    for (unsigned high_speed = 0; high_speed < 2; ++high_speed) {
        bool selected = (bool)high_speed == view.state.preview_high_speed;
        int x = 24 + high_speed * 219;
        lv_obj_t *button = box(body, x, top + 33, 213, 60, selected ? MEDIA_AMBER : MEDIA_BUTTON, 13, LV_OPA_COVER);
        const char *name = high_speed ? copy("高速", "High speed") : copy("宽视野", "Wide view");
        label(button, name, 0, 19, 213, LV_TEXT_ALIGN_CENTER, &camera_font_17, selected ? INK : WHITE);
        label(button, high_speed ? "720p · 60 FPS" : "1080p · 30 FPS", 0, 42, 213, LV_TEXT_ALIGN_CENTER,
              &camera_font_15, selected ? INK : 0xd7dad6);
        bind(button, CAMERA_ACT_PREVIEW_MODE, 0, high_speed);
    }
}

static void draw_settings(void)
{
    draw_scrim();
    camera_mode_t mode = view.state.mode;
    int rows = mode == CAMERA_PHOTO ? 1 : mode == CAMERA_VIDEO ? 2 : 3;
    int height = 203 + (rows - 1 + view.state.preview_selectable) * 113;
    lv_obj_t *body = sheet(0, HEIGHT - height, WIDTH, height, false);
    char title[48];
    snprintf(title, sizeof(title), "%s%s", mode_name(mode), copy("设置", " settings"));
    label(body, title, 24, 41, 365, LV_TEXT_ALIGN_LEFT, &camera_font_24, WHITE);
    round_button(body, 410, 18, 46, MEDIA_BUTTON, LV_OPA_COVER, &camera_icon_close, CAMERA_ACT_DISMISS);
    draw_settings_row(body, CAMERA_DELAY, 84);
    if (rows >= 2) draw_settings_row(body, CAMERA_LIMIT, 197);
    if (rows == 3) draw_settings_row(body, CAMERA_INTERVAL, 310);
    if (view.state.preview_selectable) draw_preview_row(body, 84 + 113 * rows);
    draw_back(CAMERA_ACT_DISMISS);
}

static void draw_confirm(void)
{
    bool floating = view.state.mode == CAMERA_TIMELAPSE;
    draw_scrim();
    int w = floating ? 448 : WIDTH;
    lv_obj_t *body = sheet(floating ? 16 : 0, floating ? 225 : 460, w, floating ? 172 : 180, floating);
    label(body, copy("结束并保存？", "Stop and save?"), 24, 43, w - 48, LV_TEXT_ALIGN_LEFT, &camera_font_26, WHITE);
    int button_width = (w - 60) / 2, button_height = floating ? 58 : 62;
    for (int i = 0; i < 2; i++) {
        lv_obj_t *button = box(body, 24 + i * (button_width + 12), 90, button_width, button_height,
                               i ? MEDIA_AMBER : MEDIA_BUTTON, 15, LV_OPA_COVER);
        label(button, i ? copy("结束并保存", "Stop & save") : copy("继续拍摄", "Continue"),
              0, button_height / 2, button_width, LV_TEXT_ALIGN_CENTER, &camera_font_18, i ? INK : WHITE);
        bind(button, i ? CAMERA_ACT_FINISH : CAMERA_ACT_DISMISS, 0, 0);
    }
    draw_back(CAMERA_ACT_DISMISS);
}

static void rebuild(void)
{
    lv_obj_clean(view.root);
    view.control_count = 0;
    view.badge = view.time = view.frame_separator = view.frames = NULL;
    view.arc = view.tip = view.remaining_chip = view.remaining = view.countdown = NULL;
    const camera_view_state_t *s = &view.state;
    bool busy = s->phase == CAMERA_STARTING || s->phase == CAMERA_SAVING;
    if (busy && s->mode == CAMERA_PHOTO) {
        box(view.root, 0, 0, WIDTH, HEIGHT, BLACK, 0, LV_OPA_COVER);
        return;
    }
    gradient(0, 145, 107, 0);
    gradient(378, 96, 0, 66);
    gradient(474, 166, 66, 235);
    if (s->phase == CAMERA_RECORDING) draw_badge();
    else draw_parameters();
    if (s->phase == CAMERA_IDLE) {
        round_button(view.root, 412, 20, 48, MEDIA_GLASS, MEDIA_GLASS_OPA, &camera_icon_settings, CAMERA_ACT_SETTINGS);
        draw_tabs();
    }
    if (s->phase == CAMERA_COUNTDOWN) draw_countdown();
    if (s->mode == CAMERA_TIMELAPSE && s->phase == CAMERA_RECORDING) draw_dial();
    else if (!busy) draw_shutter();
    if (s->page == CAMERA_SETTINGS) draw_settings();
    else if (s->page == CAMERA_CONFIRM) draw_confirm();
    else if (!busy) draw_back(CAMERA_ACT_BACK);
    if (busy) {
        toast(s->phase == CAMERA_STARTING ? copy("正在启动", "Starting...") : copy("正在保存", "Saving..."), false);
    } else {
        draw_notice();
    }
}

void panel_camera_view_create(lv_obj_t *screen, camera_action_cb_t action)
{
    view.action = action;
    view.root = box(screen, 0, 0, WIDTH, HEIGHT, BLACK, 0, LV_OPA_TRANSP);
    view.drawn = false;
}

void panel_camera_view_update(const camera_view_state_t *state)
{
    if (!view.root) return;
    const camera_view_state_t previous = view.state;
    const bool changed = !view.drawn || previous.page != state->page || previous.phase != state->phase ||
                         previous.mode != state->mode || previous.english != state->english ||
                         previous.notice != state->notice || previous.prefs.delay_s != state->prefs.delay_s ||
                         previous.prefs.limit_s != state->prefs.limit_s ||
                         previous.prefs.interval_s != state->prefs.interval_s ||
                         previous.preview_selectable != state->preview_selectable ||
                         previous.preview_high_speed != state->preview_high_speed;
    view.state = *state;
    if (changed) {
        rebuild();
        view.drawn = true;
    }
    if (view.badge && (changed || previous.elapsed_s != state->elapsed_s || previous.frames != state->frames)) {
        update_badge();
    }
    if (view.arc && (changed || previous.sweep_deg != state->sweep_deg)) update_sweep();
    if (view.remaining && (changed || previous.remaining_tenths != state->remaining_tenths)) update_remaining();
    if (view.countdown && (changed || previous.countdown_s != state->countdown_s)) {
        lv_label_set_text_fmt(view.countdown, "%u", state->countdown_s);
    }
}
