/** @file panel_photo_view.c
 *  @brief Decode SD photos into bounded, oriented RGB565 textures for viewing and zooming.
 */
#include "panel_photo_view.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "src/libs/lodepng/lodepng.h"
#include "src/libs/tjpgd/tjpgd.h"

#define MAX_JPEG_PIXELS (16U * 1024 * 1024)
#define MAX_PNG_PIXELS (2U * 1024 * 1024)
#define MAX_PNG_BYTES (4U * 1024 * 1024)

typedef struct {
    FILE *file;
    const atomic_bool *cancel;
    panel_photo_t *photo;
    unsigned src_w, src_h, scaled_w, scaled_h;
    unsigned orientation;
    int origin, step_x, step_y;
} decode_t;

bool panel_photo_supported(const char *name)
{
    const char *ext = strrchr(name, '.');
    return ext && (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg") || !strcasecmp(ext, ".png"));
}

static bool supported_size(unsigned w, unsigned h, unsigned max_pixels)
{
    return w && h && w <= max_pixels / h;
}

static esp_err_t allocate_photo(decode_t *ctx, unsigned w, unsigned h)
{
    const bool transpose = ctx->orientation >= 5;
    const unsigned limit_w = transpose ? PANEL_PHOTO_HEIGHT : PANEL_PHOTO_WIDTH;
    const unsigned limit_h = transpose ? PANEL_PHOTO_WIDTH : PANEL_PHOTO_HEIGHT;
    const bool fit_width = (uint64_t)w * limit_h >= (uint64_t)h * limit_w;
    const unsigned native = fit_width ? w : h;
    const unsigned fit = fit_width ? limit_w : limit_h;
    /* Keep native detail up to the largest useful zoom. If a second texture or
       the PNG decoder already occupies PSRAM, try a smaller one down to fit. */
    const unsigned levels = LV_MIN(PANEL_PHOTO_MAX_ZOOM, (native + fit - 1) / fit);
    for (unsigned level = levels; level; --level) {
        const unsigned edge = LV_MAX(fit, LV_MIN(native, fit * level));
        ctx->scaled_w = fit_width ? edge : LV_MAX(1U, (uint64_t)edge * w / h);
        ctx->scaled_h = fit_width ? LV_MAX(1U, (uint64_t)edge * h / w) : edge;
        ctx->photo->pixels = heap_caps_malloc(ctx->scaled_w * ctx->scaled_h * sizeof(uint16_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ctx->photo->pixels) break;
    }
    if (!ctx->photo->pixels) return ESP_ERR_NO_MEM;

    ctx->src_w = w;
    ctx->src_h = h;
    ctx->photo->original_width = transpose ? h : w;
    ctx->photo->original_height = transpose ? w : h;
    ctx->photo->width = transpose ? ctx->scaled_h : ctx->scaled_w;
    ctx->photo->height = transpose ? ctx->scaled_w : ctx->scaled_h;
    /* EXIF IFD0 orientations describe which displayed edge meets stored row/column zero. */
    ctx->step_x = transpose ? (int)ctx->photo->width : 1;
    ctx->step_y = transpose ? 1 : (int)ctx->photo->width;
    if (ctx->orientation == 2 || ctx->orientation == 3 || ctx->orientation == 7 || ctx->orientation == 8) {
        ctx->origin += (ctx->scaled_w - 1) * ctx->step_x;
        ctx->step_x = -ctx->step_x;
    }
    if (ctx->orientation == 3 || ctx->orientation == 4 || ctx->orientation == 6 || ctx->orientation == 7) {
        ctx->origin += (ctx->scaled_h - 1) * ctx->step_y;
        ctx->step_y = -ctx->step_y;
    }
    return ESP_OK;
}

static void put_pixel(decode_t *ctx, unsigned x, unsigned y, unsigned r, unsigned g, unsigned b)
{
    int i = ctx->origin + (int)x * ctx->step_x + (int)y * ctx->step_y;
    ctx->photo->pixels[i] = ((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3);
}

static size_t read_jpeg(JDEC *decoder, uint8_t *dst, size_t count)
{
    decode_t *ctx = decoder->device;
    if (atomic_load(ctx->cancel)) return 0;
    if (!dst) return fseek(ctx->file, (long)count, SEEK_CUR) == 0 ? count : 0;
    return fread(dst, 1, count, ctx->file);
}

static unsigned first_dest(unsigned src, unsigned scaled, unsigned original)
{
    return ((uint64_t)src * scaled + original - 1) / original;
}

static int paint_jpeg_block(JDEC *decoder, void *bitmap, JRECT *rect)
{
    decode_t *ctx = decoder->device;
    if (atomic_load(ctx->cancel)) return 0;
    unsigned x0 = first_dest(rect->left, ctx->scaled_w, ctx->src_w);
    unsigned x1 = first_dest(rect->right + 1U, ctx->scaled_w, ctx->src_w);
    unsigned y0 = first_dest(rect->top, ctx->scaled_h, ctx->src_h);
    unsigned y1 = first_dest(rect->bottom + 1U, ctx->scaled_h, ctx->src_h);
    unsigned block_w = rect->right - rect->left + 1;
    for (unsigned y = y0; y < y1; ++y) {
        unsigned row = (y * ctx->src_h / ctx->scaled_h - rect->top) * block_w;
        for (unsigned x = x0; x < x1; ++x) {
            unsigned off = row + x * ctx->src_w / ctx->scaled_w - rect->left;
            /* LVGL's bundled TJpgDec emits packed BGR888, including its partial edge blocks. */
            const uint8_t *p = (const uint8_t *)bitmap + off * 3;
            put_pixel(ctx, x, y, p[2], p[1], p[0]);
        }
    }
    return 1;
}

static uint16_t read_u16(const uint8_t *p, bool little)
{
    return little ? (uint16_t)(p[1] << 8 | p[0]) : (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t read_u32(const uint8_t *p, bool little)
{
    uint32_t a = read_u16(p, little), b = read_u16(p + 2, little);
    return little ? (b << 16 | a) : (a << 16 | b);
}

/* 'bytes' is the complete APP1 payload, already checked against the file size. */
static unsigned exif_orientation(decode_t *ctx, long start, unsigned bytes)
{
    uint8_t header[14], entry[12], count_bytes[2];
    if (bytes < sizeof(header) || fread(header, 1, sizeof(header), ctx->file) != sizeof(header) ||
        memcmp(header, "Exif\0\0", 6)) return 0;
    bool little = !memcmp(header + 6, "II", 2);
    if ((!little && memcmp(header + 6, "MM", 2)) || read_u16(header + 8, little) != 42) return 0;
    uint32_t offset = read_u32(header + 10, little);
    unsigned tiff_size = bytes - 6;
    if (offset < 8 || offset > tiff_size - 6 || fseek(ctx->file, start + 6 + offset, SEEK_SET) ||
        fread(count_bytes, 1, 2, ctx->file) != 2) return 0;
    unsigned count = read_u16(count_bytes, little);
    /* IFD0 ends with a four-byte next-IFD pointer; thumbnail metadata is ignored. */
    if (count > (tiff_size - offset - 6) / sizeof(entry)) return 0;
    for (unsigned i = 0; i < count && !atomic_load(ctx->cancel); ++i) {
        if (fread(entry, 1, sizeof(entry), ctx->file) != sizeof(entry)) break;
        if (read_u16(entry, little) == 0x0112 && read_u16(entry + 2, little) == 3 &&
            read_u32(entry + 4, little) == 1) {
            unsigned o = read_u16(entry + 8, little);
            if (o >= 1 && o <= 8) return o;
        }
    }
    return 0;
}

static unsigned jpeg_orientation(decode_t *ctx)
{
    FILE *f = ctx->file;
    if (fseek(f, 0, SEEK_END)) return 1;
    long end = ftell(f);
    rewind(f);
    if (fgetc(f) != 0xff || fgetc(f) != 0xd8) return 1;
    while (!atomic_load(ctx->cancel) && fgetc(f) == 0xff) {
        int marker;
        do {
            marker = fgetc(f);
        } while (marker == 0xff && !atomic_load(ctx->cancel));
        if (marker <= 0 || marker == 0xda || marker == 0xd9) break;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        uint8_t length[2];
        if (fread(length, 1, 2, f) != 2) break;
        int bytes = (int)read_u16(length, false) - 2;
        long start = ftell(f);
        if (start < 0 || bytes < 0 || start > end - bytes) break;
        if (marker == 0xe1) {
            unsigned o = exif_orientation(ctx, start, (unsigned)bytes);
            if (o) return o;
        }
        if (fseek(f, start + bytes, SEEK_SET)) break;
    }
    return 1;
}

static esp_err_t decode_jpeg(decode_t *ctx)
{
    JDEC decoder;
    ctx->orientation = jpeg_orientation(ctx);
    if (atomic_load(ctx->cancel)) return ESP_ERR_INVALID_STATE;
    rewind(ctx->file);
    void *work = malloc(4096);
    if (!work) return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    if (jd_prepare(&decoder, read_jpeg, work, 4096, ctx) == JDR_OK) {
        err = supported_size(decoder.width, decoder.height, MAX_JPEG_PIXELS)
                  ? allocate_photo(ctx, decoder.width, decoder.height) : ESP_ERR_INVALID_SIZE;
        if (err == ESP_OK && jd_decomp(&decoder, paint_jpeg_block, 0) != JDR_OK) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    free(work);
    return err;
}

static esp_err_t decode_png(decode_t *ctx)
{
    if (fseek(ctx->file, 0, SEEK_END)) return ESP_FAIL;
    long length = ftell(ctx->file);
    if (length < 33 || length > MAX_PNG_BYTES) return ESP_ERR_INVALID_SIZE;
    rewind(ctx->file);
    uint8_t *input = heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!input) return ESP_ERR_NO_MEM;
    /* LVGL 9.3's LodePNG returns an owned draw buffer, with RGBA byte order. */
    lv_draw_buf_t *rgba = NULL;
    unsigned w = 0, h = 0;
    LodePNGState state;
    lodepng_state_init(&state);
    state.decoder.zlibsettings.max_output_size = 4U * MAX_PNG_PIXELS + 32768U;
#ifdef LODEPNG_COMPILE_ANCILLARY_CHUNKS
    state.decoder.read_text_chunks = 0;
    state.decoder.max_icc_size = 256U * 1024U;
#endif
    esp_err_t err = ESP_ERR_INVALID_RESPONSE;
    if (fread(input, 1, length, ctx->file) == (size_t)length &&
        !atomic_load(ctx->cancel) && !lodepng_inspect(&w, &h, &state, input, length)) {
        /* The port uses a 32-bit-per-pixel intermediate and a 16-bit stride. */
        if (state.info_png.color.bitdepth > 8) err = ESP_ERR_NOT_SUPPORTED;
        else if (w > 8192 || h > 8192 || !supported_size(w, h, MAX_PNG_PIXELS)) err = ESP_ERR_INVALID_SIZE;
        else {
            unsigned char *decoded = NULL;
            unsigned result = lodepng_decode(&decoded, &w, &h, &state, input, length);
            rgba = (lv_draw_buf_t *)decoded;
            err = result == 0 ? ESP_OK : result == 83 ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_RESPONSE;
        }
    }
    free(input);
    lodepng_state_cleanup(&state);
    if (err == ESP_OK) err = allocate_photo(ctx, w, h);
    if (err == ESP_OK) {
        for (unsigned y = 0; y < ctx->scaled_h && !atomic_load(ctx->cancel); ++y) {
            const uint8_t *row = rgba->data + (size_t)(y * h / ctx->scaled_h) * rgba->header.stride;
            for (unsigned x = 0; x < ctx->scaled_w; ++x) {
                const uint8_t *p = row + (size_t)(x * w / ctx->scaled_w) * 4;
                put_pixel(ctx, x, y, p[0] * p[3] / 255, p[1] * p[3] / 255, p[2] * p[3] / 255);
            }
        }
    }
    if (rgba) lv_draw_buf_destroy(rgba);
    return err;
}

esp_err_t panel_photo_load(const char *path, const atomic_bool *cancel, panel_photo_t *photo)
{
    *photo = (panel_photo_t){0};
    FILE *file = fopen(path, "rb");
    if (!file) return ESP_ERR_NOT_FOUND;
    decode_t ctx = {.file = file, .orientation = 1, .photo = photo, .cancel = cancel};
    const char *ext = strrchr(path, '.');
    esp_err_t err = ext && !strcasecmp(ext, ".png") ? decode_png(&ctx) : decode_jpeg(&ctx);
    fclose(file);
    if (atomic_load(cancel)) err = ESP_ERR_INVALID_STATE;
    if (err != ESP_OK) {
        free(photo->pixels);
        *photo = (panel_photo_t){0};
    }
    return err;
}
