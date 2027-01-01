# 验证证据说明

本目录保存无法由纯文本复现的关键证据摘录；较长的测试输出保存在对应测试目录的 README 或测试源码中。除特别注明外，时间均为 2026-12-31（Asia/Shanghai）；2027-01-01 新增的屏幕颜色修正证据为当日时间。

公开版说明（2027-01-01）：本目录日志中的真实 MAC 已替换为文档占位值，本机路径已替换为 `«REPO»`、`«IDF_TOOLS_PATH»` 等占位符；替换范围见 [公开版脱敏说明](../公开版脱敏说明.md)。

| 文件 | 内容 | 来源 |
| --- | --- | --- |
| `fw_build_final5.log` | M0–M3 固件最终完整增量构建日志（2,414 字节）：[4/9] 重新编译 `main/ui/ui.c` 并链接，`Project build complete`，无 warning/error | lead 在 `firmware/` 下用 ESP-IDF 5.4.1 执行 `idf.py build`，原日志为 `«本地工作目录»\fw_build_final5.log`，原样归档 |
| `final5-size.txt` | 最终镜像与内存体积（`idf.py size` 与 Get-Item 核对） | lead 17:57 在 `firmware/` 执行 `idf.py size` |
| `hw-serial-open-reset-probe.txt` | PC 工具原串口打开顺序在 COM5 触发 ESP32-C3 硬件复位的原始捕获（5,450 字节，含 `ESP-ROM`、`rst:0x1 (POWERON)` 与完整启动日志） | lead 18:50 用 pyserial 按 `SerialTransport` 原顺序打开 COM5，只读、不发送管理命令 |
| `hw-serial-open-fixed.txt` | 修复后的 `SerialTransport` 打开 COM5 后连续读取 3 秒的捕获（0 行，无启动日志/复位） | lead 18:52 实测，输出 `dtr False / rts False` |
| `pc-tests-after-serial-fix.log` | PC 工具 99 项主机测试日志（`Ran 99 tests in 66.348s — OK`，含 DTR/RTS 打开顺序回归测试） | lead 18:54 复跑 |
| `hw-fix02084-build.log` | m02084 三项修复（list 每页 10 条、发送动作保存、解锁键盘循环）的 ESP-IDF 5.4.1 构建日志，0 警告/错误，bin 0x15e300=1,434,368B | lead 构建 |
| `hw-fix02084-app-flash.log` | m02084 修复版 COM5 `app-flash` 日志（首次因 PC 工具占用 COM5 失败，关闭后重跑成功；未擦 vault、未烧 eFuse） | lead 烧录 |
| `pc-tests-02084.log` | m02084 修复后 PC 测试 `Ran 99 tests in 26.739s — OK` | lead 复跑 |
| `web-node-tests-02084.log`、`web-smoke-02084.log` | m02084 修复后网页 Node 13 项通过、无头 Chrome 冒烟 109 项断言通过（list 次数期望改为 6 页×10） | lead 复跑 |
| `hw-clear-build.log` | “清空凭据”版 ESP-IDF 5.4.1 构建日志，0 警告/错误；bin 0x15e580=1,435,008B，app 余 0xa1a80（32%）、bootloader 0x5160（36%） | lead 构建 |
| `hw-clear-app-flash.log` | “清空凭据”版 COM5 `app-flash` 日志（Wrote 1435008 bytes / 813178 compressed at 0x00010000，Hash verified，Done；未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-clear-boot.txt` | “清空凭据”版复位后 8 秒启动日志（5,341 字节）：设备 7610、固件 0.1.0-m3、保险库存在、串口管理就绪，ST7735S 与五向键各初始化一次，无 panic/重启；未在实机执行清空 | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `pc-tests-clear.log` | 最新 PC 测试 `Ran 99 tests in 65.880s — OK` | lead 复跑 |
| `web-node-tests-clear.log`、`web-smoke-clear.log` | 最新网页 Node 13 项通过、无头 Chrome 冒烟 109 项断言通过（页面异常记录为空，logErrors 仅预期 409/403/离线） | lead 复跑 |
| `ble-send-seq-02644-build.log`、`ble-send-seq-02644-run.log` | 发送序列主机单测（`send_sequence.c` + `us_keyboard.c`）编译与运行：`TEST_EXIT=0`，覆盖三动作、Tab 紧跟账号、长度边界与非法输入 | lead 编译/运行 |
| `hw-fix02644-build.log` | m02644 修复版 ESP-IDF 5.4.1 构建日志，0 警告/错误；bin 0x15e610=1,435,152B，app 余 0xa19f0（32%） | lead 构建 |
| `hw-fix02644-app-flash.log` | m02644 修复版 COM5 `app-flash` 日志（Wrote 1435152 bytes / 813388 compressed，Hash verified，Done；未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-fix02644-boot.txt` | m02644 修复版复位后 7 秒启动日志（5,341 字节）：设备 7610、固件 0.1.0-m3、保险库存在、BLE 已保存 1 个绑定目标，ST7735S 与五向键各初始化一次，无 panic/重启 | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `hw-wifi-start-fail.txt` | 用户 m02998 复现 Wi‑Fi 管理“开启失败”时的 COM5 运行日志：SoftAP 已启动（`wifi:mode : softAP`、DHCP 192.168.4.1），随后 `httpd: Config option max_open_sockets is too large (max allowed 5, 3 sockets used by HTTP server internally)`、`pm_web: 启动网页管理失败: ESP_ERR_INVALID_ARG` 并回滚 | lead 用新增 `tests/hardware/capture_live.py` 只读采集（DTR/RTS 在 open 前置低、不复位） |
| `hw-wifi-start-build.log` | Wi‑Fi 开启失败修复版 ESP-IDF 5.4.1 构建日志，0 警告/错误；bin 0x15e600=1,435,136B，app 余 0xa1a00（32%） | lead 构建 |
| `hw-wifi-start-app-flash.log` | 修复版 COM5 `app-flash` 日志（Wrote 1435136 bytes / 813397 compressed at 0x00010000，Hash verified，Done；未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-wifi-start-boot.txt` | 修复版复位后 8 秒启动日志（5,450 字节）：ST7735S 与五向键各初始化一次，无 panic/abort/重启 | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `pc-tests-wifi-start.log` | Wi‑Fi 修复后 PC 测试 `Ran 99 tests in 24.338s — OK` | lead 复跑 |
| `web-node-tests-wifi-start.log`、`web-smoke-wifi-start.log` | Wi‑Fi 修复后网页 Node 13 项通过、无头 Chrome 冒烟 109 项断言通过 | lead 复跑 |
| `hw-error-code-build.log` | m03247/m03316 版 ESP-IDF 5.4.1 构建日志，0 警告/错误；bin 0x15f9f0=1,440,240B，app 余 0xa0610（31%） | lead 构建 |
| `hw-error-code-app-flash.log` | m03247/m03316 版 COM5 `app-flash` 日志（Wrote 1440240 bytes / 815603 compressed at 0x00010000，Hash verified，Done；仅写 app，未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-error-code-boot.txt` | 最新版复位后启动日志（5,341 字节，rst POWERON）：ST7735S 与五向键各初始化一次，无 panic/abort | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `pc-tests-error-code.log` | 最新版 PC 测试 `Ran 99 tests in 66.613s — OK` | lead 复跑 |
| `web-node-tests-error-code.log`、`web-smoke-error-code.log` | 最新版网页 Node 13 项通过、无头 Chrome 冒烟 109 项断言通过 | lead 复跑 |
| `ui-regress-03316.log` | UI 最终回归：`regress_02084.py` 4 PASS、`regress_cyclic_nav.py` 12 组 PASS、`regress_clear_creds.py` 4 PASS、`regress_03316.py` 6 PASS | lead 运行 |
| `hw-wifi-start-fail2.txt` | 用户 m03796 复现 Wi‑Fi 管理仍失败时的只读采集输出（872 字节）：`开始启动网页管理: heap=10536 largest=6400`，SoftAP 与 DHCP 192.168.4.1 启动成功，`热点已启动，准备网页服务: heap=4076 largest=2560`，`启动网页管理失败: 阶段=启动网页服务 错误码=0xB008 (ESP_ERR_HTTPD_TASK) heap=3112 largest=2048`，`管理入口开启失败: mode=WEB ... 阶段=启动网页服务` | lead 用 `tests/hardware/capture_live.py` 只读采集，用户实机复现 |
| `hw-memopt-build.log` | m03872 A+B 内存优化版 ESP-IDF 5.4.1 构建日志，0 警告/错误；bin 0x15ffa0=1,441,696B，app 余 0xa0060（31%） | lead 构建 |
| `hw-memopt-size.txt` | A+B 优化版 `idf.py size` 记录：DRAM 224,592/321,296B（69.9%，余 96,704B），`.bss` 106,336B、`.data` 14,832B，Flash Code 875,188B、Flash Data 448,200B | lead 在 `firmware/` 执行 |
| `hw-memopt-app-flash.log` | A+B 优化版 COM5 `app-flash` 日志（Wrote 1441696 bytes / 817795 compressed at 0x00010000，Hash verified，Done；仅写 app，未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-memopt-boot.txt` | A+B 优化版复位后 8 秒启动日志（5,241 字节，rst POWERON）：ST7735S 与五向键各初始化一次，BLE 已保存 1 个绑定目标，无 panic/abort/重启；无 `pm_serial` 启动行，`heap_init` 合计 172,252B（较优化前 +6,144B） | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `pc-tests-memopt.log` | A+B 优化版 PC 测试 `Ran 99 tests in 66.738s — OK` | lead 复跑 |
| `web-node-tests-memopt.log`、`web-smoke-memopt.log` | A+B 优化版网页 Node 13 项通过、无头 Chrome 冒烟 109 项断言通过 | lead 复跑 |
| `ui-regress-memopt.log` | A+B 优化版 UI 回归：`regress_02084.py` 4 PASS、`regress_cyclic_nav.py` 12 组 PASS、`regress_clear_creds.py` 4 PASS、`regress_03316.py` 6 PASS | lead 运行 |
| `hw-memopt-reap-build.log` | 串口停止超时回收补丁构建日志，0 警告/错误；bin 0x160170=1,442,160B | lead 构建 |
| `hw-memopt-reap-app-flash.log` | 回收补丁版 COM5 `app-flash` 日志（Wrote 1442160 bytes / 817921 compressed at 0x00010000，Hash verified，Done；仅写 app，未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-memopt-reap-boot.txt` | 回收补丁版复位后 8 秒启动日志（5,241 字节，rst POWERON，ELF SHA256 `7133d4cf2...` 与构建 ELF 一致）：ST7735S 与五向键各初始化一次，BLE 已保存 1 个绑定目标，无 panic/abort/重启，无 `pm_serial` 启动行 | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `hw-wifi-unauth-1.txt` | 用户 m04293 报告网页提示“当前客户端未获授权”时的只读采集输出：`station: 02:00:00:00:00:53 join, AID=1`、`pm_web: 管理客户端已连接`、`DHCP server assigned IP to a client, IP is: 192.168.4.2`，随后 `httpd_sock_err: error in recv : 104` 断开，无“拒绝非绑定客户端接入”；用于定位旧鉴权依赖 AP/DHCP 事件缓存 | lead 用 `tests/hardware/capture_live.py` 只读采集，用户实机复现 |
| `hw-wifi-unauth-build.log` | m04293 网页鉴权修复版 ESP-IDF 5.4.1 构建日志，0 警告/错误；bin 0x160550=1,443,152B，app 余 0x9fab0（31%） | lead 构建 |
| `hw-wifi-unauth-app-flash.log` | 网页鉴权修复版 COM5 `app-flash` 日志（Wrote 1443152 bytes / 818365 compressed at 0x00010000，Hash verified，Done；仅写 app，未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-wifi-unauth-boot.txt` | 网页鉴权修复版复位后 8 秒启动日志（5,337 字节，rst POWERON，ELF SHA 前缀 `5f3d1872d` 与构建 ELF 一致）：ST7735S 与五向键各初始化一次，无 panic/abort/重启，无 `pm_serial` 启动行；BIN SHA256 `126A54B33A7378B3918C6B206593EE940810A57F8CC96CAC4D3CB9BE4110FD4D` | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `pc-tests-wifi-unauth.log` | 网页鉴权修复版 PC 测试 `Ran 99 tests in 23.792s — OK` | lead 复跑 |
| `web-node-tests-wifi-unauth.log`、`web-smoke-wifi-unauth.log` | 网页鉴权修复版 Node 13 项通过、无头 Chrome 冒烟 109 项断言通过 | lead 复跑 |
| `hw-wifi-header-build.log` | m04591 请求头/鉴权修复版 ESP-IDF 5.4.1 构建日志，0 警告/错误；bin 0x1603A0=1,442,720B，app 余 0x9fab0（31%） | lead 构建 |
| `hw-wifi-header-app-flash.log` | m04591 修复版 COM5 `app-flash` 日志（Wrote 1442720 bytes / 818232 compressed at 0x00010000，Hash verified，Hard resetting via RTS pin，Done；仅写 app，未擦 vault、未烧 eFuse） | lead 烧录 |
| `hw-wifi-header-boot.txt` | m04591 修复版复位后 8 秒启动日志（97 行 4,117 字符，rst POWERON，boot:0xc，ELF SHA 前缀 `3de84c024` 与构建 ELF 一致）：ST7735S 与五向键各初始化一次，BLE 已保存 2 个绑定目标，无 panic/abort/Backtrace，无 `pm_serial` 启动行；BIN SHA256 `7B762098A93079304671C66D39928DE8F9C07234785102AACFFA3FE174C6CA9D` | lead 用 `tests/hardware/capture_boot.py` 采集 |
| `web-node-tests-header.log`、`web-smoke-header.log` | m04591 修复版 Node 13 项通过、无头 Chrome 冒烟 109 项断言通过 | lead 复跑 |
| `hw-bgr-fix-build.log` | 2027-01-01 ST7735S 颜色顺序修正版 ESP-IDF 5.4.1 构建日志（28 行，路径与 MAC 已按公开版占位符脱敏）：[4/9] 重编 `drivers/st7735.c` 并链接，`Project build complete`，0 警告/错误；bin 0x1603D0=1,442,768B，app 余 0x9fc30（31%）、bootloader 0x5160（36% 余） | lead 在 `firmware/` 执行 `idf.py build` |
| `hw-bgr-fix-app-flash.log` | 颜色修正版 COM5 `app-flash` 日志（77 行）：Wrote 1442768 bytes (818229 compressed) at 0x00010000 in 24.2 seconds，Hash of data verified，Hard resetting via RTS pin，Done；仅写 app，未擦 vault、未烧 eFuse | lead 执行 `idf.py -p COM5 app-flash` |
| `hw-bgr-fix-boot.txt` | 颜色修正版复位后 6 秒设备日志（5,342B、97 行，rst POWERON，boot:0xf，ELF SHA 前缀 `2f2197ad7` 与构建 ELF 一致）：ST7735S 打印 `MADCTL=0x68, gap=1,26`，ST7735S 与五向键各初始化一次，无 panic/abort/看门狗；用户 m06794 随后确认颜色显示正确 | lead 用只读串口脚本采集，证据表只保留设备输出（采集脚本的 `BYTES=`/`HAS_*` 检查行不归档） |

其他验证入口（未归档长输出，可复现）：

- 保险库主机测试：`tests/core/vault_host/`（503 checks；崩溃恢复套件 66 次 = 48 注入失败 + 18 干净完成，18 组；含“清空凭据”用例）；边界见该目录 README。
- UI 主机桩：`tests/ui/`（160×80 截图，走查报告见 README；`regress_02084.py`、`regress_clear_creds.py`、`regress_cyclic_nav.py`（12 组首尾循环）与 `regress_03316.py`（6 项清除入口迁移与错误码）回归通过；含 `clear_creds_confirm.png`、`clear_creds_done.png`、`lock_no_clear.png`、`menu_clear_vault.png`、`mgmt_error_code.png`）。
- PC 工具：`tests/pc/`（`Ran 99 tests in 23.792s — OK`，日志见 `pc-tests-wifi-unauth.log`）。
- 网页：`tests/web/`（13 项 Node 单测 + 无头 Chrome mock 109 断言，日志见 `web-node-tests-header.log`、`web-smoke-header.log`）。

这些日志只证明构建/主机侧或已注明的实机探测结果，不代表完整实机验收。

2026-12-31 已烧录并通过启动、显示/五向键初检、串口打开不复位探测。以下版本均已 `app-flash`（仅 app、未擦 vault、未烧 eFuse）且启动正常：m02084 三项修复、“清空凭据”版、m02644 修复版、m02998 Wi‑Fi 开启失败修复版、m03247/m03316 版（异常错误码/阶段显示、清除保险库入口迁到解锁菜单）、m03872 A+B 内存优化版（串口管理按需创建/释放、HTTPD 栈 8192）以及串口停止超时回收补丁版（镜像 0x160170）。用户 m03247 已确认 m02084/m02644 复测 OK。

用户 m04293 随后确认 Wi‑Fi 热点与网页服务已能开启，但网页提示“当前客户端未获授权”。已修复网页客户端绑定（首个 HTTP 请求按当前唯一关联 STA 的 MAC 绑定，不依赖事件/IP 缓存）并烧录镜像 0x160550。

用户 m04591 复测提示 `Header fields are too long`。实机日志确认 `CONFIG_HTTPD_MAX_REQ_HDR_LEN=512` 导致请求头被 httpd 直接返回 431，且 `getpeername()` 失败误拒；已将请求头上限提高到 2048（静态断言）并移除 `getpeername()` 调用。当时最新镜像 0x1603A0 已 app-flash 并启动正常（ELF SHA 一致、无 panic），Web 13 项/Chrome 109 断言通过，待用户复测网页完整功能（后续颜色修正版 0x1603D0 见下）。真实管理命令/BLE 与“清空凭据”等实机操作仍待用户验收。

2027-01-01：完成产品显示名统一后，用户反馈蓝色强调被显示为橙色；确认 ST7735S 面板为 BGR 顺序，`MADCTL` 由 0x60 改为 0x68 并保留 INVON，镜像 0x1603D0=1,442,768B 已 `app-flash`（仅 app、未擦 vault、未烧 eFuse）并启动正常（ELF SHA 前缀 `2f2197ad7` 与构建一致），用户 m06794 确认颜色显示正确。

详细状态与剩余验收项见 [实现进度](../实现进度.md)。
