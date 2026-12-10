/**
 * @file panel_ui.c
 * @brief Render the factory dashboard, touch controls and a rotatable live preview.
 */
#include "panel_ui.h"
#include "panel_files.h"
#include "panel_language.h"
#include "panel_mixer.h"
#include "panel_photo_canvas.h"
#include "panel_scanout.h"
#include "panel_video_view.h"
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
#include "panel_preview_hint.h"
#include "panel_shutter.h"
#endif

#define STRIP_ROWS 24
#define HISTORY_BARS 12

static const char *TAG = "panel_ui";
LV_IMAGE_DECLARE(panel_brand_logo);
static lv_obj_t *s_live_dot, *s_live_text, *s_rate, *s_history_bars[HISTORY_BARS];
static lv_obj_t *s_resolution;
static unsigned s_displayed_height;
static uint8_t s_history[HISTORY_BARS];
static lv_obj_t *s_title, *s_language, *s_sensor_title, *s_frame_title, *s_rate_title, *s_touch_title, *s_touch_state;
static lv_obj_t *s_storage_title;
static bool s_camera_sampled, s_camera_ready;
static int64_t s_language_error_until;
static lv_obj_t *s_dashboard, *s_wireless_page;
static lv_obj_t *s_disk_total, *s_disk_free, *s_disk_used;
static lv_obj_t *s_files_link;
static int s_disk_track_width;
static bool s_disk_mounted, s_refresh_space, s_wait_files;
static bool s_disk_check_running;
static atomic_bool s_disk_check_done;
static factory_disk_t s_disk_space, s_displayed_space;
static esp_err_t s_disk_check_error;
static wt_bsp_touch_t s_touch;
static bool s_touch_ok;
static EXT_RAM_BSS_ATTR uint8_t s_draw[PANEL_WIDTH * STRIP_ROWS * 3] __attribute__((aligned(64)));
#if !CONFIG_WT_FACTORY_P4_UVC
static lv_obj_t *s_preview, *s_missing, *s_fullscreen, *s_full_hint;
static bool s_refresh_page, s_view_changed;
static esp_err_t s_present_error;
#else
static lv_obj_t *s_usb_title, *s_usb_mode;
#endif

static void toggle_language(lv_event_t *event);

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
    panel_scanout_patch(area->x1, area->y1, lv_area_get_width(area), lv_area_get_height(area), pixels,
                        lv_display_get_buf_active(display)->header.stride,
                        lv_display_get_color_format(display) == LV_COLOR_FORMAT_ARGB8888);
#endif
    lv_display_flush_ready(display);
}

static void refresh_touch_state(void)
{
    const char *state = s_touch_ok ? panel_text("就绪", "Ready") :
                        s_touch ? panel_text("故障", "Fault") : panel_text("离线", "Offline");
    panel_set_text(s_touch_state, state);
    lv_obj_set_style_text_color(s_touch_state, lv_color_hex(s_touch_ok ? PAPER : ALERT), 0);
}

static void read_touch(lv_indev_t *input, lv_indev_data_t *data)
{
    wt_bsp_touch_point_t points[2];
    uint8_t count = 0;
    esp_err_t err = wt_bsp_touch_read_points(s_touch, points, 2, &count);
    if (s_touch_ok && err != ESP_OK) {
        ESP_LOGW(TAG, "Touch read failed: %s", esp_err_to_name(err));
    }
    if (s_touch_ok != (err == ESP_OK)) {
        s_touch_ok = err == ESP_OK;
        if (s_touch_state) refresh_touch_state();
    }
    lv_point_t contacts[2];
    for (uint8_t i = 0; i < count; ++i) {
        contacts[i] = (lv_point_t){points[i].x, points[i].y};
    }
    if (panel_photo_canvas_pinch(contacts, count)) lv_indev_wait_release(input);
    data->state = count ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (data->state == LV_INDEV_STATE_PRESSED) {
        data->point = contacts[0];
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
    lv_image_set_scale(logo, 176);
    lv_obj_set_pos(logo, 18, 20);
    s_title = panel_label(root, "", 176, 11, &lv_font_montserrat_20, PAPER);
    panel_label(root, board, 177, 39, LV_FONT_DEFAULT, MUTED);
    lv_obj_t *badge = panel_box(root, 332, 19, 83, 30, SURFACE, 15);
    s_live_dot = panel_box(badge, 5, 12, 6, 6, MUTED, 3);
    s_live_text = panel_label(badge, "", 14, 0, LV_FONT_DEFAULT, PAPER);
    lv_obj_align(s_live_text, LV_ALIGN_LEFT_MID, 14, 0);

    lv_obj_t *language = panel_box(root, 422, 19, 44, 30, SURFACE, 8);
    lv_obj_set_style_border_width(language, 1, 0);
    lv_obj_set_style_border_color(language, lv_color_hex(EDGE), 0);
    lv_obj_set_style_bg_color(language, lv_color_hex(EDGE), LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(language, 8);
    panel_bind_click(language, toggle_language);
    s_language = panel_label(language, "", 0, 0, LV_FONT_DEFAULT, ACCENT);
    lv_obj_center(s_language);
}

#if !CONFIG_WT_FACTORY_P4_UVC
static void refresh_video_view(void)
{
    s_refresh_page = true;
    s_view_changed = true;
}

static void camera_screen_changed(lv_event_t *event)
{
    /* A screen load invalidates the entire LVGL canvas. Rebind the partial
       drawing buffer so LVGL also recalculates its stride and height. */
    lv_display_t *display = lv_obj_get_display(s_fullscreen);
    bool enter = lv_event_get_code(event) == LV_EVENT_SCREEN_LOADED;
    lv_display_set_color_format(display, enter ? LV_COLOR_FORMAT_ARGB8888 : LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(display, s_draw, NULL, sizeof(s_draw), LV_DISPLAY_RENDER_MODE_PARTIAL);
    refresh_video_view();
}

static void enter_preview(lv_event_t *event)
{
    (void)event;
    panel_shutter_enter();
    panel_shutter_update(s_camera_ready, s_disk_mounted);
    lv_screen_load(s_fullscreen);
}

static void leave_preview(void)
{
    panel_shutter_leave();
    s_refresh_space = s_disk_mounted;
    lv_screen_load(s_dashboard);
}
#endif

static void refresh_resolution(void)
{
    unsigned height = P4_CAMERA_HEIGHT;
    if (s_displayed_height == height) return;
    s_displayed_height = height;
    lv_label_set_text_fmt(s_resolution, "%up", height);
    memset(s_history, 0, sizeof(s_history));
#if !CONFIG_WT_FACTORY_P4_UVC
    s_view_changed = true;
#endif
}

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
    s_missing = panel_label(view, "", 0, 0, &lv_font_montserrat_20, MUTED);
    lv_obj_center(s_missing);
    s_full_hint = panel_preview_hint_create(view);
    panel_bind_click(view, enter_preview);
    s_fullscreen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_fullscreen);
    lv_obj_set_style_bg_opa(s_fullscreen, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(s_fullscreen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fullscreen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fullscreen, camera_screen_changed, LV_EVENT_SCREEN_LOADED, NULL);
    lv_obj_add_event_cb(s_fullscreen, camera_screen_changed, LV_EVENT_SCREEN_UNLOADED, NULL);
    panel_shutter_create(s_fullscreen, storage_present, leave_preview);
#else
    (void)storage_present;
    s_usb_title = panel_label(view, "", 0, 0, &lv_font_montserrat_28, PAPER);
    lv_obj_align(s_usb_title, LV_ALIGN_CENTER, 0, -13);
    s_usb_mode = panel_label(view, "", 0, 0, LV_FONT_DEFAULT, ACCENT);
    lv_obj_align(s_usb_mode, LV_ALIGN_CENTER, 0, 20);
#endif
    lv_obj_t *rail = panel_box(frame, 369, 1, 82, 276, SURFACE, 0);
    s_sensor_title = panel_label(rail, "", 7, 11, LV_FONT_DEFAULT, MUTED);
    panel_label(rail, "SC2336", 7, 32, LV_FONT_DEFAULT, PAPER);
    panel_box(rail, 7, 60, 67, 1, EDGE, 0);
    s_frame_title = panel_label(rail, "", 7, 70, LV_FONT_DEFAULT, MUTED);
    s_resolution = panel_label(rail, "", 7, 91, LV_FONT_DEFAULT, PAPER);
    refresh_resolution();
    panel_box(rail, 7, 119, 67, 1, EDGE, 0);
    s_rate_title = panel_label(rail, "", 7, 129, LV_FONT_DEFAULT, MUTED);
    s_rate = panel_label(rail, "--", 6, 148, &lv_font_montserrat_28, ACCENT);
    for (size_t i = 0; i < HISTORY_BARS; ++i) {
        s_history_bars[i] = panel_box(rail, 7 + i * 6, 204, 4, 2, EDGE, 0);
    }
    panel_box(rail, 7, 219, 67, 1, EDGE, 0);
    s_touch_title = panel_label(rail, "", 7, 228, LV_FONT_DEFAULT, MUTED);
    s_touch_state = panel_label(rail, "", 7, 249, LV_FONT_DEFAULT, PAPER);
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

static void refresh_files_link(void)
{
    const char *text;
    if (s_wait_files) {
        text = panel_text("检测中…", "Checking...");
#if !CONFIG_WT_FACTORY_P4_UVC
        if (s_disk_mounted && !s_disk_check_running && panel_capture_status().state != PANEL_CAPTURE_IDLE) {
            text = panel_text("保存中…", "Saving...");
        }
#endif
    } else {
        text = s_disk_mounted ? panel_text("文件  " LV_SYMBOL_RIGHT, "Files  " LV_SYMBOL_RIGHT)
                              : panel_text("重试", "Retry");
    }
    panel_set_text(s_files_link, text);
}

static void cancel_files_wait(lv_event_t *event)
{
    (void)event;
    if (s_wait_files) {
        s_wait_files = false;
        refresh_files_link();
    }
}

static void open_files(lv_event_t *event)
{
    (void)event;
    if (!s_disk_mounted || s_disk_check_running) {
        s_wait_files = true;
        s_refresh_space = !s_disk_check_running;
        refresh_files_link();
        return;
    }
#if !CONFIG_WT_FACTORY_P4_UVC
    if (panel_capture_status().state != PANEL_CAPTURE_IDLE) {
        s_refresh_space = true;
        s_wait_files = true;
        refresh_files_link();
        return;
    }
#endif
    cancel_files_wait(NULL);
    show_files();
}

static void refresh_space_labels(void)
{
    int fill_width = 0;
    if (s_disk_mounted && s_displayed_space.total_bytes) {
        char total[32], free_gb[32], available[48];
        const uint64_t capacity = s_displayed_space.total_bytes;
        factory_format_gb(total, sizeof(total), capacity);
        factory_format_gb(free_gb, sizeof(free_gb), s_displayed_space.free_bytes);
        snprintf(available, sizeof(available), panel_text("可用 %s", "%s free"), free_gb);
        panel_set_text(s_disk_total, total);
        panel_set_text(s_disk_free, available);
        uint64_t used = capacity - LV_MIN(s_displayed_space.free_bytes, capacity);
        if (used) {
            fill_width = LV_MAX(2, (int)(used * s_disk_track_width / capacity));
        }
    } else {
        panel_set_text(s_disk_total, panel_text("未插卡", "No card"));
        panel_set_text(s_disk_free, panel_text("不可用", "Unavailable"));
    }
    lv_obj_set_style_text_color(s_disk_total, lv_color_hex(s_disk_mounted ? PAPER : ALERT), 0);
    lv_obj_set_width(s_disk_used, fill_width);
}

static void make_storage(lv_obj_t *root, const factory_disk_t *disk, int width)
{
    s_disk_mounted = disk != NULL;
    if (disk) s_displayed_space = *disk;
    s_refresh_space = !s_disk_mounted;
    lv_obj_t *card = panel_box(root, 14, 527, width, 99, SURFACE, 9);
    s_storage_title = panel_label(card, "", 12, 9, LV_FONT_DEFAULT, MUTED);
    s_files_link = panel_label(card, "", 0, 0, LV_FONT_DEFAULT, ACCENT);
    lv_obj_align(s_files_link, LV_ALIGN_TOP_RIGHT, -12, 9);
    panel_bind_click(card, open_files);
    s_disk_total = panel_label(card, "", 12, 28, &lv_font_montserrat_28, PAPER);
    s_disk_free = panel_label(card, "", 13, 63, LV_FONT_DEFAULT, MUTED);
    s_disk_track_width = width - 24;
    lv_obj_t *track = panel_box(card, 12, 85, s_disk_track_width, 4, EDGE, 2);
    s_disk_used = panel_box(track, 0, 0, 0, 4, ACCENT, 2);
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
        if (s_disk_mounted) s_displayed_space = s_disk_space;
        refresh_space_labels();
        if (s_disk_mounted && !was_mounted) {
            ESP_LOGI(TAG, "SD mounted after retry");
        } else if (!s_disk_mounted) {
            ESP_LOGW(TAG, "SD check failed: %s", esp_err_to_name(s_disk_check_error));
        }
        bool open = s_wait_files && s_disk_mounted && lv_screen_active() == s_dashboard;
        s_wait_files = false;
        refresh_files_link();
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

static void refresh_camera_text(void)
{
    const char *state = panel_text("启动", "START");
    if (s_camera_sampled) {
        state = s_camera_ready ? panel_text("实时", "LIVE") : panel_text("无信号", "NO FEED");
    }
    panel_set_text(s_live_text, state);
#if !CONFIG_WT_FACTORY_P4_UVC
    panel_set_text(s_missing, s_camera_sampled ? panel_text("无相机信号", "No camera signal")
                                               : panel_text("等待相机", "Waiting for camera"));
#endif
}

static void refresh_language_button(void)
{
    bool failed = s_language_error_until != 0;
    panel_set_text(s_language, failed ? panel_text("重试", "Retry") : panel_text("EN", "中文"));
    lv_obj_set_style_text_color(s_language, lv_color_hex(failed ? ALERT : ACCENT), 0);
}

static void refresh_dashboard_text(void)
{
    refresh_language_button();
    panel_set_text(s_title, panel_text("视觉监控", "Vision monitor"));
    panel_set_text(s_sensor_title, panel_text("传感器", "SENSOR"));
    panel_set_text(s_frame_title, panel_text("分辨率", "FRAME"));
    panel_set_text(s_rate_title, panel_text("帧率", "FPS"));
    panel_set_text(s_touch_title, panel_text("触摸", "TOUCH"));
    panel_set_text(s_storage_title, panel_text(LV_SYMBOL_SD_CARD "   存储卡", LV_SYMBOL_SD_CARD "   STORAGE"));
#if CONFIG_WT_FACTORY_P4_UVC
    panel_set_text(s_usb_title, panel_text(LV_SYMBOL_USB "   USB 相机", LV_SYMBOL_USB "   USB camera"));
    panel_set_text(s_usb_mode, panel_text("MJPEG 输出", "MJPEG output"));
#else
    panel_preview_hint_set_text(s_full_hint, panel_text("全屏", "Full screen"));
#endif
    refresh_camera_text();
    refresh_touch_state();
    refresh_files_link();
    refresh_space_labels();
    panel_mixer_refresh_language();
}

static void toggle_language(lv_event_t *event)
{
    (void)event;
    esp_err_t err = panel_language_set(!panel_language_english());
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Save display language: %s", esp_err_to_name(err));
        s_language_error_until = esp_timer_get_time() + 2500000;
        refresh_language_button();
        return;
    }
    s_language_error_until = 0;
    refresh_dashboard_text();
    if (s_wireless_page) panel_wireless_refresh_language();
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
#if LV_USE_TJPGD
    /* Gallery JPEGs are decoded by panel_photo_view's worker. LVGL only
       sees native bitmaps, so keep its 4 KiB JPEG probe off the UI stack. */
    lv_tjpgd_deinit();
#endif
    lv_tick_set_cb(tick_ms);
    lv_display_t *display = lv_display_create(PANEL_WIDTH, PANEL_HEIGHT);
    ESP_RETURN_ON_FALSE(display, ESP_ERR_NO_MEM, TAG, "Create LVGL display");
    lv_display_set_user_data(display, dsi);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(display, s_draw, NULL, sizeof(s_draw), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
#if !CONFIG_WT_FACTORY_P4_UVC
    lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(display), LV_OPA_TRANSP, 0);
#endif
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
    refresh_dashboard_text();
    ESP_RETURN_ON_ERROR(wt_bsp_dsi_set_brightness(dsi, PANEL_BACKLIGHT_PERCENT), TAG, "Set display brightness");
#if !CONFIG_WT_FACTORY_P4_UVC
    ESP_RETURN_ON_ERROR(panel_scanout_start(dsi, lv_canvas_get_draw_buf(s_full_hint)->data),
                        TAG, "Start camera scanout");
    refresh_video_view();
#endif
    lv_refr_now(display);
    return ESP_OK;
}

void panel_ui_status(bool camera_ready, int fps, const factory_wifi_status_t *wifi)
{
    refresh_resolution();
    poll_disk();
    if (s_language_error_until && esp_timer_get_time() >= s_language_error_until) {
        s_language_error_until = 0;
        refresh_language_button();
    }
    if (!s_camera_sampled || s_camera_ready != camera_ready) {
        s_camera_sampled = true;
        s_camera_ready = camera_ready;
        refresh_camera_text();
        lv_obj_set_style_bg_color(s_live_dot, lv_color_hex(camera_ready ? ACCENT : ALERT), 0);
#if !CONFIG_WT_FACTORY_P4_UVC
        refresh_video_view();
        if (camera_ready) {
            lv_obj_add_flag(s_missing, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(s_missing, LV_OBJ_FLAG_HIDDEN);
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
    if (active == s_fullscreen) {
        if (panel_shutter_blackout()) {
            return PANEL_SCANOUT_BLACK;
        }
        return s_camera_ready ? PANEL_SCANOUT_FULL : PANEL_SCANOUT_NO_SIGNAL;
    }
    if (!s_camera_ready) {
        return PANEL_SCANOUT_UI;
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
#if !CONFIG_WT_FACTORY_P4_UVC
    panel_capture_poll();
    panel_shutter_poll();
#endif
    lv_timer_handler();
#if !CONFIG_WT_FACTORY_P4_UVC
    if (s_refresh_page) {
        lv_refr_now(NULL);
        s_refresh_page = false;
    }
    panel_scanout_view_t view = video_view();
    if (view == PANEL_SCANOUT_UI || view == PANEL_SCANOUT_BLACK || view == PANEL_SCANOUT_NO_SIGNAL) {
        present(NULL, view);
    }
#endif
    /* A full playback redraw can take longer than a CSI frame period. With
       CSI already queued, acquisition no longer blocks this task for idle. */
    if (panel_video_view_active()) vTaskDelay(1);
}
