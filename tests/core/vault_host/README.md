# 保险库核心主机侧测试（vault_host）

本目录只用于在 PC 上验证 `firmware/main/core/vault.c` 的逻辑与断电/重启原子性，不参与 ESP-IDF 固件构建，也不会烧录或访问任何串口。所有口令与记录均为测试用虚构数据，不含真实密码。

## 文件

- `test_main.c`：功能/边界/失败注入主测试，输出 `ALL PASSED: N checks, 0 failures`。
- `test_reboot.c`：独立子进程断电/重启原子性测试（`--suite` 自动遍历）。
- `stub_impl.c`、`test_stub.h`：主机桩实现（内存 NOR Flash、PBKDF2/AES-GCM 替身、互斥锁死锁检测、随机数、日志）。
- `stubs/`：ESP-IDF / mbedTLS / FreeRTOS 的最小头文件，仅提供 `vault.c` 需要的声明。
- 编译产物（`*.exe`、`*.pdb`、`*.img`）不应提交。

## 编译与运行

要求任意可用的 C11 编译器。Windows 上系统 MinGW 可能缺少 libc 头/CRT 库；可用 Zig 自带的 `zig cc`（例如 `pip install ziglang`，无需修改项目构建文件）：

```powershell
# 在仓库根目录执行；$zig 指向 zig.exe
$core = "firmware\main\core"
$t = "tests\core\vault_host"
New-Item -ItemType Directory -Force build\vault_host | Out-Null
& $zig cc -std=c11 -O1 -g -Wall -Wextra -I "$t\stubs" -I $core -o build\vault_host\test_vault.exe "$t\test_main.c" "$t\stub_impl.c" "$core\vault.c"
& $zig cc -std=c11 -O1 -g -Wall -Wextra -I "$t\stubs" -I $core -o build\vault_host\test_reboot.exe "$t\test_reboot.c" "$t\stub_impl.c" "$core\vault.c"
.\build\vault_host\test_vault.exe
.\build\vault_host\test_reboot.exe --suite
```

Linux/macOS/gcc/clang 同理，把 `& $zig cc` 换成 `cc` 并将可执行文件名去掉 `.exe` 即可。`test_reboot.exe` 要求当前工作目录可写，因为它会写出临时镜像 `vault_crash_tmp.img` 并在通过后删除（每个 `--do` 只在结束时写一次，`--verify` 读取后校验）。

最近一次运行结果（Zig 0.17.1 `zig cc`，Windows 主机）：

- `test_vault.exe`：`ALL PASSED: 503 checks, 0 failures`
- `test_reboot.exe --suite`：`CRASH SUITE PASSED: 66 runs (48 injected failures, 18 clean completions) across 18 op/kind groups`

## 桩说明（务必了解其边界）

- **内存 NOR Flash**：容量 `0x1C0000`（约 1.75MB），行为模仿 NOR：写只能把 1 置 0（按位 AND），擦除按 4KB 扇区且要求地址对齐，否则返回错误；越界访问返回错误。
- **失败注入**：`test_fail_set(kind, index)`，`kind` 1=read、2=write、3=erase，`index` 对 write/erase 是第几次调用（从 0 计）及其之后全部失败，对 read 同理。可用 `test_fail_clear()` 解除。主测试与断电测试使用 write/erase 注入；read 注入的桩已提供，但测试用例未覆盖。
- **快照**：`test_snapshot_set(dir)` 开启后，每次写/擦后把整个 Flash 镜像与说明写入该目录的 `snap_NNN.bin/.txt`，用于人工诊断；默认关闭。
- **随机数**：`esp_fill_random` 桩使用可设种子的 xorshift（`test_srand`），仅用于测试可重复，不具备密码学强度。
- **互斥锁**：桩提供静态递归互斥（`xSemaphoreCreateRecursiveMutex` 语义），并在同线程重复获取普通锁时 `abort`，用于捕获 `vault.c` 内部重入/死锁。未做真实多线程抢占测试。
- **PBKDF2-HMAC-SHA256**：`mbedtls_pkcs5_pbkdf2_hmac_ext` 桩是自写的真实 SHA-256/HMAC/PBKDF2 实现，主测试用 RFC 7914 向量（iter=1、iter=2）校验；但**不是** ESP-IDF 里 mbedTLS 的硬件加速/库实现。`mbedtls_md_info_from_type` 返回占位指针，`mbedtls_md_get_size` 返回 32。
- **AES-256-GCM**：**是假实现**——`mbedtls_gcm_crypt_and_tag` 用 HMAC-SHA256 派生的密钥流做异或加密，并用 HMAC-SHA256 生成 16 字节标签实现认证；它验证的是 `vault.c` 的认证/篡改检测逻辑，不验证真实 AES-GCM 的密码学兼容性。真实 `mbedtls_gcm_crypt_and_tag` 第二参数为 `int`，桩与之保持一致。
- **CRC32**：`esp_rom_crc32_le` 桩为真实标准 CRC-32（IEEE 反射多项式），可直接与规格对照。
- **日志**：`ESP_LOGx` 桩只把级别/标签/格式化文本写到 stderr，测试不依赖日志；`vault.c` 的日志中不得出现明文口令/记录内容，如需可 grep 审查。

## 覆盖范围（test_main.c，项数见运行输出）

1. `test_kdf_vectors`：桩 PBKDF2-HMAC-SHA256 对 RFC 7914 向量（iter=1、iter=2）。
2. `test_password_rules`：`vault_password_valid`：NULL、长度 11/12/64/65/93、空格首尾合法、控制字符/制表符/DEL 非法、0x20..0x7E 全部可打印字符（含反引号）截取 64 字混合样本有效。
3. `test_fault_mount`：Flash 超级块区非全 FF 但无有效超级块时，`vault_init()` 返回 `FORMAT`、`vault_is_fault()=true`、`vault_exists()=false`（仅有效库算存在）；`vault_unlock` 返回 `STATE`，`vault_put`/`vault_verify_password`/`vault_change_password` 返回 `LOCKED`；`vault_create` 返回 `STATE` 且不改变故障现场；`vault_destroy` 清除后为 `NO_VAULT`，可正常重建、解锁、再销毁。
4. `test_fresh_and_create`：`vault_init` 幂等；空库 `exists/fault/count/capacity/backup_size`；未解锁时 `put/get/delete/compact/backup_read/restore_begin/unlock/destroy/verify_password` 等返回 `LOCKED`/`STATE`；非法密码 `create` 返回 `INVALID`；创建后保持锁定、不可重复创建（`EXISTS`）；错误密码与长度不符密码解锁均 `AUTH` 且保持锁定；NULL 密码 `INVALID`；正确解锁；空库容量 `total=0xDF000-64`、`used=0/free=total`、备份大小 `128+64`；`kdf_iterations` 默认值。
5. `test_crud`：字段校验（NULL 记录、全空白标题、标题含制表符的口令、非 ASCII 中文口令 `INVALID`、空口令允许、notes 非法 UTF-8 拒绝、无终止符且超过字段上限的 title/notes 拒绝）；`put` 自动生成 32 位小写 hex id；`get` 对非法格式 / 大写 id 返回 `INVALID`、不存在的合法 id 返回 `NOT_FOUND`；新记录 `created=updated` 递增逻辑序号；`index_get` 按 `updated` 降序、越界 `NOT_FOUND`；更新保留 id/created 并推进 updated、收藏位随记录保存；不存在的指定 id 更新返回 `NOT_FOUND`；`set_favorite` 推进 `updated`、收藏位未变时不递增、非法 id `INVALID`/不存在 `NOT_FOUND`；`delete` 不存在 `NOT_FOUND`/非法 `INVALID`；中文、引号、反斜杠、制表符、换行的 notes 解码往返；各字段取到上限（title/username/password 128、url 256、tags 128、notes 1024）的记录可写可读（总 JSON 约 2KB，4KB 上限本身未被触达）；`compact` 保持解锁、记录与 `updated` 不变、逻辑 used 不变；删除后 used 减小；备份大小 = `128 + used + 64`。
6. `test_change_password`：`change_password_checked`：current=NULL 返回 `INVALID`；current 错误时无论 new 是否合法均 `AUTH`；current 正确但 new 过短 `INVALID`；成功后保持解锁，旧密码 `verify_password` 为 `AUTH`、新密码为 `OK`，记录内容与 `updated` 不变；锁定后旧密码解锁 `AUTH`、新密码解锁 `OK`；解锁状态下 `change_password("bad")` 返回 `INVALID`；`change_password(PW1)` 成功后旧密码 `PW2` 失效、`PW1` 可重新解锁；重新解锁后新记录的逻辑时钟从索引最大 `updated` 继续（=5）；末尾清空记录使后续用例从空库开始。（未测试“新旧密码相同”的组合，也未在单独用例中断言未解锁时 `change_password` 的返回值。）
7. `test_corrupt_record`：直接把某记录密文字节翻转 1 位后，`vault_get`/`vault_read_at` 返回 `CORRUPT` 且 out 清零；`index` 中该记录 `corrupt=true`；`set_favorite` 对损坏记录返回 `CORRUPT`；再插入另一条新记录（扫描旧槽）仍能识别损坏项；锁定再解锁后首次 `index_get` 不显示损坏（`awaiting read`），`vault_read_at` 再次探测后标记 `corrupt=true`；`compact` 保留损坏记录的 `corrupt` 标记且不改变各记录 `updated`；用相同 id 重新 `put` 可覆盖修复损坏记录（`created` 保留原 `updated`、收藏位按新记录）；`delete` 可删除已修复记录。
8. `test_backup_restore`：备份字节级布局：前 128 字节与 Flash 中活动（seq 更大）超级块完全一致，其后为活动槽自槽头起的全部字节，总长 `128+64+data` 且等于 `vault_backup_size()`；`backup_read` 支持任意偏移/部分长度/逐字节分块读取，`offset == total` 返回 0 字节，`offset > total` 或 `out_len==NULL` 返回 `INVALID`；`restore_begin` 对过小/过大总长 `INVALID`；`restore_write` 乱序偏移/重复偏移 `INVALID` 并终止本次恢复、`commit` 返回 `STATE` 且原库保持解锁可用；各种分块写入后 `commit` 成功会**锁定**，旧密码 `AUTH`、备份时密码可解锁且恢复的记录内容/收藏位完整；恢复后逻辑时钟从备份索引最大 `updated` 继续；备份头 magic 损坏或槽内记录头 CRC 损坏时 `commit` 返回 `FORMAT`、保持解锁且原提交完整可读；恢复活动期间 `put/delete/set_favorite/compact/change_password*` 返回 `STATE`，再次 `begin` 也 `STATE`；`restore_abort` 丢弃恢复态后 `commit` 返回 `STATE` 且原库不变；恢复中 `vault_lock()` 后 `write/commit` 返回 `LOCKED`，重新解锁后需重新 `begin`；完整写入并 `commit` 再次成功。
9. `test_destroy_and_fault`：锁定/销毁后状态归零（`exists/fault/unlocked/capacity/kdf_iterations`）、`vault_destroy` 在 `NO_VAULT` 时返回 `STATE`、`unlock` 返回 `STATE`；重建后可用，记录可写可读。更完整的 fault 构建/挂载见 `test_fault_mount`，擦除中途失败的 destroy 见 `test_io_failures` 与 `test_reboot.c`。
10. `test_io_failures`：`create` 第 0 次擦除失败返回 `IO`，清除注入后重建成功；`put` 第 0 次擦除失败返回 `IO` 且旧提交/used 不变，重试成功；`delete` 第 3 次写失败返回 `IO`，索引条目/记录/时钟顺序不变，重新解锁仍为 3 条；`change_password_checked` 第 0 次写失败返回 `IO`，保持解锁、旧密码仍有效、锁定后新密码 `AUTH`、旧密码可解锁且记录完整；`restore_commit` 第 0 次擦除失败返回 `IO`，保持解锁且原提交保留、恢复态清除；`destroy` 第 1 次擦除失败返回 `IO`，之后依实际现场要么仍是可解锁的旧库、要么落入 fault 状态且可被再次 `destroy` 清空。设置快照目录的调用保留为开关检查（此用例传 NULL 关闭）。
11. `test_clear_records`（“清空凭据”）：空库清空返回 OK；未解锁返回 `LOCKED`、恢复中返回 `STATE`；3 条记录后对 erase0、write0、erase1、write1 四种注入均返回 `IO`，且旧 3 条记录、used、解锁状态与主密码保持，清除注入后可重试成功；成功后 count=0、used=0、free=total、backup_size=128+64、旧 id 返回 `NOT_FOUND`、主密码校验 OK、锁定后错密码 `AUTH`/原密码解锁 OK、空库再次清空 OK；清空后新建记录正常（空库重新解锁后逻辑时钟由索引最大 `updated` 重算为 0，故断言 `created==1 && updated==1`）、`compact` 正常、最终 destroy。该用例配合 `check_three_records` 复用三条记录场景。

`test_reboot.c` 在**每个操作各起一个全新子进程**（静态 RAM 清空，模拟掉电重启），对 `put`、`delete`、`fav`、`compact`、`changepw`、`restore`、`destroy`、`create`、`clear` 九种操作分别遍历 `erase`/`write` 失败注入索引 0 直到操作成功，每个注入点再由另一个全新进程校验：要么回到操作前旧提交（旧密码/旧记录集），要么看到完整新提交；绝不允许中间态、无法解锁或既有记录丢失。`clear` 校验旧提交 2 条 A/B 或新提交 0 条、主密码不变、无部分记录。共 18 组、66 次运行（48 次注入失败 + 18 次干净完成）。

## 未覆盖 / 已知限制

- 未运行真实 ESP-IDF 5.4.1 编译/链接与设备运行（本任务不烧录、不占 COM5）；真实 mbedTLS AES-256-GCM、esp_partition API 行为、esp_fill_random 仅通过桩模拟。
- 未做真正的多线程并发/抢占测试（桩为单线程，仅检测同线程死锁重入）。
- 未对 Flash 读失败注入做系统性用例（桩支持，测试未用）。
- 未覆盖实际掉电时 Flash 页面部分编程的模拟（桩的写失败为整体失败）；真实 NOR 半写位模式可能需在硬件测试阶段补充。
- 未直接测试 `vault_put` 在逻辑容量耗尽时返回 `FULL` 的路径（单条最大约 2KB 有效 JSON，测试规模未写满 0xDF000 槽）；未触达 4KB 单条 JSON 上限本身。
- `set_favorite`/`compact` 的擦写失败注入只在 `test_reboot.c` 子进程套件中覆盖，`test_main.c` 未单独断言返回值。
- 备份/记录字节级兼容性只按规格偏移在桩内核对；与 PC/网页端的互操作测试由项目其它测试负责。

## 与实现规格的已知偏差（AAD）

规格第 4 节文字给出超级块中 wrapped_dek 的 GCM AAD 为“字节 0..47 + 108..115”（56 字节），其中包含每次提交都会变化的 `seq`（12..15）、`active_slot`（20..23）、`active_generation`（24..27）。若按字面把真实变化字段纳入 AAD，则任何一次 `put`/`delete`/`compact` 写出新超级块时都无法沿用旧 `wrapped_dek/tag`（会导致 `AUTH`），恢复提交时又无旧备份主密码可重新包裹，功能不可实现。

实际实现（已获 lead 同意）：AAD 长度仍为 56 字节，字段偏移与备份字节格式不变，仅在构造 AAD 的副本时把 12..15、20..27 置零；其余 `magic/version/kdf_iter/reserved/salt/vault_id` 继续认证。所有 `wrap/unwrap` 路径统一走 `wrap_aad()`；超级块 CRC 仍覆盖包含真实 `seq/active_*` 在内的全部字段。文档 `docs/design/04-实现规格-M0-M3.md` 由 lead 同步更新。

