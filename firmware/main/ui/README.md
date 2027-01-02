# 旧版自绘 UI（不参与正式构建）

本目录是设备早期的自绘中文界面，采用固定的 160×80 逻辑画布和 RGB565 单帧缓冲，配套 `firmware/main/gfx/` 绘图库与 `firmware/main/fonts/` 四档点阵字库。当前正式固件只构建 `firmware/main/ui_lvgl/` 中的 LVGL 界面，`firmware/main/CMakeLists.txt` 不包含本目录的 `ui.c`，也不包含 `gfx.c`、`fonts.c` 和 `drivers/display.c`。本目录以及 `gfx/`、`fonts/`、`drivers/display.h` 只保留用于历史主机回归，不影响两块板上的实际界面。

## 文件与结构

| 文件 | 说明 |
|---|---|
| `ui.h` | 只有一个入口 `void ui_start(void)` |
| `ui.c` | 自建 UI 任务，轮询按键、维护 29 个页面和 12 类对话框的状态机，并在状态变化时请求重绘 |
| `../gfx/gfx.c`、`../gfx/gfx.h` | 绘制矩形、文本、进度条、截断与折行的软件绘图库，尺寸常量通过 `_Static_assert` 约束为 160×80 |
| `../fonts/fonts.c`、`../fonts/fonts.h` | 由 `firmware/tools/gen_fonts.py` 生成的四档 4 位灰度点阵字库（9 px 常规、10 px 常规、11 px 粗体、12 px 粗体），字符集为界面字符串字面量加上全部可打印 ASCII 和常用标点 |
| `../tools/gen_fonts.py`、`../tools/check_glyphs.py` | 旧字库的生成与一致性检查脚本；`check_glyphs.py --rebuild` 会校验码点升序、位图边界、`line_height` 和码点集合，并逐字节比对磁盘文件与生成结果 |

逻辑界面为横屏 160×80：页头 0–14、正文 15–64、页脚 65–79。`ui.c` 只通过 `drivers/display.h` 的 `display_init()`、`display_flush(fb)`、`display_wait_flush(ms)` 刷新整帧；不受当前板级驱动支持，因为正式板级代码 `boards/<板型>/display.c` 只实现 LVGL 的 `board_display_create()`。

## 按键与状态

按键来自 `drivers/keys.h` 的五向键事件（SHORT、LONG、REPEAT），中键长按 700 ms 产生 LONG，松手后不补发 SHORT。界面约定包括：中键长按在已解锁页面锁定、在对话框中等同取消、在详情和表单中返回；对话框默认选中左侧安全按钮，危险按钮在右侧；阻塞调用前先进入进度页并忽略按键；每次按键和每轮循环分别调用 `app_notify_activity()` 与 `app_tick()`；发现 `app_info_t.unlocked` 为假时清理敏感状态回到锁定页。

页面分为起始与认证（欢迎、建库、锁定、错误）、首页四个标签（全部、收藏、搜索、菜单）、详情信息与操作、表单、屏幕键盘、密码生成器、蓝牙菜单与配对发送、管理入口、设置、清除保险库等流程。页面划分与文案只对应旧界面，新界面以 `firmware/main/ui_lvgl/README.md` 为准。

## 与当前固件的接口关系

`ui.c` 使用的 `app.h`、`core/vault.h`、`ble/ble_hid.h` 接口仍在当前固件中，因此它仍可被主机桩编译。旧界面假定 `display.h` 的整帧接口可用，这一层只在 `tests/ui/stub/` 中保留替代头文件，正式构建不再使用。修改 app、vault 或 ble 的公开接口时，若删除或改动了 `ui.c` 引用的函数，需要同步处理这个目录，`tests/ui/` 才能继续编译。

## 字库与生成

旧字库只有在修改旧界面文案时才需要重新生成：

```powershell
python firmware/tools/gen_fonts.py
python firmware/tools/check_glyphs.py --rebuild
```

生成器需要系统 Python、Pillow 以及 Windows 字体目录中的微软雅黑常规体和粗体。正式 LVGL 界面的字体不使用这两个脚本，见 `firmware/main/ui_lvgl/README.md`。

## 主机回归

`tests/ui/` 用桩替代 FreeRTOS、app、vault、BLE、显示和按键驱动，直接编译 `ui.c`、`gfx.c`、`fonts.c`，把 160×80 帧缓冲导出为 PNG 并注入按键检查页面流程。它只覆盖这套旧界面，不代表当前 LVGL 界面。运行方式、命令表和已有场景见 `tests/ui/README.md`。
