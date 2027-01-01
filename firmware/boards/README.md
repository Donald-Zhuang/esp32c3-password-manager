# 板级配置

基础业务代码、保险库、BLE、管理入口和 160×80 界面布局都在 `firmware/main/` 中共用；各板只在 `firmware/boards/<板型>/` 中放置自己的硬件参数与显示实现。

## 现有板型

| 目录 / `PM_BOARD` | 硬件 | 说明 |
|---|---|---|
| `air10x-st7735s-160x80` | ESP32-C3 CORE + Air10X 扩展板（0.96 寸 ST7735S） | [板卡说明](air10x-st7735s-160x80/README.md) |
| `esp32c3-core-st7789v3-320x172` | ESP32-C3 CORE + 1.47 寸 ST7789V3 | [板卡说明](esp32c3-core-st7789v3-320x172/README.md)；当前把 160×80 逻辑界面放大 2 倍 |

## 每个板目录的约定

- `board_config.h`：板名、屏幕物理尺寸与像素窗口参数、逻辑界面尺寸、SPI2 引脚与速率、MADCTL、行列偏移、五向键 GPIO，以及是否需要反显。
- `display.c`：实现 `main/drivers/display.h` 中的接口：

```c
void display_init(void);
esp_err_t display_flush(uint16_t *framebuffer);
bool display_wait_flush(uint32_t timeout_ms);
```

- `display_flush()` 提交一帧或第一批条带；调用方在下一帧重绘前必须调用 `display_wait_flush()` 等待完成。Air10X 板会原地交换帧缓冲的字节序，ST7789V3 板只读取帧缓冲。
- 当前界面代码用 `_Static_assert` 要求 `BOARD_UI_WIDTH == 160`、`BOARD_UI_HEIGHT == 80`。新增更高物理分辨率的板时，如果仍复用同一界面布局，应像 ST7789V3 板一样只做显示端放大；要新增原生布局，需要另行实现界面层，不能只改 `board_config.h`。
- 五向键引脚由 `main/drivers/keys.c` 从 `BOARD_KEY_*_GPIO` 读取，消抖、长按与连发时序不放在板目录里。
- 板目录不保存任何凭据、密钥或设备专属的 Wi‑Fi/BLE 配置；这些仍是运行时数据。

## 选择与构建

`firmware/CMakeLists.txt` 按以下顺序确定板型：环境变量 `PM_BOARD`（优先）→ `-DPM_BOARD=...` 或已有 CMake 缓存 → 默认 `air10x-st7735s-160x80`。选定后会检查 `boards/<板型>/board_config.h` 与 `display.c` 是否存在，不存在会列出可用目录并令配置失败。

```powershell
cd firmware
$env:PM_BOARD = 'air10x-st7735s-160x80'
idf.py -B build/air10x-st7735s-160x80 build

$env:PM_BOARD = 'esp32c3-core-st7789v3-320x172'
idf.py -B build/esp32c3-core-st7789v3-320x172 build
```

板型会写入 CMake 缓存。切换板型时请换一个构建目录；如果复用同一目录，需显式传入新的 `-DPM_BOARD=<板型>` 或清掉该目录的缓存。烧录只需 `idf.py -B build/<板型> -p <端口> app-flash`；首次从其它固件迁移的擦除步骤与登录说明见[固件说明](../README.md)。

## 新增一块板

1. 在 `firmware/boards/` 新建目录，复制最接近的 `board_config.h` 与 `display.c`。
2. 修改 `BOARD_ID`、`BOARD_NAME`、物理屏尺寸、UI 缩放与偏移、SPI 引脚/速率、控制器初始化与五向键 GPIO。
3. 用新板型构建并在实机核对方向、颜色、像素偏移和按键映射。`tests/ui/stub/board_config.h` 仅提供主机 UI 走查所需的逻辑尺寸；若新板改变了共享宏，需要同步更新该桩头文件。
4. 在本目录和根 [README](../../README.md) 的板卡列表中加入新板，并补充对应说明。

`firmware/prototypes/lvgl-320x172/` 是独立的 LVGL 原型工程，有自己的 `boards/` 副本，不参与正式固件的选板与构建。
