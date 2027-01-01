# Air10X + ST7735S 160×80

ESP32-C3 CORE 通过 Air10X 扩展板连接 0.96 寸 ST7735S 横屏，是本项目最早使用的板型，也是未设置 `PM_BOARD` 时的默认配置。

| 项目 | 配置 |
|---|---|
| `BOARD_ID` | `air10x-st7735s-160x80` |
| 屏幕 | ST7735S，物理分辨率与逻辑界面均为 160×80 |
| 显示总线 | SPI2，SCLK=GPIO2、MOSI=GPIO3、DC=GPIO6、CS=GPIO7、RST=GPIO10，20 MHz mode3 |
| 面板参数 | `MADCTL=0x68`（MX、MV、BGR），保留 `INVON`；列偏移 1、行偏移 26 |
| 像素格式 | RGB565；`display_flush()` 原地交换字节序后交给 LCD 驱动 |
| 五向键（左/右/上/下/中） | GPIO5 / GPIO9 / GPIO8 / GPIO13 / GPIO4，低有效、内部上拉 |
| 界面刷新 | 直接输出 160×80 帧缓冲，无缩放 |

颜色顺序为 BGR 是这块屏的实测结果，修正记录见[实现进度](../../../docs/development-log/实现进度.md)。屏参的具体寄存器初始化在 `display.c` 中，窗口偏移来自该屏的实际可视区域，换屏或换模组时需要重新核对。

## 构建与烧录

```powershell
cd firmware
$env:PM_BOARD = 'air10x-st7735s-160x80'
idf.py -B build/air10x-st7735s-160x80 build
idf.py -B build/air10x-st7735s-160x80 -p <端口> app-flash
```

首次从旧的待办固件迁移时，先按[固件说明](../../README.md)擦除 vault 分区再完整烧录；之后只写 app，不要再次擦除 vault。
