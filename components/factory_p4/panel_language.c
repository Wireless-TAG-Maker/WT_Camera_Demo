/** @file panel_language.c
 *  @brief Remember the panel language independently of camera and Wi-Fi settings.
 */
#include "panel_language.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "panel_language";
#if CONFIG_WT_FACTORY_CAMERA_ENGLISH
static bool s_english = true;
#else
static bool s_english;
#endif

void panel_language_load(void)
{
    uint8_t value;
    nvs_handle_t handle;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) err = nvs_open("factory_ui", NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u8(handle, "english", &value);
        nvs_close(handle);
        if (err == ESP_OK && value <= 1) s_english = value != 0;
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "Load language: %s", esp_err_to_name(err));
    }
}

bool panel_language_english(void)
{
    return s_english;
}

esp_err_t panel_language_set(bool english)
{
    if (english == s_english) return ESP_OK;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("factory_ui", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(handle, "english", english);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) s_english = english;
    return err;
}

const char *panel_text(const char *zh, const char *en)
{
    return s_english ? en : zh;
}
