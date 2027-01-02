# 保险库核心主机侧测试（vault_host）

本目录用于在 PC 上验证 `firmware/main/core/vault.c` 的逻辑、失败注入和断电重启原子性。它不参与 ESP-IDF 固件构建，不烧录，也不访问任何串口。所有口令和记录都是测试用虚构数据，不含真实密码。

## 文件

- `test_main.c`：功能、边界与失败注入主测试，全部通过时输出 `ALL PASSED: N checks, 0 failures`。
- `test_reboot.c`：独立子进程的断电重启原子性测试，`--suite` 会自动遍历各操作和注入点。
- `stub_impl.c`、`test_stub.h`：主机桩实现，包括内存 NOR Flash、PBKDF2 与 AES-GCM 替身、互斥锁死锁检测、随机数和日志。
- `stubs/`：ESP-IDF、mbedTLS、FreeRTOS 的最小头文件，只提供 `vault.c` 需要的声明。
- 编译产物（`*.exe`、`*.pdb`、`*.img`）不应提交。

## 编译与运行

需要任意可用的 C11 编译器。Windows 上的系统 MinGW 可能缺少 libc 头文件或 CRT 库，可以用 Zig 自带的 `zig cc`（例如 `pip install ziglang`），不必修改项目构建文件：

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

Linux、macOS 或 gcc、clang 同理，把 `& $zig cc` 换成 `cc`，可执行文件名去掉 `.exe`。`test_reboot.exe` 要求当前工作目录可写，因为它会写出临时镜像 `vault_crash_tmp.img`，通过后删除；每个 `--do` 只在结束时写一次，`--verify` 读取后校验。

## 桩的边界

- **内存 NOR Flash**：容量 `0x1C0000`（约 1.75 MB），行为模仿 NOR：写只能把 1 置 0（按位与），擦除按 4KB 扇区且要求地址对齐，否则返回错误；越界访问返回错误。
- **失败注入**：`test_fail_set(kind, index)`，`kind` 为 1 表示 read、2 表示 write、3 表示 erase。`index` 对 write 和 erase 是第几次调用（从 0 计），该次及之后全部失败，对 read 同理。用 `test_fail_clear()` 解除。主测试和断电测试使用 write、erase 注入；read 注入的桩已提供，但测试没有覆盖。
- **快照**：`test_snapshot_set(dir)` 开启后，每次写或擦之后把整个 Flash 镜像和说明写入该目录的 `snap_NNN.bin` 与 `snap_NNN.txt`，用于人工诊断，默认关闭。
- **随机数**：`esp_fill_random` 桩使用可设种子的 xorshift（`test_srand`），只用于让测试可重复，不具备密码学强度。
- **互斥锁**：桩提供静态递归互斥（`xSemaphoreCreateRecursiveMutex` 语义），同一线程重复获取普通锁时 `abort`，用于捕获 `vault.c` 内部重入或死锁。它不做真实多线程抢占测试。
- **PBKDF2-HMAC-SHA256**：`mbedtls_pkcs5_pbkdf2_hmac_ext` 桩是自写的 SHA-256、HMAC、PBKDF2 实现，主测试用 RFC 7914 向量（iter=1、iter=2）校验；它不是 ESP-IDF 中 mbedTLS 的硬件加速或库实现。`mbedtls_md_info_from_type` 返回占位指针，`mbedtls_md_get_size` 返回 32。
- **AES-256-GCM**：是假实现。`mbedtls_gcm_crypt_and_tag` 用 HMAC-SHA256 派生的密钥流做异或加密，再用 HMAC-SHA256 生成 16 字节标签做认证。它验证的是 `vault.c` 的认证和篡改检测逻辑，不验证真实 AES-GCM 的密码学兼容性。真实 `mbedtls_gcm_crypt_and_tag` 的第二个参数是 `int`，桩与之保持一致。
- **CRC32**：`esp_rom_crc32_le` 桩是标准 CRC-32（IEEE 反射多项式），可以直接与规格对照。
- **日志**：`ESP_LOGx` 桩只把级别、标签和格式化文本写到 stderr，测试不依赖日志。`vault.c` 的日志不得出现明文口令或记录内容，必要时可以 grep 审查。

## 主测试覆盖范围

1. `test_kdf_vectors`：桩 PBKDF2-HMAC-SHA256 对 RFC 7914 向量（iter=1、iter=2）。
2. `test_password_rules`：`vault_password_valid` 对 NULL、长度 11/12/64/65/93、首尾空格、控制字符、制表符、DEL、0x20..0x7E 全部可打印字符（含反引号）截取 64 字符混合样本的判定。
3. `test_fault_mount`：Flash 超级块区非全 FF 但没有有效超级块时，`vault_init()` 返回 `FORMAT`、`vault_is_fault()=true`、`vault_exists()=false`；`vault_unlock` 返回 `STATE`，`vault_put`、`vault_verify_password`、`vault_change_password` 返回 `LOCKED`；`vault_create` 返回 `STATE` 且不改变故障现场；`vault_destroy` 清除后为 `NO_VAULT`，可以正常重建、解锁、再次销毁。
4. `test_fresh_and_create`：`vault_init` 幂等；空库的 `exists/fault/count/capacity/backup_size`；未解锁时相关操作返回 `LOCKED` 或 `STATE`；非法密码 `create` 返回 `INVALID`；创建后保持锁定，不能重复创建（`EXISTS`）；错误密码和长度不符的密码解锁返回 `AUTH` 并保持锁定；NULL 密码返回 `INVALID`；正确解锁；空库容量为 `total=0xDF000-64`、`used=0/free=total`、备份大小 `128+64`；`kdf_iterations` 默认值。
5. `test_crud`：字段校验（NULL 记录、全空白标题、标题含制表符、非 ASCII 中文口令 `INVALID`、空口令允许、notes 非法 UTF-8 拒绝、无终止符且超过字段上限的 title/notes 拒绝）；`put` 自动生成 32 位小写十六进制 id；`get` 对非法格式或大写 id 返回 `INVALID`，对不存在的合法 id 返回 `NOT_FOUND`；新记录 `created=updated` 并递增逻辑序号；`index_get` 按 `updated` 降序，越界返回 `NOT_FOUND`；更新保留 id 和 created 并推进 updated，收藏位随记录保存；用不存在的指定 id 更新返回 `NOT_FOUND`；`set_favorite` 推进 `updated`，收藏位未变时不递增，非法 id 返回 `INVALID`，不存在返回 `NOT_FOUND`；`delete` 对不存在返回 `NOT_FOUND`、对非法 id 返回 `INVALID`；中文、引号、反斜杠、制表符、换行的 notes 解码往返；各字段取到上限（title/username/password 128、url 256、tags 128、notes 1024）的记录可写可读；`compact` 保持解锁、记录与 `updated` 不变、逻辑 used 不变；删除后 used 减小；备份大小等于 `128 + used + 64`。
6. `test_change_password`：`change_password_checked` 在 current 为 NULL 时返回 `INVALID`；current 错误时无论 new 是否合法都返回 `AUTH`；current 正确但 new 过短返回 `INVALID`；成功后保持解锁，旧密码 `verify_password` 返回 `AUTH`，新密码返回 `OK`，记录内容和 `updated` 不变；锁定后旧密码解锁返回 `AUTH`，新密码返回 `OK`；解锁状态下 `change_password("bad")` 返回 `INVALID`；`change_password(PW1)` 成功后旧密码 `PW2` 失效、`PW1` 可以重新解锁；重新解锁后新记录的逻辑时钟从索引最大 `updated` 继续。末尾清空记录，使后续用例从空库开始。该用例没有测试新旧密码相同的组合，也没有单独断言未解锁时 `change_password` 的返回值。
7. `test_corrupt_record`：把某条记录的密文字节翻转 1 位后，`vault_get`、`vault_read_at` 返回 `CORRUPT` 且输出清零；索引中该记录 `corrupt=true`；`set_favorite` 对损坏记录返回 `CORRUPT`；再插入另一条新记录时扫描旧槽仍能识别损坏项；锁定再解锁后首次 `index_get` 不显示损坏，`vault_read_at` 再次探测后标记 `corrupt=true`；`compact` 保留损坏记录的 `corrupt` 标记且不改变各记录的 `updated`；用相同 id 重新 `put` 可以覆盖修复损坏记录（`created` 保留原 `updated`，收藏位按新记录）；`delete` 可以删除修复后的记录。
8. `test_backup_restore`：备份字节布局中前 128 字节与 Flash 中活动（seq 更大）的超级块完全一致，其后是活动槽自槽头起的全部字节，总长为 `128+64+data` 且等于 `vault_backup_size()`；`backup_read` 支持任意偏移、部分长度和逐字节分块读取，`offset == total` 返回 0 字节，`offset > total` 或 `out_len==NULL` 返回 `INVALID`；`restore_begin` 对过小或过大总长返回 `INVALID`；`restore_write` 乱序偏移或重复偏移返回 `INVALID` 并终止本次恢复，随后 `commit` 返回 `STATE` 且原库保持解锁可用；各种分块写入后 `commit` 成功会锁定，旧密码返回 `AUTH`，备份时的密码可以解锁且记录内容和收藏位完整；恢复后逻辑时钟从备份索引最大 `updated` 继续；备份头 magic 损坏或槽内记录头 CRC 损坏时 `commit` 返回 `FORMAT`，保持解锁且原提交完整可读；恢复期间 `put`、`delete`、`set_favorite`、`compact`、`change_password*` 返回 `STATE`，再次 `begin` 也返回 `STATE`；`restore_abort` 丢弃恢复态后 `commit` 返回 `STATE` 且原库不变；恢复中调用 `vault_lock()` 后 `write`、`commit` 返回 `LOCKED`，重新解锁后需要重新 `begin`；完整写入并 `commit` 可以再次成功。
9. `test_destroy_and_fault`：锁定或销毁后状态归零（`exists/fault/unlocked/capacity/kdf_iterations`），`vault_destroy` 在 `NO_VAULT` 时返回 `STATE`，`unlock` 返回 `STATE`；重建后可用，记录可写可读。更完整的故障构建与挂载见 `test_fault_mount`，擦除中途失败的 destroy 见 `test_io_failures` 与 `test_reboot.c`。
10. `test_io_failures`：`create` 第 0 次擦除失败返回 `IO`，清除注入后重建成功；`put` 第 0 次擦除失败返回 `IO` 且旧提交和 used 不变，重试成功；`delete` 第 3 次写失败返回 `IO`，索引条目、记录与时钟顺序不变，重新解锁后仍为 3 条；`change_password_checked` 第 0 次写失败返回 `IO`，保持解锁，旧密码仍有效，锁定后新密码返回 `AUTH`，旧密码可以解锁且记录完整；`restore_commit` 第 0 次擦除失败返回 `IO`，保持解锁且原提交保留，恢复态清除；`destroy` 第 1 次擦除失败返回 `IO`，之后按实际现场要么仍是可解锁的旧库，要么进入 fault 状态并可以被再次 `destroy` 清空。
11. `test_clear_records`（清空凭据）：空库清空返回 `OK`；未解锁返回 `LOCKED`，恢复中返回 `STATE`；写入 3 条记录后，对 erase0、write0、erase1、write1 四种注入都返回 `IO`，旧 3 条记录、used、解锁状态和主密码保持不变，清除注入后可以重试成功；成功后 `count=0`、`used=0`、`free=total`、`backup_size=128+64`、旧 id 返回 `NOT_FOUND`、主密码校验返回 `OK`，锁定后错密码返回 `AUTH`、原密码解锁返回 `OK`，空库再次清空返回 `OK`；清空后新建记录正常（空库重新解锁后逻辑时钟由索引最大 `updated` 重算为 0，因此 `created==1 && updated==1`），`compact` 正常，最后销毁。该用例配合 `check_three_records` 复用三条记录场景。

## 断电重启测试

`test_reboot.c` 对每个操作起一个全新子进程（静态 RAM 清空，模拟掉电重启），覆盖 `put`、`delete`、`fav`、`compact`、`changepw`、`restore`、`destroy`、`create`、`clear` 九种操作，分别遍历 `erase`、`write` 失败注入的索引，直到操作成功。每个注入点再由另一个全新进程校验：要么回到操作前的旧提交（旧密码和旧记录集），要么看到完整的新提交；不允许出现中间态、无法解锁或既有记录丢失。`clear` 校验旧提交 2 条 A/B 或新提交 0 条、主密码不变、没有部分记录。

## 测试边界

- 只验证 `vault.c` 在桩环境下的逻辑，不包含 ESP-IDF 的编译链接和板端运行；真实 mbedTLS AES-256-GCM、`esp_partition` API 行为和 `esp_fill_random` 都通过桩模拟。
- 桩是单线程的，只检测同线程死锁重入，不做真正的多线程并发或抢占测试。
- Flash 读失败注入有桩支持，但没有系统性用例。
- 不模拟实际掉电时 Flash 页面部分编程，桩的写失败是整体失败；真实 NOR 的半写位模式需要在硬件测试阶段补充。
- 没有直接测试 `vault_put` 在逻辑容量耗尽时返回 `FULL` 的路径：单条最大约 2KB 有效 JSON，测试规模没有写满 `0xDF000` 槽，也没有触达 4KB 单条 JSON 上限。
- `set_favorite` 和 `compact` 的擦写失败注入只在 `test_reboot.c` 子进程套件中覆盖，`test_main.c` 没有单独断言返回值。
- 备份和记录的字节级兼容性只在桩内按规格偏移核对；与 PC 工具、网页端的互操作测试在其他目录。

## 与实现规格的偏差（AAD）

规格第 4 节的文字把超级块中 wrapped_dek 的 GCM AAD 写成“字节 0..47 + 108..115”（56 字节），其中包含每次提交都会变化的 `seq`（12..15）、`active_slot`（20..23）、`active_generation`（24..27）。如果按字面把这些变化字段纳入 AAD，任何一次 `put`、`delete`、`compact` 写出新超级块时都无法沿用旧的 `wrapped_dek` 和 tag（会导致 `AUTH`），而恢复提交时又没有旧备份主密码可重新包裹，功能无法实现。

实际实现中 AAD 长度仍为 56 字节，字段偏移与备份字节格式不变，只在构造 AAD 的副本时把 12..15、20..27 置零；其余 `magic/version/kdf_iter/reserved/salt/vault_id` 继续认证。所有 wrap 和 unwrap 路径统一走 `wrap_aad()`；超级块 CRC 仍覆盖包括真实 `seq/active_*` 在内的全部字段。相关规格见 `docs/design/04-实现规格-M0-M3.md`。
