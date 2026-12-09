/**
 * @file factory_io.c
 * @brief Mount the BSP SD volume and drive the factory indicator.
 */
#include "factory_io.h"

#include <inttypes.h>
#include <stdio.h>
#include "esp_vfs_fat.h"
#include "wt_bsp.h"

esp_err_t factory_disk_info(factory_disk_t *disk)
{
    if (disk == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return esp_vfs_fat_info(FACTORY_SD_ROOT, &disk->total_bytes, &disk->free_bytes);
}

esp_err_t factory_disk_mount(factory_disk_t *disk)
{
    if (disk == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    wt_bsp_sdmmc_t sd = wt_bsp_get_handle(WT_BSP_DEVICE_SDMMC);
    esp_err_t err = wt_bsp_sdmmc_mount(sd, FACTORY_SD_ROOT);
    return err == ESP_OK ? factory_disk_info(disk) : err;
}

void factory_format_gb(char *text, size_t size, uint64_t bytes)
{
    const uint64_t bytes_per_tenth_gb = 100000000;
    uint64_t tenths = bytes / bytes_per_tenth_gb;
    if (bytes % bytes_per_tenth_gb >= bytes_per_tenth_gb / 2) {
        ++tenths;
    }
    snprintf(text, size, "%" PRIu64 ".%" PRIu64 " GB", tenths / 10, tenths % 10);
}

esp_err_t factory_led_set(wt_bsp_rgb_color_t color)
{
    wt_bsp_rgb_t rgb = wt_bsp_get_handle(WT_BSP_DEVICE_RGB);
    esp_err_t err = wt_bsp_rgb_set_pixel(rgb, 0, color);
    return err == ESP_OK ? wt_bsp_rgb_refresh(rgb) : err;
}
