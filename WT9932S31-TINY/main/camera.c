/**
 * @file camera.c
 * @brief Match the selected sensor profile to the BSP DVP capture and DMA buffers.
 */
#include "factory.h"

#include "esp_attr.h"
#include "esp_check.h"
#include "hal/cam_ll.h"
#include "wt_bsp.h"
#include "wt_bsp_dvp_gc2145.h"
#include "wt_bsp_i2c.h"

#define CAPTURE_BYTES (FACTORY_VIDEO_WIDTH * FACTORY_VIDEO_HEIGHT * 2)
static EXT_RAM_BSS_ATTR uint8_t s_capture[WT_BSP_DVP_BUFFER_COUNT][CAPTURE_BYTES]
    __attribute__((aligned(128)));

esp_err_t factory_camera_start(wt_bsp_dvp_t dvp)
{
    wt_bsp_i2c_t i2c = wt_bsp_get_handle(WT_BSP_DEVICE_I2C0);
#if CONFIG_WT_FACTORY_SENSOR_OV3660
    const wt_bsp_dvp_sensor_t *sensor = &factory_ov3660_vga;
#else
    const wt_bsp_dvp_sensor_t *sensor = &wt_bsp_dvp_gc2145_720p30;
#endif
    ESP_RETURN_ON_ERROR(wt_bsp_dvp_open(dvp, wt_bsp_i2c_get_handle(i2c), sensor), "s31_cam", "Probe camera");
#if CONFIG_WT_FACTORY_SENSOR_GC2145
    /* Geekheart's GC2145 timing note specifies the opposite sampling edge on S31.
       Controller creation resets this bit, so apply it after open and before DMA. */
    cam_ll_enable_invert_pclk(CAM_LL_GET_HW(0), true);
#endif
    wt_bsp_dvp_format_t format;
    ESP_RETURN_ON_ERROR(wt_bsp_dvp_get_format(dvp, &format), "s31_cam", "Read capture format");
    ESP_RETURN_ON_FALSE(format.width == FACTORY_VIDEO_WIDTH && format.height == FACTORY_VIDEO_HEIGHT &&
                            format.fps == FACTORY_VIDEO_FPS && format.pixel_format == WT_BSP_DVP_PIX_FMT_UYVY,
                        ESP_ERR_NOT_SUPPORTED, "s31_cam", "DVP and USB profiles differ");
    const wt_bsp_dvp_buffer_t buffers[] = {
        {.data = s_capture[0], .size = CAPTURE_BYTES},
        {.data = s_capture[1], .size = CAPTURE_BYTES},
    };
    return wt_bsp_dvp_start(dvp, buffers, WT_BSP_DVP_BUFFER_COUNT);
}
