/** @file panel_files.c
 *  @brief Browse SD folders and page through their photos from the factory panel.
 */
#include "panel_files.h"

#include <dirent.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "factory_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel_photo_view.h"
#include "panel_widgets.h"

enum { PAGE_ROWS = 7, NAME_BYTES = sizeof(((struct dirent *)0)->d_name) };

typedef struct {
    char name[NAME_BYTES];
    bool directory;
} file_entry_t;

typedef enum { READ_PAGE, READ_PHOTO, PREVIOUS_PHOTO, NEXT_PHOTO } file_action_t;
typedef struct {
    file_action_t action;
    char *directory;
    char name[NAME_BYTES];
    size_t offset;
    file_entry_t rows[PAGE_ROWS];
    unsigned count;
    bool more, at_edge;
    panel_photo_t photo;
    esp_err_t error;
    atomic_bool cancel, done;
} file_job_t;

static lv_obj_t *s_screen, *s_title, *s_path_label, *s_body, *s_status, *s_prev, *s_next;
static void (*s_back)(void);
static bool s_viewing;
static size_t s_offset;
static char *s_directory;
static char s_name[NAME_BYTES];
static file_entry_t s_rows[PAGE_ROWS];
static lv_image_dsc_t s_picture;
/* Only the worker touches an active job's result before publishing done.
   A navigation while cancelling replaces one queued request, never spawns parallel SD readers. */
static file_job_t *s_job, *s_queued;
static lv_timer_t *s_poll;

static char *child_path(const char *dir, const char *name)
{
    size_t bytes = strlen(dir) + strlen(name) + 2;
    char *result = malloc(bytes);
    if (result) snprintf(result, bytes, "%s/%s", dir, name);
    return result;
}

static bool visible_name(const char *name)
{
    return name[0] && strcmp(name, ".") && strcmp(name, "..") && !strpbrk(name, "/\\");
}

static void read_directory(file_job_t *job)
{
    DIR *dir = opendir(job->directory);
    if (!dir) {
        int error = errno;
        ESP_LOGW("sd_gallery", "Open directory: %s (%d)", strerror(error), error);
        job->error = error == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        return;
    }
    const bool listing = job->action == READ_PAGE;
    size_t index = 0, previous_offset = 0;
    char previous[NAME_BYTES] = "";
    bool passed_anchor = false, picked = false;
    while (!atomic_load(&job->cancel)) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) {
                int error = errno;
                ESP_LOGW("sd_gallery", "Read directory: %s (%d)", strerror(error), error);
                job->error = ESP_FAIL;
            }
            break;
        }
        if (!visible_name(entry->d_name)) continue;
        size_t current = index++;
        if (listing) {
            if (current < job->offset) continue;
            if (job->count == PAGE_ROWS) {
                job->more = true;
                break;
            }
            file_entry_t *row = &job->rows[job->count++];
            strlcpy(row->name, entry->d_name, sizeof(row->name));
            row->directory = entry->d_type == DT_DIR;
            continue;
        }
        if (entry->d_type == DT_DIR || !panel_photo_supported(entry->d_name)) continue;
        if (passed_anchor) {
            strlcpy(job->name, entry->d_name, sizeof(job->name));
            job->offset = current / PAGE_ROWS * PAGE_ROWS;
            picked = true;
            break;
        }
        if (!strcasecmp(entry->d_name, job->name)) {
            passed_anchor = true;
            if (job->action == PREVIOUS_PHOTO) {
                if (previous[0]) {
                    strlcpy(job->name, previous, sizeof(job->name));
                    job->offset = previous_offset;
                    picked = true;
                }
                break;
            }
        } else if (job->action == PREVIOUS_PHOTO) {
            strlcpy(previous, entry->d_name, sizeof(previous));
            previous_offset = current / PAGE_ROWS * PAGE_ROWS;
        }
    }
    closedir(dir);
    if (!listing && !picked && job->error == ESP_OK && !atomic_load(&job->cancel)) {
        if (passed_anchor) job->at_edge = true;
        else job->error = ESP_ERR_NOT_FOUND;
    }
}

static void file_worker(void *arg)
{
    file_job_t *job = arg;
    if (job->action != READ_PHOTO) read_directory(job);
    if (job->action != READ_PAGE && !job->at_edge && !job->error && !atomic_load(&job->cancel)) {
        char *path = child_path(job->directory, job->name);
        job->error = path ? panel_photo_load(path, &job->cancel, &job->photo) : ESP_ERR_NO_MEM;
        free(path);
    }
    atomic_store(&job->done, true);
    vTaskDelete(NULL);
}

static void free_job(file_job_t *job)
{
    if (!job) return;
    free(job->photo.pixels);
    free(job->directory);
    free(job);
}

static void cancel_request(void)
{
    free_job(s_queued);
    s_queued = NULL;
    if (s_job) atomic_store(&s_job->cancel, true);
}

static void clear_body(void)
{
    lv_obj_clean(s_body);
    if (s_picture.data) {
        lv_image_cache_drop(&s_picture);
        free((void *)s_picture.data);
        s_picture = (lv_image_dsc_t){0};
    }
}

static void note(const char *text)
{
    lv_label_set_text(s_status, text);
}

static void body_message(const char *text)
{
    lv_obj_t *label = panel_label(s_body, text, 0, 0, &lv_font_montserrat_20, MUTED);
    lv_obj_center(label);
}

static void show_nav(bool prev, bool next)
{
    lv_obj_set_flag(s_prev, LV_OBJ_FLAG_HIDDEN, !prev);
    lv_obj_set_flag(s_next, LV_OBJ_FLAG_HIDDEN, !next);
}

static void start_job(file_job_t *job)
{
    s_job = job;
    if (xTaskCreate(file_worker, "sd_gallery", 6144, job, 2, NULL) != pdPASS) {
        job->error = ESP_ERR_NO_MEM;
        atomic_store(&job->done, true);
    }
}

static void poll_job(lv_timer_t *timer);

static void submit(file_action_t action)
{
    cancel_request();
    file_job_t *job = calloc(1, sizeof(*job));
    if (job) job->directory = strdup(s_directory);
    if (!job || !job->directory) {
        free_job(job);
        note("Not enough memory");
        return;
    }
    atomic_init(&job->cancel, false);
    atomic_init(&job->done, false);
    job->action = action;
    job->offset = s_offset;
    strlcpy(job->name, s_name, sizeof(job->name));
    if (!s_poll) s_poll = lv_timer_create(poll_job, 30, NULL);
    if (!s_poll) {
        free_job(job);
        note("Not enough memory");
        return;
    }
    note("Reading SD card...");
    if (s_job) s_queued = job;
    else start_job(job);
}

static void list_page(void)
{
    s_viewing = false;
    clear_body();
    lv_label_set_text(s_title, "SD card");
    lv_label_set_text(s_path_label, s_directory);
    show_nav(s_offset > 0, false);
    submit(READ_PAGE);
}

static void select_entry(lv_event_t *event)
{
    if (s_job || s_queued) return;
    const file_entry_t *row = lv_event_get_user_data(event);
    if (row->directory) {
        char *path = child_path(s_directory, row->name);
        if (!path) {
            note("Not enough memory");
            return;
        }
        free(s_directory);
        s_directory = path;
        s_offset = 0;
        list_page();
    } else if (panel_photo_supported(row->name)) {
        s_viewing = true;
        strlcpy(s_name, row->name, sizeof(s_name));
        clear_body();
        lv_label_set_text(s_title, "Photo");
        lv_label_set_text(s_path_label, s_name);
        show_nav(true, true);
        submit(READ_PHOTO);
    } else {
        note("Preview: JPG / PNG");
    }
}

static void display_list(file_job_t *job)
{
    clear_body();
    show_nav(s_offset > 0, job->more);
    if (job->error) {
        body_message("Cannot read this folder");
        note("Check the SD card");
        return;
    }
    memcpy(s_rows, job->rows, job->count * sizeof(*s_rows));
    for (unsigned i = 0; i < job->count; ++i) {
        file_entry_t *entry = &s_rows[i];
        lv_obj_t *row = panel_box(s_body, 14, 3 + i * 70, 452, 64, SURFACE, 8);
        const char *icon = entry->directory ? LV_SYMBOL_DIRECTORY :
                           panel_photo_supported(entry->name) ? LV_SYMBOL_IMAGE : LV_SYMBOL_FILE;
        lv_obj_t *badge = panel_box(row, 10, 11, 42, 42, 0x243747, 7);
        lv_obj_center(panel_label(badge, icon, 0, 0, LV_FONT_DEFAULT, ACCENT));
        lv_obj_t *name = panel_label(row, entry->name, 64, 20, &lv_font_montserrat_20, PAPER);
        lv_obj_set_width(name, 372);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, select_entry, LV_EVENT_CLICKED, entry);
    }
    if (!job->count) body_message("No files on this page");
    lv_label_set_text_fmt(s_status, "Page %u", (unsigned)(s_offset / PAGE_ROWS + 1));
}

static void display_photo(file_job_t *job)
{
    if (job->at_edge) {
        note(job->action == NEXT_PHOTO ? "Last photo" : "First photo");
        return;
    }
    clear_body();
    s_offset = job->offset;
    strlcpy(s_name, job->name, sizeof(s_name));
    lv_label_set_text(s_path_label, s_name);
    if (job->error) {
        const char *why = "Cannot open image";
        if (job->error == ESP_ERR_NO_MEM) why = "Not enough memory";
        else if (job->error == ESP_ERR_INVALID_SIZE) why = "Image is too large";
        else if (job->error == ESP_ERR_NOT_SUPPORTED) why = "Unsupported image";
        body_message(why);
    } else {
        s_picture = (lv_image_dsc_t){
            .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = job->photo.width,
                       .h = job->photo.height, .stride = job->photo.width * 2},
            .data_size = job->photo.width * job->photo.height * 2, .data = (const uint8_t *)job->photo.pixels
        };
        job->photo.pixels = NULL;
        lv_obj_t *image = lv_image_create(s_body);
        lv_image_set_src(image, &s_picture);
        lv_obj_center(image);
    }
    note("Swipe to browse");
}

static void poll_job(lv_timer_t *timer)
{
    if (!s_job || !atomic_load(&s_job->done)) return;
    file_job_t *finished = s_job;
    s_job = NULL;
    if (s_screen && !atomic_load(&finished->cancel)) {
        if (finished->action == READ_PAGE) display_list(finished);
        else display_photo(finished);
    }
    free_job(finished);
    if (s_queued) {
        file_job_t *next = s_queued;
        s_queued = NULL;
        start_job(next);
    } else {
        lv_timer_delete(timer);
        s_poll = NULL;
    }
}

void panel_files_close(void)
{
    if (!s_screen) return;
    cancel_request();
    void (*back)(void) = s_back;
    lv_obj_t *old = s_screen;
    s_screen = NULL;
    clear_body();
    free(s_directory);
    s_directory = NULL;
    back();
    lv_obj_delete(old);
}

static void go_back(lv_event_t *event)
{
    (void)event;
    if (s_viewing) {
        list_page();
    } else if (strcmp(s_directory, FACTORY_SD_ROOT)) {
        *strrchr(s_directory, '/') = 0;
        s_offset = 0;
        list_page();
    } else {
        panel_files_close();
    }
}

static void navigate(bool forward)
{
    if (s_job || s_queued) return;
    if (s_viewing) {
        submit(forward ? NEXT_PHOTO : PREVIOUS_PHOTO);
    } else {
        if (!forward && s_offset < PAGE_ROWS) return;
        if (forward) s_offset += PAGE_ROWS;
        else s_offset -= PAGE_ROWS;
        list_page();
    }
}

static void nav_click(lv_event_t *event)
{
    navigate(lv_event_get_target(event) == s_next);
}

static void swipe(lv_event_t *event)
{
    (void)event;
    lv_indev_t *input = lv_indev_active();
    if (!input || !s_viewing) return;
    lv_dir_t direction = lv_indev_get_gesture_dir(input);
    if (direction == LV_DIR_LEFT || direction == LV_DIR_RIGHT) {
        lv_indev_wait_release(input);
        navigate(direction == LV_DIR_LEFT);
    }
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, const char *caption, lv_event_cb_t action)
{
    lv_obj_t *obj = panel_box(parent, x, y, 92, 48, SURFACE, 8);
    lv_obj_center(panel_label(obj, caption, 0, 0, LV_FONT_DEFAULT, ACCENT));
    panel_bind_click(obj, action);
    return obj;
}

void panel_files_open(void (*back)(void))
{
    if (s_screen || !back) return;
    s_directory = strdup(FACTORY_SD_ROOT);
    if (!s_directory) return;
    s_back = back;
    s_offset = 0;
    s_name[0] = 0;
    s_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_screen);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(INK), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    button(s_screen, 14, 14, LV_SYMBOL_LEFT " Back", go_back);
    s_title = panel_label(s_screen, "SD card", 120, 15, &lv_font_montserrat_28, PAPER);
    s_path_label = panel_label(s_screen, "", 16, 62, LV_FONT_DEFAULT, MUTED);
    lv_obj_set_width(s_path_label, 448);
    lv_label_set_long_mode(s_path_label, LV_LABEL_LONG_MODE_DOTS);
    s_body = panel_box(s_screen, 0, 85, PANEL_PHOTO_WIDTH, PANEL_PHOTO_HEIGHT, INK, 0);
    lv_obj_add_flag(s_body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_body, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(s_body, swipe, LV_EVENT_GESTURE, NULL);
    s_prev = button(s_screen, 14, 590, LV_SYMBOL_LEFT " Prev", nav_click);
    s_next = button(s_screen, 374, 590, "Next " LV_SYMBOL_RIGHT, nav_click);
    s_status = panel_label(s_screen, "", 110, 607, LV_FONT_DEFAULT, MUTED);
    lv_obj_set_width(s_status, 260);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_screen_load(s_screen);
    list_page();
}
