# BLE HID 模块（NimBLE + esp_hid 外设）

本目录实现蓝牙键盘输出通道。设备作为 BLE HID over GATT 外设（键盘）工作，解锁后只与注册表中的当前绑定目标重连；只有用户在界面上主动发起配对时，才开启 120 秒配对窗口并显示 6 位随机配对码。只支持 US 键盘布局，不实现布局切换。注释和日志使用中文，不打印密码、用户名或密钥。

## 文件

| 文件 | 说明 |
|---|---|
| `ble_hid.h` | 公开接口与状态结构，含 `pair_downgrade_pending` 字段和 `ble_hid_pairing_confirm_downgrade()` |
| `ble_hid.c` | GAP/SMP 安全流程、绑定注册表（NVS）与 NimBLE store 双写、广播与重连、HID 发送任务 |
| `us_keyboard.h`、`us_keyboard.c` | 可打印 ASCII 0x20–0x7E 到 HID 用法的映射（修饰键 + 键码）；Tab=0x2B、Enter=0x28 |
| `send_sequence.c`、`send_sequence.h` | `ble_send_sequence_build()`：按动作生成账号、Tab、密码、Enter 的键码与修饰键序列 |
| `host_test/` | 主机侧键位表一致性检查与 C 单测源码，不参与固件构建 |

## 硬件与协议要点

- 设备名 `ESP-PWM`，外观为键盘（0x03C1），HID over GATT 服务 0x1812。
- 报告描述符含 Report ID 1：输入报告 8 字节（修饰键、保留字节、最多 6 个键码，标准 6KRO），输出报告 1 字节（5 个 LED 位），另含标准键盘页的修饰键、LED 与 6 键数组用法。发送调用 `esp_hidd_dev_input_set(dev, 0, 1, report, 8)`。
- 输入报告格式为 `[modifier, 0, key1..key6]`。每个字符先发按下报告，保持 15 ms 后发全 0 的释放报告，再间隔 10 ms 发下一个字符的按下报告。
- HID 控制输出报告（LED）只记录到状态，不参与输入逻辑。

## 安全与配对流程

1. 安全参数为 LE Secure Connections（`sm_sc=1`）+ MITM（`sm_mitm=1`）+ bonding，I/O 能力 DISPLAY_ONLY（只显示 passkey，不接受输入），密钥分发 ENC | ID（LTK/IRK）。`sm_sc_only=0` 允许 legacy 对端完成 SMP，但完成后不直接接受，而是进入降级待确认状态。
2. 没有保存过目标时不广播。解锁后若存在当前目标，只有在未暂停且已解锁时才启动普通重连广播；重连只接受当前目标的加密连接，不接受新配对，`pairing_code` 为空。
3. `ble_hid_pairing_start()` 仅在就绪、已解锁、未暂停、不在配对中且不在发送时返回 true。它用 `esp_fill_random()` 加拒绝采样生成均匀的 6 位 passkey（拒绝阈值 `2^32 mod 10^6 = 294967296`，最多重抽 64 次），写入 `pairing_code`（`%06u`）并开始 120 秒倒计时。随后先断开旧 HID 连接（`BLE_ERR_REM_USER_CONN_TERM`），停止普通广播，改为只用于配对的广播；广播名仍为 `ESP-PWM`，不带配对码，配对码只通过状态给本地界面显示。
4. 配对窗口内由 worker 任务处理链路事件：
   - 对端连接后，由 NimBLE SMP 处理 passkey 显示（`BLE_GAP_EVENT_PASSKEY_ACTION` 的 DISPLAY 分支）。
   - `BLE_GAP_EVENT_ENC_CHANGE(status=0)` 后校验 `ble_gap_conn_find` 的 `sec_state.encrypted && authenticated && key_size>=16`，并用 `ble_store_read_peer_sec` 读取本对端的安全记录，确认 `authenticated && key_size>=16`。不满足（Just Works、无 MITM、key_size<7）就判失败，断开并删除密钥，不保存。
   - 记录显示 `sc=1`（LE Secure Connections）且校验通过时，保存绑定并设为当前目标，停止旧广播并尝试建立 HID 连接。
   - 记录显示 `sc=0`（legacy 降级）时进入 `pair_downgrade_pending=true`、`pair_result=WAITING`，暂留链路和 NimBLE 临时密钥，不写注册表。必须由界面调用 `ble_hid_pairing_confirm_downgrade()` 明确确认（返回 `ESP_OK`）后才保存绑定并设为当前目标。用户取消、窗口超时、锁定、暂停或断开时删除临时密钥、不保存，`pair_result` 分别为 `CANCELLED`、`TIMEOUT` 或 `FAILED`。
   - 窗口内如果旧当前目标用旧 LTK 自动加密重连，立即断开该链路，但不删除其绑定；窗口保持有效，等待新主机配对。
5. 绑定同时写入 NimBLE store 和自建注册表。NimBLE store 由 `CONFIG_BT_NIMBLE_NVS_PERSIST` 持久化到 NVS 命名空间 `nimble_bond`（LTK、IRK、CCC）；自建注册表在 NVS 命名空间 `pm_ble`，键 `targets`，blob 含 magic、version、count、8 个槽位（地址 6 字节、地址类型、显示名 40 字节）和 current 索引。
   - NimBLE store 写满时调用 `ble_store_util_status_rr` 回退策略，淘汰最旧的绑定；注册表最多 8 个目标，满了则配对失败。
   - 保存失败（NVS 写失败或注册表已满）不得报成功：`pair_result=FAILED`，不设为当前目标，断开链路并清理临时密钥。
   - 注册表保存失败时用快照回滚内存，保证内存与实际持久化内容一致。
6. 未认证、Just Works、失败、超时、取消、锁定或暂停时，断开链路并删除该对端密钥（`ble_gap_unpair` / `ble_store_util_delete_peer`），不保存为新目标。若对端已在注册表中，同时移除这条旧绑定，避免留下没有密钥的假绑定。
7. 普通重连只允许注册表中的当前目标（按地址和地址类型匹配）建立连接，并由对端用已保存的 LTK 加密；其他设备连接会被忽略或断开。`ENC_CHANGE(status=0)` 校验 `encrypted && authenticated && key_size>=16` 后才置 `connected=true`。当前目标是 legacy 绑定时，加密重建的 `authenticated` 来自存储记录，可以直接恢复。
8. `ble_hid_on_lock()` 断开链路、停止广播、取消配对（清空 `pairing_code`）、中止发送（置 `CANCELLED`，不补发），保留绑定。
9. `ble_hid_set_current` 与 `ble_hid_forget` 都会持久化。`forget` 同时调用 `ble_gap_unpair` 删除 NimBLE 密钥；`set_current` 持久化失败时保持原目标。解锁后（`on_unlock`）只有当前目标可以重连。
10. `ble_hid_pause(disconnect)` 进入管理暂停：清空配对窗口、中止发送并置 `CANCELLED`，`disconnect=true` 时断开链路。`ble_hid_resume_from_management()` 清除暂停并按内部状态恢复广播，不重新显示配对码。

## 发送接口

发送入口为 `ble_hid_send_begin`，取消入口为 `ble_hid_send_cancel`。

- 动作：`BLE_ACTION_PASSWORD` 只发送密码；`BLE_ACTION_USERNAME` 只发送账号；`BLE_ACTION_USERNAME_TAB_PASSWORD_ENTER` 发送账号 + Tab(0x2B) + 密码 + Enter(0x28)。序列由 `ble_send_sequence_build()` 统一生成，Tab 只出现在账号与密码之间，不会追加到末尾。
- 校验：未知动作、必填字段为 NULL 或空串、存在不可映射字符（不在 0x20–0x7E）时返回 `ESP_ERR_INVALID_ARG`；总按键数超过 264 返回 `ESP_ERR_INVALID_SIZE`；未就绪、锁定、暂停、配对中、未连接、没有当前目标或正在发送时返回 `ESP_ERR_INVALID_STATE`。
- 发送在内部任务中异步逐键完成，进度由 `send_step/send_total` 表示，每个字符计 2 份报告（按下与释放）；完成后 `send_result=DONE`。
- `ble_hid_send_cancel()` 立即停止后续报告；如果已经发出按下报告，只补发一次全 0 释放报告防止卡键，不重发、不回退已按键，`send_result=CANCELLED`。断开时 `send_result=FAILED`，锁定时为 `CANCELLED`。
- 发送缓冲（键码、修饰键、账号和密码临时数组）用完后用 `secure_zero()` 清零；账号和密码不写入 NVS，日志不含密码或用户名。

## 状态字段（`ble_hid_get_status`）

| 字段 | 含义 |
|---|---|
| `ready` | NimBLE host 已同步，esp_hidd 的 START 事件已到达 |
| `suspended` | 未解锁或处于管理暂停，界面应视为不可输出 |
| `has_target`、`target_*` | 是否存在当前目标以及目标信息 |
| `advertising`、`connected` | 是否正在广播，当前目标是否已建立加密连接 |
| `pairing_active`、`pairing_code`、`pair_remaining_s` | 配对窗口状态、6 位数字配对码（仅窗口内有效）、剩余秒数 |
| `pair_result` | `NONE`、`WAITING`、`SUCCESS`、`TIMEOUT`、`CANCELLED`、`FAILED` |
| `pair_downgrade_pending` | 仅在 `pair_result==WAITING` 时有效：对端只完成 legacy 配对，等待用户确认降级 |
| `send_action`、`send_result`、`send_step`、`send_total` | 发送动作、结果与进度（报告数） |

界面集成：`pair_downgrade_pending` 为真时显示“对方仅支持旧版配对（legacy），是否继续？”；用户确认调用 `ble_hid_pairing_confirm_downgrade()`，取消调用 `ble_hid_pairing_cancel()`。确认后从 `ble_hid_get_status` 读取最终 `pair_result`（`SUCCESS` 或 `FAILED`）。

`app.c` 负责在解锁、锁定、暂停、恢复和清除保险库时调用本模块的对应入口；发送期间是否延后自动锁定，由 app 根据 `send_result==RUNNING` 判断。`app_destroy_vault` 通过 `list_targets` + `forget` 逐个删除 NimBLE 密钥与注册表项；`ble_hid_on_lock()` 不清除绑定。

## 构建配置

`firmware/sdkconfig.defaults` 提供以下选项：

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
CONFIG_BT_NIMBLE_SM_LEGACY=y
# CONFIG_BT_NIMBLE_SM_SC_DEBUG_KEYS is not set
CONFIG_BT_NIMBLE_NVS_PERSIST=y
CONFIG_BT_NIMBLE_HID_SERVICE=y
CONFIG_BT_NIMBLE_MAX_BONDS=8
CONFIG_BT_NIMBLE_LOG_LEVEL_ERROR=y
CONFIG_BT_NIMBLE_MSYS_1_BLOCK_COUNT=24
CONFIG_BT_NIMBLE_MSYS_1_BLOCK_SIZE=128
```

其中 `SM_LEGACY=y` 是 legacy 对端完成配对并进入降级确认流程的前提，`SM_SC_ONLY` 保持默认 0；`SM_SC_DEBUG_KEYS` 必须关闭，以避免调试密钥；`MAX_BONDS` 必须至少为 8，才能保存 8 个目标。`MAX_CCCDS`（默认 8）、`SVC_HID_MAX_RPTS`（默认 3，本模块使用输入 8 字节 Report ID 1 和输出 1 字节 LED 共 2 个报告）、`SVC_HID_MAX_INSTANCES`（默认 2）、`HOST_TASK_STACK_SIZE`（默认 4096）、`ATT_PREFERRED_MTU` 使用默认值即可。`SM_LVL` 保持默认 0，安全门禁由本模块在应用层校验 `sec_state`。应用还需要正常初始化 `nvs_flash`（`app_init` 已完成）。

从旧的 sdkconfig 升级时，修改 `sdkconfig.defaults` 后要删除 `firmware/sdkconfig` 重新生成，或手动修改 `firmware/sdkconfig`，否则新选项不会生效。

`firmware/main/CMakeLists.txt` 的 `REQUIRES` 包含 `bt`、`esp_hid`、`nvs_flash`、`esp_event`：`bt` 提供 NimBLE 协议栈（`nimble_port_init`、`esp_nimble_enable`、`ble_gap_*`、`ble_store_*`、`ble_svc_gap_*`），`esp_hid` 提供 `esp_hidd_dev_init` 与 `esp_hidd_dev_input_set`，`nvs_flash` 用于注册表存储，`esp_event` 用于 esp_hidd 事件循环。`SRCS` 包含 `ble/ble_hid.c`、`ble/us_keyboard.c` 与 `ble/send_sequence.c`。若需要更多绑定数，同时调整 `CONFIG_BT_NIMBLE_MAX_BONDS` 与 `BLE_TARGETS_MAX`（`ble_hid.h`）。

## 主机测试

`host_test/` 下的检查不访问串口，也不需要开发板。

- `python firmware/main/ble/host_test/check_keymap_tables.py`：解析 `us_keyboard.c` 中的键位表，与脚本内独立写出的 US 布局期望表逐项比对，并检查 0x20–0x7E 全部可映射、Shift 使用正确、无重复键码、没有只能靠 Shift 输入的键以及 Tab、Enter 键码正确。发现缺项、重复或不一致时以非零退出码结束。
- `test_us_keyboard.c`：不依赖 libc 的独立 C 测试，退出码为失败项数。用宿主 C 编译器把它与 `us_keyboard.c` 一起编译运行，例如 `gcc -std=c99 -ffreestanding -I firmware/main/ble firmware/main/ble/host_test/test_us_keyboard.c firmware/main/ble/us_keyboard.c -o test_us_keyboard`。
- `test_send_sequence.c`：与 `us_keyboard.c`、`send_sequence.c` 一起编译运行，覆盖三种动作、Tab 紧跟账号且不在末尾、长度刚好和不足、非法动作、空字段、不可映射字符与空指针，退出码为失败项数。

配对、加密重连、绑定持久化和 HID 按键时序依赖 NimBLE 与真实主机，需要上板验证。
