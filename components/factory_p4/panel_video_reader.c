/** @file panel_video_reader.c
 *  @brief Indexed SD playback of the local camera's MJPEG AVI segments.
 */
#include "panel_video_reader.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/jpeg_decode.h"
#include "driver/ppa.h"
#include "esp_heap_caps.h"

enum {
    /* media_avi's single-stream header ends with the LIST type 'movi'. */
    AVI_HEADER_BYTES = 224, MOVI_TYPE_OFFSET = AVI_HEADER_BYTES - 4,
    INDEX_ENTRIES = 64, INDEX_ENTRY_BYTES = 16,
    STAGE_W = 540, STAGE_H = 405, ALIGNMENT = 128,
    STAGE_BYTES = (STAGE_W * STAGE_H * 2 + ALIGNMENT - 1) & ~(ALIGNMENT - 1),
    DISPLAY_BYTES = PANEL_VIDEO_FRAME_WIDTH * PANEL_VIDEO_FRAME_HEIGHT * 2,
};

struct panel_video_reader {
    FILE *file;
    panel_video_info_t info;
    uint32_t movi_end, max_jpeg, cached_start, cached_count;
    uint8_t entries[INDEX_ENTRIES][INDEX_ENTRY_BYTES];
    uint8_t *jpeg, *decoded, *stage;
    size_t decoded_capacity;
    jpeg_decoder_handle_t decoder;
    ppa_client_handle_t ppa;
};

static uint32_t le32(const uint8_t *data)
{
    return data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static esp_err_t read_bytes(FILE *file, void *data, size_t count)
{
    if (fread(data, 1, count, file) == count) return ESP_OK;
    return ferror(file) ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t read_header(panel_video_reader_t *r)
{
    uint8_t h[AVI_HEADER_BYTES];
    esp_err_t err = read_bytes(r->file, h, sizeof(h));
    if (err != ESP_OK) return err;
    if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "AVI LIST", 8) ||
        memcmp(h + 20, "hdrlavih", 8) || memcmp(h + 96, "strlstrh", 8) ||
        memcmp(h + 108, "vidsMJPG", 8) || memcmp(h + 164, "strf", 4) ||
        memcmp(h + 188, "MJPG", 4) || memcmp(h + 212, "LIST", 4) ||
        memcmp(h + MOVI_TYPE_OFFSET, "movi", 4)) return ESP_ERR_NOT_SUPPORTED;

    r->info = (panel_video_info_t){
        .width = le32(h + 64), .height = le32(h + 68),
        .frames = le32(h + 48), .frame_us = le32(h + 32),
    };
    if (!((r->info.width == 1440 && r->info.height == 1080) ||
          (r->info.width == 960 && r->info.height == 720))) return ESP_ERR_NOT_SUPPORTED;
    if (!r->info.frames || !r->info.frame_us || r->info.frames != le32(h + 140) ||
        r->info.width != le32(h + 176) || r->info.height != le32(h + 180)) return ESP_ERR_INVALID_RESPONSE;
    r->max_jpeg = le32(h + 60);
    if (r->max_jpeg < 4 || r->max_jpeg > r->info.width * r->info.height) return ESP_ERR_INVALID_SIZE;

    if (fseek(r->file, 0, SEEK_END)) return ESP_FAIL;
    long file_end = ftell(r->file);
    if (file_end < 0) return ESP_FAIL;
    uint32_t movi_size = le32(h + 216);
    uint64_t index_pos = MOVI_TYPE_OFFSET + (uint64_t)movi_size;
    uint64_t index_bytes = (uint64_t)r->info.frames * INDEX_ENTRY_BYTES;
    uint64_t riff_end = (uint64_t)le32(h + 4) + 8;
    if (movi_size < 4 || index_pos + 8 + index_bytes != riff_end ||
        riff_end > (uint64_t)file_end || riff_end > INT32_MAX) return ESP_ERR_INVALID_RESPONSE;

    r->movi_end = (uint32_t)index_pos;
    if (fseek(r->file, r->movi_end, SEEK_SET)) return ESP_FAIL;
    uint8_t chunk[8];
    err = read_bytes(r->file, chunk, sizeof(chunk));
    if (err != ESP_OK) return err;
    return !memcmp(chunk, "idx1", 4) && le32(chunk + 4) == index_bytes ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t read_frame(panel_video_reader_t *r, uint32_t index, uint32_t *length)
{
    /* Cache a short index page. Memory is independent of the movie duration. */
    if (index < r->cached_start || index - r->cached_start >= r->cached_count) {
        uint32_t start = index - index % INDEX_ENTRIES;
        uint32_t count = r->info.frames - start;
        if (count > INDEX_ENTRIES) count = INDEX_ENTRIES;
        if (fseek(r->file, r->movi_end + 8 + start * INDEX_ENTRY_BYTES, SEEK_SET)) return ESP_FAIL;
        r->cached_count = 0;
        esp_err_t err = read_bytes(r->file, r->entries, count * INDEX_ENTRY_BYTES);
        if (err != ESP_OK) return err;
        r->cached_start = start;
        r->cached_count = count;
    }

    const uint8_t *entry = r->entries[index - r->cached_start];
    uint32_t offset = le32(entry + 8), size = le32(entry + 12);
    uint64_t position = MOVI_TYPE_OFFSET + (uint64_t)offset;
    if (memcmp(entry, "00dc", 4) || offset < 4 || (offset & 1) ||
        size < 4 || size > r->max_jpeg || position + 8 + size + (size & 1) > r->movi_end) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (ftell(r->file) != (long)position && fseek(r->file, (long)position, SEEK_SET)) return ESP_FAIL;
    uint8_t header[8];
    esp_err_t err = read_bytes(r->file, header, sizeof(header));
    if (err != ESP_OK) return err;
    if (memcmp(header, "00dc", 4) || le32(header + 4) != size) return ESP_ERR_INVALID_RESPONSE;
    err = read_bytes(r->file, r->jpeg, size);
    if (err != ESP_OK) return err;
    if (r->jpeg[0] != 0xff || r->jpeg[1] != 0xd8 ||
        r->jpeg[size - 2] != 0xff || r->jpeg[size - 1] != 0xd9) return ESP_ERR_INVALID_RESPONSE;
    *length = size;
    return ESP_OK;
}

void panel_video_reader_close(panel_video_reader_t *r)
{
    if (!r) return;
    if (r->ppa) ppa_unregister_client(r->ppa);
    if (r->decoder) jpeg_del_decoder_engine(r->decoder);
    free(r->stage);
    free(r->decoded);
    free(r->jpeg);
    if (r->file) fclose(r->file);
    free(r);
}

esp_err_t panel_video_reader_open(const char *path, panel_video_reader_t **out, panel_video_info_t *info)
{
    if (!path || !out || !info) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    panel_video_reader_t *r = calloc(1, sizeof(*r));
    if (!r) return ESP_ERR_NO_MEM;
    r->file = fopen(path, "rb");
    esp_err_t err = r->file ? read_header(r) : ESP_ERR_NOT_FOUND;
    if (err == ESP_OK) {
        const jpeg_decode_memory_alloc_cfg_t in = {.buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER};
        const jpeg_decode_memory_alloc_cfg_t out_mem = {.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
        size_t jpeg_capacity;
        size_t bytes = r->info.width * ((r->info.height + 15U) & ~15U) * sizeof(uint16_t);
        r->jpeg = jpeg_alloc_decoder_mem(r->max_jpeg, &in, &jpeg_capacity);
        r->decoded = jpeg_alloc_decoder_mem(bytes, &out_mem, &r->decoded_capacity);
        r->stage = heap_caps_aligned_alloc(ALIGNMENT, STAGE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!r->jpeg || !r->decoded || !r->stage) err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        const jpeg_decode_engine_cfg_t config = {.timeout_ms = 500};
        err = jpeg_new_decoder_engine(&config, &r->decoder);
    }
    if (err == ESP_OK) {
        const ppa_client_config_t config = {.oper_type = PPA_OPERATION_SRM, .data_burst_length = PPA_DATA_BURST_LENGTH_128};
        err = ppa_register_client(&config, &r->ppa);
    }
    if (err != ESP_OK) {
        panel_video_reader_close(r);
        return err;
    }
    *info = r->info;
    *out = r;
    return ESP_OK;
}

static esp_err_t fit_display(panel_video_reader_t *r, uint16_t *pixels)
{
    /* The camera's two sizes reach 540x405 at exact PPA steps (6/16 or 9/16).
       As in the live viewfinder, two 270x405 regions then rotate to 480x320 each. */
    float scale = (float)STAGE_W / r->info.width;
    ppa_srm_oper_config_t op = {
        .in = {
            .buffer = r->decoded, .pic_w = r->info.width, .pic_h = r->info.height,
            .block_w = r->info.width, .block_h = r->info.height, .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = r->stage, .buffer_size = STAGE_BYTES, .pic_w = STAGE_W, .pic_h = STAGE_H,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .scale_x = scale, .scale_y = scale, .mode = PPA_TRANS_MODE_BLOCKING,
    };
    esp_err_t err = ppa_do_scale_rotate_mirror(r->ppa, &op);
    if (err != ESP_OK) return err;
    op.in = (ppa_in_pic_blk_config_t){
        .buffer = r->stage, .pic_w = STAGE_W, .pic_h = STAGE_H,
        .block_w = STAGE_W / 2, .block_h = STAGE_H, .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
    };
    op.out = (ppa_out_pic_blk_config_t){
        .buffer = pixels, .buffer_size = DISPLAY_BYTES,
        .pic_w = PANEL_VIDEO_FRAME_WIDTH, .pic_h = PANEL_VIDEO_FRAME_HEIGHT, .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
    };
    op.rotation_angle = PPA_SRM_ROTATION_ANGLE_270;
    op.scale_x = op.scale_y = 19.0f / 16.0f;
    for (unsigned i = 0; i < 2; ++i) {
        op.in.block_offset_x = i * (STAGE_W / 2);
        op.out.block_offset_y = i * (PANEL_VIDEO_FRAME_HEIGHT / 2);
        err = ppa_do_scale_rotate_mirror(r->ppa, &op);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

esp_err_t panel_video_reader_frame(panel_video_reader_t *r, uint32_t index, uint16_t *pixels)
{
    if (!r || !pixels || index >= r->info.frames) return ESP_ERR_INVALID_ARG;
    uint32_t size;
    esp_err_t err = read_frame(r, index, &size);
    if (err != ESP_OK) return err;
    jpeg_decode_picture_info_t jpeg;
    err = jpeg_decoder_get_info(r->jpeg, size, &jpeg);
    if (err != ESP_OK) return err;
    if (jpeg.width != r->info.width || jpeg.height != r->info.height) return ESP_ERR_INVALID_RESPONSE;
    const jpeg_decode_cfg_t config = {
        .output_format = JPEG_DECODE_OUT_FORMAT_RGB565, .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR,
        .conv_std = JPEG_YUV_RGB_CONV_STD_BT601,
    };
    uint32_t decoded_size;
    err = jpeg_decoder_process(r->decoder, &config, r->jpeg, size, r->decoded, r->decoded_capacity, &decoded_size);
    if (err != ESP_OK) return err;
    if (decoded_size < r->info.width * r->info.height * sizeof(uint16_t)) return ESP_ERR_INVALID_RESPONSE;
    return fit_display(r, pixels);
}
