/**
 * @file panel_geometry.h
 * @brief SC2336 sensor, capture-buffer and display geometry for the ST7102.
 */
#pragma once

#include "panel_preview_mode.h"

#define P4_WIDE_WIDTH 1920U
#define P4_WIDE_HEIGHT 1080U
#define P4_FAST_WIDTH 1280U
#define P4_FAST_HEIGHT 720U
#if PANEL_PREVIEW_SELECTABLE
#define P4_CAMERA_WIDTH (panel_preview_high_speed() ? P4_FAST_WIDTH : P4_WIDE_WIDTH)
#define P4_CAMERA_HEIGHT (panel_preview_high_speed() ? P4_FAST_HEIGHT : P4_WIDE_HEIGHT)
#define P4_CAMERA_FPS (panel_preview_high_speed() ? 60 : 30)
#else
#define P4_CAMERA_WIDTH P4_WIDE_WIDTH
#define P4_CAMERA_HEIGHT P4_WIDE_HEIGHT
#define P4_CAMERA_FPS 30
#endif
#define PANEL_WIDTH 480
#define PANEL_HEIGHT 640

enum {
    PANEL_BACKLIGHT_PERCENT = 70,
    PANEL_VIDEO_X = 18, PANEL_VIDEO_Y = 80, PANEL_VIDEO_W = 360, PANEL_VIDEO_H = 270,
    PANEL_HINT_W = 128, PANEL_HINT_H = 28,
    PANEL_HINT_X = PANEL_VIDEO_X + PANEL_VIDEO_W - PANEL_HINT_W - 8,
    PANEL_HINT_Y = PANEL_VIDEO_Y + PANEL_VIDEO_H - PANEL_HINT_H - 8,
};

/* Keep every sensor row and take the widest centered 4:3 window. */
#define PANEL_CROP_WIDTH(height) ((height) * 4U / 3U)
#define PANEL_CROP_W PANEL_CROP_WIDTH(P4_CAMERA_HEIGHT)
#define PANEL_CROP_X ((P4_CAMERA_WIDTH - PANEL_CROP_W) / 2)

/* This board has a rev. 3 P4 with ISP crop. Older P4s crop at PPA input. */
#if CONFIG_WT_BSP_BOARD_WT9932P4C61_TINY && !CONFIG_WT_FACTORY_P4_UVC
#define PANEL_ISP_CROP 1
#define PANEL_BUFFER_WIDTH(width, height) PANEL_CROP_WIDTH(height)
#else
#define PANEL_ISP_CROP 0
#define PANEL_BUFFER_WIDTH(width, height) (width)
#endif
#define PANEL_CAPTURE_W PANEL_BUFFER_WIDTH(P4_CAMERA_WIDTH, P4_CAMERA_HEIGHT)
#define PANEL_CAPTURE_H P4_CAMERA_HEIGHT
#define PANEL_CAPTURE_CROP_X ((PANEL_CAPTURE_W - PANEL_CROP_W) / 2)
#define PANEL_PREVIEW_SCALE_16 (PANEL_VIDEO_W * 16 / PANEL_CROP_W)
/* The CSI slots and the encoder's exchange buffer rotate through the same pool. */
#define PANEL_MAX_CAPTURE_BYTES (PANEL_BUFFER_WIDTH(P4_WIDE_WIDTH, P4_WIDE_HEIGHT) * P4_WIDE_HEIGHT * 2U)
