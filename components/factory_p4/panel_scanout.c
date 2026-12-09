/**
 * @file panel_scanout.c
 * @brief Compose CSI with the dashboard off-screen and swap at DPI DMA frame boundaries.
 */
#include "panel_scanout.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/param.h>
#include "driver/ppa.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_check.h"
#include "esp_lcd_mipi_dsi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define BPP 3
#define FRAME_BYTES (PANEL_WIDTH * PANEL_HEIGHT * BPP)
#define NUM_BUFFERS 3
#define SOURCE_ROW_STEP 2

enum {
    STAGE_W = 540, STAGE_H = 405,
    STAGE_SCALE_16 = STAGE_W * 16 / PANEL_CROP_W,
    ROTATED_SCALE_16 = 19,
    STAGE_ALIGNMENT = 128,
    STAGE_BYTES = (STAGE_W * STAGE_H * 2 + STAGE_ALIGNMENT - 1) & ~(STAGE_ALIGNMENT - 1),
};

_Static_assert(PANEL_CAPTURE_H % SOURCE_ROW_STEP == 0, "Whole source row groups required");
_Static_assert(PANEL_CAPTURE_CROP_X + PANEL_CROP_W <= PANEL_CAPTURE_W, "Crop must fit the CSI frame");
_Static_assert(PANEL_CROP_W * PANEL_PREVIEW_SCALE_16 == PANEL_VIDEO_W * 16 &&
               PANEL_CAPTURE_H * PANEL_PREVIEW_SCALE_16 == PANEL_VIDEO_H * 16, "Viewfinder must be filled");
_Static_assert(PANEL_CROP_W * STAGE_SCALE_16 == STAGE_W * 16 &&
               PANEL_CAPTURE_H * STAGE_SCALE_16 == STAGE_H * 16, "Crop must fill the intermediate buffer");
_Static_assert(STAGE_H * ROTATED_SCALE_16 / 16 == PANEL_WIDTH &&
               (STAGE_W / 2) * ROTATED_SCALE_16 / 16 * 2 == PANEL_HEIGHT, "Rotated halves must fill the LCD");
_Static_assert(PANEL_HINT_X >= PANEL_VIDEO_X && PANEL_HINT_Y >= PANEL_VIDEO_Y &&
               PANEL_HINT_X + PANEL_HINT_W <= PANEL_VIDEO_X + PANEL_VIDEO_W &&
               PANEL_HINT_Y + PANEL_HINT_H <= PANEL_VIDEO_Y + PANEL_VIDEO_H, "Button must fit the viewfinder");
_Static_assert(PANEL_BACK_X >= 0 && PANEL_BACK_Y >= 0 &&
               PANEL_BACK_X + PANEL_BACK_SIZE < PANEL_CAPTURE_INFO_X &&
               PANEL_CAPTURE_INFO_X + PANEL_CAPTURE_INFO_W <= PANEL_WIDTH &&
               PANEL_MODES_X >= 0 && PANEL_MODES_X + PANEL_MODES_W <= PANEL_WIDTH &&
               PANEL_MODES_Y + PANEL_MODES_H < PANEL_SHUTTER_Y &&
               PANEL_SHUTTER_Y + PANEL_SHUTTER_SIZE <= PANEL_HEIGHT, "Capture controls must fit the LCD");

typedef struct {
    int x1, y1, x2, y2; /* Ending coordinates are exclusive. */
} rect_t;

typedef struct {
    uint8_t *pixels;
    rect_t dirty;
    panel_scanout_view_t view;
    bool video_pending;
    uint32_t submitted_at;
} scan_buffer_t;

static const char *TAG = "panel_scanout";
static const rect_t s_full_area = {0, 0, PANEL_WIDTH, PANEL_HEIGHT};
static const rect_t s_clean = {PANEL_WIDTH, PANEL_HEIGHT, 0, 0};
static EXT_RAM_BSS_ATTR uint8_t s_canvas[FRAME_BYTES] __attribute__((aligned(64)));
static EXT_RAM_BSS_ATTR uint8_t s_stage[STAGE_BYTES] __attribute__((aligned(STAGE_ALIGNMENT)));
static wt_bsp_dsi_t s_dsi;
static ppa_client_handle_t s_srm;
static scan_buffer_t s_buffers[NUM_BUFFERS];
static unsigned s_front;
static uint32_t s_completed;
static atomic_uint s_dma_frames;
static StaticSemaphore_t s_event_storage;
static SemaphoreHandle_t s_event;

static bool IRAM_ATTR on_frame_complete(esp_lcd_panel_handle_t panel,
                                        esp_lcd_dpi_panel_event_data_t *event, void *ctx)
{
    (void)panel;
    (void)event;
    (void)ctx;
    atomic_fetch_add_explicit(&s_dma_frames, 1, memory_order_relaxed);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_event, &woken);
    return woken == pdTRUE;
}

esp_err_t panel_scanout_start(wt_bsp_dsi_t dsi)
{
    ESP_RETURN_ON_FALSE(!s_dsi, ESP_ERR_INVALID_STATE, TAG, "Already initialized");
    esp_lcd_panel_handle_t panel = wt_bsp_dsi_get_panel(dsi);
    void *buffers[NUM_BUFFERS];
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(panel, NUM_BUFFERS,
                                                           &buffers[0], &buffers[1], &buffers[2]),
                        TAG, "Get DPI frame buffers");
    const ppa_client_config_t client = {
        .oper_type = PPA_OPERATION_SRM,
        .data_burst_length = PPA_DATA_BURST_LENGTH_128,
    };
    ESP_RETURN_ON_ERROR(ppa_register_client(&client, &s_srm), TAG, "Register preview accelerator");
    s_event = xSemaphoreCreateBinaryStatic(&s_event_storage);
    const esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_frame_buf_complete = on_frame_complete};
    esp_err_t err = esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL);
    if (err != ESP_OK) {
        vSemaphoreDelete(s_event);
        ppa_unregister_client(s_srm);
        return err;
    }
    for (unsigned i = 0; i < NUM_BUFFERS; ++i) {
        s_buffers[i].pixels = buffers[i];
        s_buffers[i].dirty = s_full_area;
    }
    s_dsi = dsi;
    return ESP_OK;
}

void panel_scanout_patch(int x, int y, int w, int h, const uint8_t *bgr)
{
    if (!bgr || x < 0 || y < 0 || w <= 0 || h <= 0 || w > PANEL_WIDTH - x || h > PANEL_HEIGHT - y) {
        return;
    }
    for (int row = 0; row < h; ++row) {
        memcpy(s_canvas + ((y + row) * PANEL_WIDTH + x) * BPP, bgr + row * w * BPP, w * BPP);
    }
    for (unsigned i = 0; i < NUM_BUFFERS; ++i) {
        rect_t *r = &s_buffers[i].dirty;
        r->x1 = MIN(r->x1, x);
        r->y1 = MIN(r->y1, y);
        r->x2 = MAX(r->x2, x + w);
        r->y2 = MAX(r->y2, y + h);
    }
}

static esp_err_t scale_camera_crop(const void *src, ppa_out_pic_blk_config_t out, unsigned scale_16)
{
    const float scale = scale_16 / 16.0f;
    /* Each DMA row spans two captured rows. Read one row of each pair across the
       full sensor height, then compensate in scale_y to preserve the aspect ratio. */
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = src,
            .pic_w = PANEL_CAPTURE_W * SOURCE_ROW_STEP, .pic_h = PANEL_CAPTURE_H / SOURCE_ROW_STEP,
            .block_offset_x = PANEL_CAPTURE_CROP_X, .block_w = PANEL_CROP_W,
            .block_h = PANEL_CAPTURE_H / SOURCE_ROW_STEP,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = out,
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = scale, .scale_y = scale * SOURCE_ROW_STEP,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    return ppa_do_scale_rotate_mirror(s_srm, &op);
}

/* Composite only the opaque LVGL controls after the blocking PPA operation, keeping
   the surrounding pixels and rounded corners live. LCD submission writes them back. */
static void overlay_controls(uint8_t *dst, int x, int y, int w, int h, int radius)
{
    for (int row = 0; row < h; ++row) {
        int edge = MIN(row, h - 1 - row);
        int inset = 0;
        if (edge < radius) {
            const int diameter = radius * 2;
            const int dy = diameter - 1 - 2 * edge;
            int dx = diameter - 1;
            while (dx * dx + dy * dy > diameter * diameter) {
                ++inset;
                dx -= 2;
            }
        }
        size_t start = ((y + row) * PANEL_WIDTH + x + inset) * BPP;
        memcpy(dst + start, s_canvas + start, (w - 2 * inset) * BPP);
    }
}

static esp_err_t draw_window(const void *src, uint8_t *dst)
{
    const ppa_out_pic_blk_config_t out = {
        .buffer = dst, .buffer_size = FRAME_BYTES, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
        .block_offset_x = PANEL_VIDEO_X, .block_offset_y = PANEL_VIDEO_Y, .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
    };
    ESP_RETURN_ON_ERROR(scale_camera_crop(src, out, PANEL_PREVIEW_SCALE_16), TAG, "Scale viewfinder");
    overlay_controls(dst, PANEL_HINT_X, PANEL_HINT_Y, PANEL_HINT_W, PANEL_HINT_H, PANEL_HINT_RADIUS);
    return ESP_OK;
}

static esp_err_t draw_fullscreen(const void *src, uint8_t *dst)
{
    const ppa_out_pic_blk_config_t stage = {
        .buffer = s_stage, .buffer_size = sizeof(s_stage), .pic_w = STAGE_W, .pic_h = STAGE_H,
        .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
    };
    ESP_RETURN_ON_ERROR(scale_camera_crop(src, stage, STAGE_SCALE_16), TAG, "Scale fullscreen source");

    /* PPA truncates each scaled block. At 19/16 each 270x405 half rotates into
       exactly 480x320, whereas rotating the entire 540x405 would require 641 rows. */
    ppa_srm_oper_config_t rotate = {
        .in = {
            .buffer = s_stage, .pic_w = STAGE_W, .pic_h = STAGE_H, .block_w = STAGE_W / 2, .block_h = STAGE_H,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = dst, .buffer_size = FRAME_BYTES, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_270,
        .scale_x = ROTATED_SCALE_16 / 16.0f, .scale_y = ROTATED_SCALE_16 / 16.0f,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    for (unsigned half = 0; half < 2; ++half) {
        rotate.in.block_offset_x = half * (STAGE_W / 2);
        rotate.out.block_offset_y = half * (PANEL_HEIGHT / 2);
        ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(s_srm, &rotate), TAG, "Rotate fullscreen half");
    }
    overlay_controls(dst, PANEL_BACK_X, PANEL_BACK_Y, PANEL_BACK_SIZE, PANEL_BACK_SIZE, PANEL_BACK_SIZE / 2);
    overlay_controls(dst, PANEL_CAPTURE_INFO_X, PANEL_CAPTURE_INFO_Y,
                     PANEL_CAPTURE_INFO_W, PANEL_CAPTURE_INFO_H, PANEL_CAPTURE_INFO_H / 2);
    overlay_controls(dst, PANEL_MODES_X, PANEL_MODES_Y, PANEL_MODES_W, PANEL_MODES_H, PANEL_MODES_H / 2);
    overlay_controls(dst, PANEL_SHUTTER_X, PANEL_SHUTTER_Y, PANEL_SHUTTER_SIZE, PANEL_SHUTTER_SIZE, PANEL_SHUTTER_SIZE / 2);
    return ESP_OK;
}

static esp_err_t restore_ui(scan_buffer_t *buffer, panel_scanout_view_t view)
{
    rect_t r = buffer->dirty;
    /* Restore the previous video and all margins when this buffer changes views. */
    if (buffer->view != view) {
        r = s_full_area;
    }
    if (r.x1 >= r.x2) {
        return ESP_OK;
    }
    if (r.x2 - r.x1 == PANEL_WIDTH) {
        size_t start = r.y1 * PANEL_WIDTH * BPP;
        memcpy(buffer->pixels + start, s_canvas + start, (r.y2 - r.y1) * PANEL_WIDTH * BPP);
    } else {
        for (int y = r.y1; y < r.y2; ++y) {
            size_t start = (y * PANEL_WIDTH + r.x1) * BPP;
            memcpy(buffer->pixels + start, s_canvas + start, (r.x2 - r.x1) * BPP);
        }
    }

    /* PPA invalidates entire destination rows rounded to cache-line boundaries.
       Publish modified UI lines first, including pixels adjacent to the video. */
    if (view != PANEL_SCANOUT_UI) {
        return esp_cache_msync(buffer->pixels + r.y1 * PANEL_WIDTH * BPP, (r.y2 - r.y1) * PANEL_WIDTH * BPP,
                               ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    return ESP_OK;
}

static uint32_t collect_completions(void)
{
    uint32_t frame = atomic_load_explicit(&s_dma_frames, memory_order_relaxed);
    for (unsigned i = 0; i < NUM_BUFFERS; ++i) {
        if (s_buffers[i].video_pending && frame - s_buffers[i].submitted_at >= 2) {
            s_buffers[i].video_pending = false;
            ++s_completed;
        }
    }
    return frame;
}

void panel_scanout_counters(uint32_t *completed, uint32_t *scan)
{
    uint32_t frame = collect_completions();
    *completed = s_completed;
    *scan = frame;
}

esp_err_t panel_scanout_present(const void *rgb565, panel_scanout_view_t view)
{
    if (!s_dsi) {
        return ESP_ERR_INVALID_STATE;
    }
    bool video = view == PANEL_SCANOUT_WINDOW || view == PANEL_SCANOUT_FULL;
    if ((unsigned)view > PANEL_SCANOUT_BLACK || (video && !rgb565)) {
        return ESP_ERR_INVALID_ARG;
    }
    scan_buffer_t *front = &s_buffers[s_front];
    if (front->view == view && (view == PANEL_SCANOUT_BLACK ||
        (view == PANEL_SCANOUT_UI && front->dirty.x1 >= front->dirty.x2))) {
        return ESP_OK;
    }

    /* With three buffers, one may be scanning and one waiting for selection. The
       third is free for composition while those two finish. DPI starts on buffer 0. */
    unsigned next = (s_front + 1) % NUM_BUFFERS;
    scan_buffer_t *buffer = &s_buffers[next];
    if (view == PANEL_SCANOUT_BLACK) {
        /* Blank the controls and viewfinder together. The LCD keeps scanning
           this buffer while CSI supplies the full-resolution photo to the encoder. */
        memset(buffer->pixels, 0, FRAME_BYTES);
    } else if (view != PANEL_SCANOUT_FULL) {
        ESP_RETURN_ON_ERROR(restore_ui(buffer, view), TAG, "Restore UI");
    }
    buffer->dirty = s_full_area; /* Retry from the canvas if composition or submission fails. */
    if (view == PANEL_SCANOUT_FULL) {
        ESP_RETURN_ON_ERROR(draw_fullscreen(rgb565, buffer->pixels), TAG, "Compose fullscreen video");
    } else if (view == PANEL_SCANOUT_WINDOW) {
        ESP_RETURN_ON_ERROR(draw_window(rgb565, buffer->pixels), TAG, "Compose viewfinder");
    }
    /* IDF picks the next scan address at DMA EOF, before delivering the callback.
       Preserve every submission until at least one following EOF has selected it. */
    while (collect_completions() == front->submitted_at) {
        if (!xSemaphoreTake(s_event, pdMS_TO_TICKS(100)) && collect_completions() == front->submitted_at) {
            return ESP_ERR_TIMEOUT;
        }
    }
    ESP_RETURN_ON_ERROR(wt_bsp_dsi_draw_bitmap(s_dsi, 0, 0, PANEL_WIDTH, PANEL_HEIGHT, buffer->pixels, FRAME_BYTES),
                        TAG, "Submit scan buffer");
    s_front = next;
    buffer->view = view;
    buffer->dirty = s_clean;
    buffer->video_pending = video;
    buffer->submitted_at = atomic_load_explicit(&s_dma_frames, memory_order_relaxed);
    return ESP_OK;
}
