cmake_minimum_required(VERSION 3.22)
set(FACTORY_BOARD "WT9932S31-TINY")
include("../cmake/factory.cmake")
project(wt9932s31_tiny_factory)

if(NOT CONFIG_WT_BSP_BOARD_NAME STREQUAL FACTORY_BOARD)
    message(FATAL_ERROR "This project requires ${FACTORY_BOARD}, sdkconfig selected ${CONFIG_WT_BSP_BOARD_NAME}")
endif()
