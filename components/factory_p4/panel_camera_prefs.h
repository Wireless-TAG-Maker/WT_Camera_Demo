#pragma once

#include "panel_camera_model.h"
#include "esp_err.h"

void panel_camera_prefs_load(void);
camera_prefs_t panel_camera_prefs_get(camera_mode_t mode);
esp_err_t panel_camera_prefs_set(camera_mode_t mode, camera_option_t key, uint16_t value);
