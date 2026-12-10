/** @file panel_shutter.h
 *  @brief Full-screen camera navigation and capture controls.
 */
#pragma once

#include "lvgl.h"

void panel_shutter_create(lv_obj_t *screen, bool storage_present, void (*leave)(void));
void panel_shutter_enter(void);
void panel_shutter_update(bool camera_ready, bool storage_present);
void panel_shutter_poll(void);
/** Cover the entire viewfinder until the photo completes and the flash has elapsed. */
bool panel_shutter_blackout(void);
void panel_shutter_leave(void);
