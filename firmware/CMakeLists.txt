cmake_minimum_required(VERSION 3.16)

# Select a board profile under firmware/boards/<id>. The environment variable
# PM_BOARD wins (it also refreshes the cached value); otherwise keep -DPM_BOARD
# or fall back to the Air10X board. Use a separate build directory per board so
# sdkconfig/CMake caches never mix.
set(PM_BOARD_DEFAULT "air10x-st7735s-160x80")
if(DEFINED ENV{PM_BOARD} AND NOT "$ENV{PM_BOARD}" STREQUAL "")
    string(STRIP "$ENV{PM_BOARD}" PM_BOARD)
    set(PM_BOARD "${PM_BOARD}" CACHE STRING "Board profile under firmware/boards" FORCE)
elseif(NOT PM_BOARD)
    set(PM_BOARD "${PM_BOARD_DEFAULT}" CACHE STRING "Board profile under firmware/boards")
endif()
set(PM_BOARD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/boards/${PM_BOARD}")
if(NOT EXISTS "${PM_BOARD_DIR}/board_config.h" OR NOT EXISTS "${PM_BOARD_DIR}/display.c")
    file(GLOB _pm_board_dirs LIST_DIRECTORIES true RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/boards"
         "${CMAKE_CURRENT_SOURCE_DIR}/boards/*")
    string(JOIN ", " _pm_board_list ${_pm_board_dirs})
    message(FATAL_ERROR "未知板级配置 PM_BOARD='${PM_BOARD}'。可选: ${_pm_board_list}")
endif()
message(STATUS "板级配置: ${PM_BOARD} (${PM_BOARD_DIR})")

# Each native-resolution UI links only the font sizes it draws with. Kept
# separate from ui_lvgl/ui_lvgl.c, which picks fonts from BOARD_PANEL_WIDTH.
set(PM_UI_FONT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/main/ui_lvgl/fonts")
if(PM_BOARD MATCHES "320x172")
    set(PM_UI_FONTS
        "${PM_UI_FONT_DIR}/pm_320_22b.c"
        "${PM_UI_FONT_DIR}/pm_320_16b.c"
        "${PM_UI_FONT_DIR}/pm_320_13r.c"
        "${PM_UI_FONT_DIR}/pm_320_11r.c")
else()
    set(PM_UI_FONTS
        "${PM_UI_FONT_DIR}/pm_160_13b.c"
        "${PM_UI_FONT_DIR}/pm_160_10r.c"
        "${PM_UI_FONT_DIR}/pm_160_9r.c")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32c3_password_manager)
