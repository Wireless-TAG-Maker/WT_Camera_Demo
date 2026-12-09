/**
 * @file panel_radio_art.c
 * @brief Draw the wireless module, antenna traces and dot grid as one LVGL object.
 */
#include "panel_radio_art.h"
#include "panel_widgets.h"

static void draw_grid(lv_layer_t *layer, const lv_area_t *bounds)
{
    lv_draw_fill_dsc_t dot;
    lv_draw_fill_dsc_init(&dot);
    dot.color = lv_color_hex(0x344B5C);
    for (int y = bounds->y1 + 12; y <= bounds->y2; y += 16) {
        /* The panel renders in strips. Only submit dots within the current buffer. */
        if (y + 1 < layer->buf_area.y1 || y > layer->buf_area.y2) {
            continue;
        }
        for (int x = bounds->x1 + 14; x < bounds->x2; x += 16) {
            lv_area_t area = {x, y, x + 1, y + 1};
            lv_draw_fill(layer, &dot, &area);
        }
    }
}

static void draw_antenna(lv_layer_t *layer, lv_point_t center)
{
    static const int radii[] = {39, 57, 76, 96};
    lv_draw_border_dsc_t ring;
    lv_draw_border_dsc_init(&ring);
    ring.radius = LV_RADIUS_CIRCLE;
    ring.width = 1;
    ring.color = lv_color_hex(0x354F63);
    for (size_t i = 0; i < sizeof(radii) / sizeof(radii[0]); ++i) {
        int r = radii[i];
        lv_area_t area = {center.x - r, center.y - r, center.x + r - 1, center.y + r - 1};
        lv_draw_border(layer, &ring, &area);
    }

    static const struct {
        uint16_t radius, start_angle, end_angle, width;
        uint32_t color;
    } traces[] = {
        {39, 200, 321, 3, 0x6896B8},
        {57, 219, 315, 3, ACCENT},
        {76, 237, 301, 3, 0x729BB9},
        {96, 250, 283, 3, 0x537993},
        {39, 22, 82, 2, 0x587E99},
        {57, 28, 77, 2, 0x506F87},
    };
    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.center = center;
    arc.rounded = true;
    for (size_t i = 0; i < sizeof(traces) / sizeof(traces[0]); ++i) {
        arc.radius = traces[i].radius;
        arc.start_angle = traces[i].start_angle;
        arc.end_angle = traces[i].end_angle;
        arc.width = traces[i].width;
        arc.color = lv_color_hex(traces[i].color);
        lv_draw_arc(layer, &arc);
    }
}

static void draw_module(lv_layer_t *layer, lv_point_t center)
{
    const int x = center.x, y = center.y;
    lv_draw_fill_dsc_t pin;
    lv_draw_fill_dsc_init(&pin);
    pin.color = lv_color_hex(0x8CA6BA);
    pin.radius = 1;
    for (int offset = -15; offset <= 15; offset += 10) {
        lv_area_t vertical = {x + offset - 1, y - 27, x + offset + 1, y - 21};
        lv_area_t horizontal = {x - 27, y + offset - 1, x - 21, y + offset + 1};
        lv_draw_fill(layer, &pin, &vertical);
        lv_draw_fill(layer, &pin, &horizontal);
        lv_area_move(&vertical, 0, 48);
        lv_area_move(&horizontal, 48, 0);
        lv_draw_fill(layer, &pin, &vertical);
        lv_draw_fill(layer, &pin, &horizontal);
    }

    lv_draw_rect_dsc_t chip;
    lv_draw_rect_dsc_init(&chip);
    chip.radius = 7;
    chip.bg_color = lv_color_hex(0x263D50);
    chip.border_color = lv_color_hex(ACCENT);
    chip.border_width = 2;
    lv_area_t area = {x - 22, y - 22, x + 21, y + 21};
    lv_draw_rect(layer, &chip, &area);

    lv_draw_label_dsc_t icon;
    lv_draw_label_dsc_init(&icon);
    icon.text = LV_SYMBOL_WIFI;
    icon.font = &lv_font_montserrat_20;
    icon.color = chip.border_color;
    icon.align = LV_TEXT_ALIGN_CENTER;
    area.y1 = y - icon.font->line_height / 2;
    lv_draw_label(layer, &icon, &area);
}

static void draw_art(lv_event_t *event)
{
    lv_area_t bounds;
    lv_obj_get_content_coords(lv_event_get_target_obj(event), &bounds);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_point_t center = {bounds.x1 + 116, bounds.y1 + 76};
    draw_grid(layer, &bounds);
    draw_antenna(layer, center);
    draw_module(layer, center);
}

lv_obj_t *panel_radio_art_create(lv_obj_t *hero)
{
    lv_obj_t *art = lv_obj_create(hero);
    lv_obj_remove_style_all(art);
    lv_obj_remove_flag(art, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(art, 243, 0);
    lv_obj_set_size(art, 209, 157);
    lv_obj_add_event_cb(art, draw_art, LV_EVENT_DRAW_MAIN, NULL);
    return art;
}
