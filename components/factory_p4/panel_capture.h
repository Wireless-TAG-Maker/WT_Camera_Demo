/** @file panel_capture.h
 *  @brief Still photos, video and interval capture from the P4 viewfinder.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    PANEL_CAPTURE_IDLE, PANEL_CAPTURE_PHOTO, PANEL_CAPTURE_STARTING, PANEL_CAPTURE_RECORDING, PANEL_CAPTURE_STOPPING
} panel_capture_state_t;

typedef struct {
    panel_capture_state_t state;
    uint32_t accepted_frames; /* CSI buffers handed to the encoder. */
    uint32_t frames;          /* Complete JPEGs written across all segments. */
    esp_err_t error;
    char filename[13]; /* Last successfully published file of this operation. */
    /* Movie times use the same monotonic clock as the viewfinder. The first
       accepted camera frame establishes the origin and the sampling grid. */
    int64_t started_us;
    int64_t last_sample_us;
    int64_t next_sample_us;
    int64_t stopped_us;
    bool limit_reached;
} panel_capture_status_t;

/* The UI/CSI owner calls these functions. The worker encodes and writes to SD. */
esp_err_t panel_capture_photo(void);
/* Video uses interval_s=0. Time-lapse intervals are 1, 2, 5 or 10 seconds.
   A zero limit_s leaves the movie running until stopped. */
esp_err_t panel_capture_start_movie(bool timelapse, uint32_t interval_s, uint32_t limit_s);
/* Service the recording deadline even when no CSI frame is available. */
void panel_capture_poll(void);
void panel_capture_stop(void);
void panel_capture_camera_lost(void);
/* Call after display composition, before QBUF. On sampling, the worker takes
   this dequeued buffer and returns an equally sized replacement in its slot. */
void panel_capture_frame(void **csi_pixels);
panel_capture_status_t panel_capture_status(void);
