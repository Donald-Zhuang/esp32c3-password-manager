# ESP32-C3 CORE + ST7789V3 320×172

这块板使用 ESP32-C3 CORE 与 1.47 寸 ST7789V3 横屏，来自同系列的 Wi‑Fi 屏幕硬件。基础功能代码与 Air10X 板共用，板级目录只保存这块屏和按键的差异。

| 项目 | 配置 |
|---|---|
| `BOARD_ID` | `esp32c3-core-st7789v3-320x172` |
| 屏幕 | ST7789V3，物理分辨率 320×172 |
| 显示总线 | SPI2，SCLK=GPIO2、MOSI=GPIO3、DC=GPIO6、CS=GPIO7、RST=GPIO10，20 MHz mode3 |
| 面板参数 | 厂商初始化序列；`MADCTL=0x70`，保留 `INVON`；列偏移 0、行偏移 34；RGB565 小端，不交换字节 |
| 五向键（左/右/上/下/中） | GPIO1 / GPIO0 / GPIO13 / GPIO19 / GPIO18，低有效、内部上拉 |
| 界面显示 | 160×80 逻辑界面按 2 倍最近邻放大到 320×160，上下各留 6 行居中 |
| 刷新方式 | 按 16 行一条带放大到 `320×16` 像素缓冲（10,240 B）后分条发送；除最后一条外，每条都等待传输完成后再生成下一条 |

当前正式固件沿用 160×80 界面布局再放大，因此文字比原生显示更柔和，也不会增加一屏的信息量。`firmware/prototypes/lvgl-320x172/` 中有一个独立构建的 LVGL 视觉原型，用来对照原生 320×172 界面；它不是正式固件的一部分，也不会读写保险库。

## 构建与烧录

```powershell
cd firmware
$env:PM_BOARD = 'esp32c3-core-st7789v3-320x172'
idf.py -B build/esp32c3-core-st7789v3-320x172 build
idf.py -B build/esp32c3-core-st7789v3-320x172 -p <端口> app-flash
```

这块板此前运行同系列的 Wi‑Fi 壁纸固件时，vault 分区也有残留字节。首次迁移需要先擦除 vault 分区再完整烧录，步骤见[固件说明](../../README.md)；之后只写 app，不要再次擦除 vault。
