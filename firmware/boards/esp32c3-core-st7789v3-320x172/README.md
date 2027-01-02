# ESP32-C3 CORE + ST7789V3 320×172

这块板使用 ESP32-C3 CORE 与 1.47 寸 ST7789V3 横屏，来自同系列的 Wi-Fi 屏幕硬件。基础业务代码与 Air10X 板共用，板级目录只保存这块屏、按键和显示适配的差异。

| 项目 | 配置 |
|---|---|
| `BOARD_ID` | `esp32c3-core-st7789v3-320x172` |
| 屏幕 | ST7789V3，物理分辨率与界面分辨率均为 320×172 |
| 显示总线 | SPI2，SCLK=GPIO2、MOSI=GPIO3、DC=GPIO6、CS=GPIO7、RST=GPIO10，40 MHz mode3 |
| 面板参数 | 厂商初始化序列；`MADCTL=0x70`，保留 `INVON`；列偏移 0、行偏移 34；RGB565 小端，不交换字节 |
| 界面 | LVGL 原生 320×172，字号 22 px 粗体、16 px 粗体、13 px 常规、11 px 常规（`pm_320_*`） |
| 显示缓冲 | 两块 320 × 16 像素 RGB565 局部缓冲，每块 10,240 字节，合计 20,480 字节；DMA 发送与绘制重叠 |
| 五向键（左/右/上/下/中） | GPIO1 / GPIO0 / GPIO13 / GPIO19 / GPIO18，低有效、内部上拉 |

界面元素与 160×80 板一一对应，但布局按 320×172 重新排布：页头 33 px，键盘每格 31 px，详情信息页用左侧标题卡片加右侧三行字段。字号和布局常量在 `ui_lvgl.c` 中按 `BOARD_PANEL_WIDTH >= 300` 选择。

## 构建与烧录

```powershell
cd firmware
$env:PM_BOARD = 'esp32c3-core-st7789v3-320x172'
idf.py -B build/esp32c3-core-st7789v3-320x172 build
idf.py -B build/esp32c3-core-st7789v3-320x172 -p <端口> app-flash
```

这块板此前运行同系列的 Wi-Fi 壁纸固件时，vault 分区也有残留字节。首次迁移需要先擦除 vault 分区再完整烧录，步骤见[固件说明](../../README.md)；之后只写 app，不要再次擦除 vault。
