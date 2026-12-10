/**
 * @file panel_splash.h
 * @brief Present the boot logo before the dashboard takes ownership of the ST7102.
 */
#pragma once

#include <stdint.h>
#include "wt_bsp_dsi.h"

/** Present the logo on a newly opened panel and return its visible start time in us, or zero on failure. */
int64_t panel_splash_begin(wt_bsp_dsi_t dsi);

/** Finish the transition and release the DPI callbacks before starting the normal UI. */
void panel_splash_finish(wt_bsp_dsi_t dsi, int64_t started_us);
