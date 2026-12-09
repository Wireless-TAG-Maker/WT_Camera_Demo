/**
 * @file panel_ui.h
 * @brief Single-task LVGL dashboard for the ST7102 and optional ST7123.
 */
#pragma once

#include "factory_io.h"
#include "factory_p4.h"
#include "panel_geometry.h"
#include "wt_bsp_touch.h"
#include "wt_bsp_dsi.h"

/** @brief Open the ST7102, giving its DCS identification read a deadline.
 * @param dsi Configured BSP display handle, retained by the caller.
 * @return ESP_OK, ESP_ERR_TIMEOUT for an absent panel, or the underlying driver error.
 */
esp_err_t factory_panel_open(wt_bsp_dsi_t dsi);

/** @brief Create the dashboard on the opened panel.
 * @param dsi Open BSP display, borrowed for the firmware lifetime.
 * @param touch Open BSP input device, or NULL for display-only operation.
 * @param disk Mounted disk information, or NULL on failure.
 * @param board BSP display name, valid for the firmware lifetime.
 * @param has_radio Whether this board has the C61 wireless coprocessor.
 * @return ESP_OK on success or an initialization error.
 */
esp_err_t panel_ui_start(wt_bsp_dsi_t dsi, wt_bsp_touch_t touch, const factory_disk_t *disk,
                         const char *board, bool has_radio);

/** Measure new camera frames scanned out on the LCD (captured frames in USB mode). */
int panel_ui_sample_fps(unsigned captured, int64_t elapsed_us);

/** Update camera health, measured FPS (-1 between samples), and optional radio status. */
void panel_ui_status(bool camera_ready, int fps, const factory_wifi_status_t *wifi);

/** Latest SD probe result, including a retry initiated from the storage card. */
bool panel_ui_disk_mounted(void);

/** @brief Toggle wireless details on a short BOOT press when touch is unavailable. */
void panel_ui_boot_click(void);

/** @brief Present the captured RGB565 frame before returning it to CSI.
 * @param pixels Borrowed frame of PANEL_CAPTURE_W by PANEL_CAPTURE_H pixels.
 */
void panel_ui_preview(const void *pixels);

/** @brief Service LVGL timers and input in the dashboard's owner task. */
void panel_ui_poll(void);
