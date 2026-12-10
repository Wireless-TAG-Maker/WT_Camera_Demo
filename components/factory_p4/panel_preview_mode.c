/** @file panel_preview_mode.c
 *  @brief Remember the local preview profile across camera modes and power cycles.
 */
#include "panel_preview_mode.h"

#if PANEL_PREVIEW_SELECTABLE
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static bool s_high_speed;

void panel_preview_load(void)
{
#if CONFIG_WT_FACTORY_P4_PREVIEW_720P60
    s_high_speed = true;
#else
    s_high_speed = false;
#endif
    nvs_handle_t handle;
    uint8_t value;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) err = nvs_open("factory_camera", NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u8(handle, "preview_60fps", &value);
        nvs_close(handle);
        if (err == ESP_OK && value <= 1) s_high_speed = value != 0;
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW("preview_mode", "Load preview profile: %s", esp_err_to_name(err));
    }
}

bool panel_preview_high_speed(void)
{
    return s_high_speed;
}

void panel_preview_set_active(bool high_speed)
{
    s_high_speed = high_speed;
}

esp_err_t panel_preview_save(bool high_speed)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("factory_camera", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(handle, "preview_60fps", high_speed);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}
#endif
