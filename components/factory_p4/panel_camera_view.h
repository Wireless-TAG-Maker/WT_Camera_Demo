/** @file panel_camera_view.h
 *  @brief Full-screen camera controls on the 480 × 640 portrait panel.
 */
#pragma once

#include "lvgl.h"
#include "panel_camera_model.h"

void panel_camera_view_create(lv_obj_t *screen, camera_action_cb_t action);
void panel_camera_view_update(const camera_view_state_t *state);
