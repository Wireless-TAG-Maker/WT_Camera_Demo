/** @file panel_capture_file.h
 *  @brief Single-worker ownership of one in-progress photo or AVI segment.
 */
#pragma once

#include <stdio.h>
#include "avi_muxer.h"
#include "factory_io.h"

#define PANEL_CAPTURE_DIR FACTORY_SD_ROOT "/DCIM"
#define PANEL_CAPTURE_VIDEO_FPS 30U

typedef enum {
    PANEL_FILE_PHOTO, PANEL_FILE_VIDEO, PANEL_FILE_TIMELAPSE
} panel_capture_file_kind_t;

typedef struct {
    FILE *stream;
    media_avi_muxer_t mux;
    wt_pipeline_processor_t avi;
    char name[13];
    char temp_path[sizeof(PANEL_CAPTURE_DIR) + 13];
    char final_path[sizeof(PANEL_CAPTURE_DIR) + 13];
} panel_capture_file_t;

/* open() reserves a new .TMP. close() optionally publishes it at its final name. */
esp_err_t panel_capture_file_open(panel_capture_file_t *file, panel_capture_file_kind_t kind, size_t jpeg_capacity);
esp_err_t panel_capture_file_write(panel_capture_file_t *file, const uint8_t *jpeg, size_t size, int64_t sampled_us);
bool panel_capture_file_rollover(const panel_capture_file_t *file, size_t next_frame_size);
esp_err_t panel_capture_file_close(panel_capture_file_t *file, bool publish, int64_t end_us);
