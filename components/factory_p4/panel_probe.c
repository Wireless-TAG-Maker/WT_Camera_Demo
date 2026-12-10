/**
 * @file panel_probe.c
 * @brief Bound the ST7102 ID read on an empty or unresponsive DSI connector.
 */
#include "panel_ui.h"
#include "panel_geometry.h"

#include "esp_lcd_panel_io.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/mipi_dsi_host_ll.h"
#include "hal/mipi_dsi_types.h"

#define READ_DISPLAY_ID 0x04
#define DISPLAY_ID_BYTES 3

/* Only the BSP panel constructor on the startup task reads this DCS register.
   The 6.1 DBI HAL otherwise waits forever for a reply on an empty connector. */
static bool s_opening;
esp_err_t __real_esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t io, int cmd, void *data, size_t size);
esp_err_t __wrap_esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t io, int cmd, void *data, size_t size);

static esp_err_t short_packet(dsi_host_dev_t *host, mipi_dsi_data_type_t type, uint8_t value,
                              int64_t deadline)
{
    while (mipi_dsi_host_ll_gen_is_cmd_fifo_full(host)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    mipi_dsi_host_ll_gen_set_packet_header(host, 0, type, 0, value);
    return ESP_OK;
}

esp_err_t __wrap_esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t io, int cmd, void *data, size_t size)
{
    if (!s_opening || cmd != READ_DISPLAY_ID || size != DISPLAY_ID_BYTES || !data) {
        return __real_esp_lcd_panel_io_rx_param(io, cmd, data, size);
    }
    dsi_host_dev_t *host = MIPI_DSI_LL_GET_HOST(0);
    int64_t deadline = esp_timer_get_time() + 200000;
    esp_err_t err = short_packet(host, MIPI_DSI_DT_SET_MAXIMUM_RETURN_PKT, size, deadline);
    if (err != ESP_OK) {
        return err;
    }
    mipi_dsi_host_ll_enable_video_mode(host, false);
    mipi_dsi_host_ll_enable_bta(host, true);
    mipi_dsi_host_ll_gen_set_rx_vcid(host, 0);
    err = short_packet(host, MIPI_DSI_DT_DCS_READ_0, cmd, deadline);
    if (err != ESP_OK) {
        return err;
    }
    while (mipi_dsi_host_ll_gen_is_read_cmd_busy(host) || mipi_dsi_host_ll_gen_is_read_fifo_empty(host)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    /* A three-byte DCS response occupies one 32-bit FIFO word, least-significant byte first. */
    uint32_t word = mipi_dsi_host_ll_gen_read_payload_fifo(host);
    uint8_t *id = data;
    for (size_t i = 0; i < size; ++i) {
        id[i] = (uint8_t)(word >> (8 * i));
    }
    return ESP_OK;
}

esp_err_t factory_panel_open(wt_bsp_dsi_t dsi)
{
    s_opening = true;
#if CONFIG_WT_FACTORY_P4_UVC
    esp_err_t err = wt_bsp_dsi_open(dsi);
#else
    const wt_bsp_dsi_open_options_t options = {
        .num_frame_buffers = 3,
#if PANEL_PREVIEW_SELECTABLE
        .pixel_clock_source = MIPI_DSI_DPI_CLK_SRC_PLL_F160M,
#if PANEL_ISP_CROP
        /* 71.4 Hz leaves headroom for the cropped 60 FPS CSI stream. */
        .pixel_clock_mhz = 160.0f / 5.0f,
#else
        /* 59.5 Hz leaves more PSRAM bandwidth for v1's full-width CSI stream. */
        .pixel_clock_mhz = 160.0f / 6.0f,
#endif
#endif
    };
    esp_err_t err = wt_bsp_dsi_open_with_options(dsi, &options);
#endif
    s_opening = false;
    return err;
}
