# 设备固件（ESP32-C3 + Air10X 扩展板）

ESP-IDF 5.4.1 / ESP32-C3，C 语言；自研 gfx + 精简中文字库实现 160×80 ST7735S 界面。实现到 M3，不烧 eFuse、不实现 M4。

## 模块

| 路径 | 职责 |
|---|---|
| `main/main.c` | 启动入口：`app_init` → 屏幕 → 按键 → UI 任务 |
| `main/app.c/.h` | 应用状态机：解锁节流、自动锁定、管理会话开关、设备设置（NVS）、BLE 暂停/恢复 |
| `main/core/vault.c/.h` | 加密保险库：PBKDF2 主密码 → KEK 包裹 DEK，记录 AES-256-GCM，双槽+双超级块原子提交、恢复、压实、备份流、清空全部凭据（`vault_clear_records()`，保留主密码/设置） |
| `main/ble/ble_hid.c` | NimBLE BLE HID 键盘：广播/配对（SC+MITM，降级需确认）、US ASCII 映射、发送任务、绑定目标管理 |
| `main/ble/send_sequence.c/.h` | 发送序列构造：按动作生成 账号→Tab→密码→Enter，供 `ble_hid_send_begin()` 使用 |
| `main/ui/ui.c` | 五向键中文界面（锁定/首页/详情/编辑/生成器/蓝牙/设置/管理/确认对话框/风险提示；菜单 8 项，含“清空凭据”与“清除保险库”，危险确认默认取消；`cycle_i()` 统一所有可选择菜单/列表/选项首尾循环，文本滚动与数值范围保留边界；异常消息页显示错误码，管理开启失败显示错误码与阶段；锁定页不提供清除入口） |
| `main/fonts/` | 生成的 4 位灰度位图字体（ASCII + 界面中文子集） |
| `main/drivers/st7735.c` | 0.96 寸 ST7735S 160×80 SPI 屏：SDA=GPIO3、SCK=GPIO2、CS=GPIO7、DC=GPIO6、RST=GPIO10，SPI2 20MHz mode3；只借用 `esp_lcd_new_panel_st7789()` 作窗口/RAMWR 辅助，控制器初始化与 MADCTL/偏移均为 ST7735S 专用 |
| `main/drivers/keys.c` | 五向键去抖/连发/长按（实机日志引脚映射） |
| `main/mgmt/serial.c` | UART0 115200 行 JSON 管理通道；任务与 UART 驱动按需创建、关闭/锁定释放（方案 A 内存优化），仅解锁且开启管理入口时响应 |
| `main/mgmt/command.c` | 管理协议：hello/list/get/save/delete/backup_*/restore_*/ping；拒绝解锁等命令；list 每页默认/上限 10 条 |
| `main/mgmt/web.c` | 受控 SoftAP 192.168.4.1 + HTTP 服务器、token/Origin/MAC 绑定/CSP/单客户端；首个 HTTP 请求时按当前唯一关联 STA 的 MAC 绑定并校验（不依赖事件/IP 缓存或 `getpeername()`），记录绑定/拒绝日志；`max_open_sockets=HTTPD_MAX_OPEN_SOCKETS 5`，HTTPD 任务栈 8192（方案 B）；`CONFIG_HTTPD_MAX_REQ_HDR_LEN=2048`（原 512 会使浏览器请求头触发 431）并静态断言；记录失败阶段/错误码/堆余量并导出 `mgmt_web_last_error_stage()` |
| `main/web/` | 网页前端（`index.html`、`app.js`、`style.css`，构建时嵌入） |
| `tools/gen_fonts.py` | 使用 Pillow 从系统字体生成 `main/fonts/fonts.c` |
| `partitions.csv` | nvs/phy_init/factory/app 之后的 `vault` 加密数据分区 |

## 构建（Windows，已验证环境）

将下面命令中的 `«IDF_TOOLS_PATH»` 替换为本机 ESP-IDF 工具安装根目录（含 `frameworks/esp-idf-v5.4.1` 与 `python_env`），将 `«REPO»` 替换为本仓库检出目录。

```powershell
$env:IDF_PATH='«IDF_TOOLS_PATH»/frameworks/esp-idf-v5.4.1'
$env:IDF_TOOLS_PATH='«IDF_TOOLS_PATH»'
$env:PATH='«IDF_TOOLS_PATH»/python_env/idf5.4_py3.11_env/Scripts;'+$env:PATH
. '«IDF_TOOLS_PATH»/frameworks/esp-idf-v5.4.1/export.ps1' | Out-Null
cd '«REPO»/firmware'
idf.py build
```

烧录与实机测试：用户已通过 Timeline 讨论 `note-60fafb270f875066` 通知继续；2026-12-31 已先在 COM5 擦除 vault 区并完整烧录，修复启动重复初始化 SPI2 后多次 `app-flash`（未再擦 vault）。m03247/m03316 版（错误码/阶段显示、清除入口迁移）已 `app-flash` 成功，启动日志见 `docs/development-log/evidence/hw-error-code-boot.txt`。后续的 0x160170、0x160550、0x1603A0 三个镜像均为仅 app 的 `app-flash`（未擦 vault、未烧 eFuse），启动正常；Wi‑Fi 管理“开启失败”已取得实机错误码 0xB008（SoftAP 后堆不足，HTTPD 14336B 栈创建失败），用户 m03872 批准 A+B 内存优化；A（串口管理按需创建/释放）与 B（HTTPD 栈 8192）已实现并烧录，随后补充串口停止超时后的非阻塞回收补丁（`mgmt_serial_reap_stopped()`，防止恢复备份等耗时命令期间退出/锁定后 PC 管理无法再开启），镜像 0x160170=1,442,160B 已约 22:00 app-flash，开机不再出现串口管理任务；用户 m04293 确认 Wi‑Fi 热点与网页服务已能开启，但网页提示“当前客户端未获授权”，已修复网页鉴权（首个 HTTP 请求按当前唯一关联 STA 的 MAC 绑定，不依赖事件/IP 缓存），镜像 0x160550=1,443,152B 已 22:34 app-flash。用户 m04591 反馈网页访问提示 `Header fields are too long`；日志显示请求头超过 `CONFIG_HTTPD_MAX_REQ_HDR_LEN=512` 被 httpd 直接返回 431，且进入处理器的请求因 `getpeername()` 在有效 fd 上失败被拒。已移除 `getpeername()` 调用，仅用 `esp_wifi_ap_get_sta_list()` 的唯一 STA MAC 绑定/校验，并将 `CONFIG_HTTPD_MAX_REQ_HDR_LEN` 提高到 2048（静态断言）。0x1603A0=1,442,720B 已 23:01 app-flash，待用户复测网页；2027-01-01 将 `ST7735_MADCTL_LANDSCAPE` 从 0x60 改为 0x68（MX|MV|BGR）并保留 INVON，颜色修正镜像 0x1603D0=1,442,768B 已 app-flash（仅 app、未擦 vault、未烧 eFuse）并自动复位启动正常，用户 m06794 确认颜色显示正确。日常升级只执行 `idf.py -p COM5 app-flash`，不要擦 vault、不要烧写 eFuse；烧录前确认 COM5 未被 PC 工具占用。

### 首次从旧待办固件迁移（重要）

当前板上旧固件的 factory 从 0x10000 占至 0x400000，其中 0x210000–0x3D0000 现在被新分区表划为 `vault`，仍留有旧固件字节。`idf.py flash` 只写入新镜像覆盖的扇区，不会擦除该区域；首次启动新固件会检测到非空但无有效超级块，按设计进入“保险库错误”页（默认“重试”，选“清除保险库”需两级确认且默认取消），清空后进入首次设置。要干净首启，可在首次烧录前于 IDF 5.4.1 环境执行一次 `python -m esptool --chip esp32c3 -p COM5 erase_region 0x210000 0x1c0000`，再 `idf.py -p COM5 flash`。**此后升级固件不要擦除 vault**（仅 `app-flash`/`flash`），否则将丢失凭据；完整说明见 [使用说明](../docs/user-guide/使用说明-初稿.md) 第 7 节。

## 主机侧验证

- 固件完整构建（含嵌入网页资源）见 `docs/development-log/实现进度.md` 的量测记录；m03872 A+B 优化版构建/烧录/启动日志为 `docs/development-log/evidence/hw-memopt-build.log`、`hw-memopt-size.txt`、`hw-memopt-app-flash.log`、`hw-memopt-boot.txt`，主机回归证据 `pc-tests-memopt.log`、`web-node-tests-memopt.log`、`web-smoke-memopt.log`、`ui-regress-memopt.log`；随后串口停止超时回收补丁（镜像 0x160170）见 `hw-memopt-reap-build.log`、`hw-memopt-reap-app-flash.log`、`hw-memopt-reap-boot.txt`；m04293 网页鉴权修复（镜像 0x160550）见 `hw-wifi-unauth-build.log`、`hw-wifi-unauth-app-flash.log`、`hw-wifi-unauth-boot.txt`；m04591 请求头上限/鉴权修复（镜像 0x1603A0）见 `hw-wifi-header-build.log`、`hw-wifi-header-app-flash.log`、`hw-wifi-header-boot.txt` 与网页回归 `web-node-tests-header.log`、`web-smoke-header.log`；2027-01-01 颜色修正（镜像 0x1603D0）见 `hw-bgr-fix-build.log`、`hw-bgr-fix-app-flash.log`、`hw-bgr-fix-boot.txt`；此前 m03247/m03316 版见 `hw-error-code-*`。
- 保险库/重启崩溃/管理命令/网页前端/PC 工具的主机测试位于 `tests/`，不占用串口、不访问实机。
- UI 界面走查用独立主机桩渲染（证据在 `tests/ui/`），**不等同于屏幕/按键实机验证**。

## 限制

- 当前只实现 M0–M3：M4（eFuse 安全启动/Flash 加密、其它系统与键盘布局、TOTP）不做。
- 索引上限 1024 条（`IDX_MAX`）；BLE 只输出 ASCII；仅 US 布局。
- 屏幕驱动为 ST7735S 专用初始化（160×80，xoffset=1/yoffset=26 来自官方 Air10X 方向 2 示例；`MADCTL=0x68`（MX|MV|BGR）并保留 `INVON`）；旧工程 1.47 寸 ST7789V3 是另一块屏，不能在实物上混用。显示方向、基本布局与颜色已由用户确认，长按与按键手感、BLE、PC/网页和容量耗时仍待实机验收确认。
- 内存限制：ESP32-C3 静态 DRAM 已占约 71.8%，SoftAP 启动后堆余量不足以再创建 14,336B HTTPD 任务（0xB008）；因此串口管理任务/UART 驱动改为按需创建并在关闭/锁定时释放（A），HTTPD 栈降为 8192（B）。开发期新增需求与限制见 `docs/requirements/01-需求基线-v1.md` 第 7 节。
- 菜单“清空凭据”仅删除全部凭据，保留主密码、设置、蓝牙绑定；危险确认默认取消、不可恢复。不要对用户现有 vault 执行清空测试，除非用户明确同意。
