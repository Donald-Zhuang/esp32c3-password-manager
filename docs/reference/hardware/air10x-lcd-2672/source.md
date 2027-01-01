# Air10X 系列屏幕扩展板资料来源

- 用户提供的页面：https://doc.openluat.com/wiki/21?wiki_page_id=2672 （动态页）。
- 实际内容接口：https://doc.openluat.com/api/site/wiki_page?id=2672 。
- 页面标题：Air10X 系列屏幕扩展板；素材名：EVB-Air101-Expansion-LCD。
- 获取日期：2026-12-31。
- 官方示例链接：https://gitee.com/openLuat/LuatOS/blob/master/demo/lvgl/Air101/main.lua
- 官方原理图及资料压缩包：https://cdn.openluat-luatcommunity.openluat.com/attachment/20211120142713085_Air101-Expansion-LCD.zip
- 本地归档：`Air101-Expansion-LCD.zip` 及 `unzipped/`；网页截图 `board1.png`（板卡实拍）、`board2.png`（代码）、`board3.png`（API）。

## 已从官方资料核对到的示例

- 示例平台是 Air101（LuatOS），不是 ESP32-C3。
- 示例调用：`lcd.init("st7735", {port="device", pin_dc=17, pin_pwr=7, pin_rst=19, direction=2, w=160, h=80, xoffset=1, yoffset=26}, spi_lcd)`。
- 示例 SPI 为 `spi.deviceSetup(0,20,0,0,8,20000000,spi.MSB,1,1)`。
- 屏幕驱动芯片可依实际模组选择 `st7735s` 或 `st7735v`；不同模组驱动与偏移可能不同。
- 资料包来自 2021 年，命名与当前在售实物是否完全一致仍需实物核对。

**重要限制：这些是 Air101 的引脚与驱动配置，不得直接用于 ESP32-C3。** 必须根据用户实际持有的板卡版本、接线及屏幕驱动资料重新确认。

## 调研辅助记录

- [research/README.md](research/README.md)：调研期间使用的只读串口抓取与会话问答复核脚本说明；仅是研究记录，不是产品代码。
- [SHA256SUMS.txt](SHA256SUMS.txt)：本目录归档文件的 SHA-256 清单。
