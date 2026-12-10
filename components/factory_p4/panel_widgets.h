/**
 * @file panel_widgets.h
 * @brief Common styling and controls for the factory dashboard and wireless page.
 */
#pragma once

#include <string.h>
#include "lvgl.h"

#define INK 0x0C1112
#define SURFACE 0x192128
#define EDGE 0x344351
#define MUTED 0xA6B6C3
#define PAPER 0xEFF4F8
/* The logo blue is used on filled controls; its lighter tint is legible on dark surfaces. */
#define BRAND_BLUE 0x00569D
#define ACCENT 0x7FAACE
#define ALERT 0xFF9276

/** Match dashboard Chinese glyphs to the size and baseline of the existing LVGL font. */
const lv_font_t *panel_font(const lv_font_t *base);

static inline lv_obj_t *panel_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, int radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static inline lv_obj_t *panel_label(lv_obj_t *parent, const char *text, int x, int y, const lv_font_t *font,
                       uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_style_text_font(obj, panel_font(font), 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    return obj;
}

static inline void panel_bind_click(lv_obj_t *obj, lv_event_cb_t action)
{
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(obj, action, LV_EVENT_CLICKED, NULL);
}

static inline void panel_set_text(lv_obj_t *label_obj, const char *text)
{
    if (strcmp(lv_label_get_text(label_obj), text) != 0) {
        lv_label_set_text(label_obj, text);
    }
}
