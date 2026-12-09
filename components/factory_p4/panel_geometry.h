/**
 * @file panel_geometry.h
 * @brief SC2336 sensor, capture-buffer and display geometry for the ST7102.
 */
#pragma once

#include "sdkconfig.h"

#if CONFIG_WT_FACTORY_P4_PREVIEW_720P60 && !CONFIG_WT_FACTORY_P4_UVC
#define P4_CAMERA_WIDTH 1280U
#define P4_CAMERA_HEIGHT 720U
#define P4_CAMERA_FPS 60
#else
#define P4_CAMERA_WIDTH 1920U
#define P4_CAMERA_HEIGHT 1080U
#define P4_CAMERA_FPS 30
#endif
#define PANEL_WIDTH 480
#define PANEL_HEIGHT 640

enum {
    PANEL_VIDEO_X = 18, PANEL_VIDEO_Y = 80, PANEL_VIDEO_W = 360, PANEL_VIDEO_H = 270,
    PANEL_HINT_X = 273, PANEL_HINT_Y = 319, PANEL_HINT_W = 97, PANEL_HINT_H = 27,
    PANEL_HINT_RADIUS = 4,
};

/* Keep every sensor row and take the widest centered 4:3 window. */
#define PANEL_CROP_W (P4_CAMERA_HEIGHT * 4 / 3)
#define PANEL_CROP_X ((P4_CAMERA_WIDTH - PANEL_CROP_W) / 2)

/* This board has a rev. 3 P4 with ISP crop. Older P4s crop at PPA input. */
#if CONFIG_WT_BSP_BOARD_WT9932P4C61_TINY && !CONFIG_WT_FACTORY_P4_UVC
#define PANEL_ISP_CROP 1
#define PANEL_CAPTURE_W PANEL_CROP_W
#else
#define PANEL_ISP_CROP 0
#define PANEL_CAPTURE_W P4_CAMERA_WIDTH
#endif
#define PANEL_CAPTURE_H P4_CAMERA_HEIGHT
#define PANEL_CAPTURE_CROP_X ((PANEL_CAPTURE_W - PANEL_CROP_W) / 2)
#define PANEL_PREVIEW_SCALE_16 (PANEL_VIDEO_W * 16 / PANEL_CROP_W)
