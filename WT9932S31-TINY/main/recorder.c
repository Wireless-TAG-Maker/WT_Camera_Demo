/**
 * @file recorder.c
 * @brief Persist Geekheart's AVI stream into exclusive, numbered SD segments.
 */
#include "factory.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "avi_muxer.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"

#define MAX_SEGMENT_BYTES (64U * 1024U * 1024U)
#define MAX_FRAMES ((CONFIG_WT_FACTORY_SEGMENT_SECONDS + 1U) * FACTORY_VIDEO_FPS)
static const char *TAG = "recorder";
static EXT_RAM_BSS_ATTR media_avi_index_t s_index[MAX_FRAMES];
static EXT_RAM_BSS_ATTR uint8_t s_chunk[FACTORY_JPEG_CAPACITY + MEDIA_AVI_CHUNK_OVERHEAD];
static media_avi_muxer_t s_mux = {
    .width = FACTORY_VIDEO_WIDTH,
    .height = FACTORY_VIDEO_HEIGHT,
    .nominal_fps = FACTORY_VIDEO_FPS,
    .index = s_index,
    .index_capacity = MAX_FRAMES,
    .chunk_buffer = s_chunk,
    .chunk_capacity = sizeof(s_chunk),
};
static wt_pipeline_processor_t s_node;
static FILE *s_file;
static char s_partial[80], s_final[80];
static unsigned s_number;
static bool s_scanned;

static esp_err_t scan_numbers(void)
{
    if (mkdir(RECORD_DIR, 0775) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    DIR *dir = opendir(RECORD_DIR);
    if (!dir) {
        return ESP_FAIL;
    }
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            int read_err = errno;
            return closedir(dir) == 0 && !read_err ? ESP_OK : ESP_FAIL;
        }
        unsigned n = factory_record_number(entry->d_name, true);
        if (n > s_number) {
            s_number = n;
        }
    }
}

static esp_err_t pump(bool finishing)
{
    for (;;) {
        wt_pipeline_data_t bytes;
        wt_pipeline_stream_result_t result;
        esp_err_t err = s_node.stream->pull(&s_mux, &bytes, &result);
        if (err != ESP_OK) {
            return err;
        }
        if (result == WT_PIPELINE_STREAM_OUTPUT) {
            if (fwrite(bytes.data, 1, bytes.size, s_file) != bytes.size) {
                return ESP_FAIL;
            }
        } else {
            const wt_pipeline_stream_result_t expected =
                finishing ? WT_PIPELINE_STREAM_DRAINED : WT_PIPELINE_STREAM_NEED_INPUT;
            return result == expected ? ESP_OK : ESP_ERR_INVALID_STATE;
        }
    }
}

static void abandon(factory_status_t *status)
{
    if (s_file) {
        fclose(s_file);
    }
    s_file = NULL;
    if (s_node.node.close) {
        s_node.node.close(&s_mux);
    }
    status->filename[0] = 0;
    ESP_LOGE(TAG, "Incomplete segment retained at %s", s_partial);
}

static esp_err_t begin(factory_status_t *status)
{
    if (!s_scanned) {
        esp_err_t err = scan_numbers();
        if (err != ESP_OK) {
            return err;
        }
        s_scanned = true;
    }
    if (s_number >= 999999) {
        return ESP_ERR_INVALID_SIZE;
    }
    snprintf(s_final, sizeof(s_final), RECORD_DIR "/rec_%06u.avi", ++s_number);
    snprintf(s_partial, sizeof(s_partial), RECORD_DIR "/rec_%06u.avi.part", s_number);
    struct stat existing;
    if (stat(s_final, &existing) == 0 || errno != ENOENT) {
        return ESP_FAIL;
    }
    int fd = open(s_partial, O_WRONLY | O_CREAT | O_EXCL, 0664);
    if (fd < 0) {
        return ESP_FAIL;
    }
    s_file = fdopen(fd, "wb");
    if (!s_file) {
        close(fd);
        return ESP_FAIL;
    }
    s_node = media_avi_muxer_node(&s_mux);
    esp_err_t err = s_node.node.open(&s_mux);
    if (err == ESP_OK) {
        err = pump(false);
    }
    if (err == ESP_OK) {
        snprintf(status->filename, sizeof(status->filename), "rec_%06u.avi.part", s_number);
    } else {
        abandon(status);
    }
    return err;
}

esp_err_t factory_record_finish(factory_status_t *status)
{
    if (!s_file) {
        return ESP_OK;
    }
    wt_pipeline_data_t header;
    esp_err_t err = s_node.stream->finish(&s_mux);
    if (err == ESP_OK) {
        err = pump(true);
    }
    if (err == ESP_OK) {
        err = media_avi_muxer_get_header(&s_mux, &header);
    }
    if (err == ESP_OK &&
        (fseek(s_file, 0, SEEK_SET) != 0 || fwrite(header.data, 1, header.size, s_file) != header.size ||
         fflush(s_file) != 0 || fsync(fileno(s_file)) != 0)) {
        err = ESP_FAIL;
    }
    if (fclose(s_file) != 0) {
        err = ESP_FAIL;
    }
    s_file = NULL;
    s_node.node.close(&s_mux);
    status->filename[0] = 0;
    /* FatFs f_rename fails if the destination exists. Publish only a synced complete file. */
    if (err == ESP_OK && rename(s_partial, s_final) != 0) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        ++status->completed_segments;
        ESP_LOGI(TAG, "Saved %s", s_final);
    } else {
        ESP_LOGE(TAG, "Finalization failed; retained %s", s_partial);
    }
    return err;
}

esp_err_t factory_record_append(const factory_jpeg_t *jpeg, factory_status_t *status)
{
    uint64_t projected = MEDIA_AVI_HEADER_SIZE + (uint64_t)s_mux.movi_bytes + jpeg->size +
                         MEDIA_AVI_CHUNK_OVERHEAD + 8U + ((uint64_t)s_mux.frames + 1U) * 16U;
    if (s_file && (projected > MAX_SEGMENT_BYTES || s_mux.frames >= MAX_FRAMES ||
                   esp_timer_get_time() - s_mux.first_timestamp_us >=
                       CONFIG_WT_FACTORY_SEGMENT_SECONDS * INT64_C(1000000))) {
        esp_err_t err = factory_record_finish(status);
        if (err != ESP_OK) {
            return err;
        }
    }
    if (!s_file) {
        esp_err_t err = begin(status);
        if (err != ESP_OK) {
            return err;
        }
    }
    const wt_pipeline_data_t frame = {.data = jpeg->data, .size = jpeg->size};
    esp_err_t err = s_node.stream->push(&s_mux, &frame);
    if (err == ESP_OK) {
        err = pump(false);
    }
    if (err == ESP_OK) {
        ++status->recorded_frames;
    } else {
        abandon(status);
    }
    return err;
}
