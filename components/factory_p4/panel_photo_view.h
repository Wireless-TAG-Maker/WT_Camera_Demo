/** @file panel_photo_view.h
 *  @brief Decode an SD photo into a screen-sized RGB565 image in a worker task.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include "esp_err.h"

#define PANEL_PHOTO_WIDTH 480
#define PANEL_PHOTO_HEIGHT 504

typedef struct {
    uint16_t *pixels;
    unsigned width, height;
} panel_photo_t;

bool panel_photo_supported(const char *name);
/** On success the caller owns photo->pixels and releases it with free(). */
esp_err_t panel_photo_load(const char *path, const atomic_bool *cancel, panel_photo_t *photo);
