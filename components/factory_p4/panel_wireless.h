/**
 * @file panel_wireless.h
 * @brief C61 wireless dashboard card and connection details for the P4 display.
 */
#pragma once

#include "factory_p4.h"
#include "lvgl.h"

/** Create the dashboard entry and the corresponding full-screen wireless page. */
lv_obj_t *panel_wireless_create(lv_obj_t *dashboard, lv_event_cb_t navigate, bool touch_ok);

/** Refresh the dashboard and wireless details in the LVGL owner task. */
void panel_wireless_update(const factory_wifi_status_t *wifi, bool touch_ok);

/** Repaint localized labels with the latest radio snapshot after a language change. */
void panel_wireless_refresh_language(void);
