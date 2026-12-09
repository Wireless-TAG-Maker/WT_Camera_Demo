/**
 * @file panel_wireless.c
 * @brief Display the C61 setup AP and station connection status.
 */
#include "panel_wireless.h"

#include <stdio.h>
#include "panel_radio_art.h"
#include "panel_widgets.h"
#include "panel_wifi_qr.h"

LV_IMAGE_DECLARE(panel_brand_logo);

#if LV_FONT_MONTSERRAT_36
#define TITLE_FONT (&lv_font_montserrat_36)
#else
#define TITLE_FONT (&lv_font_montserrat_28)
#endif

static lv_obj_t *s_card_state, *s_card_hint;
static lv_obj_t *s_title, *s_indicator, *s_activity, *s_ap_band, *s_channel;
static lv_obj_t *s_radio_art, *s_scan_hint;
static lv_obj_t *s_instructions, *s_ssid, *s_password, *s_url;
static lv_obj_t *s_connection, *s_detail, *s_clock, *s_date, *s_time, *s_ap_utc, *s_boot_hint;
static bool s_showing_code;
static int s_last_state = -1;

static void make_hero(lv_obj_t *body)
{
    const int width = 452;
    const int qr_x = width - 27 - PANEL_WIFI_QR_SIZE;
    const int qr_y = 8;
    lv_obj_t *hero = panel_box(body, 0, 0, width, LV_SIZE_CONTENT, 0x152531, 12);
    lv_obj_set_style_clip_corner(hero, true, 0);
    s_radio_art = panel_radio_art_create(hero);
    panel_wifi_qr_create(hero, qr_x, qr_y);
    s_scan_hint = panel_label(hero, "Scan to join", qr_x, qr_y + PANEL_WIFI_QR_SIZE + 2, LV_FONT_DEFAULT, PAPER);
    lv_obj_set_width(s_scan_hint, PANEL_WIFI_QR_SIZE);
    lv_obj_set_style_text_align(s_scan_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(s_scan_hint, LV_OBJ_FLAG_HIDDEN);
    s_showing_code = false;
    lv_obj_t *section = panel_label(hero, "WIRELESS", 19, 21, LV_FONT_DEFAULT, 0xA8BECE);
    lv_obj_set_style_text_letter_space(section, 3, 0);
    s_title = panel_label(hero, "", 17, 44, TITLE_FONT, PAPER);
    s_indicator = panel_box(hero, 20, 114, 8, 8, MUTED, LV_RADIUS_CIRCLE);
    s_activity = panel_label(hero, "", 37, 108, LV_FONT_DEFAULT, MUTED);

    s_ap_band = panel_box(hero, 0, 151, width, 40, 0x1D3040, 0);
    panel_box(s_ap_band, 18, 0, 416, 1, 0x344B5B, 0);
    panel_label(s_ap_band, "2.4 GHz", 19, 12, LV_FONT_DEFAULT, PAPER);
    panel_box(s_ap_band, 93, 14, 1, 14, 0x566C7C, 0);
    s_channel = panel_label(s_ap_band, "", 112, 12, LV_FONT_DEFAULT, PAPER);
    panel_box(s_ap_band, 205, 14, 1, 14, 0x566C7C, 0);
    panel_label(s_ap_band, "WPA2-PSK", 224, 12, LV_FONT_DEFAULT, PAPER);
}

static void make_step(lv_obj_t *parent, const char *number, const char *title)
{
    lv_obj_t *step = panel_box(parent, 0, 0, lv_pct(100), 27, INK, 0);
    lv_obj_t *badge = panel_box(step, 2, 0, 27, 27, 0x243747, 7);
    lv_obj_center(panel_label(badge, number, 0, 0, LV_FONT_DEFAULT, ACCENT));
    panel_label(step, title, 39, 1, &lv_font_montserrat_20, PAPER);
}

static lv_obj_t *make_credential_row(lv_obj_t *parent, const char *name)
{
    lv_obj_t *row = panel_box(parent, 0, 0, lv_pct(100), 0, SURFACE, 0);
    lv_obj_set_flex_grow(row, 1);
    lv_obj_align(panel_label(row, name, 0, 0, LV_FONT_DEFAULT, MUTED), LV_ALIGN_LEFT_MID, 18, 0);
    lv_obj_t *value = panel_label(row, "", 0, 0, &lv_font_montserrat_20, PAPER);
    lv_obj_align(value, LV_ALIGN_LEFT_MID, 155, 0);
    return value;
}

static void make_instructions(lv_obj_t *body)
{
    s_instructions = panel_box(body, 0, 0, lv_pct(100), 0, INK, 0);
    lv_obj_set_flex_flow(s_instructions, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_grow(s_instructions, 1);
    lv_obj_set_style_pad_row(s_instructions, 8, 0);
    make_step(s_instructions, "1", "Join the hotspot");
    lv_obj_t *credentials = panel_box(s_instructions, 0, 0, lv_pct(100), 0, SURFACE, 9);
    lv_obj_set_style_clip_corner(credentials, true, 0);
    lv_obj_set_flex_flow(credentials, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_grow(credentials, 1);
    s_ssid = make_credential_row(credentials, "Network name");
    lv_obj_t *divider = panel_box(credentials, 0, 0, 416, 1, EDGE, 0);
    lv_obj_set_style_margin_left(divider, 18, 0);
    s_password = make_credential_row(credentials, "Password");

    make_step(s_instructions, "2", "Open Wi-Fi setup");
    lv_obj_t *portal = panel_box(s_instructions, 0, 0, lv_pct(100), 76, 0x192933, 9);
    panel_box(portal, 0, 18, 3, 40, ACCENT, 1);
    panel_label(portal, "If setup does not open, browse to", 18, 9, LV_FONT_DEFAULT, MUTED);
    s_url = panel_label(portal, "", 17, 32, &lv_font_montserrat_28, ACCENT);
}

static void make_station(lv_obj_t *body)
{
    s_connection = panel_box(body, 0, 0, lv_pct(100), LV_SIZE_CONTENT, SURFACE, 9);
    lv_obj_set_flex_flow(s_connection, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(s_connection, 18, 0);
    lv_obj_set_style_pad_ver(s_connection, 16, 0);
    lv_obj_set_style_pad_row(s_connection, 7, 0);
    panel_label(s_connection, "Connection status", 0, 0, LV_FONT_DEFAULT, MUTED);
    s_detail = panel_label(s_connection, "", 0, 0, &lv_font_montserrat_20, PAPER);
    lv_obj_set_width(s_detail, lv_pct(100));
    /* Anchor the clock above the footer independently of the status text. */
    s_clock = lv_obj_create(body);
    lv_obj_remove_style_all(s_clock);
    lv_obj_remove_flag(s_clock, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_clock, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(s_clock, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_clock, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_clock, 7, 0);
    lv_obj_align(s_clock, LV_ALIGN_BOTTOM_LEFT, 18, -6);
    s_date = panel_label(s_clock, "", 0, 0, &lv_font_montserrat_20, MUTED);
    s_time = panel_label(s_clock, "", 0, 0, TITLE_FONT, ACCENT);
    s_ap_utc = panel_label(body, "", 0, 0, &lv_font_montserrat_28, PAPER);
}

/* Radio timestamps are formatted as YYYY-MM-DD HH:MM:SS UTC. */
static void update_clock(const char *utc, bool ap)
{
    if (ap) {
        lv_obj_set_flag(s_ap_utc, LV_OBJ_FLAG_HIDDEN, !utc[0]);
        panel_set_text(s_ap_utc, utc);
        return;
    }
    const char *separator = strchr(utc, ' ');
    char date[sizeof("YYYY-MM-DD")];
    if (separator && separator - utc == sizeof(date) - 1) {
        memcpy(date, utc, sizeof(date) - 1);
        date[sizeof(date) - 1] = 0;
        panel_set_text(s_date, date);
        panel_set_text(s_time, separator + 1);
    } else {
        panel_set_text(s_date, "Time not synchronized");
        panel_set_text(s_time, "--:--:-- UTC");
    }
}

lv_obj_t *panel_wireless_create(lv_obj_t *dashboard, lv_event_cb_t navigate, bool touch_ok)
{
    lv_obj_t *card = panel_box(dashboard, 246, 527, 220, 99, BRAND_BLUE, 9);
    panel_label(card, LV_SYMBOL_WIFI "   WIRELESS", 12, 9, LV_FONT_DEFAULT, PAPER);
    s_card_state = panel_label(card, "", 12, 31, &lv_font_montserrat_28, PAPER);
    s_card_hint = panel_label(card, "", 13, 72, LV_FONT_DEFAULT, PAPER);
    panel_label(card, LV_SYMBOL_RIGHT, 192, 71, LV_FONT_DEFAULT, PAPER);
    panel_bind_click(card, navigate);

    lv_obj_t *page = lv_obj_create(NULL);
    lv_obj_remove_style_all(page);
    lv_obj_set_style_bg_color(page, lv_color_hex(INK), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *back = panel_box(page, 14, 12, 126, 44, SURFACE, 8);
    panel_label(back, LV_SYMBOL_LEFT, 13, 13, LV_FONT_DEFAULT, ACCENT);
    panel_label(back, "Monitor", 34, 13, LV_FONT_DEFAULT, PAPER);
    panel_bind_click(back, navigate);
    lv_obj_t *brand = lv_image_create(page);
    lv_image_set_src(brand, &panel_brand_logo);
    lv_image_set_pivot(brand, 0, 0);
    lv_image_set_scale(brand, 158);
    lv_obj_set_pos(brand, 331, 21);

    lv_obj_t *body = panel_box(page, 14, 72, 452, 508, INK, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, 14, 0);
    make_hero(body);
    make_instructions(body);
    make_station(body);
    panel_box(page, 14, 591, 452, 1, EDGE, 0);
    lv_obj_t *key = panel_box(page, 15, 606, 58, 22, INK, 5);
    lv_obj_set_style_border_width(key, 1, 0);
    lv_obj_set_style_border_color(key, lv_color_hex(0x586977), 0);
    lv_obj_center(panel_label(key, "BOOT", 0, 0, LV_FONT_DEFAULT, PAPER));
    s_boot_hint = panel_label(page, "", 84, 609, LV_FONT_DEFAULT, MUTED);
    const factory_wifi_status_t initial = {.state = FACTORY_WIFI_OFFLINE};
    s_last_state = -1;
    panel_wireless_update(&initial, touch_ok);
    return page;
}

void panel_wireless_update(const factory_wifi_status_t *wifi, bool touch_ok)
{
    static const char *const states[] = {
        [FACTORY_WIFI_OFFLINE] = "Offline", [FACTORY_WIFI_CONNECTING] = "Connecting",
        [FACTORY_WIFI_CONNECTED] = "Connected", [FACTORY_WIFI_PROVISIONING] = "Setup AP",
        [FACTORY_WIFI_FAILED] = "Link failed",
    };
    const bool ap = wifi->state == FACTORY_WIFI_PROVISIONING;
    if (s_last_state != (int)wifi->state) {
        s_last_state = wifi->state;
        uint32_t color = MUTED;
        if (ap || wifi->state == FACTORY_WIFI_CONNECTED) {
            color = ACCENT;
        } else if (wifi->state == FACTORY_WIFI_FAILED) {
            color = ALERT;
        }
        panel_set_text(s_card_state, states[wifi->state]);
        panel_set_text(s_title, ap ? "Setup AP" : "Wireless");
        panel_set_text(s_activity, ap ? "Broadcasting" : states[wifi->state]);
        lv_obj_set_style_text_color(s_activity, lv_color_hex(color), 0);
        lv_obj_set_style_bg_color(s_indicator, lv_color_hex(color), 0);
        lv_obj_set_flag(s_clock, LV_OBJ_FLAG_HIDDEN, ap);
        lv_obj_set_flag(s_ap_utc, LV_OBJ_FLAG_HIDDEN, !ap || !wifi->utc[0]);
        lv_obj_set_flag(s_ap_band, LV_OBJ_FLAG_HIDDEN, !ap);
        lv_obj_set_flag(s_instructions, LV_OBJ_FLAG_HIDDEN, !ap);
        lv_obj_set_flag(s_connection, LV_OBJ_FLAG_HIDDEN, ap);
    }
    if (ap) {
        char channel[16];
        snprintf(channel, sizeof(channel), "Channel %u", (unsigned)wifi->ap_channel);
        panel_set_text(s_channel, channel);
    }
    const bool show_code = panel_wifi_qr_update(ap ? wifi->ap_ssid : NULL, ap ? wifi->ap_password : NULL);
    if (show_code != s_showing_code) {
        s_showing_code = show_code;
        lv_obj_set_flag(s_radio_art, LV_OBJ_FLAG_HIDDEN, show_code);
        lv_obj_set_flag(s_scan_hint, LV_OBJ_FLAG_HIDDEN, !show_code);
    }
    panel_set_text(s_ssid, wifi->ap_ssid);
    panel_set_text(s_password, wifi->ap_password);
    panel_set_text(s_url, wifi->ap_url);
    panel_set_text(s_detail, wifi->detail[0] ? wifi->detail : "Starting Wi-Fi");
    update_clock(wifi->utc, ap);
    panel_set_text(s_card_hint, touch_ok ? "Connection details" : "Press BOOT for details");
    panel_set_text(s_boot_hint, touch_ok ? (ap ? "Hold for 1 s to reopen setup" : "Hold for 1 s to open setup")
                                         : "Press to return. Hold 1 s to open setup.");
}
