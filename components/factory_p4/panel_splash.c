/**
 * @file panel_splash.c
 * @brief Animate the transparent Wireless-Tag boot artwork on the ST7102.
 */
#include "panel_splash.h"

#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "panel_geometry.h"
#include "panel_language.h"

extern const uint8_t logo_en_start[] asm("_binary_splash_en_bgra_start");
extern const uint8_t logo_en_end[] asm("_binary_splash_en_bgra_end");
extern const uint8_t logo_zh_start[] asm("_binary_splash_zh_bgra_start");
extern const uint8_t logo_zh_end[] asm("_binary_splash_zh_bgra_end");

enum {
    LOGO_WIDTH = 297,
    LOGO_X = (PANEL_WIDTH - LOGO_WIDTH) / 2,
    PANEL_BPP = 3,
    HOLD_US = 1000000,
    DIM_US = 400000,
    FADE_US = 650000,
    FULL_LEVEL = 256,
    DIM_LEVEL = 210,
};

static const char *TAG = "panel_splash";

typedef struct {
    const uint8_t *start, *end;
    unsigned height;
} logo_t;

static const logo_t s_chinese = {logo_zh_start, logo_zh_end, 60};
static const logo_t s_english = {logo_en_start, logo_en_end, 39};
static const logo_t *selected_logo(void)
{
    return panel_language_english() ? &s_english : &s_chinese;
}

/* Static storage also outlives any last ISR already dispatched during handover. */
static StaticSemaphore_t s_frame_storage;
static SemaphoreHandle_t s_frame;

static bool IRAM_ATTR on_frame(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
    (void)panel;
    (void)event;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_frame, &woken);
    return woken == pdTRUE;
}

static bool wait_next_frame(void)
{
    xSemaphoreTake(s_frame, 0);
    return xSemaphoreTake(s_frame, pdMS_TO_TICKS(100)) == pdTRUE;
}

static void release_frame_callback(esp_lcd_panel_handle_t panel)
{
    const esp_lcd_dpi_panel_event_callbacks_t callbacks = {0};
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL));
}

/* Smoothstep, with the result in [0,256]. */
static unsigned eased_level(unsigned elapsed, unsigned duration)
{
    if (elapsed >= duration) return FULL_LEVEL;
    unsigned t = elapsed * FULL_LEVEL / duration;
    return (t * t * (3 * FULL_LEVEL - 2 * t) + 32768) >> 16;
}

static void render_logo(const logo_t *logo, uint8_t *dst, size_t stride, unsigned brightness, unsigned opacity)
{
    const uint8_t *src = logo->start;
    for (unsigned y = 0; y < logo->height; ++y) {
        uint8_t *out = dst + y * stride;
        for (unsigned x = 0; x < LOGO_WIDTH; ++x, src += 4) {
            unsigned alpha = (src[3] * opacity + 128) >> 8;
            for (unsigned ch = 0; ch < PANEL_BPP; ++ch) {
                unsigned color = (src[ch] * brightness + 128) >> 8;
                *out++ = 255 - ((255 - color) * alpha + 127) / 255;
            }
        }
    }
}

int64_t panel_splash_begin(wt_bsp_dsi_t dsi)
{
    const logo_t *logo = selected_logo();
    const unsigned y = (PANEL_HEIGHT - logo->height) / 2;
    wt_bsp_dsi_info_t info;
    esp_lcd_panel_handle_t panel = wt_bsp_dsi_get_panel(dsi);
    if (!panel || wt_bsp_dsi_get_info(dsi, &info) != ESP_OK || info.width != PANEL_WIDTH ||
        info.height != PANEL_HEIGHT || info.bytes_per_pixel != PANEL_BPP ||
        (uintptr_t)logo->end - (uintptr_t)logo->start != LOGO_WIDTH * logo->height * 4) {
        ESP_LOGW(TAG, "Unsupported panel or boot artwork");
        return 0;
    }

    void *buffer = NULL;
    esp_err_t err = esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &buffer);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Get initial framebuffer: %s", esp_err_to_name(err));
        return 0;
    }
    const size_t stride = PANEL_WIDTH * PANEL_BPP;
    const size_t frame_bytes = stride * PANEL_HEIGHT;
    memset(buffer, 255, frame_bytes);
    render_logo(logo, (uint8_t *)buffer + y * stride + LOGO_X * PANEL_BPP, stride, FULL_LEVEL, FULL_LEVEL);
    err = wt_bsp_dsi_draw_bitmap(dsi, 0, 0, PANEL_WIDTH, PANEL_HEIGHT, buffer, frame_bytes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Present boot artwork: %s", esp_err_to_name(err));
        return 0;
    }

    s_frame = xSemaphoreCreateBinaryStatic(&s_frame_storage);
    const esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_frame_buf_complete = on_frame};
    err = esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Register boot frame sync: %s", esp_err_to_name(err));
        return 0;
    }
    /* Illuminate only after an entire prepared frame has reached the panel. */
    if (!wait_next_frame() || !wait_next_frame()) err = ESP_ERR_TIMEOUT;
    if (err == ESP_OK) err = wt_bsp_dsi_set_brightness(dsi, PANEL_BACKLIGHT_PERCENT);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Show first boot frame: %s", esp_err_to_name(err));
        release_frame_callback(panel);
        return 0;
    }
    return esp_timer_get_time();
}

void panel_splash_finish(wt_bsp_dsi_t dsi, int64_t started_us)
{
    if (!started_us) return;
    int64_t remaining;
    while ((remaining = started_us + HOLD_US - esp_timer_get_time()) > 0) {
        vTaskDelay(pdMS_TO_TICKS(remaining / 1000) + 1);
    }

    /* Prepare only the logo off-screen. The CPU draw path copies it at the
       start of a refresh, well before DMA reaches the middle of framebuffer 0. */
    const logo_t *logo = selected_logo();
    const unsigned y = (PANEL_HEIGHT - logo->height) / 2;
    const size_t bytes = LOGO_WIDTH * logo->height * PANEL_BPP;
    uint8_t *patch = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_err_t err = patch ? ESP_OK : ESP_ERR_NO_MEM;
    int64_t animation_start = esp_timer_get_time();
    while (err == ESP_OK) {
        unsigned elapsed = esp_timer_get_time() - animation_start;
        unsigned brightness = DIM_LEVEL;
        unsigned opacity = FULL_LEVEL;
        if (elapsed < DIM_US) {
            brightness = FULL_LEVEL - ((FULL_LEVEL - DIM_LEVEL) * eased_level(elapsed, DIM_US) + 128) / FULL_LEVEL;
        } else {
            opacity -= eased_level(elapsed - DIM_US, FADE_US);
        }
        render_logo(logo, patch, LOGO_WIDTH * PANEL_BPP, brightness, opacity);
        if (!wait_next_frame()) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        err = wt_bsp_dsi_draw_bitmap(dsi, LOGO_X, y, LOGO_X + LOGO_WIDTH, y + logo->height, patch, bytes);
        if (elapsed >= DIM_US + FADE_US) {
            if (err == ESP_OK && !wait_next_frame()) err = ESP_ERR_TIMEOUT;
            break;
        }
    }
    heap_caps_free(patch);
    release_frame_callback(wt_bsp_dsi_get_panel(dsi));
    if (err != ESP_OK) ESP_LOGW(TAG, "End boot transition early: %s", esp_err_to_name(err));
}
