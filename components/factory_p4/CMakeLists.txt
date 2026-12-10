set(requires factory_io esp_hal_lcd esp_psram esp_timer fatfs lvgl__lvgl nvs_flash esp_driver_jpeg esp_driver_ppa)
set(sources factory_p4.c panel_language.c panel_preview_mode.c panel_splash.c assets/panel_font.c panel_ui.c
    panel_wireless.c panel_wifi_qr.c panel_radio_art.c panel_mixer.c
    panel_brand.c panel_probe.c panel_files.c panel_photo_view.c panel_photo_canvas.c
    panel_playback.c panel_video_reader.c panel_video_view.c
    assets/gallery/gallery_icons.c assets/camera/camera_assets.c)
if(NOT CONFIG_WT_FACTORY_P4_UVC)
    list(APPEND sources panel_scanout.c panel_capture.c panel_capture_file.c panel_shutter.c
         panel_camera_prefs.c panel_camera_view.c panel_preview_hint.c)
endif()
if(CONFIG_WT_FACTORY_P4_SELECTABLE_PREVIEW)
    list(APPEND sources sc2336_preview.c)
endif()
idf_component_register(SRCS ${sources}
                       EMBED_FILES "assets/wireless_tag.bgra" "assets/splash_zh.bgra" "assets/splash_en.bgra"
                                   "assets/panel_glyphs.a4"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES ${requires} REQUIRED_IDF_TARGETS esp32p4)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/Kconfig")
# Only the P4 factory carries this IDF 6.1 workaround for an unplugged DSI panel.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_lcd_panel_io_rx_param")
if(CONFIG_WT_FACTORY_P4_SELECTABLE_PREVIEW)
    target_link_options(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=esp_cam_sensor_set_format" "-Wl,-u,__wrap_esp_cam_sensor_set_format")
endif()
