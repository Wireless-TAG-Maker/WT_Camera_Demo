/**
 * @file panel_brand.c
 * @brief Official Wireless-Tag logo, stored losslessly as an LVGL ARGB8888 flash image.
 *
 * Source: the logoImg on https://www.wireless-tag.com/p-about.html
 * Original PNG SHA-256: c88f9e5f6945a72f73589ca9fc321278cb54cfc11b2602a05c3e8b7b879fc005
 */
#include "lvgl.h"

extern const uint8_t logo_pixels[218 * 44 * 4] asm("_binary_wireless_tag_bgra_start");

const lv_image_dsc_t panel_brand_logo = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC,
        .cf = LV_COLOR_FORMAT_ARGB8888,
        .w = 218,
        .h = 44,
        .stride = 218 * 4,
    },
    .data_size = sizeof(logo_pixels),
    .data = logo_pixels,
};
