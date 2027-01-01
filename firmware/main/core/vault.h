#pragma once
/* 加密保险库核心接口。所有公开函数内部加锁，可从 UI/管理任务调用。
 * 设计规格见 docs/design/04-实现规格-M0-M3.md。明文只在校验通过后写入调用方缓冲区。 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VAULT_TITLE_MAX   128
#define VAULT_USERNAME_MAX 128
#define VAULT_PASSWORD_MAX 128
#define VAULT_URL_MAX     256
#define VAULT_TAGS_MAX    128
#define VAULT_NOTES_MAX   1024
#define VAULT_ID_MAX      32
#define VAULT_PASSWORD_MIN_LEN 12
#define VAULT_PASSWORD_MAX_LEN 64
#define VAULT_BACKUP_HEADER_SIZE 128
#ifndef VAULT_KDF_ITERATIONS_DEFAULT
#define VAULT_KDF_ITERATIONS_DEFAULT 100000
#endif

typedef enum {
    VAULT_OK = 0,
    VAULT_ERR_FORMAT,   /* 元数据/备份结构损坏 */
    VAULT_ERR_AUTH,     /* 主密码错误或密钥解包失败（不区分原因） */
    VAULT_ERR_CRYPTO,   /* 内部密码学操作失败 */
    VAULT_ERR_IO,       /* Flash 读写/擦除失败 */
    VAULT_ERR_FULL,     /* 槽空间不足 */
    VAULT_ERR_NOT_FOUND,
    VAULT_ERR_INVALID,  /* 字段超长/非法/主密码规则不符/记录损坏 */
    VAULT_ERR_LOCKED,
    VAULT_ERR_EXISTS,
    VAULT_ERR_STATE,    /* 当前状态不允许该操作 */
    VAULT_ERR_CORRUPT,  /* 单条记录认证失败 */
} vault_err_t;

typedef struct {
    char id[VAULT_ID_MAX + 1];      /* 32 位小写十六进制，服务端生成，调用方可留空表示新建 */
    char title[VAULT_TITLE_MAX + 1];
    char username[VAULT_USERNAME_MAX + 1];
    char password[VAULT_PASSWORD_MAX + 1]; /* 仅可打印 ASCII(0x20-0x7E) 或空串 */
    char url[VAULT_URL_MAX + 1];
    char tags[VAULT_TAGS_MAX + 1];
    char notes[VAULT_NOTES_MAX + 1];
    bool favorite;
    uint64_t created;   /* 由保险库生成的单调逻辑序号，不是墙上时间 */
    uint64_t updated;   /* 同上；越大越新 */
} vault_record_t;

typedef struct {
    char id[VAULT_ID_MAX + 1];
    uint64_t updated;
    bool favorite;
    bool corrupt;       /* 读取/解密失败后置位，会话内保留 */
} vault_index_t;

const char *vault_err_name(vault_err_t err);
bool vault_password_valid(const char *password); /* 12-64 个 0x20-0x7E，不修剪空白 */

/* 挂载数据分区并校验超级块/活动槽结构。可重复调用。 */
vault_err_t vault_init(void);
bool vault_exists(void);     /* 存在有效保险库 */
bool vault_is_fault(void);   /* 超级块非空但无效，或活动槽结构损坏 */
bool vault_is_unlocked(void);
uint32_t vault_kdf_iterations(void); /* 当前库保存的迭代数；无库时为默认值 */

/* 首次创建：仅当 NO_VAULT 时允许；成功后仍为锁定状态。 */
vault_err_t vault_create(const char *password);
/* 解锁：成功后才保留 KEK/DEK/索引；失败不改变已锁定状态。 */
vault_err_t vault_unlock(const char *password);
/* 清除 RAM 中的密钥/明文/索引，不写 Flash。 */
void vault_lock(void);
/* 修改主密码：仅解锁时；原子替换超级块，保持解锁。 */
vault_err_t vault_change_password(const char *new_password);
/* 修改主密码并校验当前主密码：仅解锁时。current 错误返回 VAULT_ERR_AUTH 且不改任何数据；
 * 正确后等价于 vault_change_password(new_password)，保持解锁。 */
vault_err_t vault_change_password_checked(const char *current, const char *new_password);
/* 校验当前主密码（仅解锁时；未解锁返回 VAULT_ERR_LOCKED）：用当前超级块 salt/kdf_iter 重算 KEK、
 * 解包 wrapped_dek 并与内存 DEK 常数时间比较。匹配返回 VAULT_OK，否则 VAULT_ERR_AUTH。
 * 不修改任何密钥、数据、记录时钟或锁定状态。 */
vault_err_t vault_verify_password(const char *password);
/* 清除全部数据（两级确认由 UI 完成）：擦除两个超级块扇区及两个槽，最后为 NO_VAULT。 */
vault_err_t vault_destroy(void);

size_t vault_count(void);           /* 解锁时有效，否则 0 */
/* 以下容量单位均为字节：total = 槽大小 - 64（不含槽头）；used = data_end - 64，
 * 即已用记录头+密文字节数（不含槽头）；free = total - used。未解锁时均为 0。 */
size_t vault_capacity_total(void);
size_t vault_capacity_used(void);
size_t vault_capacity_free(void);
/* 以下均要求已解锁。索引按 updated 降序。 */
vault_err_t vault_index_get(size_t index, vault_index_t *out);
/* 等价于按当前索引顺序读取；记录损坏返回 VAULT_ERR_CORRUPT（此时 out 清零）。 */
vault_err_t vault_read_at(size_t index, vault_record_t *out);
/* 按 id 读取；内部扫描索引，不按 index。 */
vault_err_t vault_get(const char *id, vault_record_t *out);
/* 新建(id 为空)或更新；成功后 out 回填 id/created/updated/favorite。
 * 字段限制：title 去首尾空白后非空；username/password/url/tags/notes 可空；
 * password 仅可打印 ASCII；所有文本须为合法 UTF-8，且不超过 *_MAX 字节。 */
vault_err_t vault_put(vault_record_t *rec);
vault_err_t vault_delete(const char *id);
/* 原子清空全部凭据：一次槽重写提交，保留保险库超级块/主密码/设置与蓝牙绑定。
 * 空库也可调用并返回 OK；要求已解锁且不处于备份恢复中。 */
vault_err_t vault_clear_records(void);
/* 仅修改收藏位；不改变 updated？实现约定：收藏切换会更新 updated 以反映保存。 */
vault_err_t vault_set_favorite(const char *id, bool favorite);
/* 整理存储：重写活动槽一次（回收残留/丢弃旧提交），不删除有效记录。成功后保持解锁。 */
vault_err_t vault_compact(void);

/* 加密备份容器（未加密的容器头 + 密文槽）：SB(128) || 槽内容[0..data_end) */
size_t vault_backup_size(void); /* 未解锁为 0 */
/* 流式读取备份字节；offset 从 0 开始，可随机读取。out_len 返回本次实际字节数。 */
vault_err_t vault_backup_read(size_t offset, uint8_t *buf, size_t len, size_t *out_len);
/* 恢复分为 begin/write/commit；只允许解锁时调用。begin 校验长度并选择非活动槽并擦除。
 * write 要求 offset 严格顺序，len>0；前 128 字节缓存，其余写入目标槽。
 * commit 校验 SB 与槽头/记录头 CRC（不解密），原子切换超级块，成功后锁定保险库；
 * 当前主密码可能不再适用，解锁须使用备份创建时的主密码。失败保留原提交且不锁定。
 * 任一步失败或恢复流程被 vault_lock() 打断后需重新 begin。 */
vault_err_t vault_restore_begin(size_t total_len);
vault_err_t vault_restore_write(size_t offset, const uint8_t *data, size_t len);
vault_err_t vault_restore_commit(void);
void vault_restore_abort(void);

#ifdef __cplusplus
}
#endif
