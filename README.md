# ESP32-C3硬件密码管理器

一个运行在合宙 ESP32-C3 开发板上的离线密码保险库。凭据加密保存在设备 Flash 中，解锁后通过 BLE HID 模拟蓝牙键盘，把账号和密码输入到 Windows、Android 等系统当前获得焦点的输入框。

## 它能做什么

- **离线保存凭据**：标题、账号、密码、网址、标签、备注和收藏状态保存在设备 Flash 中；主密码只在设备本机输入。
- **在板端完成日常操作**：五向键配合中文界面完成浏览、搜索、密码生成、少量 ASCII 编辑，以及向已配对主机发送密码、账号或“账号 + Tab + 密码 + Enter”。
- **用 PC 或手机补充管理**：Windows PC 串口工具与内嵌 Wi‑Fi 网页提供更完整的增删改查、密码生成、加密备份与恢复、CSV 导入。两个入口都只能在设备解锁后由板端手动开启，不能解锁保险库、修改主密码或清除保险库。
- **共用一个保险库**：板端、PC 和网页读写同一套加密存储；主密码与明文数据不发送给 PC 或网页。

## 硬件与界面

| 部件 | 本项目采用 |
| --- | --- |
| 主控 | 合宙 ESP32-C3-CORE（ESP32-C3 v0.3、4 MB Flash、BLE） |
| 屏幕 | 两块板经独立板级配置支持原生分辨率界面：Air10X 扩展板 0.96 寸 ST7735S 160×80；ESP32-C3 CORE + 1.47 寸 ST7789V3 320×172 |
| 按键 | 两块板均为五向键：上/下选择，左/右切换或调整，中键短按确认，长按返回或锁定；引脚映射在各自板级配置中 |
| 连接 | USB 供电与 CH343 串口（UART0，115200 8N1）；没有电池或 USB HID 功能 |

板端界面基于 LVGL 9.2.2，按两块板各自的分辨率布局，使用 Noto Sans SC 子集点阵字库（4bpp），两块板各自配置字号和颜色顺序。旧的自研 gfx 界面保留在仓库中，但不参与正式构建。凭据列表只显示标题与账号摘要，进入详情后才会在明确操作或 10 秒超时范围内显示密码；列表与详情的标题、账号固定单行，选中项循环滚动，未选中项超出部分用省略号表示。普通文字可含中文，**密码与键盘输入仅支持可打印 ASCII，发送时只保证 English (US) 布局**；板端搜索也只能输入 ASCII 关键字，中文查询请使用 PC 或网页。菜单、列表、对话框等可选择项首尾循环，危险操作默认选中取消。

## 三个管理入口

### 板端五向键

首次上电进入“创建保险库”页，用屏幕键盘设置 12–64 位主密码并再次输入确认；创建成功后回到锁定页，用刚设置的主密码解锁一次，之后进入“全部 / 收藏 / 搜索 / 菜单”四个标签。菜单包含新建凭据、密码生成器、蓝牙键盘、管理入口、设置、清空凭据、清除保险库与锁定。自动锁定默认 120 秒，可设为 30/60/120/300/600 秒；锁定会清除内存中的明文与密钥，并关闭正在运行的管理会话。

![PC 串口管理工具：记录列表、详情与加密备份入口（合成演示数据）](docs/user-guide/manual-assets/pc_main.png)

### PC 串口管理工具

Windows 上的 Python 3.10+ / Tkinter 工具，通过 USB 串口管理设备。先在板端解锁并进入“管理入口 → PC 管理（USB 串口）”，再在工具中手动选择串口并连接。它支持凭据管理、密码生成、加密备份下载（`.pmsv`）、恢复、CSV 预览导入和冲突跳过；不会导出整库明文，也不接收主密码。退出工具、设备锁定或关闭管理后会话结束。

![Wi‑Fi 网页管理：板端已解锁会话与凭据列表（合成演示数据）](docs/user-guide/manual-assets/web_list.png)

### Wi‑Fi 网页管理

板端解锁后进入“管理入口 → Wi‑Fi 管理（无线热点）”，手动开启独立 2.4 GHz WPA2 SoftAP（`PM-` 开头，默认地址 `http://192.168.4.1`，无互联网），用手机或电脑浏览器访问。静态资源全部内嵌在固件中，不依赖 CDN；首个 HTTP 请求绑定唯一的关联客户端，后续请求校验该客户端。网页在板端锁定、空闲超时或手动关闭后立即失效；断电不会自动开启热点。

## 安全设计

- **密钥与记录加密**：主密码经 PBKDF2-HMAC-SHA256（默认 100,000 次）派生 KEK，包裹随机 256 位 DEK；每条记录使用 AES-256-GCM 和随机 96 位 nonce，记录头纳入 AAD。修改主密码只需重新包裹 DEK。
- **原子存储**：vault 分区采用双超级块、双槽与原子提交，支持断电恢复、写失败注入测试和压实。索引固定 1,024 条，这是实现上限，不等同于无上限。
- **锁定与失败等待**：解锁失败从等待 2 秒起递增，单次上限 30 秒；成功后清零。锁定时取消蓝牙配对窗口、中止发送并断开连接，关闭 PC 与 Wi‑Fi 管理，清空内存中的明文。
- **忘记主密码**：无法解锁，锁定页没有清除入口；只能按固件说明用串口擦除 `vault` 分区后重建。已有加密备份仍需原主密码。仍记得主密码、只想清空时，可在解锁后的菜单执行“清除保险库”。
- **BLE 配对**：首选 LE Secure Connections + MITM Passkey（6 位配对码，120 秒窗口）；对端只能降级时显示风险并默认取消；Just Works 或无法认证的连接被拒绝。
- **不包含的加固**：Secure Boot、Flash 加密、其他键盘布局和 TOTP 不在支持范围内，eFuse 保持未烧写。软件防护按实用级设计，不防高级物理攻击。

## 快速上手

完整操作见[使用说明](docs/user-guide/使用说明-初稿.md)。

### 构建与烧录固件

需要 ESP-IDF 5.4.1，目标 `esp32c3`。在 `firmware/` 目录用环境变量 `PM_BOARD` 选择板型，不同板型使用各自的构建目录，避免 CMake 缓存串板。未设置 `PM_BOARD` 时默认使用 `air10x-st7735s-160x80`。

```powershell
cd firmware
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

首次完整烧录之后只使用 `app-flash` 或 `flash` 升级，**不要再次擦除 vault**。烧录前关闭占用串口的 PC 工具。板级目录、切换方式与新增板步骤见[板级配置说明](firmware/boards/README.md)，显示缓冲、存储布局与构建细节见[固件说明](firmware/README.md)。

### 运行 PC 工具

```powershell
python -m pip install pyserial
python tools\pc\main.py
```

先在板端开启“管理入口 → PC 管理（USB 串口）”，再在工具里手动选择串口并连接。协议、界面与限制见[PC 工具说明](tools/pc/README.md)。

### 使用网页管理

在板端解锁后进入“管理入口 → Wi‑Fi 管理（无线热点）”，用手机或电脑连接屏幕显示的热点，浏览器访问 `http://192.168.4.1`。前端与安全约束见[网页前端说明](firmware/main/web/README.md)。

## 项目结构

| 路径 | 内容 |
| --- | --- |
| `firmware/` | ESP-IDF 固件：加密保险库、BLE HID、板级显示与按键适配、基于 LVGL 9.2.2 的原生分辨率界面与 Noto Sans SC 字库、串口管理与 SoftAP 网页服务 |
| `firmware/boards/` | 各板独立的屏参、像素偏移、颜色顺序、显示刷新与五向键引脚配置 |
| `tools/pc/` | Python/Tkinter PC 串口管理工具 |
| `tests/` | 主机侧自动化测试与旧版 160×80 界面的主机桩；`tests/ui/shots/` 为旧界面的模拟截图 |
| `docs/design/` | 总体方案、安全评估、交互行为与 M0–M3 实现规格 |
| `docs/requirements/` | 首轮确认问题与需求基线 |
| `docs/development-log/` | 开发记录、实现进度、公开版脱敏说明与本地验证证据的说明 |
| `docs/user-guide/` | 使用说明、配图、生成脚本与历史版 Word/PDF 说明书 |
| `docs/reference/` | 归档的板卡与扩展板资料，保留原文件 |

## 文档入口

- [使用说明](docs/user-guide/使用说明-初稿.md)：设备、PC 工具与网页的操作方法，以及备份恢复和常见问题。
- [实现进度](docs/development-log/实现进度.md)：项目进展与记录集中记在这里。
- [需求基线 v1.1](docs/requirements/01-需求基线-v1.md)：需求与开发过程中补充的限制。
- [总体技术方案 v1](docs/design/01-总体方案.md)与[用户交互行为 v1](docs/design/03-用户交互行为.md)：总体架构与交互方案。
- [安全评估与加固结论](docs/design/02-安全评估与加固结论.md)：D1 安全边界与 M4 加固评估。
- [实现规格 M0–M3](docs/design/04-实现规格-M0-M3.md)：存储格式、引脚、协议、网页约束与模块分工。
- [开发记录 2026-12-31](docs/development-log/2026-12-31.md)、[公开版脱敏说明](docs/development-log/公开版脱敏说明.md)。
- 模块说明：[固件](firmware/README.md)、[板级配置](firmware/boards/README.md)、[LVGL 界面](firmware/main/ui_lvgl/README.md)、[BLE HID](firmware/main/ble/README.md)、[网页前端](firmware/main/web/README.md)、[PC 工具](tools/pc/README.md)。

## 已知限制

1. 只支持可打印 ASCII 密码与 English (US) 键盘布局，不提供中文/Emoji 密码或剪贴板自动填充；发送前需把光标放到目标输入框，中途取消可能留下已输入的部分字符。
2. 索引固定 1,024 条；标题、账号、密码、标签各 128 UTF-8 字节，网址 256 字节，备注 1024 字节。
3. Wi‑Fi 管理是受控的本地入口，不是公网服务；开启管理时 BLE 暂停，锁定或关闭后恢复。
4. 不支持 Secure Boot v2、Flash 加密、其他系统或键盘布局以及 TOTP；这些方向留待后续评估。
5. 板端只有五向键，不能输入中文或 Emoji；中文查询与更完整的编辑请用 PC 工具或网页。
6. `docs/reference/` 的第三方资料不在本项目 GPL 授权范围内，可能包含厂商本机路径且未附明确再分发许可，使用或再分发前请核对。

## 许可证

本项目原创代码、文档、配图与固件镜像采用 [GNU General Public License v3.0（GPL-3.0-only）](LICENSE)。界面字体为 Noto Sans SC 子集，按 SIL Open Font License 1.1 授权，许可文本见 `firmware/main/ui_lvgl/fonts/OFL-NotoSansSC.txt`。`docs/reference/` 中归档的厂商资料版权归原权利人所有。
