/** @file panel_capture_file.c
 *  @brief Write complete JPEGs and indexed MJPEG AVIs to the SD card.
 */
#include "panel_capture_file.h"
#include "panel_geometry.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_heap_caps.h"

#define TIMELAPSE_PLAYBACK_FPS 10U
#define PANEL_PHOTO_PREFIX "IMG"
#define PANEL_MOVIE_PREFIX "VID"
#define SEGMENT_FRAMES 3600U
#define SEGMENT_BYTES (64U * 1024U * 1024U)

static unsigned s_number;
static bool s_scanned;

static esp_err_t scan_numbers(void)
{
    DIR *dir = opendir(PANEL_CAPTURE_DIR);
    if (!dir) {
        return ESP_FAIL;
    }
    for (;;) {
        errno = 0;
        const struct dirent *entry = readdir(dir);
        if (!entry) {
            int read_error = errno;
            return closedir(dir) == 0 && !read_error ? ESP_OK : ESP_FAIL;
        }
        const char *name = entry->d_name;
        if (strlen(name) == 12 && name[8] == '.' &&
            (strncasecmp(name, PANEL_PHOTO_PREFIX, 3) == 0 || strncasecmp(name, PANEL_MOVIE_PREFIX, 3) == 0) &&
            strspn(name + 3, "0123456789") == 5) {
            unsigned number = (unsigned)strtoul(name + 3, NULL, 10);
            if (number > s_number) {
                s_number = number;
            }
        }
    }
}

static esp_err_t reserve_file(panel_capture_file_t *f, bool movie)
{
    if (mkdir(PANEL_CAPTURE_DIR, 0775) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    if (!s_scanned) {
        if (scan_numbers() != ESP_OK) {
            return ESP_FAIL;
        }
        s_scanned = true;
    }
    const char *prefix = movie ? PANEL_MOVIE_PREFIX : PANEL_PHOTO_PREFIX;
    for (unsigned attempt = 0; attempt < 99999U; ++attempt) {
        s_number = s_number % 99999U + 1U;
        snprintf(f->name, sizeof(f->name), "%s%05u.%s", prefix, s_number, movie ? "AVI" : "JPG");
        snprintf(f->final_path, sizeof(f->final_path), "%s/%s", PANEL_CAPTURE_DIR, f->name);
        snprintf(f->temp_path, sizeof(f->temp_path), "%s/%.8s.TMP", PANEL_CAPTURE_DIR, f->name);
        struct stat st;
        if (stat(f->final_path, &st) == 0) {
            continue;
        }
        if (errno != ENOENT) {
            return ESP_FAIL;
        }
        int fd = open(f->temp_path, O_WRONLY | O_CREAT | O_EXCL, 0664);
        if (fd < 0) {
            if (errno == EEXIST) {
                continue;
            }
            return ESP_FAIL;
        }
        f->stream = fdopen(fd, "wb");
        if (!f->stream) {
            close(fd);
            unlink(f->temp_path);
            return ESP_FAIL;
        }
        return ESP_OK;
    }
    return ESP_ERR_INVALID_SIZE;
}

static esp_err_t drain(panel_capture_file_t *f, bool finish)
{
    for (;;) {
        wt_pipeline_data_t bytes;
        wt_pipeline_stream_result_t result;
        esp_err_t err = f->avi.stream->pull(&f->mux, &bytes, &result);
        if (err != ESP_OK) {
            return err;
        }
        if (result != WT_PIPELINE_STREAM_OUTPUT) {
            return result == (finish ? WT_PIPELINE_STREAM_DRAINED : WT_PIPELINE_STREAM_NEED_INPUT) ?
                   ESP_OK : ESP_ERR_INVALID_STATE;
        }
        if (fwrite(bytes.data, 1, bytes.size, f->stream) != bytes.size) {
            return ESP_FAIL;
        }
    }
}

esp_err_t panel_capture_file_open(panel_capture_file_t *f, panel_capture_file_kind_t kind, size_t jpeg_capacity)
{
    *f = (panel_capture_file_t){0};
    bool movie = kind != PANEL_FILE_PHOTO;
    esp_err_t err = reserve_file(f, movie);
    if (err != ESP_OK || !movie) {
        return err;
    }
    f->mux = (media_avi_muxer_t){
        .width = PANEL_CROP_W, .height = PANEL_CAPTURE_H,
        .nominal_fps = kind == PANEL_FILE_VIDEO ? PANEL_CAPTURE_VIDEO_FPS : TIMELAPSE_PLAYBACK_FPS,
        .fixed_playback_rate = kind == PANEL_FILE_TIMELAPSE,
        .index_capacity = SEGMENT_FRAMES, .chunk_capacity = jpeg_capacity + MEDIA_AVI_CHUNK_OVERHEAD,
    };
    f->mux.chunk_buffer = heap_caps_malloc(f->mux.chunk_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    f->mux.index = heap_caps_malloc(SEGMENT_FRAMES * sizeof(*f->mux.index), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    f->avi = media_avi_muxer_node(&f->mux);
    err = f->mux.chunk_buffer && f->mux.index ? f->avi.node.open(&f->mux) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = drain(f, false);
    }
    if (err != ESP_OK) {
        panel_capture_file_close(f, false, 0);
    }
    return err;
}

bool panel_capture_file_rollover(const panel_capture_file_t *f, size_t next_frame_size)
{
    return f->mux.frames && (f->mux.frames >= SEGMENT_FRAMES ||
           (uint64_t)f->mux.movi_bytes + next_frame_size + MEDIA_AVI_CHUNK_OVERHEAD +
           MEDIA_AVI_HEADER_SIZE + 8U + (f->mux.frames + 1U) * 16U > SEGMENT_BYTES);
}

static esp_err_t write_photo(FILE *out, const uint8_t *jpeg, size_t size)
{
    /* IFD0 has a single SHORT Orientation=6: display the sensor image 90 degrees clockwise. */
    static const uint8_t orientation[] = {
        0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
        'I', 'I', 42, 0, 8, 0, 0, 0,        /* Little-endian TIFF, IFD0 at offset 8 */
        1, 0, 0x12, 0x01, 3, 0, 1, 0, 0, 0, /* One IFD entry: tag 0x0112, SHORT[1] */
        6, 0, 0, 0, 0, 0, 0, 0,             /* Inline value, no next IFD */
    };
    if (size < 4 || jpeg[0] != 0xff || jpeg[1] != 0xd8) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    size_t insert = 2;
    /* IDF emits JFIF APP0 without Exif. Keep APP0 first, preserve other APP
       blocks and leave any existing Exif supplied by an encoder untouched. */
    for (size_t pos = 2; size - pos >= 4 && jpeg[pos] == 0xff && (jpeg[pos + 1] & 0xf0) == 0xe0;) {
        size_t length = ((size_t)jpeg[pos + 2] << 8) | jpeg[pos + 3];
        if (length < 2 || length > size - pos - 2) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (pos == 2 && jpeg[pos + 1] == 0xe0) {
            insert = pos + 2 + length;
        }
        if (jpeg[pos + 1] == 0xe1 && length >= 8 && memcmp(jpeg + pos + 4, "Exif\0\0", 6) == 0) {
            return fwrite(jpeg, 1, size, out) == size ? ESP_OK : ESP_FAIL;
        }
        pos += 2 + length;
    }
    if (fwrite(jpeg, 1, insert, out) != insert ||
        fwrite(orientation, 1, sizeof(orientation), out) != sizeof(orientation) ||
        fwrite(jpeg + insert, 1, size - insert, out) != size - insert) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t panel_capture_file_write(panel_capture_file_t *f, const uint8_t *jpeg, size_t size, int64_t sampled_us)
{
    if (!f->avi.stream) {
        return write_photo(f->stream, jpeg, size);
    }
    const wt_pipeline_data_t input = {.data = jpeg, .size = size};
    esp_err_t err = media_avi_muxer_push_frame_at(&f->mux, &input, sampled_us);
    return err == ESP_OK ? drain(f, false) : err;
}

static esp_err_t finish_avi(panel_capture_file_t *f, int64_t end_us)
{
    wt_pipeline_data_t header;
    esp_err_t err = media_avi_muxer_finish_at(&f->mux, end_us);
    if (err == ESP_OK) {
        err = drain(f, true);
    }
    if (err == ESP_OK) {
        err = media_avi_muxer_get_header(&f->mux, &header);
    }
    if (err == ESP_OK && (fseek(f->stream, 0, SEEK_SET) ||
                          fwrite(header.data, 1, header.size, f->stream) != header.size)) {
        err = ESP_FAIL;
    }
    return err;
}

esp_err_t panel_capture_file_close(panel_capture_file_t *f, bool publish, int64_t end_us)
{
    esp_err_t err = ESP_OK;
    if (!f->stream) {
        return ESP_OK;
    }
    if (publish && f->avi.stream) {
        err = finish_avi(f, end_us);
    }
    if (publish && err == ESP_OK && (fflush(f->stream) || fsync(fileno(f->stream)))) {
        err = ESP_FAIL;
    }
    if (fclose(f->stream)) {
        err = ESP_FAIL;
    }
    f->stream = NULL;
    if (publish && err == ESP_OK) {
        /* FatFs refuses to rename onto an existing final file. */
        if (rename(f->temp_path, f->final_path) != 0) {
            err = ESP_FAIL;
            unlink(f->temp_path);
        }
    } else {
        unlink(f->temp_path);
    }
    if (f->avi.stream) {
        f->avi.node.close(&f->mux);
    }
    free(f->mux.index);
    free(f->mux.chunk_buffer);
    return err;
}
