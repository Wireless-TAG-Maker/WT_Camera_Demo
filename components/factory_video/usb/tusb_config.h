/** @file tusb_config.h
 *  @brief TinyUSB high-speed device configuration shared by the descriptors and stack.
 */
#pragma once
#include "sdkconfig.h"

#define CFG_TUSB_OS OPT_OS_FREERTOS
/* TinyUSB stringifies this prefix next to FreeRTOS.h; whitespace changes the header name. */
// clang-format off
#define CFG_TUSB_OS_INC_PATH freertos/
// clang-format on
#define CFG_TUD_ENABLED 1
#define CFG_TUD_MAX_SPEED OPT_MODE_HIGH_SPEED
#if CONFIG_IDF_TARGET_ESP32P4
#define CFG_TUSB_RHPORT1_MODE (OPT_MODE_DEVICE | OPT_MODE_HIGH_SPEED)
#else
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE | OPT_MODE_HIGH_SPEED)
#endif
#define CFG_TUD_ENDPOINT0_SIZE 64
#define CFG_TUD_VIDEO 1
#define CFG_TUD_VIDEO_STREAMING 1
#if CONFIG_IDF_TARGET_ESP32S31
/* Match Geekheart's high-speed isochronous UVC payload. Also fits full-speed ISO. */
#define CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE 1023
#define CFG_TUD_CDC 1
#define CFG_TUD_CDC_EP_BUFSIZE 512
#define CFG_TUD_CDC_RX_BUFSIZE 1024
#define CFG_TUD_CDC_TX_BUFSIZE 8192
#else
#define CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE 512
#endif
