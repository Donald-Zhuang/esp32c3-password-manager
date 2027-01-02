#pragma once

/* 正式固件 LVGL 界面入口：创建界面并在调用任务中运行 LVGL 与按键循环。
 * 调用前 app_init()、lv_init()、lv_tick_set_cb() 和 board_display_create() 已完成。 */
void ui_lvgl_start(void);
