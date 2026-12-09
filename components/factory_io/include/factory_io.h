/**
 * @file factory_io.h
 * @brief Shared factory operations on BSP-owned peripherals.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "wt_bsp_button.h"
#include "wt_bsp_rgb.h"
#include "wt_bsp_sdmmc.h"

#define FACTORY_SD_ROOT "/sdcard"

typedef struct {
    uint64_t total_bytes;
    uint64_t free_bytes;
} factory_disk_t;

/** @brief Mount the factory volume without formatting and query its size.
 * @param[out] disk Receives the capacity on success.
 * @return ESP_OK or the BSP/FatFs error. BSP owns the mount for the firmware lifetime.
 */
esp_err_t factory_disk_mount(factory_disk_t *disk);

/** @brief Query space on the already mounted volume.
 * @param[out] disk Receives the current FAT volume capacity and available space.
 * @return ESP_OK or a FatFs error.
 */
esp_err_t factory_disk_info(factory_disk_t *disk);

/** @brief Format a byte count in decimal GB, rounded to one fractional digit. */
void factory_format_gb(char *text, size_t size, uint64_t bytes);

/** @brief Set and latch one logical RGB color on the board's first LED.
 * @param color RGB intensities. Call from the task owning the indicator.
 * @return ESP_OK or the BSP error.
 */
esp_err_t factory_led_set(wt_bsp_rgb_color_t color);
