/**
 * @file panel_wifi_qr.h
 * @brief Wi-Fi join code for the P4C61 setup hotspot.
 */
#pragma once

#include "lvgl.h"

enum { PANEL_WIFI_QR_SIZE = 123 };

/** Place the initially hidden square code on the setup screen. */
void panel_wifi_qr_create(lv_obj_t *parent, int x, int y);

/** Display the current WPA credentials or clear the code if either field is empty. */
bool panel_wifi_qr_update(const char *ssid, const char *password);
