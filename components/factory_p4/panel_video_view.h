/** @file panel_video_view.h
 *  @brief Fullscreen player for SD recordings. Called on the LVGL owner task.
 */
#pragma once

#include "lvgl.h"

/* The path is borrowed for this call. Returning restores the existing browser page. */
void panel_video_view_open(lv_obj_t *browser, const char *path);
void panel_video_view_close(void);
bool panel_video_view_active(void);
