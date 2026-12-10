/**
 * @file panel_scanout.h
 * @brief Compose the factory UI and CSI video into ST7102 scanout buffers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "panel_geometry.h"
#include "wt_bsp_dsi.h"

typedef enum {
    PANEL_SCANOUT_UI,
    PANEL_SCANOUT_WINDOW,
    PANEL_SCANOUT_FULL,
    PANEL_SCANOUT_NO_SIGNAL,
    PANEL_SCANOUT_BLACK,
} panel_scanout_view_t;

/** Open on a 480x640 RGB888 DSI panel. hint_bgra is a persistent packed PANEL_HINT_W x PANEL_HINT_H layer. */
esp_err_t panel_scanout_start(wt_bsp_dsi_t dsi, const uint8_t *hint_bgra);

/** Update the current LVGL canvas. The camera HUD uses BGRA8888, other pages BGR888. */
void panel_scanout_patch(int x, int y, int w, int h, const uint8_t *pixels, size_t stride, bool camera_hud);

/** Present from the UI owner task. A video view borrows a packed RGB565 capture buffer for this call. */
esp_err_t panel_scanout_present(const void *rgb565, panel_scanout_view_t view);

/** Read unique, completed video frames and total DPI DMA frames from the UI owner task. */
void panel_scanout_counters(uint32_t *completed, uint32_t *scan);
