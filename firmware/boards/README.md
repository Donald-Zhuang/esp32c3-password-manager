# 板级配置

基础业务代码、保险库、BLE、管理入口与界面逻辑都在 `firmware/main/` 中共用；各板只在 `firmware/boards/<板型>/` 中放置自己的硬件参数与 LVGL 显示适配。界面按屏幕原生分辨率绘制，160×80 与 320×172 各有一套布局常量和字号，不做放大或缩放。

## 现有板型

| 目录 / `PM_BOARD` | 硬件 | 说明 |
|---|---|---|
| `air10x-st7735s-160x80` | ESP32-C3 CORE + Air10X 扩展板（0.96 寸 ST7735S） | 原生 160×80 界面；[板卡说明](air10x-st7735s-160x80/README.md) |
| `esp32c3-core-st7789v3-320x172` | ESP32-C3 CORE + 1.47 寸 ST7789V3 | 原生 320×172 界面；[板卡说明](esp32c3-core-st7789v3-320x172/README.md) |

## 每个板目录的约定

- `board_config.h`：板名、物理屏尺寸（`BOARD_PANEL_WIDTH/HEIGHT`）、SPI2 引脚与速率、`MADCTL`、行列偏移、颜色顺序（`BOARD_LCD_BGR`）、字节序交换（`BOARD_LCD_BIG_ENDIAN`）、五向键 GPIO，以及旧版界面保留的 `BOARD_UI_*` 逻辑尺寸宏。
- `display.c`：实现 `main/ui_lvgl/board_display.h` 中的接口：

```c
lv_display_t *board_display_create(void);
```

  创建 LVGL 显示对象（原生分辨率、RGB565），配置两块 `BOARD_PANEL_WIDTH × 16` 像素的局部刷新缓冲，并注册刷新回调与等待回调。刷新回调把脏区交给 `esp_lcd_panel_draw_bitmap()` 后立即返回；面板传输完成中断释放完成信号量；等待回调在复用缓冲前取该信号量（超时 200 ms），取到后调用 `lv_display_flush_ready()`。`BOARD_LCD_BIG_ENDIAN` 为 1 时先在缓冲内交换 RGB565 字节序；为 0 时不交换。`main.c` 在 `lv_init()` 之后、`ui_lvgl_start()` 之前调用 `board_display_create()`。
- 界面内部用 `BOARD_PANEL_WIDTH >= 300` 选择 320 布局（四号字体、33 px 页头、31 px 键盘格）或 160 布局（三号字体、15 px 页头、16 px 键盘格），其余位置按这两套常量推导。新增不同分辨率的屏幕时，需要同时提供对应字号并在 `ui_lvgl.c` 中增加布局分支，只改 `board_config.h` 不够。
- 五向键引脚由 `main/drivers/keys.c` 从 `BOARD_KEY_*_GPIO` 读取，消抖、长按与连发时序不放在板目录里。
- 板目录不保存任何凭据、密钥或设备专属的 Wi-Fi/BLE 配置；这些仍是运行时数据。
- `tests/ui/stub/board_config.h` 只服务旧版自绘界面，提供 `BOARD_UI_WIDTH/HEIGHT` 等宏；旧界面相关宏改动时同步该桩文件。新界面由 LVGL 和板目录的 `display.c` 驱动，不使用该桩。

## 选择与构建

`firmware/CMakeLists.txt` 按以下顺序确定板型：环境变量 `PM_BOARD`（优先）→ `-DPM_BOARD=...` 或已有 CMake 缓存 → 默认 `air10x-st7735s-160x80`。选定后会检查 `boards/<板型>/board_config.h` 与 `display.c` 是否存在，不存在会列出可用目录并令配置失败；再按板型选择 `main/ui_lvgl/fonts/` 中对应的字体文件，320 板用 `pm_320_*`，其它板用 `pm_160_*`。

```powershell
cd firmware
$env:PM_BOARD = 'air10x-st7735s-160x80'
idf.py -B build/air10x-st7735s-160x80 build

$env:PM_BOARD = 'esp32c3-core-st7789v3-320x172'
idf.py -B build/esp32c3-core-st7789v3-320x172 build
```

板型会写入 CMake 缓存。切换板型时请换一个构建目录；如果复用同一目录，需显式传入新的 `-DPM_BOARD=<板型>` 或清掉该目录的缓存。烧录只需 `idf.py -B build/<板型> -p <端口> app-flash`；首次从其它固件迁移的擦除步骤与登录说明见[固件说明](../README.md)。

## 新增一块板

1. 在 `firmware/boards/` 新建目录，复制最接近的 `board_config.h` 与 `display.c`。目录名就是 `PM_BOARD` 的取值。
2. 修改 `BOARD_ID`、`BOARD_NAME`、物理屏尺寸、SPI 引脚与速率、`MADCTL`、偏移、颜色顺序、字节序与五向键 GPIO；核对控制器的初始化序列。
3. 若屏幕分辨率与现有两种不同，补上 `ui_lvgl.c` 的布局分支与对应字体，并在 `firmware/CMakeLists.txt` 中按板型选中这些字体。
4. 用新板型构建并在板子上核对方向、颜色、像素偏移、刷新与按键映射。
5. 在本目录和根 [README](../../README.md) 的板卡列表中加入新板，并补充板卡说明。
