# 设备固件

ESP-IDF 5.4.1 / ESP32-C3，C 语言。基础业务代码共用；屏幕初始化与显示刷新按板卡放在 `firmware/boards/` 下，构建时用 `PM_BOARD` 选择一个板级配置。固件覆盖 M0–M3 的功能范围，不烧写 eFuse，不包含 M4（eFuse 安全启动、Flash 加密、其它系统与键盘布局、TOTP）。

## 支持的板卡

| `PM_BOARD` | 硬件 | 物理屏幕 | 界面 | 五向键 GPIO（左/右/上/下/中） |
|---|---|---|---|---|
| `air10x-st7735s-160x80` | ESP32-C3 CORE + Air10X 扩展板 | ST7735S 160×80 | LVGL 原生 160×80 | 5 / 9 / 8 / 13 / 4 |
| `esp32c3-core-st7789v3-320x172` | ESP32-C3 CORE + 1.47 寸 ST7789V3 | 320×172 | LVGL 原生 320×172 | 1 / 0 / 13 / 19 / 18 |

两块板共用 SPI2 显示引脚（SCLK=GPIO2、MOSI=GPIO3、DC=GPIO6、CS=GPIO7、RST=GPIO10）与低有效上拉按键；Air10X 屏跑 20 MHz、ST7789V3 屏跑 40 MHz，均为 mode3。屏参、偏移、颜色顺序、显示刷新和按键映射都在各自板目录中；选板方式与新增板步骤见[板级配置说明](boards/README.md)。

## 模块

| 路径 | 职责 |
|---|---|
| `main/main.c` | 启动入口：`app_init` → `lv_init` → 注册 LVGL 时钟 → `board_display_create` → `keys_init` → `ui_lvgl_start` |
| `main/app.c/.h` | 应用状态机：解锁节流、自动锁定、管理会话开关、设备设置（NVS）、BLE 暂停/恢复 |
| `main/core/vault.c/.h` | 加密保险库：PBKDF2 主密码 → KEK 包裹 DEK，记录 AES-256-GCM，双槽与双超级块原子提交、恢复、压实、备份流、清空全部凭据（`vault_clear_records()`，保留主密码、设置和蓝牙绑定） |
| `main/ui_lvgl/` | 正式界面：22 个页面状态与模态对话框、按键分发、两套分辨率布局、Noto Sans SC 子集字体，基于 LVGL 9.2.2；说明见 [ui_lvgl/README.md](main/ui_lvgl/README.md) |
| `boards/<板型>/display.c` | LVGL 显示适配：SPI2、ESP LCD 面板初始化、两块 `BOARD_PANEL_WIDTH × 16` 局部刷新缓冲（DMA 发送与绘制重叠）；接口在 `main/ui_lvgl/board_display.h` |
| `main/ui/`、`main/gfx/`、`main/fonts/` | 旧版自绘 160×80 界面、gfx 与 4 位灰度字库，仅供 `tests/ui` 历史回归，不参与正式构建 |
| `main/drivers/display.h` | 旧版界面的显示接口声明，只被 `main/ui/ui.c` 引用 |
| `main/drivers/keys.c` | 五向键读取：20 ms 消抖、700 ms 长按、方向键 500 ms 重复延迟与 120 ms 周期 |
| `main/ble/ble_hid.c` | NimBLE BLE HID 键盘：广播与配对（SC+MITM，降级需确认）、US ASCII 映射、发送任务、绑定目标管理 |
| `main/ble/send_sequence.c/.h` | 发送序列构造：按动作生成 账号 → Tab → 密码 → Enter，供 `ble_hid_send_begin()` 使用 |
| `main/mgmt/serial.c` | UART0 115200 行 JSON 管理通道；任务与 UART 驱动按需创建、关闭或锁定时释放，仅解锁且开启管理入口时响应 |
| `main/mgmt/command.c` | 管理协议：`hello/list/get/save/delete/backup_*/restore_*/ping`；拒绝解锁等命令；`list` 每页 1–10 条（默认 10） |
| `main/mgmt/web.c` | 受控 SoftAP 192.168.4.1 与 HTTP 服务器：token、Origin、首个请求绑定唯一 STA 的 MAC、CSP、单客户端；`max_open_sockets=5`，HTTPD 任务栈 8192，请求头上限 2048 |
| `main/web/` | 网页前端（`index.html`、`app.js`、`style.css`），构建时嵌入固件 |
| `partitions.csv` | nvs、phy_init、factory 与 `vault` 加密数据分区 |

## 构建

先准备 ESP-IDF 5.4.1 环境。下面是 Windows 的示例，将 `«IDF_TOOLS_PATH»` 替换为 ESP-IDF 工具安装根目录（含 `frameworks/esp-idf-v5.4.1` 与 `python_env`），将 `«REPO»` 替换为仓库检出目录：

```powershell
$env:IDF_PATH='«IDF_TOOLS_PATH»/frameworks/esp-idf-v5.4.1'
$env:IDF_TOOLS_PATH='«IDF_TOOLS_PATH»'
$env:PATH='«IDF_TOOLS_PATH»/python_env/idf5.4_py3.11_env/Scripts;'+$env:PATH
. '«IDF_TOOLS_PATH»/frameworks/esp-idf-v5.4.1/export.ps1' | Out-Null
cd '«REPO»/firmware'

# Air10X 扩展板（ST7735S 160×80）
$env:PM_BOARD = 'air10x-st7735s-160x80'
idf.py -B build/air10x-st7735s-160x80 build

# ESP32-C3 CORE + ST7789V3（320×172）
$env:PM_BOARD = 'esp32c3-core-st7789v3-320x172'
idf.py -B build/esp32c3-core-st7789v3-320x172 build
```

不设置 `PM_BOARD` 时默认使用 `air10x-st7735s-160x80`。每块板使用独立构建目录，切换板型时不要复用同一目录里的 CMake 缓存。LVGL 在 `main/idf_component.yml` 中固定为 9.2.2，由 ESP-IDF 组件管理器获取。构建与烧录概述见根 [README](../README.md)。

## 烧录与首次迁移

日常升级只写 app 分区：`idf.py -B build/<板型> -p <端口> app-flash`。烧录前关闭占用该串口的 PC 工具。

如果板上曾运行其他固件（例如 Air10X 代理板的旧待办固件或 1.47 寸板的旧壁纸固件），factory 分区占据 0x10000–0x400000，而新分区表中的 `vault` 是 0x210000–0x3D0000，首次烧录前会残留旧字节。先在 IDF 5.4.1 环境对目标端口执行一次：

```powershell
python -m esptool --chip esp32c3 -p <端口> erase_region 0x210000 0x1c0000
idf.py -B build/<板型> -p <端口> flash
```

首次完整烧录后不要再擦除 vault，否则会丢失凭据。若没有预先擦除，首次启动会进入“保险库错误”页，可按页面提示清除后重建（两级确认，默认取消）。上电或复位后无法靠按键处理的异常，可按[使用说明](../docs/user-guide/使用说明-初稿.md)第 7 节用串口擦除后重来。

## 约束与限制

- 主机测试位于 `tests/`，不占用串口、不连接设备；板端验证记录与证据索引统一记在[实现进度](../docs/development-log/实现进度.md)和[证据说明](../docs/development-log/evidence/README.md)。
- 索引上限 1024 条（`IDX_MAX`）；BLE 只输出 ASCII，仅保证 US 布局；主密码 12–64 个可打印 ASCII。记录字段上限见 `main/core/vault.h`：标题、账号、密码各 128 字节，网址 256 字节，标签 128 字节，备注 1024 字节。
- 两块板都按屏幕原生分辨率绘制，各有自己的布局常量与字号，不做缩放。
- LVGL 使用两块 `BOARD_PANEL_WIDTH × 16` 像素的局部刷新缓冲：320×172 板每块 10,240 B，160×80 板每块 5,120 B。刷新回调提交 DMA 后立即返回，传输完成中断释放信号量，缓冲复用前等待回调阻塞取信号量并调用 `lv_display_flush_ready()`。Air10X 板在大端模式下交换 RGB565 字节序，ST7789V3 板不交换。
- 菜单“清空凭据”只删除全部凭据，保留主密码、设置与蓝牙绑定；危险确认默认取消、不可恢复。没有用户明确同意时，不要对现有 vault 执行清空测试。
- 字体为 Noto Sans SC 子集（SIL Open Font License 1.1，许可文本见 `firmware/main/ui_lvgl/fonts/OFL-NotoSansSC.txt`），4bpp 压缩点阵；对外分发或商用前应核对字体许可。
