/** @file panel_camera_prefs.c
 *  @brief Per-mode settings for the P4 camera, stored independently in NVS.
 */
#include "panel_camera_prefs.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const uint16_t s_delays[] = {0, 3, 5, 10};
static const uint16_t s_video_limits[] = {0, 30, 60, 300};
static const uint16_t s_lapse_limits[] = {0, 300, 900, 1800};
static const uint16_t s_intervals[] = {1, 2, 5, 10};
static const char *const s_keys[CAMERA_MODE_COUNT][3] = {
    [CAMERA_PHOTO] = {"photo_delay"},
    [CAMERA_VIDEO] = {"video_delay", "video_limit"},
    [CAMERA_TIMELAPSE] = {"lapse_delay", "lapse_limit", "lapse_interval"},
};

static camera_prefs_t s_prefs[CAMERA_MODE_COUNT];

const uint16_t *panel_camera_options(camera_mode_t mode, camera_option_t key)
{
    if ((unsigned)mode >= CAMERA_MODE_COUNT) return NULL;
    if (key == CAMERA_DELAY) return s_delays;
    if (key == CAMERA_LIMIT && mode == CAMERA_VIDEO) return s_video_limits;
    if (key == CAMERA_LIMIT && mode == CAMERA_TIMELAPSE) return s_lapse_limits;
    if (key == CAMERA_INTERVAL && mode == CAMERA_TIMELAPSE) return s_intervals;
    return NULL;
}

static bool allowed(camera_mode_t mode, camera_option_t key, uint16_t value)
{
    const uint16_t *options = panel_camera_options(mode, key);
    if (!options) return false;
    for (unsigned i = 0; i < 4; ++i) {
        if (options[i] == value) return true;
    }
    return false;
}

static uint16_t *pref_field(camera_mode_t mode, camera_option_t key)
{
    if (key == CAMERA_DELAY) return &s_prefs[mode].delay_s;
    if (key == CAMERA_LIMIT) return &s_prefs[mode].limit_s;
    return &s_prefs[mode].interval_s;
}

void panel_camera_prefs_load(void)
{
    for (unsigned mode = 0; mode < CAMERA_MODE_COUNT; ++mode) {
        s_prefs[mode] = (camera_prefs_t){.interval_s = mode == CAMERA_TIMELAPSE ? 2 : 0};
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) err = nvs_open("factory_camera", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) ESP_LOGW("camera_prefs", "Load: %s", esp_err_to_name(err));
        return;
    }
    for (unsigned mode = 0; mode < CAMERA_MODE_COUNT; ++mode) {
        for (unsigned key = CAMERA_DELAY; key <= CAMERA_INTERVAL; ++key) {
            uint16_t value;
            if (s_keys[mode][key] && nvs_get_u16(handle, s_keys[mode][key], &value) == ESP_OK &&
                allowed(mode, key, value)) {
                *pref_field(mode, key) = value;
            }
        }
    }
    nvs_close(handle);
}

camera_prefs_t panel_camera_prefs_get(camera_mode_t mode)
{
    return s_prefs[mode];
}

esp_err_t panel_camera_prefs_set(camera_mode_t mode, camera_option_t key, uint16_t value)
{
    if (!allowed(mode, key, value)) return ESP_ERR_INVALID_ARG;
    *pref_field(mode, key) = value;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("factory_camera", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u16(handle, s_keys[mode][key], value);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
