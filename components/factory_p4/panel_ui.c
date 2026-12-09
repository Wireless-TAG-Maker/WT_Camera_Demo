/**
 * @file panel_ui.c
 * @brief Render the factory dashboard, touch controls and a rotatable live preview.
 */
#include "panel_ui.h"
#include "panel_files.h"
#include "panel_mixer.h"
#include "panel_scanout.h"
#include "panel_widgets.h"
#include "panel_wireless.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "sdkconfig.h"
#if !CONFIG_WT_FACTORY_P4_UVC
#include "panel_capture.h"
#include "panel_shutter.h"
#endif

#define STRIP_ROWS 24
#define HISTORY_BARS 12

static const char *TAG = "panel_ui";
LV_IMAGE_DECLARE(panel_brand_logo);
static lv_obj_t *s_live_dot, *s_live_text, *s_rate, *s_history_bars[HISTORY_BARS];
static uint8_t s_history[HISTORY_BARS];
static lv_obj_t *s_touch_state;
static lv_obj_t *s_dashboard, *s_wireless_page;
static lv_obj_t *s_disk_total, *s_disk_free, *s_disk_used;
static lv_obj_t *s_files_link;
static int s_disk_track_width;
static bool s_disk_mounted, s_refresh_space, s_wait_files;
static bool s_disk_check_running;
static atomic_bool s_disk_check_done;
static factory_disk_t s_disk_space;
static esp_err_t s_disk_check_error;
static wt_bsp_touch_t s_touch;
static bool s_touch_ok;
static EXT_RAM_BSS_ATTR uint8_t s_draw[PANEL_WIDTH * STRIP_ROWS * 3] __attribute__((aligned(64)));
#if !CONFIG_WT_FACTORY_P4_UVC
static lv_obj_t *s_preview, *s_missing, *s_fullscreen;
static bool s_camera_ready, s_refresh_page, s_view_changed;
static esp_err_t s_present_error;
#endif

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
#if CONFIG_WT_FACTORY_P4_UVC
    const size_t size = (size_t)lv_area_get_width(area) * lv_area_get_height(area) * 3;
    esp_err_t err = wt_bsp_dsi_draw_bitmap(lv_display_get_user_data(display), area->x1, area->y1,
                                           area->x2 + 1, area->y2 + 1, pixels, size);
    ESP_ERROR_CHECK_WITHOUT_ABORT(err);
#else
    panel_scanout_patch(area->x1, area->y1, lv_area_get_width(area), lv_area_get_height(area), pixels);
#endif
    lv_display_flush_ready(display);
}

static void read_touch(lv_indev_t *input, lv_indev_data_t *data)
{
    (void)input;
    wt_bsp_touch_point_t point;
    uint8_t count = 0;
    esp_err_t err = wt_bsp_touch_read_points(s_touch, &point, 1, &count);
    if (s_touch_ok && err != ESP_OK) {
        ESP_LOGW(TAG, "Touch read failed: %s", esp_err_to_name(err));
    }
    if (s_touch_state && s_touch_ok != (err == ESP_OK)) {
        lv_label_set_text(s_touch_state, err == ESP_OK ? "Ready" : "Fault");
        lv_obj_set_style_text_color(s_touch_state, lv_color_hex(err == ESP_OK ? PAPER : ALERT), 0);
    }
    s_touch_ok = err == ESP_OK;
    data->state = (s_touch_ok && count) ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (data->state == LV_INDEV_STATE_PRESSED) {
        data->point.x = point.x;
        data->point.y = point.y;
#if !CONFIG_WT_FACTORY_P4_UVC
        if (lv_screen_active() == s_fullscreen && panel_shutter_blackout()) {
            lv_indev_wait_release(input);
        }
#endif
    }
}

static void make_header(lv_obj_t *root, const char *board)
{
    lv_obj_t *logo = lv_image_create(root);
    lv_image_set_src(logo, &panel_brand_logo);
    lv_image_set_pivot(logo, 0, 0);
    lv_image_set_scale(logo, 186);
    lv_obj_set_pos(logo, 18, 20);
    panel_label(root, "Vision monitor", 193, 11, &lv_font_montserrat_20, PAPER);
    panel_label(root, board, 194, 39, LV_FONT_DEFAULT, MUTED);
    lv_obj_t *badge = panel_box(root, 376, 19, 90, 30, SURFACE, 15);
    s_live_dot = panel_box(badge, 9, 11, 8, 8, MUTED, 4);
    s_live_text = panel_label(badge, "START", 24, 6, LV_FONT_DEFAULT, PAPER);
}

#if !CONFIG_WT_FACTORY_P4_UVC
static void refresh_video_view(void)
{
    s_refresh_page = true;
    s_view_changed = true;
}

static void toggle_preview(lv_event_t *event)
{
    const bool enter = lv_event_get_current_target(event) == s_preview;
    if (enter) {
        panel_shutter_update(s_camera_ready, s_disk_mounted);
    } else {
        panel_shutter_leave();
        s_refresh_space = s_disk_mounted;
    }
    lv_obj_t *parent = enter ? s_fullscreen : s_preview;
    lv_obj_set_parent(s_missing, parent);
    lv_obj_center(s_missing);
    lv_screen_load(enter ? s_fullscreen : lv_obj_get_screen(s_preview));
    refresh_video_view();
}
#endif

static void make_viewfinder(lv_obj_t *root, bool storage_present)
{
    lv_obj_t *frame = panel_box(root, 14, 76, 452, 278, EDGE, 4);
    lv_obj_t *view = panel_box(frame, PANEL_VIDEO_X - 14, PANEL_VIDEO_Y - 76,
                         PANEL_VIDEO_W, PANEL_VIDEO_H, 0x11171C, 0);
    /* Corner marks outline the entire touch target, including the letterbox bars. */
    for (int i = 0; i < 4; ++i) {
        bool right = i & 1, bottom = i & 2;
        panel_box(frame, right ? 346 : 1, bottom ? 274 : 1, 21, 3, ACCENT, 0);
        panel_box(frame, right ? 364 : 1, bottom ? 257 : 1, 3, 20, ACCENT, 0);
    }
#if !CONFIG_WT_FACTORY_P4_UVC
    s_preview = view;
    s_missing = panel_label(view, "Waiting for camera", 0, 0, &lv_font_montserrat_20, MUTED);
    lv_obj_center(s_missing);
    lv_obj_t *hint = panel_box(view, PANEL_HINT_X - PANEL_VIDEO_X, PANEL_HINT_Y - PANEL_VIDEO_Y,
                         PANEL_HINT_W, PANEL_HINT_H, INK, PANEL_HINT_RADIUS);
    panel_label(hint, "Full screen", 11, 4, LV_FONT_DEFAULT, PAPER);
    panel_bind_click(view, toggle_preview);
    s_fullscreen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_fullscreen);
    lv_obj_set_style_bg_color(s_fullscreen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_fullscreen, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_fullscreen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fullscreen, LV_OBJ_FLAG_CLICKABLE);
    panel_shutter_create(s_fullscreen, storage_present, toggle_preview);
#else
    (void)storage_present;
    lv_obj_t *usb = panel_label(view, LV_SYMBOL_USB "   USB camera", 0, 0, &lv_font_montserrat_28, PAPER);
    lv_obj_align(usb, LV_ALIGN_CENTER, 0, -13);
    lv_obj_t *mode = panel_label(view, "MJPEG output", 0, 0, LV_FONT_DEFAULT, ACCENT);
    lv_obj_align(mode, LV_ALIGN_CENTER, 0, 20);
#endif
    lv_obj_t *rail = panel_box(frame, 369, 1, 82, 276, SURFACE, 0);
    panel_label(rail, "SENSOR", 7, 11, LV_FONT_DEFAULT, MUTED);
    panel_label(rail, "SC2336", 7, 32, LV_FONT_DEFAULT, PAPER);
    panel_box(rail, 7, 60, 67, 1, EDGE, 0);
    panel_label(rail, "FRAME", 7, 70, LV_FONT_DEFAULT, MUTED);
    lv_obj_t *resolution = panel_label(rail, "", 7, 91, LV_FONT_DEFAULT, PAPER);
    lv_label_set_text_fmt(resolution, "%up", P4_CAMERA_HEIGHT);
    panel_box(rail, 7, 119, 67, 1, EDGE, 0);
    panel_label(rail, "FPS", 7, 129, LV_FONT_DEFAULT, MUTED);
    s_rate = panel_label(rail, "--", 6, 148, &lv_font_montserrat_28, ACCENT);
    for (size_t i = 0; i < HISTORY_BARS; ++i) {
        s_history_bars[i] = panel_box(rail, 7 + i * 6, 204, 4, 2, EDGE, 0);
    }
    panel_box(rail, 7, 219, 67, 1, EDGE, 0);
    panel_label(rail, "TOUCH", 7, 228, LV_FONT_DEFAULT, MUTED);
    s_touch_state = panel_label(rail, s_touch_ok ? "Ready" : "Offline", 7, 249, LV_FONT_DEFAULT,
                          s_touch_ok ? PAPER : ALERT);
}

static void return_from_files(void)
{
    lv_screen_load(s_dashboard);
    s_refresh_space = s_disk_mounted;
#if !CONFIG_WT_FACTORY_P4_UVC
    refresh_video_view();
#endif
}

static void show_files(void)
{
    panel_files_open(return_from_files);
#if !CONFIG_WT_FACTORY_P4_UVC
    refresh_video_view();
#endif
}

static void cancel_files_wait(lv_event_t *event)
{
    (void)event;
    if (s_wait_files) {
        s_wait_files = false;
        panel_set_text(s_files_link, s_disk_mounted ? "Files  " LV_SYMBOL_RIGHT : "Retry");
    }
}

static void open_files(lv_event_t *event)
{
    (void)event;
    if (!s_disk_mounted || s_disk_check_running) {
        s_wait_files = true;
        s_refresh_space = !s_disk_check_running;
        panel_set_text(s_files_link, "Checking...");
        return;
    }
#if !CONFIG_WT_FACTORY_P4_UVC
    if (panel_capture_status().state != PANEL_CAPTURE_IDLE) {
        s_refresh_space = true;
        s_wait_files = true;
        panel_set_text(s_files_link, "Saving...");
        return;
    }
#endif
    cancel_files_wait(NULL);
    show_files();
}

static void show_space(const factory_disk_t *disk)
{
    char total[32] = "No card", available[40] = "Unavailable";
    int fill_width = 0;
    if (disk && disk->total_bytes) {
        char free_gb[32];
        factory_format_gb(total, sizeof(total), disk->total_bytes);
        factory_format_gb(free_gb, sizeof(free_gb), disk->free_bytes);
        snprintf(available, sizeof(available), "%s free", free_gb);
        uint64_t used = disk->total_bytes - LV_MIN(disk->free_bytes, disk->total_bytes);
        if (used) {
            fill_width = LV_MAX(2, (int)(used * s_disk_track_width / disk->total_bytes));
        }
    }
    panel_set_text(s_disk_total, total);
    lv_obj_set_style_text_color(s_disk_total, lv_color_hex(disk ? PAPER : ALERT), 0);
    panel_set_text(s_disk_free, available);
    lv_obj_set_width(s_disk_used, fill_width);
}

static void make_storage(lv_obj_t *root, const factory_disk_t *disk, int width)
{
    s_disk_mounted = disk != NULL;
    s_refresh_space = !s_disk_mounted;
    lv_obj_t *card = panel_box(root, 14, 527, width, 99, SURFACE, 9);
    panel_label(card, LV_SYMBOL_SD_CARD "   STORAGE", 12, 9, LV_FONT_DEFAULT, MUTED);
    s_files_link = panel_label(card, s_disk_mounted ? "Files  " LV_SYMBOL_RIGHT : "Retry", 0, 0, LV_FONT_DEFAULT, ACCENT);
    lv_obj_align(s_files_link, LV_ALIGN_TOP_RIGHT, -12, 9);
    panel_bind_click(card, open_files);
    s_disk_total = panel_label(card, "", 12, 28, &lv_font_montserrat_28, PAPER);
    s_disk_free = panel_label(card, "", 13, 63, LV_FONT_DEFAULT, MUTED);
    s_disk_track_width = width - 24;
    lv_obj_t *track = panel_box(card, 12, 85, s_disk_track_width, 4, EDGE, 2);
    s_disk_used = panel_box(track, 0, 0, 0, 4, ACCENT, 2);
    show_space(disk);
}

static void check_disk(void *arg)
{
    (void)arg;
    s_disk_check_error = factory_disk_mount(&s_disk_space);
    atomic_store(&s_disk_check_done, true);
    vTaskDelete(NULL);
}

bool panel_ui_disk_mounted(void)
{
    return s_disk_mounted;
}

static void poll_disk(void)
{
    if (s_disk_check_running) {
        if (!atomic_load(&s_disk_check_done)) {
            return;
        }
        bool was_mounted = s_disk_mounted;
        s_disk_check_running = false;
        s_disk_mounted = s_disk_check_error == ESP_OK;
        show_space(s_disk_mounted ? &s_disk_space : NULL);
        if (s_disk_mounted && !was_mounted) {
            ESP_LOGI(TAG, "SD mounted after retry");
        } else if (!s_disk_mounted) {
            ESP_LOGW(TAG, "SD check failed: %s", esp_err_to_name(s_disk_check_error));
        }
        panel_set_text(s_files_link, s_disk_mounted ? "Files  " LV_SYMBOL_RIGHT : "Retry");
        bool open = s_wait_files && s_disk_mounted && lv_screen_active() == s_dashboard;
        s_wait_files = false;
        if (open) {
            show_files();
        }
    }
    if (!s_refresh_space || lv_screen_active() != s_dashboard) {
        return;
    }
#if !CONFIG_WT_FACTORY_P4_UVC
    /* A click can leave full screen while the writer is flushing the last frame. */
    if (panel_capture_status().state != PANEL_CAPTURE_IDLE) {
        return;
    }
#endif
    s_refresh_space = false;
    atomic_store(&s_disk_check_done, false);
    s_disk_check_running = true;
    if (xTaskCreate(check_disk, "sd_check", 4096, NULL, 2, NULL) != pdPASS) {
        s_disk_check_error = ESP_ERR_NO_MEM;
        atomic_store(&s_disk_check_done, true);
    }
}

static void toggle_wireless(lv_event_t *event)
{
    (void)event;
    lv_obj_t *page = lv_screen_active() == s_wireless_page ? s_dashboard : s_wireless_page;
    lv_screen_load(page);
    ESP_LOGI(TAG, "Opened %s", page == s_wireless_page ? "wireless details" : "monitor");
#if !CONFIG_WT_FACTORY_P4_UVC
    refresh_video_view();
#endif
}

void panel_ui_boot_click(void)
{
    if (s_touch_ok) {
        return;
    }
    lv_obj_t *active = lv_screen_active();
#if !CONFIG_WT_FACTORY_P4_UVC
    if (active == s_fullscreen) {
        return;
    }
#endif
    if (active != s_dashboard && active != s_wireless_page) {
        panel_files_close();
    } else if (s_wireless_page) {
        toggle_wireless(NULL);
    }
}

esp_err_t panel_ui_start(wt_bsp_dsi_t dsi, wt_bsp_touch_t touch, const factory_disk_t *disk,
                         const char *board, bool has_radio)
{
    wt_bsp_dsi_info_t info;
    ESP_RETURN_ON_ERROR(wt_bsp_dsi_get_info(dsi, &info), TAG, "Read display geometry");
    ESP_RETURN_ON_FALSE(info.width == PANEL_WIDTH && info.height == PANEL_HEIGHT &&
                            info.pixel_format == LCD_COLOR_FMT_RGB888,
                        ESP_ERR_NOT_SUPPORTED, TAG, "Panel format");
    lv_init();
    lv_tick_set_cb(tick_ms);
    lv_display_t *display = lv_display_create(PANEL_WIDTH, PANEL_HEIGHT);
    ESP_RETURN_ON_FALSE(display, ESP_ERR_NO_MEM, TAG, "Create LVGL display");
    lv_display_set_user_data(display, dsi);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(display, s_draw, NULL, sizeof(s_draw), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    if (touch) {
        lv_indev_t *input = lv_indev_create();
        ESP_RETURN_ON_FALSE(input, ESP_ERR_NO_MEM, TAG, "Create LVGL touch input");
        s_touch = touch;
        s_touch_ok = true;
        lv_indev_set_type(input, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(input, read_touch);
        lv_indev_set_display(input, display);
    }

    lv_obj_t *root = lv_display_get_screen_active(display);
    lv_obj_remove_style_all(root);
    lv_obj_set_style_bg_color(root, lv_color_hex(INK), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    s_dashboard = root;
    lv_obj_add_event_cb(root, cancel_files_wait, LV_EVENT_SCREEN_UNLOAD_START, NULL);
    make_header(root, board);
    make_viewfinder(root, disk != NULL);
    panel_mixer_create(root);
    make_storage(root, disk, has_radio ? 222 : 452);
    if (has_radio) {
        s_wireless_page = panel_wireless_create(root, toggle_wireless, s_touch_ok);
    }
    ESP_RETURN_ON_ERROR(wt_bsp_dsi_set_brightness(dsi, 70), TAG, "Set display brightness");
#if !CONFIG_WT_FACTORY_P4_UVC
    ESP_RETURN_ON_ERROR(panel_scanout_start(dsi), TAG, "Start camera scanout");
    refresh_video_view();
#endif
    return ESP_OK;
}

void panel_ui_status(bool camera_ready, int fps, const factory_wifi_status_t *wifi)
{
    poll_disk();
    const char *live = camera_ready ? "LIVE" : "NO FEED";
    if (strcmp(lv_label_get_text(s_live_text), live) != 0) {
        panel_set_text(s_live_text, live);
        lv_obj_set_style_bg_color(s_live_dot, lv_color_hex(camera_ready ? ACCENT : ALERT), 0);
#if !CONFIG_WT_FACTORY_P4_UVC
        s_camera_ready = camera_ready;
        refresh_video_view();
        if (camera_ready) {
            lv_obj_add_flag(s_missing, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_missing, LV_OBJ_FLAG_HIDDEN);
            panel_set_text(s_missing, "No camera signal");
        }
#endif
    }
    if (fps >= 0) {
        char value[12];
        snprintf(value, sizeof(value), "%d", fps);
        panel_set_text(s_rate, value);
        memmove(s_history, s_history + 1, HISTORY_BARS - 1);
        const int graph_max = LV_MAX(P4_CAMERA_FPS, 50);
        s_history[HISTORY_BARS - 1] = LV_MIN(fps, graph_max);
        for (size_t i = 0; i < HISTORY_BARS; ++i) {
            int height = 2 + s_history[i] * 19 / graph_max;
            lv_obj_set_height(s_history_bars[i], height);
            lv_obj_set_y(s_history_bars[i], 206 - height);
            lv_obj_set_style_bg_color(s_history_bars[i], lv_color_hex(s_history[i] ? ACCENT : EDGE), 0);
        }
    }
    if (s_wireless_page && wifi) {
        panel_wireless_update(wifi, s_touch_ok);
    }
#if !CONFIG_WT_FACTORY_P4_UVC
    if (lv_screen_active() == s_fullscreen) {
        panel_shutter_update(camera_ready, s_disk_mounted);
    }
#endif
}

#if !CONFIG_WT_FACTORY_P4_UVC
static panel_scanout_view_t video_view(void)
{
    lv_obj_t *active = lv_screen_active();
    if (active == s_fullscreen && panel_shutter_blackout()) {
        return PANEL_SCANOUT_BLACK;
    }
    if (!s_camera_ready) {
        return PANEL_SCANOUT_UI;
    }
    if (active == s_fullscreen) {
        return PANEL_SCANOUT_FULL;
    }
    return active == s_dashboard ? PANEL_SCANOUT_WINDOW : PANEL_SCANOUT_UI;
}

static void present(const void *pixels, panel_scanout_view_t view)
{
    esp_err_t err = panel_scanout_present(pixels, view);
    if (err != ESP_OK && err != s_present_error) {
        ESP_LOGW(TAG, "Display frame: %s", esp_err_to_name(err));
    }
    s_present_error = err;
}
#endif

int panel_ui_sample_fps(unsigned captured, int64_t elapsed_us)
{
#if CONFIG_WT_FACTORY_P4_UVC
    return (int)((captured * INT64_C(1000000) + elapsed_us / 2) / elapsed_us);
#else
    static uint32_t previous_completed, previous_scans;
    static unsigned samples, total_displayed, total_scans, total_captured;
    static int64_t total_us;
    uint32_t completed, scans;
    panel_scanout_counters(&completed, &scans);
    unsigned displayed = completed - previous_completed;
    unsigned scanned = scans - previous_scans;
    previous_completed = completed;
    previous_scans = scans;
    panel_scanout_view_t view = video_view();
    if (!s_view_changed && (view == PANEL_SCANOUT_FULL || view == PANEL_SCANOUT_WINDOW)) {
        total_displayed += displayed;
        total_scans += scanned;
        total_captured += captured;
        total_us += elapsed_us;
        if (++samples >= 5) {
            double seconds = total_us / 1e6;
            ESP_LOGI(TAG, "Preview %s: %.2f FPS (%u unique frames in %.2f s), CSI %.2f FPS, DPI %.2f Hz",
                     view == PANEL_SCANOUT_FULL ? "fullscreen" : "dashboard", total_displayed / seconds,
                     total_displayed, seconds, total_captured / seconds, total_scans / seconds);
            samples = 0;
        }
    } else {
        samples = 0;
    }
    if (!samples) {
        total_displayed = total_captured = total_scans = 0;
        total_us = 0;
    }
    s_view_changed = false;
    return (int)((displayed * INT64_C(1000000) + elapsed_us / 2) / elapsed_us);
#endif
}

void panel_ui_preview(const void *pixels)
{
#if !CONFIG_WT_FACTORY_P4_UVC
    panel_scanout_view_t view = video_view();
    if (view != PANEL_SCANOUT_UI) {
        present(pixels, view);
    }
#else
    (void)pixels;
#endif
}

void panel_ui_poll(void)
{
    lv_timer_handler();
#if !CONFIG_WT_FACTORY_P4_UVC
    if (s_refresh_page) {
        lv_refr_now(NULL);
        s_refresh_page = false;
    }
    panel_scanout_view_t view = video_view();
    if (view == PANEL_SCANOUT_UI || view == PANEL_SCANOUT_BLACK) {
        present(NULL, view);
    }
#endif
}
