# ESP32-C3硬件密码管理器

一个运行在合宙 ESP32-C3 开发板上的离线密码保险库。凭据加密保存在设备里，解锁后通过 BLE HID 模拟蓝牙键盘，把账号和密码输入到 Windows、Android 等系统当前获得焦点的输入框中。

![板端界面、PC 工具与 Wi‑Fi 网页管理概览](docs/user-guide/manual-assets/cover_hero.png)

## 它能做什么

- **离线保存凭据**：标题、账号、密码、网址、标签、备注和收藏状态保存在设备 Flash 中；主密码只在设备本机输入。
- **在板端完成日常操作**：横屏中文界面和五向键支持浏览、搜索、密码生成、少量 ASCII 编辑，以及向已配对主机发送密码、账号或“账号 + Tab + 密码 + Enter”。
- **用 PC 或手机补充管理**：Windows PC 串口工具与内嵌 Wi‑Fi 网页提供更完整的增删改查、密码生成、加密备份与恢复、CSV 导入。两个入口都只能在设备解锁后由板端手动开启，不能解锁保险库、修改主密码或清除保险库。
- **共用一个保险库**：板端、PC 和网页读写同一套加密存储；主密码与明文数据不发送给 PC 或网页。

## 硬件与界面

| 部件 | 本项目采用 |
| --- | --- |
| 主控 | 合宙 ESP32-C3-CORE（ESP32-C3 v0.3、4 MB Flash、BLE） |
| 屏幕 | 两块板经独立板级配置支持：Air10X 扩展板 0.96 寸 ST7735S 160×80；ESP32-C3 CORE + 1.47 寸 ST7789V3 320×172（正式固件把 160×80 逻辑界面放大 2 倍显示，另有原生分辨率视觉原型） |
| 按键 | 两块板均为五向键：上/下选择，左/右切换或调整，中键短按确认，长按返回；顶层长按锁定。引脚映射在各自板级配置中 |
| 连接 | USB 供电与 CH343 串口（UART0，115200 8N1）；没有电池或 USB HID 功能 |

板端为深色中文 UI，凭据列表只显示标题与账号摘要，进入详情后才会在明确操作或 10 秒超时范围内显示密码。普通文字可含中文，**密码与键盘输入仅支持可打印 ASCII，发送时只保证 English (US) 布局**；板端搜索也只能输入 ASCII 关键字，中文查询请使用 PC 或网页。菜单、列表、对话框等可选择项首尾循环，危险操作默认选中取消。

## 三个管理入口

### 板端五向键

首次上电通过屏幕键盘设置 12–64 位主密码，之后解锁进入“全部 / 收藏 / 搜索 / 菜单”四个标签。菜单包含新建凭据、密码生成器、蓝牙键盘、管理入口、设置、清空凭据、清除保险库与锁定。自动锁定默认 120 秒，可设为 30/60/120/300/600 秒；锁定会清除内存中的明文与密钥，并关闭正在运行的管理会话。

![PC 串口管理工具：记录列表、详情与加密备份入口（合成演示数据）](docs/user-guide/manual-assets/pc_main.png)

### PC 串口管理工具

Windows 上的 Python 3.10+ / Tkinter 工具，通过 USB 串口管理设备。先在板端解锁并进入“管理入口 → PC 串口管理”，再在工具中选择串口并连接。它支持凭据管理、密码生成、加密备份下载（`.pmsv`）、恢复、CSV 预览导入和冲突跳过；不会导出整库明文，也不接收主密码。退出工具、设备锁定或关闭管理后会话结束。

![Wi‑Fi 网页管理：板端已解锁会话与凭据列表（合成演示数据）](docs/user-guide/manual-assets/web_list.png)

### Wi‑Fi 网页管理

板端解锁后手动开启独立 2.4 GHz WPA2 SoftAP（`PM-` 开头，默认地址 `http://192.168.4.1`，无互联网），用手机或电脑浏览器访问。静态资源全部内嵌在固件中，不依赖 CDN；首个 HTTP 请求绑定唯一的关联客户端，后续请求校验 MAC 与每次会话的令牌。网页在板端锁定、空闲超时或手动关闭后立即失效；断电不会自动开启热点。

## 安全设计

- **密钥与记录加密**：主密码经 PBKDF2-HMAC-SHA256（默认 100,000 次）派生 KEK，包裹随机 256 位 DEK；每条记录使用 AES-256-GCM 和随机 96 位 nonce，记录头纳入 AAD。修改主密码只需重新包裹 DEK。
- **原子存储**：vault 分区采用双超级块、双槽与原子提交，支持断电恢复、写失败注入测试和压实。首版索引固定 1,024 条，是当前实现限制，不等同于无上限。
- **锁定与失败等待**：解锁失败从等待 2 秒起递增，单次上限 30 秒；成功后清零。锁定时停止 BLE 发送、关闭 PC/Wi‑Fi 管理并清空明文。
- **忘记主密码**：无法解锁，锁定页没有清除入口；只能按开发说明用串口擦除 `vault` 分区后重建。已有加密备份仍需原主密码。仍记得主密码、只想清空时，可在解锁后的菜单执行“清除保险库”。
- **BLE 配对**：首选 LE Secure Connections + MITM Passkey（6 位配对码，120 秒窗口）；对端只能降级时显示风险并默认取消；Just Works 或无法认证的连接被拒绝。
- **尚未实施的加固**：M4 的 Secure Boot、Flash 加密和其他键盘布局、TOTP 均未实施。项目从未烧写 eFuse，当前是实用级防护，不宣称防高级物理攻击。

## 快速上手

完整操作见[使用说明书（Word）](docs/user-guide/ESP32-C3硬件密码管理器使用说明书-v1.0.docx)、[使用说明书（PDF）](docs/user-guide/ESP32-C3硬件密码管理器使用说明书-v1.0.pdf)或[使用说明初稿](docs/user-guide/使用说明-初稿.md)。

### 构建与烧录固件

需要 ESP-IDF 5.4.1，目标 `esp32c3`。不同板型使用各自的构建目录，避免 CMake 缓存串板。在 `firmware/` 目录按硬件选择板级配置：

```powershell
$env:PM_BOARD = 'air10x-st7735s-160x80'
idf.py -B build/air10x-st7735s-160x80 build
idf.py -B build/air10x-st7735s-160x80 -p <端口> app-flash

$env:PM_BOARD = 'esp32c3-core-st7789v3-320x172'
idf.py -B build/esp32c3-core-st7789v3-320x172 build
idf.py -B build/esp32c3-core-st7789v3-320x172 -p <端口> app-flash
```

从设备原有固件首次迁移时，旧的 factory 镜像会落到新划分的 `vault` 区，需在完整烧录前擦除该区域一次：

```powershell
python -m esptool --chip esp32c3 -p <端口> erase_region 0x210000 0x1c0000
idf.py -B build/<板型> -p <端口> flash
```

首次完整烧录之后只使用 `app-flash` 或 `flash` 升级，**不要再次擦除 vault**。烧录前关闭占用串口的 PC 工具。板级目录、切换方式与新增板步骤见[板级配置说明](firmware/boards/README.md)，存储布局与构建细节见[固件说明](firmware/README.md)。

### 运行 PC 工具

```powershell
python -m pip install pyserial
python tools\pc\main.py
```

先在板端开启 PC 串口管理，再在工具里选择串口连接。协议、界面与限制见[PC 工具说明](tools/pc/README.md)。

### 使用网页管理

在板端解锁后进入“管理入口 → Wi‑Fi 网页管理”，用手机或电脑连接屏幕显示的热点，浏览器访问 `http://192.168.4.1`。前端与安全约束见[网页前端说明](firmware/main/web/README.md)。

## 项目结构

| 路径 | 内容 |
| --- | --- |
| `firmware/` | ESP-IDF 固件：加密保险库、BLE HID、板级显示与按键适配、自研 gfx 与中文字库、板端 UI、串口管理与 SoftAP 网页服务 |
| `firmware/boards/` | 各板独立的屏参、像素偏移、颜色顺序、显示刷新与五向键引脚配置 |
| `firmware/prototypes/` | 独立的界面原型工程，不参与正式固件构建，不改动保险库数据 |
| `tools/pc/` | Python/Tkinter PC 串口管理工具 |
| `tests/` | 主机侧自动化测试与 UI 主机桩截图；`tests/ui/shots/` 为 160×80 模拟界面 |
| `docs/design/` | 总体方案、安全评估、交互行为与 M0–M3 实现规格 |
| `docs/requirements/` | 首轮确认问题与需求基线 |
| `docs/development-log/` | 开发记录、实现进度、公开版脱敏说明与验证证据 |
| `docs/user-guide/` | 说明书、生成脚本与配图 |
| `docs/reference/` | 归档的板卡与扩展板资料，保留原文件，不纳入文档改写 |

## 文档入口

- [实现进度](docs/development-log/实现进度.md)：已实现、已写未验证、未实现、遗留实机项与证据索引。
- [需求基线 v1.1](docs/requirements/01-需求基线-v1.md)：首轮需求与开发期新增限制。
- [总体技术方案 v1](docs/design/01-总体方案.md)与[用户交互行为 v1](docs/design/03-用户交互行为.md)：已批准的路线与交互基线。
- [安全评估与加固结论](docs/design/02-安全评估与加固结论.md)：D1 边界与 M4 加固评估。
- [实现规格 M0–M3](docs/design/04-实现规格-M0-M3.md)：存储格式、引脚、协议、网页约束与模块分工。
- [开发记录 2026-12-31](docs/development-log/2026-12-31.md)、[公开版脱敏说明](docs/development-log/公开版脱敏说明.md)。
- 模块说明：[固件](firmware/README.md)、[板级配置](firmware/boards/README.md)、[BLE HID](firmware/main/ble/README.md)、[板端 UI](firmware/main/ui/README.md)、[网页前端](firmware/main/web/README.md)、[PC 工具](tools/pc/README.md)。
- [LVGL 原生界面视觉原型](firmware/prototypes/lvgl-320x172/README.md)：两块板各自分辨率的独立演示工程、操作方式与烧录说明；不接真实保险库。
- [旧版根 README 原文](docs/README-v1.0-原始版.md)：2027-01-01 重写前的版本，原样保存作追溯。

## 已知限制与后续方向

1. 首版只支持可打印 ASCII 密码与 English (US) 键盘布局，不提供中文/Emoji 密码或剪贴板自动填充；发送前需把光标放到目标输入框，中途取消可能留下已输入的部分字符。
2. 索引固定 1,024 条，字段长度与单条明文大小均有上限；实际可用条数、写耗时与锁定耗时尚未在实机上系统测量。
3. Wi‑Fi 管理是受控本地入口，不是公网服务；开启管理时 BLE 暂停，锁定或关闭后恢复。
4. M4 尚未授权实施：Secure Boot v2、Flash 加密、更多系统/布局与 TOTP 都留待后续评估。
5. 中文字库由系统微软雅黑生成，对外分发或商用前应核对字体许可，必要时改用开源字体重新生成；`docs/reference/` 的第三方资料也不在本项目 GPL 授权范围内。
6. 正式固件在 320×172 屏上仍使用 160×80 逻辑界面最近邻放大，尚无原生 320×172 正式界面；`firmware/prototypes/lvgl-320x172/` 是只用于对照展示效果的独立原型，烧录它会覆盖正式固件的 app 分区（vault 不动），恢复密码管理功能需重新烧录正式固件。

## 许可证

本项目原创代码、文档、配图与固件镜像采用 [GNU General Public License v3.0（GPL-3.0-only）](LICENSE)。`docs/reference/` 中归档的厂商资料版权归原权利人所有，可能包含本机路径且未附明确再分发许可，再分发前请自行核对；详见[公开版脱敏说明](docs/development-log/公开版脱敏说明.md)。
