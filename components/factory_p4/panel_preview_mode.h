/** @file panel_preview_mode.h
 *  @brief SC2336 preview profile for the local camera and display.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "sdkconfig.h"

#if CONFIG_WT_BSP_BOARD_WT9932P4C61_TINY && !CONFIG_WT_FACTORY_P4_UVC
#define PANEL_PREVIEW_SELECTABLE 1

/* Load before initializing the panel or CSI. Only the camera owner changes
   the active profile, with CSI stopped and the capture worker idle. */
void panel_preview_load(void);
bool panel_preview_high_speed(void);
void panel_preview_set_active(bool high_speed);
esp_err_t panel_preview_save(bool high_speed);

/* Called on the camera/UI task. Reopen CSI, then persist the working profile. */
esp_err_t panel_preview_switch(bool high_speed);
#else
#define PANEL_PREVIEW_SELECTABLE 0
static inline bool panel_preview_high_speed(void) { return false; }
static inline esp_err_t panel_preview_switch(bool high_speed)
{
    (void)high_speed;
    return ESP_ERR_NOT_SUPPORTED;
}
#endif
