cmake_minimum_required(VERSION 3.16)

# 独立的 LVGL 视觉原型工程，只用于展示界面；不链接正式固件的保险库、BLE 或网页管理代码。
# 选择板级配置：$env:PM_BOARD='st7789v3-320x172' 或 'st7735s-160x80'
set(PM_BOARD "$ENV{PM_BOARD}" CACHE STRING "Prototype board profile under boards")
if(PM_BOARD STREQUAL "")
    set(PM_BOARD "st7789v3-320x172" CACHE STRING "Prototype board profile under boards" FORCE)
endif()
set(PM_BOARD_DIR "${CMAKE_CURRENT_LIST_DIR}/boards/${PM_BOARD}")
if(NOT EXISTS "${PM_BOARD_DIR}/display.c" OR NOT EXISTS "${PM_BOARD_DIR}/board_config.h")
    file(GLOB PM_BOARDS RELATIVE "${CMAKE_CURRENT_LIST_DIR}/boards" LIST_DIRECTORIES true "${CMAKE_CURRENT_LIST_DIR}/boards/*")
    message(FATAL_ERROR "未知原型板级配置 '${PM_BOARD}'。可选: ${PM_BOARDS}")
endif()
message(STATUS "原型板级配置: ${PM_BOARD} (${PM_BOARD_DIR})")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32c3_lvgl_prototype)
