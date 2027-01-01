# BLE HID 模块（NimBLE + esp_hid 外设）

本目录实现「蓝牙键盘」输出通道：设备作为 BLE HID over GATT 外设（键盘），在解锁后只与注册表中
当前绑定目标重连；只有用户在界面主动发起配对时才开启 120 秒配对窗口并显示 6 位随机配对码。
仅支持 **US 键盘布局**，不实现布局切换。所有注释、日志均为中文，不打印密码、用户名或密钥。

## 文件

| 文件 | 说明 |
| --- | --- |
| `ble_hid.h` | 公开接口与状态结构（保持兼容；新增 `pair_downgrade_pending` 字段与 `ble_hid_pairing_confirm_downgrade()`） |
| `ble_hid.c` | GAP/SMP 安全流程、绑定注册表（NVS）、广播/重连、HID 发送任务 |
| `us_keyboard.h/.c` | 可打印 ASCII 0x20–0x7E → HID 用法（修饰键 + 键码）映射；Tab=0x2B、Enter=0x28 |
| `send_sequence.c/.h` | 发送序列构造 `ble_send_sequence_build()`：按动作生成 账号→Tab→密码→Enter，失败时清零计数 |
| `host_test/` | 主机侧键位表一致性检查脚本与 C 单测源码（不参与固件构建） |

## 硬件与协议要点

- 设备名 `ESP-PWM`，外观键盘（0x03C1），HID over GATT 服务 0x1812。
- 报告描述符：Report ID 1，输入报告 8 字节（modifier、保留、6 键码，标准 6KRO），输出报告 1 字节（5 个 LED 位）；
  另含标准键盘页用法（修饰键、LED、6 键数组）。发送使用 `esp_hidd_dev_input_set(dev, 0, 1, report, 8)`。
- 输入报告格式：`[modifier, 0, key1..key6]`。每个字符先发「按下」，保持 15 ms 后发「释放」（全 0 键码）；
  释放后再间隔 10 ms 发下一个按下报告。
- HID 控制输出报告（LED）只记录到状态，不参与输入逻辑。

## 安全与配对流程

1. 安全参数：LE Secure Connections（`sm_sc=1`）+ MITM（`sm_mitm=1`）+ bonding，I/O 能力 DISPLAY_ONLY（只显示 passkey，不接受输入）；
   密钥分发 ENC | ID（LTK/IRK）。`sm_sc_only=0` 允许 legacy 对端完成 SMP，但完成后**不直接接受**，而是进入降级待确认状态。
2. 从未保存过目标时不会广播；解锁后若存在当前目标才启动普通重连广播（未暂停、已解锁），只接受当前目标的加密重连，
   不接受新配对、`pairing_code` 为空。
3. `ble_hid_pairing_start()`：仅当 就绪、已解锁、未暂停、不在配对中且未在发送 时返回 true；
   生成均匀分布的 6 位 passkey（`esp_fill_random` + 拒绝采样，拒绝阈值 `2^32 mod 10^6 = 294967296`，最多重抽 64 次），
   写入状态 `pairing_code`（`%06u`）并开始 120 s 倒计时；先断开旧 HID 连接（`BLE_ERR_REM_USER_CONN_TERM`），停止普通广播，
   改为只供配对使用的广播（广播名仍为 `ESP-PWM`，不带配对码；配对码只通过状态给本地 UI 显示）。
4. 配对窗口内的链路管理（worker 任务中处理）：
   - 对端发起连接后由 NimBLE SMP 处理 passkey 显示（`BLE_GAP_EVENT_PASSKEY_ACTION` 的 DISPLAY 分支）。
   - `BLE_GAP_EVENT_ENC_CHANGE(status=0)` 后校验：`ble_gap_conn_find` 的 `sec_state.encrypted && authenticated && key_size>=16`，
     并读取 NimBLE 存储的本对端安全记录（`ble_store_read_peer_sec`）确认 `authenticated && key_size>=16`；
     不满足（Just Works / 无 MITM / key_size<7）→ 判失败，断开并删除密钥，不保存。
   - 记录显示 `sc=1`（LE Secure Connections）→ 校验通过后保存绑定并设为当前目标；断开旧广播并尝试连接 HID（由 HID 协议层完成）。
   - `sc=0`（legacy 降级）→ 进入 `pair_downgrade_pending=true`、`pair_result=WAITING`，暂留链路与 NimBLE 临时密钥，不写注册表；
     必须由 UI 调用 `ble_hid_pairing_confirm_downgrade()` 明确确认（返回 `ESP_OK`）后才保存绑定并设为当前目标；
     用户取消/窗口超时/锁定/暂停/断开 → 删除临时密钥、不保存、`pair_result` 为 `CANCELLED`/`TIMEOUT`/`FAILED`。
   - 窗口内若旧当前目标用旧 LTK 发起自动加密重连：立即断开该链路，但**不删除其绑定**，窗口保持有效等待新主机配对。
5. 绑定保存：双写 NimBLE store（由 `CONFIG_BT_NIMBLE_NVS_PERSIST` 持久化到 NVS 命名空间 `nimble_bond`，LTK/IRK/CCC）
   与自建注册表（NVS 命名空间 `pm_ble`，键 `targets`，blob 含 magic/version/count/8 个槽位：地址 6B、地址类型、显示名 40B、current 索引）。
   - 若 NimBLE store 写满：调用 `ble_store_util_status_rr` 回退策略（会淘汰最旧绑定）；注册表最多 8 个目标，满了则配对失败。
   - **保存绑定失败（NVS 写失败或注册表已满）不得报成功**：`pair_result=FAILED`、不设为当前目标、断开链路并清理临时密钥。
   - 注册表保存失败时通过快照回滚内存，保证与实际持久化内容一致。
6. 未认证 / Just Works / 失败 / 超时 / 取消 / 锁定 / 暂停：断开链路并删除该对端密钥（`ble_gap_unpair` / `ble_store_util_delete_peer`），
   不保存为新目标；若对端原本已在注册表中，同时把这条旧绑定也移除（避免留下无密钥的假绑定）。
7. 普通重连：只允许注册表中的**当前目标**（按地址 + 地址类型匹配）建立连接并由对端用已保存 LTK 加密；
   其他设备连接会被忽略/断开；`ENC_CHANGE(status=0)` 校验 `encrypted && authenticated && key_size>=16` 后才置 `connected=true`。
   与小节 4 相同，若当前目标是 legacy 绑定，加密重建时 `authenticated` 来自存储记录，可直接恢复。
8. `ble_hid_on_lock()`：断开链路、停止广播、取消配对（清 `pairing_code`）、中止发送（置 `CANCELLED`，不补发），**保留绑定**。
9. `ble_hid_set_current` / `ble_hid_forget` 持久化；`forget` 同时 `ble_gap_unpair` 删除 NimBLE 密钥；
   `set_current` 持久化失败保持原目标；`on_unlock` 后仅当前目标可重连。
10. `ble_hid_pause(disconnect)`：暂停（清配对窗口、中止发送置 `CANCELLED`）；`disconnect=true` 断开链路；
    `ble_hid_resume_from_management()` 清除暂停并按状态恢复广播（不重新显示配对码）。

## 发送（`ble_hid_send_begin` / `ble_hid_send_cancel`）

- 动作：`BLE_ACTION_PASSWORD` 只发送密码字符；`BLE_ACTION_USERNAME` 只发送用户名；
  `BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER` 发送 用户名 + Tab(0x2B) + 密码 + Enter(0x28)。
- 发送序列由 `ble_send_sequence_build()` 统一生成（顺序固定为账号→Tab→密码→Enter，Tab 不再被追加到末尾）；主机单测 `host_test/test_send_sequence.c` 输出 `TEST_EXIT=0`（日志 `docs/development-log/evidence/ble-send-seq-02644-*.log`）。
- 校验：未知动作 / 必填字段为 NULL 或空串 / 存在不可映射字符（非 0x20–0x7E）→ `ESP_ERR_INVALID_ARG`；
  总按键数超过 264 → `ESP_ERR_INVALID_SIZE`；未就绪、锁定、暂停、配对中、未连接、无当前目标、正在发送 → `ESP_ERR_INVALID_STATE`。
- 发送在内部任务中异步逐键完成；状态 `send_step/send_total`（每个字符 2 份报告：按下 + 释放）；
  完成后 `send_result=DONE`。
- `ble_hid_send_cancel()`：立即停止后续报告（若已发出「按下」则只补发一次全 0 释放报告防止卡键，不重发、不回退已按键）；
  `send_result=CANCELLED`。断开/锁定时 `send_result=FAILED`（锁定为 `CANCELLED`），不重发不回退。
- 发送缓冲（键码/修饰键与用户名/密码临时数组）在用完后 `secure_zero` 清零；不保存账号密码到 NVS；日志不含任何密码/用户名。

## 状态字段说明（`ble_hid_get_status`）

| 字段 | 含义 |
| --- | --- |
| `ready` | NimBLE host 已同步、esp_hidd START 事件已到达 |
| `suspended` | 未解锁或处于管理暂停（UI 应视为不可输出） |
| `has_target` / `target_*` | 是否存在当前目标及其信息 |
| `advertising` / `connected` | 是否正在广播 / 当前目标是否已加密连接 |
| `pairing_active` / `pairing_code` / `pair_remaining_s` | 配对窗口状态、6 位数字配对码（仅窗口内有效）、剩余秒数 |
| `pair_result` | `NONE/WAITING/SUCCESS/TIMEOUT/CANCELLED/FAILED` |
| `pair_downgrade_pending` | 仅 `pair_result==WAITING` 时有效：对端只完成 legacy 配对，等待用户确认降级 |
| `send_action/send_result/send_step/send_total` | 发送动作、结果与进度（报告数） |

UI 集成：`pair_downgrade_pending==true` 时显示「对方仅支持旧版配对（legacy），是否继续？」；
用户确认调用 `ble_hid_pairing_confirm_downgrade()`，取消调用 `ble_hid_pairing_cancel()`；
确认后从 `ble_hid_get_status` 读取最终 `pair_result`（`SUCCESS` 或 `FAILED`）。

## 目录内构建配置要求

### 1. `sdkconfig.defaults` 必需/建议选项

必须（当前 `firmware/sdkconfig.defaults` 已具备的保持不动，缺的由 lead 补）：

```ini
CONFIG_BT_ENABLED=y
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y
CONFIG_BT_NIMBLE_ROLE_BROADCASTER=y
# CONFIG_BT_NIMBLE_ROLE_CENTRAL is not set
# CONFIG_BT_NIMBLE_ROLE_OBSERVER is not set
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1
CONFIG_BT_NIMBLE_SECURITY_ENABLE=y
CONFIG_BT_NIMBLE_SM_SC=y
CONFIG_BT_NIMBLE_SM_LEGACY=y              # 必须：否则 legacy 对端无法完成配对，降级确认流程不可用
# CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS is not set   # 必须：禁止调试密钥（Just Works 类固定密钥）
CONFIG_BT_NIMBLE_SM_SC_ONLY=0             # 默认 0；不要开启，否则 legacy 对端无法进入确认流程
CONFIG_BT_NIMBLE_NVS_PERSIST=y            # 必须：NimBLE store 持久化到 NVS
CONFIG_BT_NIMBLE_HID_SERVICE=y            # 必须：编译 esp_hid 的 NimBLE HID 传输与 HID GATT 服务
CONFIG_BT_NIMBLE_MAX_BONDS=8              # 必须：默认 3 不够保存 8 个目标
CONFIG_BT_NIMBLE_NVS_PERSIST=y
CONFIG_BT_NIMBLE_LOG_LEVEL_ERROR=y        # 建议：减少日志，避免泄露信息
```

建议/默认即可（无需改动）：

- `CONFIG_BT_NIMBLE_MAX_CCCDS`（默认 8）、`CONFIG_BT_NIMBLE_SVC_HID_MAX_RPTS`（默认 3，本模块用 2 个报告：输入 8 字节 Report ID 1、输出 1 字节 LED）、
  `CONFIG_BT_NIMBLE_SVC_HID_MAX_INSTANCES`（默认 2）、`CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE`（默认 4096）、
  `CONFIG_BT_NIMBLE_MSYS_1_BLOCK_COUNT=24`、`CONFIG_BT_NIMBLE_MSYS_1_BLOCK_SIZE=128`。
- `CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU` 默认即可（报告 8 字节）。
- `CONFIG_BT_NIMBLE_SM_LVL` 保持默认 0（安全门禁由本模块在应用层校验 `sec_state`）。
- 应用还需 `nvs_flash` 正常初始化（`app_init` 已做）。

> 注意：如果从旧 sdkconfig 升级，修改 `sdkconfig.defaults` 后需要删除 `firmware/sdkconfig` 重新生成或手动改 sdkconfig，否则不会生效。

### 2. 组件依赖（`firmware/main/CMakeLists.txt` 的 `REQUIRES`，已存在）

```cmake
REQUIRES bt esp_hid nvs_flash esp_event
```

- `bt`：NimBLE 头文件/协议栈（`nimble_port_init`、`esp_nimble_enable`、`ble_gap_*`、`ble_store_*`、`ble_svc_gap_*`）。
- `esp_hid`：`esp_hidd_dev_init` / `esp_hidd_dev_input_set`。
- `nvs_flash`：注册表 NVS 存储。
- `esp_event`：esp_hidd 事件循环。
- `freertos`、`log`、`esp_system` 等为 IDF 公共依赖，无需列出。

`CMakeLists.txt` 的 `SRCS` 已包含 `ble/ble_hid.c`、`ble/us_keyboard.c` 与 `ble/send_sequence.c`。

## 验证记录

已做（主机侧，不烧录、不占串口、不进行实机测试）：

1. `us_keyboard.c` 主机编译（MinGW gcc 4.8.1，`-std=c99 -ffreestanding -Wall -Wextra -Werror -c`）：通过，无警告。
2. 键位表一致性检查（`host_test/check_keymap_tables.py`）：解析 `us_keyboard.c` 源表并与独立生成的 US 布局期望表逐项比对，
   结果 `printable mapped: 95 shifted: 47 unshifted: 48 failures: []`；确认 0x20–0x7E 全部可映射、shift 使用正确、
   无重复键码、无仅 Shift 可用键；特定键（A/a、!、1、0、)、空格、反斜杠、引号、Tab=0x2B、Enter=0x28）均校验。
   （`host_test/test_us_keyboard.c` 是等价 C 测试源码，因本机 MinGW 缺少 CRT/stdint 头文件未能链接运行。）
3. 固件整体构建：`idf.py -C firmware build` 因项目其他模块 `fonts/fonts.c` 尚未落盘而在 CMake 配置阶段失败（与本模块无关）。
   为单独验证本模块，在临时目录建立最小 IDF 工程（仅 `ble_hid.c`、`us_keyboard.c` 与 `main.c` 桩函数，复用 IDF 5.4.1 工具链），
   结果见下方「编译检查结果」。

编译检查结果（临时工程 `%TEMP%\ble_hid_check`，实际工具链 riscv32-esp-elf-gcc 14.2.0 / ESP-IDF 5.4.1，临时 `sdkconfig.defaults` 含
`CONFIG_BT_NIMBLE_SM_LEGACY=y`、`CONFIG_BT_NIMBLE_MAX_BONDS=8`、`CONFIG_BT_NIMBLE_HID_SERVICE=y`、`CONFIG_BT_NIMBLE_NVS_PERSIST=y`、`SM_SC=y`、
`SM_SC_DEBUG_KEYS` 未开启；仅编译 `ble_hid.c`、`us_keyboard.c` 与一个调用全部公开 API 的 `main.c` 桩）：

- 最终 `idf.py build` 成功：`[11/11] ... Successfully created esp32c3 image`，`ble_hid_check.bin binary size 0x81190 bytes`，
  `Project build complete`；`ble_hid.c.obj` 与 `us_keyboard.c.obj` 均零警告（构建日志 0 条 `warning:`）。
- 首次编译暴露并已修复的问题：`pair_close_locked` 调用处误用了不存在的 `BLE_PAIR_*` 枚举名（已改为 `BLE_PAIR_RESULT_SUCCESS/FAILED/TIMEOUT/CANCELLED`）
  以及一个未使用局部变量；修复后通过。
- 说明：临时工程构建成功只证明本模块在 IDF 5.4.1 + 上述 sdkconfig 下可编译、可链接；项目本体 `firmware/build` 仍因 `fonts/fonts.c` 缺失无法完成配置。

发送序列主机单测（`ble/host_test/test_send_sequence.c` 与 `us_keyboard.c`、`send_sequence.c` 用 zig cc 编译运行）：`TEST_EXIT=0`，覆盖三动作、Tab 紧跟账号且非末尾、长度刚好/不足、非法动作/空字段/非法字符/空指针。

尚未实机验证（截至 2026-12-31 20:18，固件已烧录并启动，但 BLE 配对与发送尚未实测）：NimBLE 实际广播/连接/配对（SC 与 legacy 两种对端）、passkey 显示与输入、
绑定持久化与重启恢复、Windows/Android/Linux 主机键入时序、断开/锁定/暂停时的取消行为、LED 输出。

## 集成事项（已并入主工程，保留作核对清单）

1. `firmware/main/CMakeLists.txt` 的 `SRCS` 已包含 `ble/ble_hid.c`、`ble/us_keyboard.c` 与 `ble/send_sequence.c`。
2. `firmware/sdkconfig.defaults` 增加 `CONFIG_BT_NIMBLE_SM_LEGACY=y`、`CONFIG_BT_NIMBLE_MAX_BONDS=8`（当前为 legacy 未开启、MAX_BONDS 默认 3）；
   并确认 `CONFIG_BT_NIMBLE_NVS_PERSIST=y`、`CONFIG_BT_NIMBLE_HID_SERVICE=y`、`CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS` 未开启已存在。
3. `ble_hid.h` 已新增：`ble_status_t.pair_downgrade_pending`（`bool`，位于 `pair_result` 之后）与 `ble_hid_pairing_confirm_downgrade()`；
   `ui.c` 已引用，其余公开 API 未改。UI 需在 `pair_downgrade_pending` 时提供「确认降级 / 取消」入口。
4. `app.c` 现有调用流程（`ble_hid_init`/`on_unlock`/`on_lock`/`pause`/`resume_from_management`/`forget` 清理绑定）与本模块语义一致；
   发送期间暂停自动锁定由 app 依据 `send_result==RUNNING` 处理，已具备。
5. `app_destroy_vault` 循环 `list_targets` + `forget` 会逐个删除 NimBLE 密钥与注册表；`ble_hid_on_lock()` 不清除绑定。
6. 若后续需要更多绑定数：同时调整 `CONFIG_BT_NIMBLE_MAX_BONDS` 与 `BLE_TARGETS_MAX`（`ble_hid.h`）。
