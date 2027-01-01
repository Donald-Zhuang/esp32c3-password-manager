# 合宙 ESP32-C3 CORE 开发板参考资料

本目录保存合宙官方 ESP32-C3 CORE 开发板的说明、原理图和尺寸资料，用于核对板载外设占用、启动脚和可用 GPIO。归档日期：2026-12-31。

- 官方说明页：<https://docs.openluat.com/esp32/esp32c3/board/>
- 官方硬件资料页：<https://docs.openluat.com/esp32/esp32c3/hardware/>
- 当前项目使用的是带 CH343 USB 转串口的**经典款**：现有工程日志为 `UART0 / CH343 115200`；Windows 中 COM6 的设备记录为 `USB-Enhanced-SERIAL CH343`（`VID_1A86&PID_55D3`）。归档时该设备不在线。

PDF 文件保留官方原件，未改动；`board-guide.md` 由官方说明页离线转录，图片路径改为本地副本，转录时去掉了网页导航/CSS/脚本。官方资料与工程的关系以官方原文为准。

## 文件清单

| 文件 | 内容 | 官方来源 |
| --- | --- | --- |
| [`board-guide.md`](board-guide.md) | 开发板说明离线转录：型号差异、32 针引脚表、供电、LED、按键、Flash 与使用注意事项 | [ESP32C3核心板说明](https://docs.openluat.com/esp32/esp32c3/board/) |
| [`CORE-ESP32-C3经典开发板原理图_V1.2.pdf`](CORE-ESP32-C3经典开发板原理图_V1.2.pdf) | 经典款原理图（带 CH343；16 脚 USB 转串口芯片 U4） | [官方 PDF](https://cdn.openluat-luatcommunity.openluat.com/attachment/CORE-ESP32-C3%E8%AE%BE%E8%AE%A1%E5%8E%9F%E7%90%86%E5%9B%BE_V1.2.pdf) |
| [`CORE-ESP32-C3简约开发板原理图.pdf`](CORE-ESP32-C3简约开发板原理图.pdf) | 简约款新版原理图（无串口桥，Type-C 直连 ESP32-C3 的 GPIO18/19） | [官方 PDF](https://cdn.openluat-luatcommunity.openluat.com/attachment/20220609213416069_CORE-ESP32-A12.pdf)（原文件名 `20220609213416069_CORE-ESP32-A12.pdf`） |
| [`CORE-ESP32-C3参考尺寸_V1.2.pdf`](CORE-ESP32-C3参考尺寸_V1.2.pdf) | 开发板机械尺寸图 | [官方 PDF](https://cdn.openluat-luatcommunity.openluat.com/attachment/CORE-ESP32-C3%E5%8F%82%E8%80%83%E5%B0%BA%E5%AF%B8_V1.2.pdf) |

`images/` 中的图片均来自上述官方说明页，仅将文件名改为便于检索的名称：

| 本地文件 | 官方原文件 | 内容 |
| --- | --- | --- |
| [`images/board-pinout.png`](images/board-pinout.png) | `../img/20221023.png` | 开发板正反面实拍与 PinOut 示意图 |
| [`images/pinout-legend.jpg`](images/pinout-legend.jpg) | `clip_image002.jpg` | PinOut 图例 |
| [`images/onboard-leds.jpg`](images/onboard-leds.jpg) | `clip_image010.jpg` | 板载 LED D4、D5 |
| [`images/onboard-buttons.jpg`](images/onboard-buttons.jpg) | `clip_image012.jpg` | 板载 BOOT、RST 按键 |
| [`images/external-flash.jpg`](images/external-flash.jpg) | `clip_image014.jpg` | 板载外置 SPI Flash |
| [`images/chip-variants.jpg`](images/chip-variants.jpg) | `clip_image016.jpg` | ESP32-C3、ESP32-C3FN4、ESP32-C3FH4 型号对比 |

文件校验值见 [`SHA256SUMS.txt`](SHA256SUMS.txt)。CH343 驱动可从官方页面的 [WCH 驱动链接](http://www.wch.cn/downloads/CH343SER_EXE.html)获取，本目录未归档驱动安装包。

## 原理图核对要点

### 经典款与简约款

- **经典款**：Type-C 的 D+/D- 经 0 Ω 电阻 R14/R15 进入 CH343（U4）的 UD+/UD-；CH343 的 TXD/RXD 经 0 Ω 电阻 R18/R19 接 ESP32-C3 的 UART0（GPIO21/GPIO20）。ESP32-C3 的 GPIO19/GPIO18 只引出到 J2 排针（27/28 脚），未接板载 Type-C 或 CH343。
- **简约款**：Type-C 的 D+/D- 直接接 ESP32-C3 的 GPIO19/GPIO18，板载 Type-C 占用了这两个脚。官网说明：若必须把 GPIO18/19 当普通 IO，需要外接 USB-TTL 到 UART0 刷机/看日志，不再使用板载 Type-C。

### 引脚、Flash 与板载占用

- 经典款外置 Flash U1 使用 `SPICS0/SPICLK/SPID/SPIQ` 四根线，对应 GPIO14～17。板子为增加可用 GPIO，采用 2 线 DIO 模式；官方页说明 GPIO12/13 在 QIO 下才是 SPIHD/SPIWP，在本板上并未连接 Flash。**固件必须保持 DIO**，否则 GPIO12/13 会与 QIO 复用功能冲突。
- 官方页提醒：若核心换用带内置 Flash 的芯片（ESP32-C3FN4/FH4），GPIO11/12/13 不可用。合宙说明其 CORE 板搭载的是不带内置 Flash 的 ESP32-C3，并外贴 4 MB Flash；本项目 `sdkconfig` 已核对为 `CONFIG_ESPTOOLPY_FLASHMODE_DIO=y`、40 MHz、4 MB。
- 板载 LED：**D4 接 GPIO12、D5 接 GPIO13**，高电平点亮；经典款原理图中两路各串 1 kΩ 电阻到 GND。拿这两脚作按键输入时，LED 支路会与内部上拉形成释放态负载。最终按键接线用 GPIO13 作 UP，未使用 GPIO12；若实测释放/按下电平不稳，再用万用表确认高电平余量。
- 启动/下载相关：BOOT 键为 GPIO9，下载需上电时 GPIO9 为低；官方列出 Strapping 脚为 GPIO2、GPIO8、GPIO9，GPIO8 上电/下载时也不应外部拉低。GPIO0、GPIO1、GPIO12、GPIO18、GPIO19 均不在启动配置脚中。
- GPIO11（VDD_SPI）默认功能特殊；官方给出的解锁方法是烧写一次性 eFuse `VDD_SPI_AS_GPIO=1`，不可逆，本项目不使用它做按键。

### 最终按键接线的板级可用性

| 功能 | 最终 GPIO | 官方资料/经典款原理图核对 | 结论 |
| --- | --- | --- | --- |
| UP | GPIO13 | J2 排针；板载 D5 LED 经 1 kΩ 到 GND（高电平点亮）；外置 Flash 为 DIO，未用 SPIHD | 可用；作输入时注意 LED 支路的负载 |
| DOWN | GPIO19 | J2 第 27 脚；复用功能 USB_D+，经典款未接 Type-C | 可用；固件已关闭 USB Serial/JTAG，释放该脚 |
| CENTER | GPIO18 | J2 第 28 脚；复用功能 USB_D-，经典款未接 Type-C | 可用；固件已关闭 USB Serial/JTAG，释放该脚 |
| LEFT | GPIO1 | J2 第 30 脚；可复用 UART1_RX/ADC1，未接 CH343/外置 Flash | 可用 |
| RIGHT | GPIO0 | J2 第 31 脚；可复用 UART1_TX/ADC0，未接 CH343/外置 Flash | 可用 |

最终方案相对早先评估做了调整：UP 由 GPIO19 改为 GPIO13；CENTER 由 GPIO12 改为 GPIO18；DOWN 仍为 GPIO19；LEFT/RIGHT 保持 GPIO1/GPIO0。这样不使用带 D4 LED 的 GPIO12，也不使用带 D5 LED 的 GPIO13 作 CENTER；GPIO13 作 UP 的 LED 负载仍需实机观察。

上述 GPIO 都支持内部上拉；按键另一端直接接地（低电平有效），且均非 BOOT/Strapping 脚，本身不会导致上电进入下载模式或启动失败。工程中的实际实现：

1. `main/drivers/keys.c` 的 `s_pins[]`（顺序为 LEFT、RIGHT、UP、DOWN、CENTER）从 `{5, 9, 8, 13, 4}` 改为 `{1, 0, 13, 19, 18}`，内部上拉、低电平有效、20 ms 去抖。
2. `sdkconfig.defaults` / `sdkconfig` 已把 USB 二级控制台改为 `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`，并显式关闭 `CONFIG_USJ_ENABLE_USB_SERIAL_JTAG`；主控制台保持 UART0 115200，烧录、日志和同步仍走经典款的 CH343（当前 COM6）。
3. `CONFIG_ESPTOOLPY_FLASHMODE_DIO=y` 保持不变，未切到 QIO。
