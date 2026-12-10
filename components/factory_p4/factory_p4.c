/**
 * @file factory_p4.c
 * @brief Own P4 peripheral lifetimes and run local factory diagnostics.
 */
#include "factory_p4.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "linux/videodev2.h"
#include "panel_ui.h"
#include "panel_language.h"
#include "panel_splash.h"
#include "panel_mixer.h"
#include "wt_bsp.h"
#include "wt_bsp_csi.h"
#include "wt_bsp_i2c.h"
#if CONFIG_WT_FACTORY_P4_UVC
#include "factory_video.h"
_Static_assert(PANEL_CAPTURE_W == FACTORY_VIDEO_WIDTH && PANEL_CAPTURE_H == FACTORY_VIDEO_HEIGHT,
               "CSI dimensions must match the advertised USB video profile");
#else
#include "panel_capture.h"
#endif

#define PIXELS (PANEL_CAPTURE_W * PANEL_CAPTURE_H)
#define CAMERA_TIMEOUT_US 1500000
static const char *TAG = "p4_factory";
#if CONFIG_WT_FACTORY_P4_UVC
#define CAPTURE_BUFFERS 2
#else
/* Keep a buffer queued for CSI while the PPA is reading the dequeued frame. */
#define CAPTURE_BUFFERS 3
#endif
static EXT_RAM_BSS_ATTR uint8_t s_capture[CAPTURE_BUFFERS][PIXELS * 2] __attribute__((aligned(128)));
/* ESP Video accepts the current USERPTR address each time the slot is requeued. */
static wt_bsp_csi_buffer_t s_capture_slots[] = {
    {.data = s_capture[0], .size = sizeof(s_capture[0])},
    {.data = s_capture[1], .size = sizeof(s_capture[1])},
#if !CONFIG_WT_FACTORY_P4_UVC
    {.data = s_capture[2], .size = sizeof(s_capture[2])},
#endif
};

static bool is_capture_mode(const esp_cam_sensor_format_t *format)
{
#if CONFIG_WT_FACTORY_P4_PREVIEW_720P60
    const esp_cam_sensor_output_format_t raw = ESP_CAM_SENSOR_PIXFORMAT_RAW10;
#else
    const esp_cam_sensor_output_format_t raw = ESP_CAM_SENSOR_PIXFORMAT_RAW8;
#endif
    return format->width == P4_CAMERA_WIDTH && format->height == P4_CAMERA_HEIGHT &&
           format->format == raw && format->fps == P4_CAMERA_FPS;
}

static esp_err_t select_capture_mode(int fd)
{
    struct v4l2_sensor_format_enum mode = {0};
    ESP_RETURN_ON_FALSE(ioctl(fd, VIDIOC_G_SENSOR_FMT, &mode.format) == 0, ESP_FAIL, TAG, "Read SC2336 mode");
    if (is_capture_mode(&mode.format)) {
        return ESP_OK;
    }

    /* Existing sdkconfig files may still start the sensor in its cropped VGA mode.
       The order of ESP Video's supported modes depends on the enabled register tables. */
    while (ioctl(fd, VIDIOC_ENUM_SENSOR_FMT, &mode) == 0) {
        if (is_capture_mode(&mode.format)) {
            return ioctl(fd, VIDIOC_S_SENSOR_FMT, &mode.format) == 0 ? ESP_OK : ESP_FAIL;
        }
        ++mode.index;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t configure_capture(wt_bsp_csi_t csi, int fd, uint32_t fourcc)
{
    ESP_RETURN_ON_ERROR(select_capture_mode(fd), TAG, "Select SC2336 capture mode");
    ESP_RETURN_ON_ERROR(wt_bsp_csi_set_pixel_format(csi, fourcc), TAG, "Select ISP format");
#if PANEL_ISP_CROP
    /* Select the ISP's input window before USERPTR buffers are sized and queued. */
    struct v4l2_selection crop = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .target = V4L2_SEL_TGT_CROP,
        .r = {.left = PANEL_CROP_X, .top = 0, .width = PANEL_CROP_W, .height = P4_CAMERA_HEIGHT},
    };
    struct v4l2_selection active = {.type = crop.type, .target = crop.target};
    ESP_RETURN_ON_FALSE(ioctl(fd, VIDIOC_S_SELECTION, &crop) == 0, ESP_FAIL, TAG, "Set ISP crop");
    ESP_RETURN_ON_FALSE(ioctl(fd, VIDIOC_G_SELECTION, &active) == 0, ESP_FAIL, TAG, "Read ISP crop");
    ESP_RETURN_ON_FALSE(active.r.left == PANEL_CROP_X && active.r.top == 0 &&
                            active.r.width == PANEL_CAPTURE_W && active.r.height == PANEL_CAPTURE_H,
                        ESP_ERR_INVALID_RESPONSE, TAG, "Unexpected ISP crop");
    ESP_LOGI(TAG, "SC2336 %ux%u, ISP crop %ux%u at (%d,%d)", (unsigned)P4_CAMERA_WIDTH,
             (unsigned)P4_CAMERA_HEIGHT, (unsigned)active.r.width, (unsigned)active.r.height,
             (int)active.r.left, (int)active.r.top);
#endif
    return ESP_OK;
}

static esp_err_t open_camera(wt_bsp_csi_t csi, i2c_master_bus_handle_t bus)
{
    const uint32_t fourcc =
#if CONFIG_WT_FACTORY_P4_UVC
        V4L2_PIX_FMT_UYVY;
#else
        V4L2_PIX_FMT_RGB565;
#endif
    ESP_RETURN_ON_ERROR(wt_bsp_csi_open(csi, bus), TAG, "Open SC2336");
    /* The BSP owns capture; the second descriptor is only used before buffer allocation. */
    int fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    ESP_RETURN_ON_FALSE(fd >= 0, ESP_FAIL, TAG, "Open sensor controls");
    esp_err_t err = configure_capture(csi, fd, fourcc);
    int close_result = close(fd);
    ESP_RETURN_ON_ERROR(err, TAG, "Configure capture");
    ESP_RETURN_ON_FALSE(close_result == 0, ESP_FAIL, TAG, "Close sensor controls");
    wt_bsp_csi_format_t fmt;
    ESP_RETURN_ON_ERROR(wt_bsp_csi_get_format(csi, &fmt), TAG, "Read ISP format");
    ESP_RETURN_ON_FALSE(fmt.width == PANEL_CAPTURE_W && fmt.height == PANEL_CAPTURE_H &&
                            fmt.pixel_format == fourcc &&
                            (!fmt.bytes_per_line || fmt.bytes_per_line == fmt.width * 2),
                        ESP_ERR_NOT_SUPPORTED, TAG, "Expected packed frame in the selected mode");
    return wt_bsp_csi_start(csi, s_capture_slots, CAPTURE_BUFFERS);
}

static wt_bsp_rgb_color_t hardware_color(bool panel, bool camera, bool disk, bool radio)
{
    if (!panel && !camera && !disk) {
        return (wt_bsp_rgb_color_t){24, 0, 0};
    }
    if (!panel) {
        return (wt_bsp_rgb_color_t){24, 0, 12};
    }
    if (!camera) {
        return (wt_bsp_rgb_color_t){0, 0, 24};
    }
    if (!disk) {
        return (wt_bsp_rgb_color_t){24, 24, 0};
    }
    return (wt_bsp_rgb_color_t){0, radio ? 24 : 0, 0};
}

static wt_bsp_rgb_color_t radio_color(factory_wifi_state_t state)
{
    switch (state) {
    case FACTORY_WIFI_CONNECTING:
        return (wt_bsp_rgb_color_t){0, 0, 24};
    case FACTORY_WIFI_CONNECTED:
        return (wt_bsp_rgb_color_t){0, 24, 0};
    case FACTORY_WIFI_PROVISIONING:
        return (wt_bsp_rgb_color_t){20, 0, 24};
    default:
        return (wt_bsp_rgb_color_t){24, 0, 0};
    }
}

static esp_err_t consume_frame(wt_bsp_csi_t csi, bool panel)
{
    wt_bsp_csi_frame_t frame;
    esp_err_t err = wt_bsp_csi_acquire_frame(csi, &frame, 20);
    if (err != ESP_OK) {
        return err;
    }
    if (frame.size != sizeof(s_capture[0])) {
        err = ESP_ERR_INVALID_SIZE;
    } else {
#if CONFIG_WT_FACTORY_P4_UVC
        if (factory_usb_wants_frame()) {
            factory_jpeg_t jpeg;
            err = factory_video_encode(frame.data, frame.size, &jpeg);
            if (err == ESP_OK) {
                factory_usb_publish(&jpeg);
            }
        }
#else
        if (panel) {
            panel_ui_preview(frame.data);
            for (size_t i = 0; i < CAPTURE_BUFFERS; ++i) {
                if (s_capture_slots[i].data == frame.data) {
                    panel_capture_frame(&s_capture_slots[i].data);
                    break;
                }
            }
        }
#endif
    }
    esp_err_t released = wt_bsp_csi_release_frame(csi);
    return released == ESP_OK ? err : released;
}

void factory_p4_run(const factory_radio_t *radio)
{
    ESP_RETURN_VOID_ON_ERROR(wt_bsp_init(), TAG, "Initialize board");
    const char *board = wt_bsp_board_get_name(wt_bsp_get_board());
    ESP_LOGI(TAG, "%s factory", board);
    i2c_master_bus_handle_t bus = wt_bsp_i2c_get_handle(wt_bsp_get_handle(WT_BSP_DEVICE_I2C0));
    wt_bsp_touch_t touch = wt_bsp_get_handle(WT_BSP_DEVICE_TOUCH);
    wt_bsp_dsi_t dsi = wt_bsp_get_handle(WT_BSP_DEVICE_DSI);
    wt_bsp_csi_t csi = wt_bsp_get_handle(WT_BSP_DEVICE_CSI);
    wt_bsp_button_t button = wt_bsp_get_handle(WT_BSP_DEVICE_BUTTON);
    panel_language_load();
    const esp_err_t panel_err = factory_panel_open(dsi);
    const int64_t splash_started = panel_err == ESP_OK ? panel_splash_begin(dsi) : 0;
    factory_disk_t disk;
    bool disk_ok = factory_disk_mount(&disk) == ESP_OK;
    if (disk_ok) {
        char total[32], available[32];
        factory_format_gb(total, sizeof(total), disk.total_bytes);
        factory_format_gb(available, sizeof(available), disk.free_bytes);
        ESP_LOGI(TAG, "SD mounted: %s total, %s free", total, available);
    }
    esp_err_t touch_err = wt_bsp_touch_open(touch, bus);
    if (panel_err == ESP_OK && (touch_err == ESP_ERR_NOT_FOUND || touch_err == ESP_ERR_TIMEOUT)) {
        /* The touch controller can briefly NACK after the display module resets. */
        ESP_LOGW(TAG, "Touch probe: %s, retrying after 100 ms", esp_err_to_name(touch_err));
        vTaskDelay(pdMS_TO_TICKS(100));
        touch_err = wt_bsp_touch_open(touch, bus);
    }
    if (splash_started) {
        panel_splash_finish(dsi, splash_started);
    }
    const bool panel = panel_err == ESP_OK && panel_ui_start(dsi, touch_err == ESP_OK ? touch : NULL,
                                                             disk_ok ? &disk : NULL, board, radio != NULL) == ESP_OK;
    if (panel) {
        panel_ui_poll();
    } else {
        ESP_LOGW(TAG, "Display unavailable (DSI: %s, touch: %s)", esp_err_to_name(panel_err),
                 esp_err_to_name(touch_err));
        ESP_ERROR_CHECK_WITHOUT_ABORT(wt_bsp_dsi_close(dsi));
    }

    bool capture = open_camera(csi, bus) == ESP_OK;
    if (!capture) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(wt_bsp_csi_close(csi));
    }
#if CONFIG_WT_FACTORY_P4_UVC
    ESP_ERROR_CHECK_WITHOUT_ABORT(factory_video_encoder_open());
    ESP_ERROR_CHECK_WITHOUT_ABORT(factory_usb_start());
#endif
    bool camera_ok = false;
    bool led_dirty = true;
    bool radio_started = false;
    factory_wifi_state_t previous_radio = FACTORY_WIFI_OFFLINE;
    int64_t last_frame = 0;
    int64_t next_status = 0;
    int64_t rate_start = esp_timer_get_time();
    unsigned frames = 0;
    ESP_LOGI(TAG, "Display=%d touch=%d CSI=%d SD=%d", panel, touch_err == ESP_OK, capture, disk_ok);
    for (;;) {
        if (panel) {
            panel_ui_poll();
        }
        if (capture) {
            esp_err_t err = consume_frame(csi, panel);
            if (err == ESP_OK) {
                last_frame = esp_timer_get_time();
                ++frames;
            } else if (err != ESP_ERR_TIMEOUT) {
                ESP_LOGE(TAG, "CSI frame: %s", esp_err_to_name(err));
                capture = false;
                ESP_ERROR_CHECK_WITHOUT_ABORT(wt_bsp_csi_close(csi));
            }
        }
        const int64_t now = esp_timer_get_time();
        const bool healthy = capture && last_frame && now - last_frame < CAMERA_TIMEOUT_US;
        if (healthy != camera_ok) {
            camera_ok = healthy;
#if !CONFIG_WT_FACTORY_P4_UVC
            if (!camera_ok) {
                panel_capture_camera_lost();
            }
#endif
            ESP_LOGI(TAG, "CSI %ux%u: %s", (unsigned)PANEL_CAPTURE_W, (unsigned)PANEL_CAPTURE_H,
                     camera_ok ? "receiving frames" : "no frames");
            led_dirty = true;
            next_status = 0;
        }
        wt_bsp_button_event_t event;
        if (radio && wt_bsp_button_poll(button, &event) == ESP_OK) {
            if (event.flags & WT_BSP_BUTTON_EVENT_LONG_PRESS) {
                if (radio_started) {
                    radio->provision();
                }
            } else if (panel && (event.flags & WT_BSP_BUTTON_EVENT_CLICK) && event.click_count == 1) {
                panel_ui_boot_click();
            }
        }
        if (now >= next_status) {
            if (panel && disk_ok != panel_ui_disk_mounted()) {
                disk_ok = panel_ui_disk_mounted();
                led_dirty = true;
            }
            factory_wifi_status_t wifi = {.state = FACTORY_WIFI_OFFLINE};
            if (radio_started) {
                radio->status(&wifi);
            }
            if (led_dirty || wifi.state != previous_radio) {
                wt_bsp_rgb_color_t color = radio_started && wifi.state != FACTORY_WIFI_OFFLINE
                                               ? radio_color(wifi.state)
                                               : hardware_color(panel, camera_ok, disk_ok, radio != NULL);
                esp_err_t led_err = factory_led_set(color);
                ESP_ERROR_CHECK_WITHOUT_ABORT(led_err);
                if (panel && led_err == ESP_OK) {
                    panel_mixer_show_color(color);
                }
                previous_radio = wifi.state;
                led_dirty = false;
            }
            if (panel) {
                const int64_t elapsed = now - rate_start;
                int fps = -1;
                if (elapsed >= 1000000) {
                    fps = panel_ui_sample_fps(frames, elapsed);
                    frames = 0;
                    rate_start = now;
                }
                panel_ui_status(camera_ok, fps, radio ? &wifi : NULL);
            }
            if (radio && !radio_started && (camera_ok || !capture || now > CAMERA_TIMEOUT_US)) {
                radio->start();
                radio_started = true;
            }
            next_status = now + 500000;
        }
        if (!capture) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}
