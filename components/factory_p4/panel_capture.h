/** @file panel_capture.h
 *  @brief Still photos and fixed-rate time-lapse movies from the P4 viewfinder.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef enum {
    PANEL_CAPTURE_IDLE, PANEL_CAPTURE_PHOTO, PANEL_CAPTURE_RECORDING, PANEL_CAPTURE_STOPPING
} panel_capture_state_t;

typedef struct {
    panel_capture_state_t state;
    uint32_t frames;
    esp_err_t error;
    char filename[13]; /* Last successfully published file of this operation. */
    /* Monotonic esp_timer timestamps for the current time-lapse. The sample
       bounds stay zero until CSI hands over the first frame. */
    int64_t started_us;
    int64_t last_sample_us;
    int64_t next_sample_us;
} panel_capture_status_t;

/* The UI/CSI owner calls these functions. The worker encodes and writes to SD. */
esp_err_t panel_capture_photo(void);
esp_err_t panel_capture_start(void);
void panel_capture_stop(void);
void panel_capture_camera_lost(void);
/* Call after display composition, before QBUF. On sampling, the worker takes
   this dequeued buffer and returns an equally sized replacement in its slot. */
void panel_capture_frame(void **csi_pixels);
panel_capture_status_t panel_capture_status(void);
