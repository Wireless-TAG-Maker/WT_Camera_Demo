/**
 * @file panel_scanout.h
 * @brief Compose the factory UI and CSI video into ST7102 scanout buffers.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "panel_geometry.h"
#include "wt_bsp_dsi.h"

typedef enum {
    PANEL_SCANOUT_UI,
    PANEL_SCANOUT_WINDOW,
    PANEL_SCANOUT_FULL,
    PANEL_SCANOUT_BLACK,
} panel_scanout_view_t;

/** Open on an initialized 480x640 RGB888 DSI panel with three native frame buffers. */
esp_err_t panel_scanout_start(wt_bsp_dsi_t dsi);

/** Update a packed RGB888 (B, G, R in memory) rectangle of the persistent UI. */
void panel_scanout_patch(int x, int y, int w, int h, const uint8_t *bgr);

/** Present from the UI owner task. A video view borrows a packed RGB565 capture buffer for this call. */
esp_err_t panel_scanout_present(const void *rgb565, panel_scanout_view_t view);

/** Read unique, completed video frames and total DPI DMA frames from the UI owner task. */
void panel_scanout_counters(uint32_t *completed, uint32_t *scan);
