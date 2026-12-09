/**
 * @file factory.h
 * @brief S31 diagnostic state and the read-only CDC interface.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "factory_io.h"
#include "factory_video.h"
#include "wt_bsp_dvp.h"

#define RECORD_DIR FACTORY_SD_ROOT "/recordings"
#define RECORD_NAME_SIZE 24

typedef struct {
    bool usb;
    bool paused;
    bool camera_ok;
    bool sd_ok;
    uint32_t recorded_frames;
    uint32_t completed_segments;
    char filename[RECORD_NAME_SIZE];
} factory_status_t;

/** @brief Get a coherent copy of the last published diagnostic state. */
factory_status_t factory_status_read(void);

/** @brief Latch an SD read error from the CDC task for the indicator and recorder. */
void factory_storage_fault(void);

/** @brief Start the CDC command worker on CPU1, independent of the camera.
 * @return ESP_OK or ESP_ERR_NO_MEM.
 */
esp_err_t factory_console_start(void);

/** @brief Parse a completed recording basename or, when allowed, its partial form.
 * @param name Directory entry to validate.
 * @param partial Accept the .part suffix when reserving recording numbers.
 * @return Recording number 1..999999, or zero for any other name.
 */
unsigned factory_record_number(const char *name, bool partial);

/** @brief Open and start the selected DVP sensor on the calling pinned task.
 * @param dvp Borrowed BSP handle; the caller closes it on failure or teardown.
 * @return ESP_OK or the probe/configuration error.
 */
esp_err_t factory_camera_start(wt_bsp_dvp_t dvp);

#if CONFIG_WT_FACTORY_SENSOR_OV3660
/** Static 20 MHz VGA UYVY sensor mode for the BSP DVP interface. */
extern const wt_bsp_dvp_sensor_t factory_ov3660_vga;
#endif

#if CONFIG_WT_FACTORY_ENABLE_SD_RECORDING
/** @brief Append a complete JPEG, opening or rotating a segment as required.
 * @param jpeg Frame borrowed until return.
 * @param[in,out] status Capture-task counters and current basename.
 * @return ESP_OK or an SD/muxing error. Failed files keep their partial suffix.
 */
esp_err_t factory_record_append(const factory_jpeg_t *jpeg, factory_status_t *status);

/** @brief Finalize and close an open AVI before entering pause or USB mode.
 * @param[in,out] status Capture-task counters and current basename.
 * @return ESP_OK if idle or finalized, otherwise an SD/muxing error.
 */
esp_err_t factory_record_finish(factory_status_t *status);
#endif
