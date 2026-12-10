/** @file panel_files.c
 *  @brief Browse SD folders, view photos and play recorded videos.
 */
#include "panel_files.h"
#include "panel_language.h"
#include "panel_media_style.h"
#include "assets/camera/camera_assets.h"
#include "assets/gallery/gallery_icons.h"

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
#include "panel_photo_canvas.h"
#include "panel_video_view.h"
#include "panel_widgets.h"

enum {
    PAGE_ROWS = 6, NAME_BYTES = sizeof(((struct dirent *)0)->d_name),
    LIST_Y = 96, ROW_HEIGHT = 68, ROW_STEP = 76,
    PHOTO_NAV_SIZE = 72, PHOTO_NAV_INSET = 12,
    WHITE = 0xffffff, SECONDARY = 0xc3c6c1,
};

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
    size_t page_count;
    file_entry_t rows[PAGE_ROWS];
    unsigned count;
    bool at_edge;
    panel_photo_t photo;
    esp_err_t error;
    atomic_bool cancel, done;
} file_job_t;

static lv_obj_t *s_screen, *s_body, *s_controls, *s_top_shade, *s_bottom_shade;
static lv_obj_t *s_title, *s_subtitle, *s_status, *s_page, *s_back_button, *s_prev, *s_next;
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

static bool video_name(const char *name)
{
    const char *extension = strrchr(name, '.');
    return extension && !strcasecmp(extension, ".avi");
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
    const size_t requested_page = job->offset / PAGE_ROWS;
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
            /* Keep the last available page if the directory shrank since the last read. */
            if (current / PAGE_ROWS > requested_page) continue;
            unsigned slot = current % PAGE_ROWS;
            file_entry_t *row = &job->rows[slot];
            strlcpy(row->name, entry->d_name, sizeof(row->name));
            row->directory = entry->d_type == DT_DIR;
            job->count = slot + 1;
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
    if (listing) {
        job->page_count = index ? 1 + (index - 1) / PAGE_ROWS : 1;
        if (requested_page >= job->page_count) job->offset = (job->page_count - 1) * PAGE_ROWS;
    } else if (!picked && job->error == ESP_OK && !atomic_load(&job->cancel)) {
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
    panel_photo_canvas_clear();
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

static void report(const char *text)
{
    lv_obj_remove_flag(s_controls, LV_OBJ_FLAG_HIDDEN);
    note(text);
}

static lv_obj_t *icon(lv_obj_t *parent, const lv_image_dsc_t *art, uint32_t color)
{
    lv_obj_t *image = lv_image_create(parent);
    lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(image, art);
    lv_obj_set_style_image_recolor(image, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(image, LV_OPA_COVER, 0);
    return image;
}

static void body_message(const char *text, const lv_image_dsc_t *art)
{
    lv_obj_align(icon(s_body, art, MEDIA_AMBER), LV_ALIGN_CENTER, 0, -23);
    lv_obj_t *label = panel_label(s_body, text, 0, 0, &lv_font_montserrat_20, SECONDARY);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, 17);
}

static void show_nav(bool prev, bool next)
{
    lv_obj_set_flag(s_prev, LV_OBJ_FLAG_HIDDEN, !prev);
    lv_obj_set_flag(s_next, LV_OBJ_FLAG_HIDDEN, !next);
}

static void draw_photo_chevron(lv_event_t *event)
{
    if (!s_viewing) return;
    lv_obj_t *button = lv_event_get_target_obj(event);
    lv_area_t bounds;
    lv_obj_get_coords(button, &bounds);
    const int cx = bounds.x1 + lv_area_get_width(&bounds) / 2;
    const int cy = bounds.y1 + lv_area_get_height(&bounds) / 2;
    const int direction = button == s_next ? 1 : -1;
    lv_draw_line_dsc_t stroke;
    lv_draw_line_dsc_init(&stroke);
    stroke.color = lv_obj_has_state(button, LV_STATE_PRESSED) ? lv_color_hex(MEDIA_GLASS) : lv_color_white();
    stroke.width = 5;
    stroke.round_start = stroke.round_end = true;
    stroke.p1 = (lv_point_precise_t){cx - direction * 7, cy - 13};
    stroke.p2 = (lv_point_precise_t){cx + direction * 7, cy};
    lv_draw_line(lv_event_get_layer(event), &stroke);
    stroke.p1.y = cy + 13;
    lv_draw_line(lv_event_get_layer(event), &stroke);
}

static void place_nav_button(lv_obj_t *button, bool forward, bool viewing)
{
    const int size = viewing ? PHOTO_NAV_SIZE : 48;
    const int inset = viewing ? PHOTO_NAV_INSET : 20;
    const lv_image_dsc_t *list_icon = forward ? &gallery_icon_next : &gallery_icon_prev;
    lv_obj_set_size(button, size, size);
    lv_obj_set_pos(button, forward ? PANEL_PHOTO_WIDTH - inset - size : inset,
                   viewing ? (PANEL_PHOTO_HEIGHT - size) / 2 : 572);
    lv_obj_set_ext_click_area(button, viewing ? 12 : 8);
    lv_obj_set_style_bg_image_src(button, viewing ? NULL : list_icon, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(viewing ? MEDIA_GLASS : MEDIA_BUTTON), 0);
    lv_obj_set_style_bg_opa(button, viewing ? LV_OPA_70 : LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(button, viewing ? 1 : 0, 0);
    lv_obj_set_style_border_color(button, lv_color_white(), 0);
    lv_obj_set_style_border_opa(button, LV_OPA_30, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(viewing ? MEDIA_AMBER : 0x444740), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(button, 0, LV_STATE_PRESSED);
}

static void set_layout(bool viewing)
{
    s_viewing = viewing;
    lv_obj_add_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_MID, 0, viewing ? -36 : -62);
    lv_obj_set_y(s_body, viewing ? 0 : LIST_Y);
    lv_obj_set_height(s_body, viewing ? PANEL_PHOTO_HEIGHT : (PAGE_ROWS - 1) * ROW_STEP + ROW_HEIGHT);
    lv_obj_set_style_bg_color(s_body, lv_color_hex(viewing ? 0 : MEDIA_SHEET), 0);
    lv_obj_set_flag(s_body, LV_OBJ_FLAG_CLICKABLE, viewing);
    lv_obj_set_flag(s_top_shade, LV_OBJ_FLAG_HIDDEN, !viewing);
    lv_obj_set_flag(s_bottom_shade, LV_OBJ_FLAG_HIDDEN, !viewing);
    lv_obj_remove_flag(s_controls, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(s_back_button, lv_color_hex(viewing ? MEDIA_GLASS : MEDIA_BUTTON), 0);
    lv_obj_set_style_bg_opa(s_back_button, viewing ? MEDIA_GLASS_OPA : LV_OPA_COVER, 0);
    place_nav_button(s_prev, false, viewing);
    place_nav_button(s_next, true, viewing);
    lv_obj_set_style_text_font(s_title, panel_font(viewing ? &lv_font_montserrat_20 : &lv_font_montserrat_28), 0);
    lv_label_set_text(s_title, viewing ? s_name : panel_text("SD 卡文件", "SD files"));
    lv_label_set_text(s_subtitle, viewing ? "" : s_directory);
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
    panel_photo_canvas_cancel_tap();
    cancel_request();
    file_job_t *job = calloc(1, sizeof(*job));
    if (job) job->directory = strdup(s_directory);
    if (!job || !job->directory) {
        free_job(job);
        report(panel_text("内存不足", "Not enough memory"));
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
        report(panel_text("内存不足", "Not enough memory"));
        return;
    }
    note(panel_text("正在读取 SD 卡…", "Reading SD card..."));
    if (s_job) s_queued = job;
    else start_job(job);
}

static void list_page(void)
{
    clear_body();
    set_layout(false);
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
            note(panel_text("内存不足", "Not enough memory"));
            return;
        }
        free(s_directory);
        s_directory = path;
        s_offset = 0;
        list_page();
    } else if (panel_photo_supported(row->name)) {
        strlcpy(s_name, row->name, sizeof(s_name));
        clear_body();
        set_layout(true);
        show_nav(true, true);
        submit(READ_PHOTO);
    } else if (video_name(row->name)) {
        char *path = child_path(s_directory, row->name);
        if (path) {
            panel_video_view_open(s_screen, path);
            free(path);
        } else {
            note(panel_text("内存不足", "Not enough memory"));
        }
    } else {
        note(panel_text("没有预览，可查看 JPG / PNG / AVI", "No preview. Open JPG / PNG / AVI files."));
    }
}

static void display_list(file_job_t *job)
{
    clear_body();
    if (job->error) {
        body_message(panel_text("无法读取文件夹", "Cannot read this folder"), &gallery_icon_folder);
        note(panel_text("请检查 SD 卡", "Check the SD card"));
        return;
    }
    s_offset = job->offset;
    const unsigned page = (unsigned)(s_offset / PAGE_ROWS + 1);
    show_nav(page > 1, page < job->page_count);
    note("");
    lv_label_set_text_fmt(s_page, panel_text("第 %u / %u 页", "Page %u / %u"), page, (unsigned)job->page_count);
    lv_obj_remove_flag(s_page, LV_OBJ_FLAG_HIDDEN);
    memcpy(s_rows, job->rows, job->count * sizeof(*s_rows));
    for (unsigned i = 0; i < job->count; ++i) {
        file_entry_t *entry = &s_rows[i];
        const bool photo = !entry->directory && panel_photo_supported(entry->name);
        const bool video = !entry->directory && video_name(entry->name);
        const bool opens = entry->directory || photo || video;
        const char *ext = strrchr(entry->name, '.');
        const lv_image_dsc_t *art = &gallery_icon_file;
        const char *type = panel_text("文件", "File");
        if (entry->directory) {
            art = &gallery_icon_folder;
            type = panel_text("文件夹", "Folder");
        } else if (photo) {
            art = &gallery_icon_photo;
            type = !strcasecmp(ext, ".png") ? panel_text("PNG 照片", "PNG photo")
                                             : panel_text("JPEG 照片", "JPEG photo");
        } else if (video) {
            art = &gallery_icon_video;
            type = panel_text("AVI 视频", "AVI video");
        }
        lv_obj_t *row = panel_box(s_body, 28, i * ROW_STEP, 424, ROW_HEIGHT, MEDIA_BUTTON, 18);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x41433c), LV_STATE_PRESSED);
        lv_obj_align(icon(row, art, opens ? MEDIA_AMBER : SECONDARY), LV_ALIGN_LEFT_MID, 18, 0);
        lv_obj_t *name = panel_label(row, entry->name, 64, 12, &lv_font_montserrat_20, WHITE);
        lv_obj_set_width(name, 310);
        lv_obj_set_height(name, lv_font_montserrat_20.line_height);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        panel_label(row, type, 65, 39, LV_FONT_DEFAULT, SECONDARY);
        if (opens) {
            lv_obj_align(icon(row, &gallery_icon_next, SECONDARY), LV_ALIGN_RIGHT_MID, -15, 0);
        }
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, select_entry, LV_EVENT_CLICKED, entry);
    }
    if (!job->count) {
        body_message(panel_text("文件夹为空", "Empty folder"), &gallery_icon_folder);
    }
}

static void display_photo(file_job_t *job)
{
    if (job->at_edge) {
        report(job->action == NEXT_PHOTO ? panel_text("已是最后一张", "Last photo")
                                         : panel_text("已是第一张", "First photo"));
        return;
    }
    clear_body();
    s_offset = job->offset;
    strlcpy(s_name, job->name, sizeof(s_name));
    lv_label_set_text(s_title, s_name);
    if (job->error) {
        const char *why = panel_text("无法打开图片", "Cannot open image");
        if (job->error == ESP_ERR_NO_MEM) why = panel_text("内存不足", "Not enough memory");
        else if (job->error == ESP_ERR_INVALID_SIZE) why = panel_text("图片太大", "Image is too large");
        else if (job->error == ESP_ERR_NOT_SUPPORTED) why = panel_text("不支持此图片格式", "Unsupported image");
        lv_obj_remove_flag(s_controls, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_subtitle, "");
        body_message(why, &gallery_icon_photo);
        note("");
    } else {
        const char *ext = strrchr(s_name, '.');
        const char *format = ext && !strcasecmp(ext, ".png") ? "PNG" : "JPEG";
        lv_label_set_text_fmt(s_subtitle, "%s · %u × %u", format,
                              job->photo.original_width, job->photo.original_height);
        s_picture = (lv_image_dsc_t){
            .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = job->photo.width,
                       .h = job->photo.height, .stride = job->photo.width * 2},
            .data_size = job->photo.width * job->photo.height * 2, .data = (const uint8_t *)job->photo.pixels
        };
        job->photo.pixels = NULL;
        panel_photo_canvas_show(&s_picture);
    }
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
    panel_video_view_close();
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

static lv_obj_t *button(int x, int y, const lv_image_dsc_t *art, lv_event_cb_t action)
{
    lv_obj_t *obj = panel_box(s_controls, x, y, 48, 48, MEDIA_BUTTON, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x444740), LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(obj, 8);
    lv_obj_set_style_bg_image_src(obj, art, 0);
    lv_obj_set_style_bg_image_recolor(obj, lv_color_white(), 0);
    lv_obj_set_style_bg_image_recolor_opa(obj, LV_OPA_COVER, 0);
    panel_bind_click(obj, action);
    return obj;
}

static lv_obj_t *shade(int y, int height, lv_opa_t top, lv_opa_t bottom)
{
    lv_obj_t *obj = panel_box(s_controls, 0, y, PANEL_PHOTO_WIDTH, height, 0, 0);
    lv_obj_set_style_bg_grad_color(obj, lv_color_black(), 0);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_main_opa(obj, top, 0);
    lv_obj_set_style_bg_grad_opa(obj, bottom, 0);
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
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(MEDIA_SHEET), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    s_body = panel_box(s_screen, 0, 0, PANEL_PHOTO_WIDTH, PANEL_PHOTO_HEIGHT, MEDIA_SHEET, 0);
    /* A separate, non-intercepting overlay lets a portrait photo use all 640 lines. */
    s_controls = panel_box(s_screen, 0, 0, PANEL_PHOTO_WIDTH, PANEL_PHOTO_HEIGHT, 0, 0);
    lv_obj_set_style_bg_opa(s_controls, LV_OPA_TRANSP, 0);
    s_top_shade = shade(0, 145, 225, 0);
    s_bottom_shade = shade(510, 130, 0, 220);
    s_back_button = button(20, 20, &camera_icon_back, go_back);
    s_title = panel_label(s_controls, "", 84, 18, &lv_font_montserrat_28, WHITE);
    lv_obj_set_width(s_title, 368);
    lv_obj_set_height(s_title, lv_font_montserrat_28.line_height);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    s_subtitle = panel_label(s_controls, "", 85, 54, LV_FONT_DEFAULT, SECONDARY);
    lv_obj_set_width(s_subtitle, 367);
    lv_label_set_long_mode(s_subtitle, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    s_prev = button(20, 572, &gallery_icon_prev, nav_click);
    s_next = button(412, 572, &gallery_icon_next, nav_click);
    lv_obj_add_event_cb(s_prev, draw_photo_chevron, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_next, draw_photo_chevron, LV_EVENT_DRAW_MAIN, NULL);
    s_status = panel_label(s_controls, "", 0, 0, LV_FONT_DEFAULT, SECONDARY);
    lv_obj_set_width(s_status, 316);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    s_page = panel_label(s_controls, "", 0, 0, &lv_font_montserrat_20, WHITE);
    lv_obj_align(s_page, LV_ALIGN_BOTTOM_MID, 0, -33);
    panel_photo_canvas_bind(s_body, s_controls, s_status, navigate);
    lv_screen_load(s_screen);
    list_page();
}
