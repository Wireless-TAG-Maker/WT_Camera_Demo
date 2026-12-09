idf_component_register(SRCS "video.c" "usb_descriptors.c" INCLUDE_DIRS "include"
                       PRIV_REQUIRES media_jpeg_encoder esp_psram esp_hw_support esp_timer WHOLE_ARCHIVE)
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_get_property(tinyusb_lib espressif__tinyusb COMPONENT_LIB)
    target_include_directories(${tinyusb_lib} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/usb")
endif()
