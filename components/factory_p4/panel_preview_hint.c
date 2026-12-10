/**
 * @file panel_preview_hint.c
 * @brief Render a compact transparent viewfinder hint once per language change.
 */
#include "panel_preview_hint.h"

#include <string.h>
#include "esp_attr.h"
#include "panel_geometry.h"
#include "panel_widgets.h"

enum { ICON_SIZE = 14, GAP = 6, PADDING = 8 };
static EXT_RAM_BSS_ATTR uint8_t s_pixels[PANEL_HINT_W * PANEL_HINT_H * 4] __attribute__((aligned(128)));

lv_obj_t *panel_preview_hint_create(lv_obj_t *viewfinder)
{
    lv_obj_t *canvas = lv_canvas_create(viewfinder);
    lv_obj_remove_style_all(canvas);
    lv_obj_remove_flag(canvas, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_canvas_set_buffer(canvas, s_pixels, PANEL_HINT_W, PANEL_HINT_H, LV_COLOR_FORMAT_ARGB8888);
    lv_obj_set_size(canvas, PANEL_HINT_W, PANEL_HINT_H);
    lv_obj_set_pos(canvas, PANEL_HINT_X - PANEL_VIDEO_X, PANEL_HINT_Y - PANEL_VIDEO_Y);
    return canvas;
}

static void draw_ink(lv_layer_t *layer, const lv_draw_label_dsc_t *label, int x, int dy)
{
    lv_draw_fill_dsc_t stroke;
    lv_draw_fill_dsc_init(&stroke);
    stroke.color = label->color;
    stroke.opa = label->opa;
    const int top = (PANEL_HINT_H - ICON_SIZE) / 2 + dy;
    for (int corner = 0; corner < 4; ++corner) {
        int arm_x = x + ((corner & 1) ? ICON_SIZE - 5 : 0);
        int arm_y = top + ((corner & 2) ? ICON_SIZE - 5 : 0);
        int edge_x = x + ((corner & 1) ? ICON_SIZE - 2 : 0);
        int edge_y = top + ((corner & 2) ? ICON_SIZE - 2 : 0);
        lv_area_t horizontal = {arm_x, edge_y, arm_x + 4, edge_y + 1};
        lv_area_t vertical = {edge_x, arm_y, edge_x + 1, arm_y + 4};
        lv_draw_fill(layer, &stroke, &horizontal);
        lv_draw_fill(layer, &stroke, &vertical);
    }
    lv_area_t area = {x + ICON_SIZE + GAP, (PANEL_HINT_H - label->font->line_height) / 2 + dy,
                      PANEL_HINT_W - 1, PANEL_HINT_H - 1};
    lv_draw_label(layer, label, &area);
}

void panel_preview_hint_set_text(lv_obj_t *canvas, const char *text)
{
    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.text = text;
    label.font = panel_font(LV_FONT_DEFAULT);
    const int text_w = lv_text_get_width(text, strlen(text), label.font, 0);
    const int x = PANEL_HINT_W - PADDING - text_w - GAP - ICON_SIZE;

    lv_draw_buf_clear(lv_canvas_get_draw_buf(canvas), NULL);
    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);
    lv_draw_fill_dsc_t pill;
    lv_draw_fill_dsc_init(&pill);
    pill.color = lv_color_black();
    pill.opa = 22;
    pill.radius = PANEL_HINT_H / 2;
    lv_area_t bounds = {x - PADDING, 0, PANEL_HINT_W - 1, PANEL_HINT_H - 1};
    lv_draw_fill(&layer, &pill, &bounds);
    /* A narrow shadow keeps the white glyphs readable on bright camera frames. */
    label.color = lv_color_black();
    label.opa = LV_OPA_50;
    draw_ink(&layer, &label, x - 1, 1);
    draw_ink(&layer, &label, x + 1, 1);
    label.color = lv_color_white();
    label.opa = LV_OPA_COVER;
    draw_ink(&layer, &label, x, 0);
    lv_canvas_finish_layer(canvas, &layer);
}
