# 设备固件（ESP32-C3）

ESP-IDF 5.4.1 / ESP32-C3，C 语言。基础功能代码共用，屏幕与五向键按板卡放在 `boards/` 下，通过 `PM_BOARD` 选择一个板级配置。当前实现到 M3，不烧 eFuse、不实现 M4。项目状态、镜像数值与实机记录统一见[实现进度](../docs/development-log/实现进度.md)。

## 支持的板卡

| `PM_BOARD` | 硬件 | 物理屏幕 | 板端界面 | 五向键 GPIO（左/右/上/下/中） |
|---|---|---|---|---|
| `air10x-st7735s-160x80` | ESP32-C3 CORE + Air10X 扩展板 | ST7735S 160×80 | 160×80 原生输出 | 5 / 9 / 8 / 13 / 4 |
| `esp32c3-core-st7789v3-320x172` | ESP32-C3 CORE + 1.47 寸 ST7789V3 | 320×172 | 160×80 逻辑界面，2 倍最近邻放大，上下各留 6 行 | 1 / 0 / 13 / 19 / 18 |

两块板共用 SPI2 显示引脚（SCLK=GPIO2、MOSI=GPIO3、DC=GPIO6、CS=GPIO7、RST=GPIO10）、20 MHz mode3 与低有效上拉按键。屏参、偏移、颜色顺序、显示刷新和按键映射都在各自板目录中；选板方式与新增板步骤见[板级配置说明](boards/README.md)。

## 模块

| 路径 | 职责 |
|---|---|
| `main/main.c` | 启动入口：`app_init` → `display_init` → 按键 → UI 任务 |
| `main/app.c/.h` | 应用状态机：解锁节流、自动锁定、管理会话开关、设备设置（NVS）、BLE 暂停/恢复 |
| `main/core/vault.c/.h` | 加密保险库：PBKDF2 主密码 → KEK 包裹 DEK，记录 AES-256-GCM，双槽与双超级块原子提交、恢复、压实、备份流、清空全部凭据（`vault_clear_records()`，保留主密码、设置和蓝牙绑定） |
| `main/ble/ble_hid.c` | NimBLE BLE HID 键盘：广播与配对（SC+MITM，降级需确认）、US ASCII 映射、发送任务、绑定目标管理 |
| `main/ble/send_sequence.c/.h` | 发送序列构造：按动作生成 账号 → Tab → 密码 → Enter，供 `ble_hid_send_begin()` 使用 |
| `main/ui/ui.c` | 五向键中文界面：锁定、首页、详情、编辑、生成器、蓝牙、设置、管理、确认对话框、风险提示；菜单固定 8 项，含“清空凭据”与“清除保险库”，危险确认默认取消；锁定页不提供清除入口 |
| `main/gfx/`、`main/fonts/` | 自研 gfx 与 4 位灰度位图字体（ASCII + 界面中文子集），供正式固件的 160×80 逻辑界面使用 |
| `main/drivers/display.h` | 板级显示接口：`display_init()`、`display_flush()`、`display_wait_flush()`；实现位于所选 `boards/<板型>/display.c` |
| `boards/` | 每个板卡一个目录，含 `board_config.h` 与 `display.c`；[说明](boards/README.md) |
| `main/drivers/keys.c` | 五向键读取：20 ms 消抖、700 ms 长按、方向键 500 ms 重复延迟与 120 ms 周期 |
| `main/mgmt/serial.c` | UART0 115200 行 JSON 管理通道；任务与 UART 驱动按需创建、关闭或锁定时释放，仅解锁且开启管理入口时响应 |
| `main/mgmt/command.c` | 管理协议：`hello/list/get/save/delete/backup_*/restore_*/ping`；拒绝解锁等命令；`list` 每页 1–10 条（默认 10） |
| `main/mgmt/web.c` | 受控 SoftAP 192.168.4.1 与 HTTP 服务器：token、Origin、首个请求绑定唯一 STA 的 MAC、CSP、单客户端；`max_open_sockets=5`，HTTPD 任务栈 8192，请求头上限 2048 |
| `main/web/` | 网页前端（`index.html`、`app.js`、`style.css`），构建时嵌入固件 |
| `tools/gen_fonts.py` | 使用 Pillow 从系统字体生成正式固件使用的 `main/fonts/fonts.c` |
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

不设置 `PM_BOARD` 时默认使用 `air10x-st7735s-160x80`。每块板使用独立构建目录，切换板型时不要复用同一目录里的 CMake 缓存。构建与烧录细节见根 [README](../README.md#快速上手)。

## 烧录与首次迁移

日常升级只写 app 分区：`idf.py -B build/<板型> -p <端口> app-flash`。烧录前关闭占用该串口的 PC 工具。

如果板上曾运行其他固件（例如 Air10X 代理板的旧待办固件或 1.47 寸板的旧壁纸固件），factory 分区占据 0x10000–0x400000，而新分区表中的 `vault` 是 0x210000–0x3D0000，首次烧录前会残留旧字节。先在 IDF 5.4.1 环境对目标端口执行一次：

```powershell
python -m esptool --chip esp32c3 -p <端口> erase_region 0x210000 0x1c0000
idf.py -B build/<板型> -p <端口> flash
```

**首次完整烧录后不要再擦除 vault**，否则会丢失凭据。若没有预先擦除，首次启动会进入“保险库错误”页，可按页面提示清除后重建（两级确认，默认取消）。上电或复位后无法靠按键处理的异常，可按[使用说明](../docs/user-guide/使用说明-初稿.md)第 7 节用串口擦除后重来。

## 验证与限制

- 主机测试位于 `tests/`，不占用串口、不访问实机；结果、实机记录与证据索引统一记在[实现进度](../docs/development-log/实现进度.md)和[证据说明](../docs/development-log/evidence/README.md)。
- 正式固件只实现 M0–M3，不实现 M4（eFuse 安全启动/Flash 加密、其它系统与键盘布局、TOTP）。
- 索引上限 1024 条（`IDX_MAX`）；BLE 只输出 ASCII，仅保证 US 布局；主密码 12–64 个可打印 ASCII。
- 正式固件的板端界面按 160×80 逻辑分辨率绘制。ST7789V3 320×172 屏上的 2 倍放大使用最近邻采样，文字边缘不会比 160×80 原生显示更锐利；`prototypes/lvgl-320x172/` 是独立的 LVGL 原生分辨率视觉原型，不参与正式固件构建。
- 显示输出在 ESP32-C3 内存预算内：ST7789V3 板使用 `320×16` 像素条带缓冲（10,240 B），Air10X 板直接输出 160×80 帧缓冲。
- 菜单“清空凭据”只删除全部凭据，保留主密码、设置与蓝牙绑定；危险确认默认取消、不可恢复。没有用户明确同意时，不要对现有 vault 执行清空测试。
- 正式字库由系统微软雅黑生成，对外分发或商用前应核对字体许可；原型使用 Noto Sans SC（SIL OFL），其许可与来源说明见原型 README。
