/**
 * @file factory_video.h
 * @brief A single JPEG producer feeding a high-speed UVC device.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32P4
#define FACTORY_VIDEO_WIDTH 1920U
#define FACTORY_VIDEO_HEIGHT 1080U
#define FACTORY_VIDEO_FPS 30U
#define FACTORY_JPEG_CAPACITY (1024U * 1024U)
#else
#define FACTORY_JPEG_CAPACITY (512U * 1024U)
#if CONFIG_WT_FACTORY_SENSOR_OV3660
#define FACTORY_VIDEO_WIDTH 640U
#define FACTORY_VIDEO_HEIGHT 480U
#define FACTORY_VIDEO_FPS 10U
#else
#define FACTORY_VIDEO_WIDTH 1280U
#define FACTORY_VIDEO_HEIGHT 720U
#define FACTORY_VIDEO_FPS 30U
#endif
#endif

typedef struct {
    const uint8_t *data;
    size_t size;
} factory_jpeg_t;

/** @brief Open the hardware encoder for the selected UYVY camera profile.
 * @return ESP_OK or a driver error. One capture task owns encoding for the firmware lifetime.
 */
esp_err_t factory_video_encoder_open(void);

/** @brief Encode one tightly packed UYVY frame with the Geekheart media node.
 * @param data Borrowed source pixels, valid until the call returns.
 * @param size Source length in bytes.
 * @param[out] jpeg Encoded view, valid until the next encode call.
 * @return ESP_OK or an encoder/format error.
 */
esp_err_t factory_video_encode(const void *data, size_t size, factory_jpeg_t *jpeg);

/** @brief Install a single USB device independently of camera availability.
 * @return ESP_OK or a PHY, stack or RTOS error.
 */
esp_err_t factory_usb_start(void);

/** @brief Return true once the host has configured USB during this boot. */
bool factory_usb_seen_host(void);

/** @brief Return true when the producer should encode a frame for the USB host. */
bool factory_usb_wants_frame(void);

/** @brief Copy a frame into the USB-owned slot. S31 waits up to one frame period
 * for the preceding transfer; P4 drops the frame if the slot is busy.
 * @param jpeg Borrowed encoded view, reusable immediately after return.
 */
void factory_usb_publish(const factory_jpeg_t *jpeg);

#if CONFIG_IDF_TARGET_ESP32S31
/** @brief Return the current DTR session ID, or zero when disconnected. */
uint32_t factory_cdc_session(void);

/** @brief Read available command bytes for the CDC console task.
 * @param data Destination buffer.
 * @param capacity Maximum bytes to read.
 * @return Number of bytes read without waiting.
 */
size_t factory_cdc_read(void *data, size_t capacity);

/** @brief Send data with backpressure, abandoning a closed or stalled session.
 * @param session DTR session from which the command originated.
 * @param data Buffer borrowed for the duration of this call.
 * @param size Exact number of bytes to send.
 * @return True on success, false on disconnection or timeout.
 */
bool factory_cdc_write(uint32_t session, const void *data, size_t size);
#endif
