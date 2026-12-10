/**
 * @file sc2336_preview.c
 * @brief Start the ISP with the timing and exposure range of the selected SC2336 mode.
 */
#include <inttypes.h>
#include <string.h>
#include "esp_cam_sensor.h"
#include "esp_check.h"
#include "panel_geometry.h"
#include "panel_preview_mode.h"
#include "sc2336.h"

static const char *TAG = "sc2336_preview";
/* The driver retains the format pointer while streaming. */
static esp_cam_sensor_format_t s_format;
static esp_cam_sensor_isp_info_t s_timing;

esp_err_t __real_esp_cam_sensor_set_format(esp_cam_sensor_device_t *dev, const esp_cam_sensor_format_t *format);
esp_err_t __wrap_esp_cam_sensor_set_format(esp_cam_sensor_device_t *dev, const esp_cam_sensor_format_t *format);

esp_err_t __wrap_esp_cam_sensor_set_format(esp_cam_sensor_device_t *dev, const esp_cam_sensor_format_t *format)
{
    /* ESP Video initializes its auto-exposure controller inside BSP open, before
       the application can use VIDIOC_S_SENSOR_FMT. Select the profile at that point. */
    if (format || !dev || dev->id.pid != SC2336_PID || dev->sensor_port != ESP_CAM_SENSOR_MIPI_CSI) {
        return __real_esp_cam_sensor_set_format(dev, format);
    }

    esp_cam_sensor_format_array_t modes;
    ESP_RETURN_ON_ERROR(esp_cam_sensor_query_format(dev, &modes), TAG, "Read SC2336 formats");
    const bool fast = panel_preview_high_speed();
    const esp_cam_sensor_output_format_t raw = fast ? ESP_CAM_SENSOR_PIXFORMAT_RAW10 : ESP_CAM_SENSOR_PIXFORMAT_RAW8;
    for (uint32_t i = 0; i < modes.count; ++i) {
        const esp_cam_sensor_format_t *mode = &modes.format_array[i];
        if (mode->width != P4_CAMERA_WIDTH || mode->height != P4_CAMERA_HEIGHT ||
                mode->fps != P4_CAMERA_FPS || mode->format != raw) {
            continue;
        }
        if (!fast) return __real_esp_cam_sensor_set_format(dev, mode);
        ESP_RETURN_ON_FALSE(mode->isp_info, ESP_ERR_INVALID_STATE, TAG, "Missing 720p60 ISP timing");
        s_format = *mode;
        ESP_RETURN_ON_ERROR(__real_esp_cam_sensor_set_format(dev, &s_format), TAG, "Load SC2336 720p60");

        /* The supplied register table starts at 894 lines; the active 750-line
           frame allows only 744. The ISP uses this default to initialize AE. */
        esp_cam_sensor_param_desc_t exposure = {.id = ESP_CAM_SENSOR_EXPOSURE_VAL};
        ESP_RETURN_ON_ERROR(esp_cam_sensor_query_para_desc(dev, &exposure), TAG, "Read exposure range");
        if (exposure.default_value > exposure.number.maximum) {
            const uint32_t lines = exposure.number.maximum;
            memcpy(&s_timing, mode->isp_info, sizeof(s_timing));
            s_timing.isp_v1_info.exp_def = lines;
            s_format.isp_info = &s_timing;
            ESP_RETURN_ON_ERROR(esp_cam_sensor_set_para_value(dev, exposure.id, &lines, sizeof(lines)),
                                TAG, "Set initial exposure");
        }
        ESP_LOGI(TAG, "%s, maximum exposure %" PRIi32 " lines", mode->name, exposure.number.maximum);
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}
