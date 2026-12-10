/**
 * @file panel_mixer.c
 * @brief Render the RGB mixer and reflect successful LED updates in its readouts.
 */
#include "panel_mixer.h"

#include <stdio.h>
#include "esp_check.h"
#include "factory_io.h"
#include "panel_language.h"
#include "panel_widgets.h"

enum {
    TRACK_LEFT = 49,
    TRACK_WIDTH = 335,
    TRACK_TOP = 56,
    TRACK_HEIGHT = 8,
    ROW_STEP = 35,
};

static lv_obj_t *s_sliders[3];
static lv_obj_t *s_levels[3];
static lv_obj_t *s_title, *s_swatch;
static lv_obj_t *s_hex;
static wt_bsp_rgb_color_t s_color;

static lv_obj_t *mixer_label(lv_obj_t *parent, const char *text, int x, int y, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text_static(label, text);
    lv_obj_set_pos(label, x, y);
    return label;
}

static void draw_ticks(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_target_obj(event), &area);
    lv_draw_line_dsc_t tick;
    lv_draw_line_dsc_init(&tick);
    tick.color = lv_color_hex(0x697C8A);
    tick.width = 3;
    tick.dash_width = 1;
    tick.dash_gap = 20;
    tick.p1.x = area.x1 + TRACK_LEFT;
    tick.p2.x = tick.p1.x + TRACK_WIDTH;
    for (int i = 0; i < 3; ++i) {
        tick.p1.y = area.y1 + TRACK_TOP + ROW_STEP * i + TRACK_HEIGHT + 3;
        tick.p2.y = tick.p1.y;
        lv_draw_line(lv_event_get_layer(event), &tick);
    }
}

void panel_mixer_show_color(wt_bsp_rgb_color_t color)
{
    const uint8_t levels[] = {color.r, color.g, color.b};
    const uint8_t old_levels[] = {s_color.r, s_color.g, s_color.b};
    for (int i = 0; i < 3; ++i) {
        lv_slider_set_value(s_sliders[i], levels[i], LV_ANIM_OFF);
        if (levels[i] != old_levels[i]) {
            lv_label_set_text_fmt(s_levels[i], "%u", (unsigned)levels[i]);
        }
    }
    if (color.r != s_color.r || color.g != s_color.g || color.b != s_color.b) {
        char hex[8];
        snprintf(hex, sizeof(hex), "#%02X%02X%02X", (unsigned)color.r, (unsigned)color.g,
                 (unsigned)color.b);
        lv_label_set_text(s_hex, hex);
        lv_obj_set_style_bg_color(s_swatch, lv_color_make(color.r, color.g, color.b), 0);
        s_color = color;
    }
}

static void change_color(lv_event_t *event)
{
    (void)event;
    const wt_bsp_rgb_color_t requested = {
        .r = lv_slider_get_value(s_sliders[0]),
        .g = lv_slider_get_value(s_sliders[1]),
        .b = lv_slider_get_value(s_sliders[2]),
    };
    esp_err_t err = factory_led_set(requested);
    ESP_ERROR_CHECK_WITHOUT_ABORT(err);
    panel_mixer_show_color(err == ESP_OK ? requested : s_color);
}

void panel_mixer_refresh_language(void)
{
    panel_set_text(s_title, panel_text("RGB 调色", "RGB mixer"));
}

void panel_mixer_create(lv_obj_t *root)
{
    static const char *const names[] = {"R", "G", "B"};
    static const uint32_t colors[] = {0xe18b94, 0x80b294, ACCENT};
    static const uint32_t tracks[] = {0x5c3b43, 0x354f43, 0x314b5f};
    lv_obj_t *card = lv_obj_create(root);
    lv_obj_remove_style_all(card);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(card, 14, 362);
    lv_obj_set_size(card, 452, 155);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(SURFACE), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(EDGE), 0);
    lv_obj_set_style_radius(card, 9, 0);
    lv_obj_add_event_cb(card, draw_ticks, LV_EVENT_DRAW_MAIN_END, NULL);

    s_title = panel_label(card, "", 16, 10, &lv_font_montserrat_20, PAPER);
    s_hex = mixer_label(card, "#000000", 334, 13, MUTED);
    lv_obj_set_width(s_hex, 98);
    lv_obj_set_style_text_align(s_hex, LV_TEXT_ALIGN_RIGHT, 0);
    s_swatch = lv_obj_create(card);
    lv_obj_remove_style_all(s_swatch);
    lv_obj_remove_flag(s_swatch, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(s_swatch, 331, 13);
    lv_obj_set_size(s_swatch, 16, 16);
    lv_obj_set_style_bg_color(s_swatch, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_swatch, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_swatch, 1, 0);
    lv_obj_set_style_border_color(s_swatch, lv_color_hex(MUTED), 0);
    lv_obj_set_style_radius(s_swatch, 3, 0);

    s_color = (wt_bsp_rgb_color_t){0};
    for (int i = 0; i < 3; ++i) {
        const int y = TRACK_TOP + ROW_STEP * i;
        mixer_label(card, names[i], 17, y - 5, colors[i]);
        s_levels[i] = mixer_label(card, "0", 388, y - 5, PAPER);
        lv_obj_set_width(s_levels[i], 44);
        lv_obj_set_style_text_align(s_levels[i], LV_TEXT_ALIGN_RIGHT, 0);

        lv_obj_t *slider = lv_slider_create(card);
        s_sliders[i] = slider;
        lv_obj_remove_style_all(slider);
        lv_obj_set_pos(slider, TRACK_LEFT, y);
        lv_obj_set_size(slider, TRACK_WIDTH, TRACK_HEIGHT);
        lv_obj_set_ext_click_area(slider, 13);
        lv_slider_set_range(slider, 0, 255);
        lv_obj_set_style_bg_color(slider, lv_color_hex(tracks[i]), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(slider, 2, LV_PART_MAIN);
        lv_obj_set_style_bg_color(slider, lv_color_hex(colors[i]), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(slider, 2, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(slider, lv_color_hex(colors[i]), LV_PART_KNOB);
        lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_KNOB);
        lv_obj_set_style_pad_hor(slider, 2, LV_PART_KNOB);
        lv_obj_set_style_pad_ver(slider, 5, LV_PART_KNOB);
        lv_obj_set_style_radius(slider, 3, LV_PART_KNOB);
        lv_obj_set_style_border_width(slider, 1, LV_PART_KNOB);
        lv_obj_set_style_border_color(slider, lv_color_hex(PAPER), LV_PART_KNOB);
        lv_obj_add_event_cb(slider, change_color, LV_EVENT_VALUE_CHANGED, NULL);
    }
}
