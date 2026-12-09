/**
 * @file ov3660_mode.c
 * @brief Adapt Espressif's OV3660 VGA mode to the Geekheart DVP sensor interface.
 */
#include "factory.h"

#include "driver/i2c_master.h"
#include "esp_cam_sensor.h"
#include "esp_sccb_io_interface.h"
#include "ov3660.h"
#include "wt_bsp_dvp_port.h"

/* The BSP already owns the SCCB address and XCLK. Borrow that device for
   the two register transactions used by the Espressif sensor driver. */
typedef struct {
    esp_sccb_io_t ops;
    i2c_master_dev_handle_t device;
} sensor_bus_t;

static esp_err_t write_reg(esp_sccb_io_t *io, const uint8_t *data, size_t size, int timeout)
{
    return i2c_master_transmit(((sensor_bus_t *)io)->device, data, size, timeout);
}

static esp_err_t read_reg(esp_sccb_io_t *io, const uint8_t *addr, size_t addr_size, uint8_t *data,
                          size_t size, int timeout)
{
    return i2c_master_transmit_receive(((sensor_bus_t *)io)->device, addr, addr_size, data, size, timeout);
}

static esp_err_t set_stream(i2c_master_dev_handle_t device, bool enabled)
{
    /* SYSTEM_CTROL0: leave SCCB powered while putting the DSP into standby. */
    const uint8_t command[] = {0x30, 0x08, enabled ? 0x02 : 0x42};
    return i2c_master_transmit(device, command, sizeof(command), 100);
}

static esp_err_t configure(i2c_master_dev_handle_t device)
{
    sensor_bus_t bus = {
        .ops = {.transmit_reg_a16v8 = write_reg, .transmit_receive_reg_a16v8 = read_reg},
        .device = device,
    };
    esp_cam_sensor_config_t cfg = {
        .sccb_handle = &bus.ops,
        .xclk_pin = -1,
        .reset_pin = -1,
        .pwdn_pin = -1,
        .sensor_port = ESP_CAM_SENSOR_DVP,
        .xclk_freq_hz = 20000000,
    };
    esp_cam_sensor_device_t *cam = ov3660_detect(&cfg);
    if (!cam) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_cam_sensor_format_array_t formats;
    esp_err_t err = esp_cam_sensor_query_format(cam, &formats);
    if (err == ESP_OK) {
        err = ESP_ERR_NOT_SUPPORTED;
        for (size_t i = 0; i < formats.count; ++i) {
            const esp_cam_sensor_format_t *fmt = &formats.format_array[i];
            if (fmt->width == FACTORY_VIDEO_WIDTH && fmt->height == FACTORY_VIDEO_HEIGHT &&
                fmt->fps == FACTORY_VIDEO_FPS && fmt->format == ESP_CAM_SENSOR_PIXFORMAT_YUV422_YUYV) {
                err = esp_cam_sensor_set_format(cam, fmt);
                break;
            }
        }
    }
    if (err == ESP_OK) {
        /* Same VGA timing; FORMAT CONTROL 00 changes YUYV to UYVY for the JPEG engine. */
        const uint8_t order[] = {0x43, 0x00, 0x32};
        err = i2c_master_transmit(device, order, sizeof(order), 100);
    }
    esp_err_t standby = set_stream(device, false);
    esp_err_t released = esp_cam_sensor_del_dev(cam);
    if (err != ESP_OK) {
        return err;
    }
    return standby == ESP_OK ? released : standby;
}

const wt_bsp_dvp_sensor_t factory_ov3660_vga = {
    .format = {.width = FACTORY_VIDEO_WIDTH,
               .height = FACTORY_VIDEO_HEIGHT,
               .fps = FACTORY_VIDEO_FPS,
               .pixel_format = WT_BSP_DVP_PIX_FMT_UYVY},
    .xclk_hz = 20000000,
    .sccb_address = OV3660_SCCB_ADDR,
    .startup_discard = 3,
    .configure = configure,
    .set_stream = set_stream,
};
