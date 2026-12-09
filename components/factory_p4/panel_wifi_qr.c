/**
 * @file panel_wifi_qr.c
 * @brief Encode the active WPA hotspot credentials for a phone's camera.
 */
#include "panel_wifi_qr.h"

#if LV_USE_QRCODE
#include "panel_widgets.h"

enum {
    QR_CANVAS_SIZE = 99,
    WIFI_SSID_MAX_BYTES = 32,
    WPA_PASSPHRASE_MAX_BYTES = 63,
};

static lv_obj_t *s_card, *s_qr;
static char s_ssid[WIFI_SSID_MAX_BYTES + 1], s_password[WPA_PASSPHRASE_MAX_BYTES + 1];

/* The caller reserves two output bytes for every input byte. */
static char *append_field(char *out, const char *value)
{
    while (*value) {
        if (strchr("\\;,:\"", *value)) {
            *out++ = '\\';
        }
        *out++ = *value++;
    }
    return out;
}

void panel_wifi_qr_create(lv_obj_t *parent, int x, int y)
{
    s_card = panel_box(parent, x, y, PANEL_WIFI_QR_SIZE, PANEL_WIFI_QR_SIZE, 0xFFFFFF, 0);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    s_qr = lv_qrcode_create(s_card);
    lv_qrcode_set_size(s_qr, QR_CANVAS_SIZE);
    /* Each of the 33 modules takes 3 px. Keep exactly four light modules around the code. */
    lv_obj_center(s_qr);
    memset(s_ssid, 0, sizeof(s_ssid));
    memset(s_password, 0, sizeof(s_password));
}

static bool clear_code(void)
{
    if (s_ssid[0]) {
        lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
        lv_draw_buf_clear(lv_canvas_get_draw_buf(s_qr), NULL);
        memset(s_ssid, 0, sizeof(s_ssid));
        memset(s_password, 0, sizeof(s_password));
    }
    return false;
}

bool panel_wifi_qr_update(const char *ssid, const char *password)
{
    if (!s_qr || !ssid || !password || !*ssid || !*password ||
        strlen(ssid) > WIFI_SSID_MAX_BYTES || strlen(password) > WPA_PASSPHRASE_MAX_BYTES) {
        return clear_code();
    }
    if (strcmp(ssid, s_ssid) == 0 && strcmp(password, s_password) == 0) {
        return true;
    }

    static const char prefix[] = "WIFI:T:WPA;S:";
    char payload[sizeof("WIFI:T:WPA;S:;P:;;") + 2 * (WIFI_SSID_MAX_BYTES + WPA_PASSPHRASE_MAX_BYTES)];
    memcpy(payload, prefix, sizeof(prefix) - 1);
    char *end = append_field(payload + sizeof(prefix) - 1, ssid);
    memcpy(end, ";P:", 3);
    end = append_field(end + 3, password);
    memcpy(end, ";;", 2);
    if (lv_qrcode_update(s_qr, payload, (uint32_t)(end + 2 - payload)) != LV_RESULT_OK) {
        return clear_code();
    }
    strcpy(s_ssid, ssid);
    strcpy(s_password, password);
    lv_obj_remove_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    return true;
}

#else
void panel_wifi_qr_create(lv_obj_t *parent, int x, int y)
{
    (void)parent;
    (void)x;
    (void)y;
}

bool panel_wifi_qr_update(const char *ssid, const char *password)
{
    (void)ssid;
    (void)password;
    return false;
}
#endif
