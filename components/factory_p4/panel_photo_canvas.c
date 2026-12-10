/** @file panel_photo_canvas.c
 *  @brief Fit, zoom and pan a decoded photo without modifying its pixels.
 */
#include "panel_photo_canvas.h"

#include "panel_language.h"
#include "panel_photo_view.h"

enum { DOUBLE_TAP_MS = 280, TAP_SLOP = 12, DOUBLE_TAP_RADIUS = 28, SWIPE_PX = 44 };

/* All state belongs to the single LVGL panel task. Scales are relative to the
 * source texture in LVGL units (256 == 1:1); offsets are viewport pixels. */
static struct {
    lv_obj_t *body, *image, *controls, *hint;
    void (*navigate)(bool);
    lv_timer_t *tap_timer;
    int width, height, fit, scale;
    lv_point_t offset, press, press_offset, last_tap;
    uint32_t press_time;
    bool touching, dragged, second_tap;
    bool pinching;
    int pinch_span, pinch_scale;
    lv_point_t pinch_center, pinch_offset;
} s;

static int clamp_axis(int offset, int extent, int viewport)
{
    if (extent <= viewport) return (viewport - extent) / 2;
    return LV_CLAMP(viewport - extent, offset, 0);
}

static void position_image(int scale, lv_point_t offset)
{
    const int width = (s.width * scale + LV_SCALE_NONE / 2) / LV_SCALE_NONE;
    const int height = (s.height * scale + LV_SCALE_NONE / 2) / LV_SCALE_NONE;
    s.offset.x = clamp_axis(offset.x, width, PANEL_PHOTO_WIDTH);
    s.offset.y = clamp_axis(offset.y, height, PANEL_PHOTO_HEIGHT);
    if (scale != s.scale) {
        s.scale = scale;
        lv_image_set_scale(s.image, scale);
        if (scale == s.fit) {
            lv_label_set_text(s.hint, panel_text("双指缩放 · 双击放大", "Pinch or double-tap to zoom"));
        } else {
            unsigned tenths = (scale * 10 + s.fit / 2) / s.fit;
            lv_label_set_text_fmt(s.hint, panel_text("%u.%u× · 拖动查看", "%u.%u× · Drag to pan"),
                                  tenths / 10, tenths % 10);
        }
    }
    lv_obj_set_pos(s.image, s.offset.x, s.offset.y);
}

/* Keep the texture point under 'from' anchored at 'to' during a zoom. */
static void anchored_zoom(int old_scale, lv_point_t old_offset, lv_point_t from, lv_point_t to, int scale)
{
    lv_point_t offset = {
        to.x - (from.x - old_offset.x) * scale / old_scale,
        to.y - (from.y - old_offset.y) * scale / old_scale,
    };
    position_image(scale, offset);
}

static void toggle_controls(void)
{
    lv_obj_set_flag(s.controls, LV_OBJ_FLAG_HIDDEN, !lv_obj_has_flag(s.controls, LV_OBJ_FLAG_HIDDEN));
}

static void single_tap(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    if (s.image) toggle_controls();
}

void panel_photo_canvas_cancel_tap(void)
{
    if (s.tap_timer) lv_timer_pause(s.tap_timer);
    s.second_tap = false;
}

void panel_photo_canvas_clear(void)
{
    panel_photo_canvas_cancel_tap();
    s.image = NULL;
    s.touching = false;
    s.scale = 0;
    s.pinch_span = 0;
}

static int distance_squared(lv_point_t a, lv_point_t b)
{
    int dx = a.x - b.x, dy = a.y - b.y;
    return dx * dx + dy * dy;
}

bool panel_photo_canvas_pinch(const lv_point_t points[], unsigned count)
{
    if (count < 2 || !s.image) {
        bool consumed = s.pinching;
        s.pinch_span = 0;
        if (!count) s.pinching = false;
        return consumed;
    }

    lv_point_t center = {(points[0].x + points[1].x) / 2, (points[0].y + points[1].y) / 2};
    int span = lv_sqrt32(distance_squared(points[0], points[1]));
    if (span < TAP_SLOP) span = TAP_SLOP;
    s.pinching = true;
    if (!s.pinch_span) {
        panel_photo_canvas_cancel_tap();
        s.touching = false;
        s.pinch_span = span;
        s.pinch_center = center;
        s.pinch_scale = s.scale;
        s.pinch_offset = s.offset;
    } else {
        int scale = (s.pinch_scale * span + s.pinch_span / 2) / s.pinch_span;
        anchored_zoom(s.pinch_scale, s.pinch_offset, s.pinch_center, center,
                      LV_CLAMP(s.fit, scale, s.fit * PANEL_PHOTO_MAX_ZOOM));
    }
    return true;
}

static void photo_touch(lv_event_t *event)
{
    lv_indev_t *input = lv_event_get_indev(event);
    if (!input || s.pinching) return;
    lv_point_t at;
    lv_indev_get_point(input, &at);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        s.touching = true;
        s.press = at;
        s.press_offset = s.offset;
        s.press_time = lv_tick_get();
        s.dragged = false;
        bool pending = s.tap_timer && !lv_timer_get_paused(s.tap_timer);
        s.second_tap = pending && distance_squared(s.last_tap, at) <= DOUBLE_TAP_RADIUS * DOUBLE_TAP_RADIUS;
        if (pending) lv_timer_pause(s.tap_timer);
        return;
    }
    if (!s.touching) return;
    if (code == LV_EVENT_RELEASED) s.touching = false;

    int dx = at.x - s.press.x, dy = at.y - s.press.y;
    if (LV_ABS(dx) > TAP_SLOP || LV_ABS(dy) > TAP_SLOP) s.dragged = true;
    if (s.dragged) {
        if (s.image && s.scale > s.fit) {
            position_image(s.scale, (lv_point_t){s.press_offset.x + dx, s.press_offset.y + dy});
        } else if (code == LV_EVENT_RELEASED && LV_ABS(dx) >= SWIPE_PX && LV_ABS(dx) > LV_ABS(dy)) {
            s.navigate(dx < 0);
        }
    } else if (code == LV_EVENT_RELEASED && s.image && lv_tick_elaps(s.press_time) < 500) {
        if (s.second_tap) {
            s.second_tap = false;
            anchored_zoom(s.scale, s.offset, at, at, s.scale == s.fit ? s.fit * 2 : s.fit);
        } else if (s.tap_timer) {
            s.last_tap = at;
            lv_timer_reset(s.tap_timer);
            lv_timer_resume(s.tap_timer);
        } else {
            toggle_controls();
        }
    }
}

static void delete_canvas(lv_event_t *event)
{
    (void)event;
    if (s.tap_timer) lv_timer_delete(s.tap_timer);
    s.tap_timer = NULL;
    s.image = NULL;
}

void panel_photo_canvas_bind(lv_obj_t *body, lv_obj_t *controls, lv_obj_t *hint, void (*navigate)(bool))
{
    s.body = body;
    s.controls = controls;
    s.hint = hint;
    s.navigate = navigate;
    s.tap_timer = lv_timer_create(single_tap, DOUBLE_TAP_MS, NULL);
    if (s.tap_timer) lv_timer_pause(s.tap_timer);
    lv_obj_add_flag(body, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(body, photo_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(body, photo_touch, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(body, photo_touch, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(body, delete_canvas, LV_EVENT_DELETE, NULL);
}

void panel_photo_canvas_show(const lv_image_dsc_t *source)
{
    s.image = lv_image_create(s.body);
    lv_obj_remove_flag(s.image, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(s.image, source);
    lv_image_set_inner_align(s.image, LV_IMAGE_ALIGN_TOP_LEFT);
    lv_image_set_pivot(s.image, 0, 0);
    s.width = source->header.w;
    s.height = source->header.h;
    s.fit = LV_MIN(PANEL_PHOTO_WIDTH * LV_SCALE_NONE / s.width, PANEL_PHOTO_HEIGHT * LV_SCALE_NONE / s.height);
    position_image(s.fit, (lv_point_t){0, 0});
}
