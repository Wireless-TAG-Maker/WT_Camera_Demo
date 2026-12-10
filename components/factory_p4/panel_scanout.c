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
#define HUD_BPP 4
#define FRAME_BYTES (PANEL_WIDTH * PANEL_HEIGHT * BPP)
#define NUM_BUFFERS 3
#define SOURCE_ROW_STEP 2

enum {
    STAGE_W = 540, STAGE_H = 405,
    WIDE_CROP_W = PANEL_CROP_WIDTH(P4_WIDE_HEIGHT),
    FAST_CROP_W = PANEL_CROP_WIDTH(P4_FAST_HEIGHT),
    STAGE_SCALE_16 = STAGE_W * 16 / WIDE_CROP_W,
    ROTATED_SCALE_16 = 19,
    STAGE_ALIGNMENT = 128,
    STAGE_BYTES = (STAGE_W * STAGE_H * 2 + STAGE_ALIGNMENT - 1) & ~(STAGE_ALIGNMENT - 1),
    MIN_CLEAR_ROWS = 16, /* One PPA call is cheaper than splitting tiny gaps between glyphs. */
};

_Static_assert(P4_WIDE_HEIGHT % SOURCE_ROW_STEP == 0 && P4_FAST_HEIGHT % SOURCE_ROW_STEP == 0,
               "Whole source row groups required");
_Static_assert(WIDE_CROP_W <= P4_WIDE_WIDTH && FAST_CROP_W <= P4_FAST_WIDTH, "Crop must fit both sensor modes");
_Static_assert(PANEL_VIDEO_W * 16 % WIDE_CROP_W == 0 && PANEL_VIDEO_W * 16 % FAST_CROP_W == 0 &&
               PANEL_VIDEO_W * 3 == PANEL_VIDEO_H * 4, "Both crops must exactly fill the viewfinder");
_Static_assert(WIDE_CROP_W * STAGE_SCALE_16 == STAGE_W * 16 &&
               P4_WIDE_HEIGHT * STAGE_SCALE_16 == STAGE_H * 16, "Wide crop must fill the intermediate buffer");
_Static_assert(STAGE_H * ROTATED_SCALE_16 / 16 == PANEL_WIDTH &&
               (STAGE_W / 2) * ROTATED_SCALE_16 / 16 * 2 == PANEL_HEIGHT, "Rotated halves must fill the LCD");
_Static_assert(PANEL_HINT_X >= PANEL_VIDEO_X && PANEL_HINT_Y >= PANEL_VIDEO_Y &&
               PANEL_HINT_X + PANEL_HINT_W <= PANEL_VIDEO_X + PANEL_VIDEO_W &&
               PANEL_HINT_Y + PANEL_HINT_H <= PANEL_VIDEO_Y + PANEL_VIDEO_H, "Button must fit the viewfinder");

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
/* LVGL repaints the entire screen on each page switch. Opaque BGR pages and
   the fullscreen BGRA layer can reuse this storage without retaining both. */
static EXT_RAM_BSS_ATTR uint8_t s_canvas[PANEL_WIDTH * PANEL_HEIGHT * HUD_BPP]
    __attribute__((aligned(STAGE_ALIGNMENT)));
static uint16_t s_first_ink[PANEL_HEIGHT]; /* Leftmost nonzero alpha, UINT16_MAX for a clear row. */
static bool s_canvas_is_hud;
static const uint8_t *s_hint_bgra;
#if PANEL_ISP_CROP
static EXT_RAM_BSS_ATTR uint8_t s_stage[STAGE_BYTES] __attribute__((aligned(STAGE_ALIGNMENT)));
#endif
static wt_bsp_dsi_t s_dsi;
static ppa_client_handle_t s_srm, s_blend;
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

esp_err_t panel_scanout_start(wt_bsp_dsi_t dsi, const uint8_t *hint_bgra)
{
    ESP_RETURN_ON_FALSE(!s_dsi, ESP_ERR_INVALID_STATE, TAG, "Already initialized");
    ESP_RETURN_ON_FALSE(hint_bgra, ESP_ERR_INVALID_ARG, TAG, "Missing preview hint");
    esp_lcd_panel_handle_t panel = wt_bsp_dsi_get_panel(dsi);
    void *buffers[NUM_BUFFERS];
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(panel, NUM_BUFFERS,
                                                           &buffers[0], &buffers[1], &buffers[2]),
                        TAG, "Get DPI frame buffers");
    ppa_client_config_t client = {
        .oper_type = PPA_OPERATION_SRM,
        .data_burst_length = PPA_DATA_BURST_LENGTH_128,
    };
    ESP_RETURN_ON_ERROR(ppa_register_client(&client, &s_srm), TAG, "Register preview accelerator");
    client.oper_type = PPA_OPERATION_BLEND;
    esp_err_t err = ppa_register_client(&client, &s_blend);
    if (err != ESP_OK) {
        ppa_unregister_client(s_srm);
        return err;
    }
    s_event = xSemaphoreCreateBinaryStatic(&s_event_storage);
    const esp_lcd_dpi_panel_event_callbacks_t callbacks = {.on_frame_buf_complete = on_frame_complete};
    err = esp_lcd_dpi_panel_register_event_callbacks(panel, &callbacks, NULL);
    if (err != ESP_OK) {
        vSemaphoreDelete(s_event);
        ppa_unregister_client(s_blend);
        ppa_unregister_client(s_srm);
        return err;
    }
    for (unsigned i = 0; i < NUM_BUFFERS; ++i) {
        s_buffers[i].pixels = buffers[i];
        s_buffers[i].dirty = s_full_area;
    }
    s_hint_bgra = hint_bgra;
    s_dsi = dsi;
    return ESP_OK;
}

static void update_hud_row(int y, int x, int end, const uint8_t *row)
{
    int first = s_first_ink[y];
    if (first < x) return;

    /* If the patch overwrote the first visible pixel, also search its right
       neighbor. Otherwise only the newly written pixels can change the answer. */
    int limit = first < end ? PANEL_WIDTH : end;
    for (int col = x; col < limit; ++col) {
        if (row[col * HUD_BPP + 3]) {
            s_first_ink[y] = col;
            return;
        }
    }
    if (first < end) s_first_ink[y] = UINT16_MAX;
}

void panel_scanout_patch(int x, int y, int w, int h, const uint8_t *pixels, size_t stride, bool camera_hud)
{
    const unsigned bpp = camera_hud ? HUD_BPP : BPP;
    if (!pixels || x < 0 || y < 0 || w <= 0 || h <= 0 || w > PANEL_WIDTH - x || h > PANEL_HEIGHT - y ||
        stride < (size_t)w * bpp) {
        return;
    }
    if (camera_hud && !s_canvas_is_hud) memset(s_first_ink, 0xff, sizeof(s_first_ink));
    s_canvas_is_hud = camera_hud;
    for (int row = 0; row < h; ++row) {
        uint8_t *dst = s_canvas + (y + row) * PANEL_WIDTH * bpp;
        memcpy(dst + x * bpp, pixels + row * stride, w * bpp);
        if (camera_hud) update_hud_row(y + row, x, x + w, dst);
    }
    for (unsigned i = 0; i < NUM_BUFFERS; ++i) {
        rect_t *r = &s_buffers[i].dirty;
        r->x1 = MIN(r->x1, x);
        r->y1 = MIN(r->y1, y);
        r->x2 = MAX(r->x2, x + w);
        r->y2 = MAX(r->y2, y + h);
    }
}

static esp_err_t scale_camera_crop(const void *src, ppa_out_pic_blk_config_t out,
                                   unsigned scale_16, unsigned row_step)
{
    const float scale = scale_16 / 16.0f;
    /* Sample evenly across the full sensor height and compensate the row pitch in scale_y. */
    const ppa_srm_oper_config_t op = {
        .in = {
            .buffer = src,
            .pic_w = PANEL_CAPTURE_W * row_step, .pic_h = PANEL_CAPTURE_H / row_step,
            .block_offset_x = PANEL_CAPTURE_CROP_X, .block_w = PANEL_CROP_W,
            .block_h = PANEL_CAPTURE_H / row_step,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = out,
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = scale, .scale_y = scale * row_step,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    return ppa_do_scale_rotate_mirror(s_srm, &op);
}

/* Blend in place over the camera frame that PPA just produced. The dashboard
   strip is already flattened against its placeholder and cannot supply alpha. */
static esp_err_t blend_layer(uint8_t *dst, int x, int y, ppa_in_pic_blk_config_t fg)
{
    const ppa_blend_oper_config_t op = {
        .in_bg = {
            .buffer = dst, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
            .block_offset_x = x, .block_offset_y = y, .block_w = fg.block_w, .block_h = fg.block_h,
            .blend_cm = PPA_BLEND_COLOR_MODE_RGB888,
        },
        .in_fg = fg,
        .out = {
            .buffer = dst, .buffer_size = FRAME_BYTES, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
            .block_offset_x = x, .block_offset_y = y, .blend_cm = PPA_BLEND_COLOR_MODE_RGB888,
        },
        .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .bg_alpha_fix_val = 255,
        .fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    return ppa_do_blend(s_blend, &op);
}

static esp_err_t draw_window(const void *src, uint8_t *dst)
{
    const ppa_out_pic_blk_config_t out = {
        .buffer = dst, .buffer_size = FRAME_BYTES, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
        .block_offset_x = PANEL_VIDEO_X, .block_offset_y = PANEL_VIDEO_Y, .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
    };
#if PANEL_ISP_CROP
    const unsigned row_step = SOURCE_ROW_STEP;
#else
    /* The v1 ISP delivers the full row. Sample 240 or 270 rows for the 270-row window. */
    const unsigned row_step = panel_preview_high_speed() ? 3 : 4;
#endif
    ESP_RETURN_ON_ERROR(scale_camera_crop(src, out, PANEL_PREVIEW_SCALE_16, row_step), TAG, "Scale viewfinder");
    const ppa_in_pic_blk_config_t hint = {
        .buffer = s_hint_bgra, .pic_w = PANEL_HINT_W, .pic_h = PANEL_HINT_H,
        .block_w = PANEL_HINT_W, .block_h = PANEL_HINT_H, .blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888,
    };
    return blend_layer(dst, PANEL_HINT_X, PANEL_HINT_Y, hint);
}

#if PANEL_ISP_CROP
/* The PPA truncates each scaled block. At 11/16, 45 columns yield exactly 30
 * LCD rows and 30 columns yield 20. Both edges and the centre therefore land
 * at their 2/3 coordinates, with less than one pixel of drift inside a strip. */
enum { FULL_ROW_STEP = 3, EDGE_COLS = 30, STRIP_COLS = 45, STRIP_SCALE_16 = 11 };
_Static_assert(FAST_CROP_W == 2 * EDGE_COLS + 20 * STRIP_COLS &&
               PANEL_HEIGHT == 2 * (EDGE_COLS * STRIP_SCALE_16 / 16) + 20 * (STRIP_COLS * STRIP_SCALE_16 / 16) &&
               P4_FAST_HEIGHT == PANEL_WIDTH / 2 * FULL_ROW_STEP, "60 FPS strips must fill the panel");

static esp_err_t draw_fullscreen_fast(const void *src, uint8_t *dst)
{
    /* A three-row input pitch samples 240 lines across the 720-line capture.
       Rotate and double those samples directly into the 480-pixel LCD width. */
    const unsigned capture_w = PANEL_BUFFER_WIDTH(P4_FAST_WIDTH, P4_FAST_HEIGHT);
    ppa_srm_oper_config_t op = {
        .in = {
            .buffer = src, .pic_w = capture_w * FULL_ROW_STEP, .pic_h = P4_FAST_HEIGHT / FULL_ROW_STEP,
            .block_h = P4_FAST_HEIGHT / FULL_ROW_STEP, .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = dst, .buffer_size = FRAME_BYTES, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_270,
        .scale_x = STRIP_SCALE_16 / 16.0f, .scale_y = 2.0f,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    for (unsigned x = 0; x < FAST_CROP_W; x += op.in.block_w) {
        op.in.block_w = (x == 0 || x == FAST_CROP_W - EDGE_COLS) ? EDGE_COLS : STRIP_COLS;
        op.in.block_offset_x = (capture_w - FAST_CROP_W) / 2 + x;
        op.out.block_offset_y = x * 2 / 3;
        ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(s_srm, &op), TAG, "Render fullscreen strip");
    }
    return ESP_OK;
}

static esp_err_t draw_fullscreen(const void *src, uint8_t *dst)
{
    if (panel_preview_high_speed()) return draw_fullscreen_fast(src, dst);
    const ppa_out_pic_blk_config_t stage = {
        .buffer = s_stage, .buffer_size = sizeof(s_stage), .pic_w = STAGE_W, .pic_h = STAGE_H,
        .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
    };
    ESP_RETURN_ON_ERROR(scale_camera_crop(src, stage, STAGE_SCALE_16, SOURCE_ROW_STEP), TAG, "Scale fullscreen source");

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
    return ESP_OK;
}
#else
/* On v1, CSI writes the entire sensor frame to PSRAM. Rotate and scale its
   centred 4:3 crop straight into the LCD buffer to avoid an intermediate frame.
   The PPA truncates each tile and accepts scales in multiples of 1/16. */
typedef struct {
    uint16_t pixels;
    uint8_t scale_16;
} scaled_span_t;

static esp_err_t draw_fullscreen(const void *src, uint8_t *dst)
{
    /* Each list spans the full source axis. Source columns become 640 LCD
       rows; sampled source rows become 480 LCD columns in reverse order. */
    static const scaled_span_t fast_cols[] = {
        {32, 10}, {128, 11}, {64, 10}, {128, 11}, {64, 10}, {128, 11},
        {64, 10}, {128, 11}, {64, 10}, {128, 11}, {32, 10},
    };
    static const scaled_span_t wide_cols[] = {
        {32, 8}, {432, 7}, {48, 8}, {416, 7}, {48, 8}, {432, 7}, {32, 8},
    };
    static const scaled_span_t fast_rows[] = {{120, 64}};
    static const scaled_span_t wide_rows[] = {{48, 35}, {120, 36}, {48, 35}};
    const bool fast = panel_preview_high_speed();
    const unsigned row_step = fast ? 6 : 5;
    const scaled_span_t *cols = fast ? fast_cols : wide_cols;
    const scaled_span_t *rows = fast ? fast_rows : wide_rows;
    const size_t num_cols = fast ? sizeof(fast_cols) / sizeof(*cols) : sizeof(wide_cols) / sizeof(*cols);
    const size_t num_rows = fast ? sizeof(fast_rows) / sizeof(*rows) : sizeof(wide_rows) / sizeof(*rows);
    ppa_srm_oper_config_t op = {
        .in = {
            .buffer = src, .pic_w = PANEL_CAPTURE_W * row_step, .pic_h = PANEL_CAPTURE_H / row_step,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = dst, .buffer_size = FRAME_BYTES, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_270,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    unsigned right = PANEL_WIDTH;
    for (size_t y = 0; y < num_rows; ++y) {
        right -= rows[y].pixels * rows[y].scale_16 / 16;
        op.in.block_h = rows[y].pixels;
        op.scale_y = rows[y].scale_16 / 16.0f;
        op.out.block_offset_x = right;
        op.in.block_offset_x = PANEL_CAPTURE_CROP_X;
        op.out.block_offset_y = 0;
        for (size_t x = 0; x < num_cols; ++x) {
            op.in.block_w = cols[x].pixels;
            op.scale_x = cols[x].scale_16 / 16.0f;
            ESP_RETURN_ON_ERROR(ppa_do_scale_rotate_mirror(s_srm, &op), TAG, "Render fullscreen tile");
            op.in.block_offset_x += cols[x].pixels;
            op.out.block_offset_y += cols[x].pixels * cols[x].scale_16 / 16;
        }
        op.in.block_offset_y += rows[y].pixels;
    }
    return ESP_OK;
}
#endif

static esp_err_t blend_hud_rows(uint8_t *dst, int y, int height)
{
    const ppa_in_pic_blk_config_t hud = {
        .buffer = s_canvas, .pic_w = PANEL_WIDTH, .pic_h = PANEL_HEIGHT,
        .block_offset_y = y, .block_w = PANEL_WIDTH, .block_h = height, .blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888,
    };
    return blend_layer(dst, 0, y, hud);
}

static esp_err_t blend_camera_hud(uint8_t *dst)
{
    int start = -1, last = -1;
    for (int y = 0; y < PANEL_HEIGHT; ++y) {
        if (s_first_ink[y] == UINT16_MAX) continue;
        if (start >= 0 && y - last > MIN_CLEAR_ROWS) {
            ESP_RETURN_ON_ERROR(blend_hud_rows(dst, start, last - start + 1), TAG, "Blend HUD band");
            start = -1;
        }
        if (start < 0) start = y;
        last = y;
    }
    return start < 0 ? ESP_OK : blend_hud_rows(dst, start, last - start + 1);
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
        (!video && front->dirty.x1 >= front->dirty.x2))) {
        return ESP_OK;
    }

    /* With three buffers, one may be scanning and one waiting for selection. The
       third is free for composition while those two finish. DPI starts on buffer 0. */
    unsigned next = (s_front + 1) % NUM_BUFFERS;
    scan_buffer_t *buffer = &s_buffers[next];
    if (view == PANEL_SCANOUT_BLACK || view == PANEL_SCANOUT_NO_SIGNAL) {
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
    if (view == PANEL_SCANOUT_FULL || view == PANEL_SCANOUT_NO_SIGNAL) {
        ESP_RETURN_ON_ERROR(blend_camera_hud(buffer->pixels), TAG, "Blend camera controls");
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
