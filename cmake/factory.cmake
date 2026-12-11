# Each entry project selects its board before loading ESP-IDF.
get_filename_component(factory_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(factory_components "${factory_root}/components")
set(board_dir "${factory_components}/wt_bsp/boards/${FACTORY_BOARD}")
file(READ "${board_dir}/board.json" board_json)
string(JSON factory_target GET "${board_json}" target)
if(DEFINED IDF_TARGET AND NOT IDF_TARGET STREQUAL factory_target)
    message(FATAL_ERROR "${FACTORY_BOARD} requires ${factory_target}, requested ${IDF_TARGET}")
endif()
set(IDF_TARGET "${factory_target}")
set(EXTRA_COMPONENT_DIRS
    "${factory_components}/wt_bsp"
    "${factory_components}/factory_io"
    "${factory_components}/wt_pipeline"
    "${factory_components}/media_jpeg_encoder")
if(IDF_TARGET STREQUAL "esp32p4")
    list(APPEND EXTRA_COMPONENT_DIRS "${factory_components}/factory_p4")
else()
    list(APPEND EXTRA_COMPONENT_DIRS "${factory_components}/factory_video")
endif()
# Append optional overrides after the project's normal defaults (e.g. CI configurations).
set(factory_overrides ${SDKCONFIG_DEFAULTS})
set(SDKCONFIG_DEFAULTS "${board_dir}/sdkconfig.defaults" "${factory_root}/cmake/sdkconfig.common")
if(IDF_TARGET STREQUAL "esp32p4")
    list(APPEND SDKCONFIG_DEFAULTS "${factory_root}/cmake/sdkconfig.p4")
endif()
list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig.defaults" ${factory_overrides})
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)

# Apply the same flags when IDF configures components in the app and in its
# separate bootloader project, after each project's Kconfig has been loaded.
set(CMAKE_PROJECT_esp-idf_INCLUDE "${CMAKE_CURRENT_LIST_DIR}/release.cmake")
idf_build_set_property(EXTRA_CMAKE_ARGS "-DCMAKE_PROJECT_esp-idf_INCLUDE=${CMAKE_PROJECT_esp-idf_INCLUDE}" APPEND)
