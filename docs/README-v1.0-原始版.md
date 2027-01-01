# ESP32-C3 硬件密码管理器（暂定名）

> 状态：**M0–M3 功能按完成记录（用户 m04883 决定先不处理遗留实机问题）：代码已全部落盘，ESP-IDF 5.4.1 完整固件构建成功，主机侧自动化测试通过；已烧录到 COM5 并通过启动、首轮显示/五向键初检与串口打开不复位验证；遗留实机验收项暂缓，未闭环项不宣称通过**。总体方案 v1 与用户交互行为文档 v1 均已获用户批准（m00303、m00441）；用户批准直接实现到 M3，随后通过 Timeline 通知继续 M0 实机验收。已修复启动重复初始化、ST7735S 反显、PC 串口打开复位，以及用户 m02084 反馈的列表加载 internal/发送动作失效/解锁键盘首尾不循环三项问题；按用户 m02312 在菜单新增“清空凭据”（仅删全部凭据，保留主密码/设置/蓝牙绑定，默认取消、不可恢复）；按用户 m02644 修复发送序列为账号+Tab+密码+Enter，并将所有可选择菜单/列表/选项统一为首尾循环；按用户 m03247 在失败/异常消息页显示错误码（管理入口开启失败同时显示阶段），按用户 m03316 将“清除保险库”从锁定页移到解锁后菜单（菜单 8 项，锁定页不提供清除入口，错误页保留恢复性清除）。m03247/m03316 版固件 0x15f9f0 已 `app-flash`（未擦 vault）并启动正常。Wi‑Fi 管理“开启失败”已取得实机错误码 0xB008（`ESP_ERR_HTTPD_TASK`），根因是 SoftAP 启动后堆仅约 4KB、HTTPD 14,336B 任务栈创建失败；用户 m03872 批准 A+B 内存优化（串口管理按需创建、HTTPD 栈 8192），并已将开发期新增需求/限制同步到 [需求基线 v1.1](docs/requirements/01-需求基线-v1.md)；A+B 已实现、构建 0 警告/错误、主机回归通过并 21:50 app-flash（镜像 0x15ffa0=1,441,696B），随后又补充串口停止超时后的非阻塞回收补丁并重新构建烧录（镜像 0x160170=1,442,160B，仅 app、未擦 vault、未烧 eFuse），启动正常且开机不再常驻串口管理任务，待用户实机复测 Wi‑Fi 热点与网页及 PC 管理启停。随后用户 m04293 确认 Wi‑Fi 热点与网页服务已能开启，但网页提示“当前客户端未获授权”；已定位为旧网页鉴权依赖 AP/DHCP 事件缓存，首个 HTTP 请求可能被直接 403，改为首个请求时按当前唯一关联 STA 的 MAC 绑定并校验，补充绑定/拒绝日志；镜像 0x160550=1,443,152B 已 22:34 app-flash（仅 app、未擦 vault、未烧 eFuse）并启动正常。用户 m04591 随后反馈网页访问提示 `Header fields are too long`，实机日志定位为 `CONFIG_HTTPD_MAX_REQ_HDR_LEN=512` 使浏览器请求头被 httpd 直接返回 431，且进入处理器的请求因 `getpeername()` 失败被拒；已移除 `getpeername()` 依赖，仅按 `esp_wifi_ap_get_sta_list()` 的唯一 STA MAC 绑定/校验，并将 `CONFIG_HTTPD_MAX_REQ_HDR_LEN` 提高到 2048（静态断言防回归）。最新镜像 0x1603A0=1,442,720B 已 23:01 app-flash（仅 app、未擦 vault、未烧 eFuse）并启动正常，待用户复测网页。已实现/已写未验证/未实现内容与验证证据见 [实现进度](docs/development-log/实现进度.md)；当前未烧写任何 eFuse，M4 未实施。

## 项目目的

基于合宙 ESP32-C3 开发板与 Air10X 屏幕扩展板，制作带中文 UI 的离线硬件密码库：凭据加密保存在本机 Flash，解锁后通过 BLE HID 标准蓝牙键盘把选定账号、密码等输入到 Windows、Android 等系统内。设备支持板端少量编辑、PC 工具管理与可选 Wi-Fi 网页管理，三者共用同一套加密数据库。

## 已确认需求（2026-12-31）

- 硬件：合宙 ESP32-C3-CORE（ESP32-C3 v0.3、4MB Flash、CH343 串口 COM5）接 Air10X 屏幕扩展板（0.96 寸 ST7735S 160×80 横屏 + 五向键）。用户 m00885 确认“按键和屏幕配置就是外接 Air10x 这个，具体接线方式同官方说明”；按此实现 ST7735S 与旧工程 ST7735S 固件曾用的同一组 ESP32-C3 引脚（SPI2：SCLK=GPIO2、MOSI=GPIO3、DC=GPIO6、CS=GPIO7、RST=GPIO10；按键 LEFT=GPIO5、RIGHT=GPIO9、UP=GPIO8、DOWN=GPIO13、CENTER=GPIO4）。旧工程后期 1.47 寸 ST7789V3 320×172 不再是本项目屏幕基线。
- 维护方式：B+D 新方案 = 板端少量编辑 + PC 工具管理 + Wi-Fi 网页管理。
- 输入目标：最终 Windows / macOS / Linux / Android / iOS，先实现并验证 Windows 与 Android；不做 BIOS/UEFI 或无蓝牙环境。输入方式为 BLE HID 键盘。
- 字符：密码仅 ASCII 字母/数字/英文符号，无需中文/Emoji 密码；希望有键盘布局菜单。UI 用中文。
- 供电：USB 供电的桌面原型，不要求电池。
- 安全：首版实用级（主密码、慢 KDF、认证加密、自动锁定），同时已给出 C（Secure Boot v2、Flash 加密）评估结论；当前未烧写 eFuse。
- 功能：常用字段、密码生成器、搜索、加密备份/恢复、CSV 导入、TOTP 尽量支持；无现成密码库要迁移；用户不要求人为设条数上限，按 Flash 实际容量评估。**首版实现采用固定 1024 条索引（满足 ≥1000 条典型记录目标，具体槽容量与实机条数待验收）**，属已记录限制；TOTP 列 M4 未实施。
- 详见 [需求基线 v1.1](docs/requirements/01-需求基线-v1.md)：首轮基线 + 开发期新增需求/限制（第 7 节）。

## 关键核查结论

1. **屏幕与按键配置已按用户确认更新。** 官方 Air10X Air101 示例使用 0.96 寸 ST7735S、160×80 横屏、`direction=2,xoffset=1,yoffset=26`；其 Air101 引脚不能直接套到 ESP32-C3。新工程 `firmware/main/drivers/st7735.c` 按旧工程 ST7735S 曾工作的 ESP32-C3 引脚和初始化命令实现，MADCTL=0x60、gap=(1,26)，真实方向/镜像/颜色需在用户通知后烧录实机确认。旧 COM5 日志中的 ST7789V3 配置是旧工程后期固件遗留，已不再采用。
2. **不能做 USB HID。** ESP32-C3 的 USB Serial/JTAG 是固定串口/JTAG 设备，不能改成 USB 键盘；BLE HID 是现实方案，目标系统需蓝牙且在系统内使用。
3. **输入限制。** BLE HID 发送按键用法码，按键字符受目标系统当前键盘布局影响；密码仅承诺 ASCII，且要按布局选择对应映射。中文/Emoji 密码、剪贴板自动填充不在此通道能力内。
4. **安全加固不可逆。** 当前芯片 `SECURE_BOOT_EN=False`、Flash 加密关闭、eFuse 密钥块为空。C 技术上可行，但会永久修改 eFuse，配置错误或密钥丢失可能无法启动或更新；首版不启用，建议另备第二块板做 M4 实验。
5. **Wi-Fi 网页是受控本地入口。** 用户需要 D，因此纳入范围，但设计为默认关闭、板端解锁后手动开独立 SoftAP、随机 WPA2 口令、无互联网、网页不能解锁/提交主密码、锁定即关闭 AP 和会话；首版不把它开放为公网服务。

## 当前交付物

- [需求基线 v1.1](docs/requirements/01-需求基线-v1.md)：首轮回答、已批准的设计默认值、交互稿闸门与进度记录要求，以及第 7 节开发期新增需求、限制与决策（m02084/m02312/m02644/m02998/m03247/m03316/m03813/m03872）。
- [总体技术方案 v1（已获用户批准）](docs/design/01-总体方案.md)：硬件/软件路线、加密存储、UI/键位、BLE HID、三种维护入口、M0–M4 阶段与验收。
- [用户交互行为 v1（用户已批准）](docs/design/03-用户交互行为.md)：页面、按键、确认与取消、默认值、错误/断电结果、Mermaid 流程和需重点审核的默认值。
- [安全评估与加固结论 C](docs/design/02-安全评估与加固结论.md)：当前 eFuse 实测、实用级 D1 边界、Secure Boot/Flash 加密代价与建议步骤、Wi-Fi 风险；仅评估，未授权烧写。
- [实现进度](docs/development-log/实现进度.md)：已实现（已验证）/已写未验证/未实现的持续记录；当前 M0–M3 代码与完整构建/主机测试已通过，实机烧录与启动/初检完成，其余硬件验收进行中。
- [使用说明（初稿，待实机核对）](docs/user-guide/使用说明-初稿.md)：首次设置、日常操作、BLE 配对/发送、PC 与 Wi-Fi 管理、构建烧录与限制。
- [PC 工具说明](tools/pc/README.md)、[网页前端说明](firmware/main/web/README.md)、[BLE 模块说明](firmware/main/ble/README.md)。
- [首轮问题原文](docs/requirements/00-首轮确认问题.md)。
- [开发记录 2026-12-31](docs/development-log/2026-12-31.md)。
- [实现规格 M0–M3](docs/design/04-实现规格-M0-M3.md)：硬件引脚、加密存储格式、管理协议、网页安全约束与模块分工。
- [固件说明](firmware/README.md)、[最终构建日志归档](docs/development-log/evidence/fw_build_final5.log)、[验证证据说明](docs/development-log/evidence/README.md)。
- 源码：`firmware/`（ESP-IDF 固件）、`tools/pc/`（Python/Tkinter PC 工具）、`tests/`（主机侧测试：保险库/BLE/UI/PC/网页）。

## 验证结果（2026-12-31，主机/构建与实机初检）

- 固件：ESP-IDF 5.4.1 `idf.py build` 最新成功（含 m04591 请求头上限 2048 与鉴权移除 getpeername 修复），0 警告 0 错误；bin `0x1603A0`=1,442,720 字节（此前 m04293 网页鉴权修复版为 0x160550=1,443,152 字节，含 m03872 A+B 内存优化与串口停止超时回收补丁的版本为 0x160170=1,442,160 字节）；bootloader 0x5160（36%）；A+B 优化后静态 DRAM 224,592/321,296 字节（69.9%，余 96,704），`.bss` 106,336B（行缓冲移入堆，较前减少 6,136B），见 [A+B 构建日志](docs/development-log/evidence/hw-memopt-build.log)、[体积记录](docs/development-log/evidence/hw-memopt-size.txt) 与 [回收补丁构建日志](docs/development-log/evidence/hw-memopt-reap-build.log) 与 [网页鉴权修复构建日志](docs/development-log/evidence/hw-wifi-unauth-build.log)，以及 [请求头/鉴权修复构建日志](docs/development-log/evidence/hw-wifi-header-build.log)。
- 保险库主机测试：503 checks 通过；断电/写失败注入恢复套件 66 次（48 注入失败 + 18 干净完成，18 组）通过（使用主机测试桩，不代表真实 mbedTLS/实机）；含新增“清空凭据”原子性与失败注入用例。
- UI 主机桩：全流程走查（建库/清库、首页、详情、表单/键盘、生成器、蓝牙、管理、设置、关于、清空凭据）与 160×80 截图，修复了对话框默认取消可被短按中键绕过、列表重叠等问题；`regress_02084.py`、`regress_clear_creds.py`、`regress_cyclic_nav.py`（12 组首尾循环）与 `regress_03316.py`（6 项清除入口迁移与错误码）回归通过；发送序列主机单测 `TEST_EXIT=0`（[运行日志](docs/development-log/evidence/ble-send-seq-02644-run.log)）。
- PC 工具：`Ran 99 tests in 23.792s — OK`（[pc-tests-wifi-unauth.log](docs/development-log/evidence/pc-tests-wifi-unauth.log)）；网页：Node 13 项全过、无头 Chrome mock 109 项断言通过（[web-node-tests-wifi-unauth.log](docs/development-log/evidence/web-node-tests-wifi-unauth.log)、[web-smoke-wifi-unauth.log](docs/development-log/evidence/web-smoke-wifi-unauth.log)）；UI 四组回归此前通过（[ui-regress-memopt.log](docs/development-log/evidence/ui-regress-memopt.log)），本次未改 UI。
- **实机初检（非完整验收）**：2026-12-31 已先擦除 vault 区再完整烧录 COM5，修复启动重复初始化 SPI2 后启动无 panic；用户 m01891 照片确认屏幕点亮、文字方向与布局正常、五向键可操作并进入搜索页；发现反显后改为 INVON 并 `app-flash`，颜色待确认。PC 串口打开已实测不再复位；m02084 三项修复、“清空凭据”、m02644 修复版与 m03247/m03316 版（错误码/阶段显示、清除保险库入口迁到解锁菜单）已 `app-flash`（未擦 vault），启动日志正常；用户 m02644/m02084 等修复已复测 OK。用户 m03796 复现 Wi‑Fi 管理仍失败并上报错误码：`阶段=启动网页服务 错误码=0xB008 (ESP_ERR_HTTPD_TASK) heap=3112 largest=2048`，根因是 SoftAP 启动后堆仅约 4KB，HTTPD 14,336B 任务栈创建失败，按用户 m03872 实施 A+B 内存优化；固件 0x160170 已 `app-flash` 成功（仅 app、未擦 vault、未烧 eFuse），启动日志正常、开机不再常驻串口管理任务，初始堆较优化前 +6,144B；用户 m04293 随后确认 Wi‑Fi 热点与网页服务已能开启，但网页提示“当前客户端未获授权”。已定位为旧 `peer_allowed()` 依赖 AP/DHCP 事件缓存，首个 HTTP 请求可能被直接 403；改为首个请求时用 `esp_wifi_ap_get_sta_list()` 绑定并校验当前唯一关联 STA 的 MAC，补充绑定/拒绝日志，移除 IP 缓存依赖。用户 m04591 随后反馈网页提示 `Header fields are too long`；实机日志显示浏览器请求头超过 `CONFIG_HTTPD_MAX_REQ_HDR_LEN=512` 被 httpd 直接 431，进入处理器的请求又因 `getpeername()` 失败被拒。已移除 `getpeername()` 依赖并改为仅按唯一关联 STA MAC 鉴权，`CONFIG_HTTPD_MAX_REQ_HDR_LEN` 512→2048 并加静态断言；最新固件 0x1603A0=1,442,720B 已 23:01 `app-flash` 成功（仅 app、未擦 vault、未烧 eFuse），启动日志正常、ELF SHA 一致，待用户复测网页。BLE 配对与三动作发送、真实 PC 管理命令往返、SoftAP/网页、长按与完整导航、容量与耗时等仍待实机验收；不得把主机或构建通过当作实机通过。

## 当前闸门与下一步

- 用户已于 2026-12-31 批准总体方案第 11 节六项，全部按推荐执行；批准记录见 [总体方案](docs/design/01-总体方案.md)第 11 节。
- 用户审核通过 [用户交互行为文档 v1](docs/design/03-用户交互行为.md) 后，批准直接实现 M0–M3；已通过 Timeline 讨论 `note-60fafb270f875066` 通知继续实机验收，首次擦除 vault 并完整烧录、后续 `app-flash` 均已完成。当前**实机验收进行中**：用户已复测 m02084/m02644 等修复 OK；Wi‑Fi 管理错误码 0xB008 已定位为内存不足，按 m03872 实施 A+B 优化并烧录后，用户 m04293 确认热点与网页服务可开启；网页 403“当前客户端未获授权”已修复，随后按 m04591 修复请求头上限 512→2048 与 `getpeername()` 误拒并烧录 0x1603A0，待用户复测网页完整功能；仍待确认反显颜色、“清空凭据”实机操作、PC 真实命令往返/备份恢复、BLE Windows/Android 配对与三动作、长按/完整导航、容量与耗时；M4（eFuse 加固、其他布局/系统、TOTP）不实施。
- 实现选择：首版 UI 使用旧工程自研 gfx + 精简中文字库（非 LVGL），屏幕为 Air10X 0.96 寸 ST7735S 160×80；已记录在实现规格与进度文档。
- 代码开始实施后，按 [实现进度](docs/development-log/实现进度.md) 持续记录已实现、已写未验证、未实现、阻塞和下一步；未验证不标记为已实现。
- 安全加固 C 目前只完成评估，未烧写任何 eFuse；未来实施前需单独取得用户明确同意并准备第二块板。

## 目录

| 目录 | 用途 |
| --- | --- |
| `docs/requirements/` | 需求、范围、确认记录与问题清单 |
| `docs/design/` | 总体方案、安全评估、交互行为、硬件适配与接口设计 |
| `docs/reference/` | 官方资料、参考代码与来源说明 |
| `docs/development-log/` | 开发记录、实现进度、决策、测试与问题复盘 |
| `firmware/` | ESP-IDF 5.4.1 设备固件（M0–M3 代码完成；`firmware/build/` 为构建产物） |
| `tools/` | Python/Tkinter PC 管理工具（M2 代码完成，主机测试通过） |
| `docs/user-guide/` | 使用说明初稿（含 BLE 配对、录入、PC/Wi-Fi 管理、首次迁移、故障排查，待实机核对） |
| `tests/` | 主机侧自动化测试（vault/BLE 逻辑/UI/PC/网页）；实机验收记录持续补入实现进度文档 |

## 已归档参考资料

- [ESP32-C3 核心板资料](docs/reference/hardware/esp32c3-core/README.md)：LuatOS 板卡说明、两版原理图、尺寸图与图片。
- [Air10X 屏幕扩展板资料](docs/reference/hardware/air10x-lcd-2672/source.md)：官方原理图压缩包、解压文件、网页截图与限制说明，附带 [文件校验和](docs/reference/hardware/air10x-lcd-2672/SHA256SUMS.txt)。
- [研究辅助记录](docs/reference/hardware/air10x-lcd-2672/research/README.md)：COM5 只读日志采集脚本与已脱敏的会话查询辅助脚本，仅作研究用途，不是产品代码。
- 临时研究目录的官方资料与脚本已并入项目并校验（15 个文件 SHA-256 全部通过），临时目录已清理。

## 许可证

本项目原创代码、文档、配图与固件镜像采用 GNU General Public License v3.0（SPDX：`GPL-3.0-only`），许可证全文见 [LICENSE](LICENSE)。

`docs/reference/` 中归档的厂商 PDF、原理图、KiCad 工程、截图和压缩包等第三方资料版权归各自权利人所有，不属于上述原创内容授权范围，其原文件可能包含厂商本机路径且未附明确分发许可；如需再分发，请自行核对并取得相应许可。

界面点阵字库由开发环境中的系统微软雅黑字形生成；若公开分发或商用，请先核对原字体许可，必要时改用开源字体重新生成。

## 公开版脱敏说明

本仓库公开版已对真实设备/客户端 MAC、可识别的演示账号与本机工作路径做脱敏，并重写了 V1.0 提交与标签（公开历史不含替换前的旧提交对象）。设备与操作流程未因此改变；占位符、替换范围及保留项见 [公开版脱敏说明](docs/development-log/公开版脱敏说明.md)。
