/** @file panel_photo_view.h
 *  @brief Decode a bounded RGB565 texture for the pannable photo viewer.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include "esp_err.h"

#define PANEL_PHOTO_WIDTH 480
#define PANEL_PHOTO_HEIGHT 640
#define PANEL_PHOTO_MAX_ZOOM 3

typedef struct {
    uint16_t *pixels;
    unsigned width, height; /**< Decoded texture dimensions, including EXIF orientation. */
    unsigned original_width, original_height; /**< In display orientation, before fitting. */
} panel_photo_t;

bool panel_photo_supported(const char *name);
/** On success the caller owns photo->pixels and releases it with free(). */
esp_err_t panel_photo_load(const char *path, const atomic_bool *cancel, panel_photo_t *photo);
