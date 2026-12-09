/**
 * @file panel_shutter.h
 * @brief Touch controls composited over the local full-screen preview.
 */
#pragma once

#include "lvgl.h"

void panel_shutter_create(lv_obj_t *screen, bool storage_present, lv_event_cb_t leave);
void panel_shutter_update(bool camera_ready, bool storage_present);
/** Keep the entire viewfinder black while an accepted photo is being saved. */
bool panel_shutter_blackout(void);
void panel_shutter_leave(void);
