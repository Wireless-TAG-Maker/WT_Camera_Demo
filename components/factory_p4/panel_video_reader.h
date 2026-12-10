/** @file panel_video_reader.h
 *  @brief Read and decode the indexed MJPEG AVIs saved by the factory camera.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#define PANEL_VIDEO_FRAME_WIDTH 480
#define PANEL_VIDEO_FRAME_HEIGHT 640

typedef struct panel_video_reader panel_video_reader_t;
typedef struct {
    uint32_t frames, frame_us;  /* Frame count and playback interval from the finalized AVI. */
    unsigned width, height;    /* Encoded landscape dimensions. */
} panel_video_info_t;

/* The worker owns the reader, including its SD stream and hardware decoder. */
esp_err_t panel_video_reader_open(const char *path, panel_video_reader_t **out, panel_video_info_t *info);
/* Decode a zero-based frame into caller-owned, 128-byte aligned PSRAM.
   The result fills the 480 x 640 RGB565 display in the camera's clockwise orientation. */
esp_err_t panel_video_reader_frame(panel_video_reader_t *reader, uint32_t index, uint16_t *pixels);
void panel_video_reader_close(panel_video_reader_t *reader);
