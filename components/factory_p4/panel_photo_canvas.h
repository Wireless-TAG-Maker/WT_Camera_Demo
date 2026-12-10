/** @file panel_photo_canvas.h
 *  @brief Touch navigation for the aspect-fitted SD photo viewport.
 */
#pragma once

#include "lvgl.h"

void panel_photo_canvas_bind(lv_obj_t *body, lv_obj_t *controls, lv_obj_t *hint, void (*navigate)(bool));
void panel_photo_canvas_show(const lv_image_dsc_t *source);
/** Called before deleting the image or releasing its backing pixels. */
void panel_photo_canvas_clear(void);
void panel_photo_canvas_cancel_tap(void);

/** Consume a multi-contact gesture, including the final release, before LVGL dispatches a click. */
bool panel_photo_canvas_pinch(const lv_point_t points[], unsigned count);
