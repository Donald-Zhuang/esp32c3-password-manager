#include "vault.h"

#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/pkcs5.h"

static const char *TAG = "vault";

/*
 * 保险库核心实现（规格见 docs/design/04-实现规格-M0-M3.md 第 4 节）。
 *
 * Flash 布局（分区内偏移，均小端）：
 *   SB A   @ 0x0000  4KB（只用前 128B）
 *   SB B   @ 0x1000  4KB（只用前 128B）
 *   slot 0 @ 0x2000  0xDF000
 *   slot 1 @ 0xE1000 0xDF000
 *
 * 所有公开 API 通过同一把互斥锁串行化；*_locked 后缀的内部函数不再加锁。
 * 明文/密钥只存在于静态 RAM 缓冲区，锁定/销毁/失败路径用 secure_zero 清除。
 */

#define VAULT_PART_LABEL "vault"
#define VAULT_PART_MIN_SIZE 0x1C0000u
#define VAULT_SB_A_OFF 0x0000u
#define VAULT_SB_B_OFF 0x1000u
#define VAULT_SLOT0_OFF 0x2000u
#define VAULT_SLOT_SIZE 0xDF000u
#define VAULT_SLOT1_OFF (VAULT_SLOT0_OFF + VAULT_SLOT_SIZE)
#define VAULT_SECTOR_SIZE 0x1000u

#define VAULT_SB_PAYLOAD 128u
#define VAULT_SLOT_HDR 64u
#define VAULT_REC_HDR 88u
#define VAULT_MAX_PLAINTEXT 4096u
#define VAULT_MAX_INDEX 1024u
#define VAULT_KDF_ITER_MAX 10000000u

typedef enum {
    VS_UNINIT = 0,   /* 尚未挂载 */
    VS_UNAVAILABLE,  /* 分区不存在/过小 */
    VS_NO_VAULT,     /* 两个超级块扇区均为 0xFF */
    VS_FAULT,        /* 非全 FF 但没有有效超级块，或活动槽结构损坏 */
    VS_LOCKED,       /* 结构有效，尚未解锁 */
    VS_UNLOCKED,     /* 已解锁，DEK/KEK/索引有效 */
} vault_state_t;

typedef struct {
    uint8_t id[16];
    uint64_t updated;
    uint32_t offset;     /* 记录头相对槽起始的偏移 */
    uint16_t cipher_len; /* 密文字节数（<=4096） */
    uint8_t flags;       /* bit0 = favorite */
    uint8_t corrupt;     /* 会话内 GCM/解析失败标记 */
} vidx_t;
_Static_assert(sizeof(vidx_t) == 32, "vidx_t 必须保持 32 字节紧凑布局");

typedef struct {
    uint32_t generation;
    uint32_t record_count;
    uint32_t data_end;
} slot_hdr_t;

static const esp_partition_t *s_part = NULL;
static vault_state_t s_state = VS_UNINIT;
static vault_err_t s_mount_err = VAULT_OK;

static uint8_t s_kek[32];
static uint8_t s_dek[32];
static uint8_t s_sb[VAULT_SB_PAYLOAD];
static uint8_t s_sb_sector = 0; /* 当前有效 SB：0=A，1=B */

static vidx_t s_idx[VAULT_MAX_INDEX];
static size_t s_count = 0;
static uint32_t s_data_end = 0;
static uint64_t s_clock = 0;

/* 静态工作缓冲，避免 4KB 级数据占用任务栈 */
static uint8_t s_buf_a[VAULT_MAX_PLAINTEXT];
static uint8_t s_buf_b[VAULT_MAX_PLAINTEXT];

/* 恢复流程中间状态（仅在解锁时有效） */
static bool s_restore_active = false;
static uint32_t s_restore_total = 0;   /* 备份总字节数（含 128B SB） */
static uint32_t s_restore_written = 0;
static uint32_t s_restore_target = 0;  /* 目标槽编号 0/1 */
static uint8_t s_restore_sb[VAULT_SB_PAYLOAD];

/* ---------- 互斥锁（静态分配，无堆分配，不会失败） ---------- */

static StaticSemaphore_t s_mu_storage;
static SemaphoreHandle_t s_mu = NULL;
static portMUX_TYPE s_mu_mux = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t mu_get(void)
{
    if (s_mu != NULL) {
        return s_mu;
    }
    portENTER_CRITICAL(&s_mu_mux);
    if (s_mu == NULL) {
        s_mu = xSemaphoreCreateMutexStatic(&s_mu_storage);
    }
    SemaphoreHandle_t m = s_mu;
    portEXIT_CRITICAL(&s_mu_mux);
    return m;
}

static bool mu_lock(void)
{
    SemaphoreHandle_t m = mu_get();
    if (m == NULL) {
        return false;
    }
    return xSemaphoreTake(m, portMAX_DELAY) == pdTRUE;
}

static void mu_unlock(void)
{
    if (s_mu != NULL) {
        xSemaphoreGive(s_mu);
    }
}

/* ---------- 小工具 ---------- */

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

/* 标准 CRC-32/ISO-HDLC（初值 0xFFFFFFFF，多项式反转 0xEDB88320，结果取反） */
static uint32_t vault_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static void secure_zero(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n > 0) {
        *v++ = 0;
        n--;
    }
}

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static bool all_ff(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != 0xFF) {
            return false;
        }
    }
    return true;
}

static size_t bounded_len(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

static int hexval_any(uint8_t c)
{
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a') + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return (int)(c - 'A') + 10;
    }
    return -1;
}

static int hexval_lower(uint8_t c)
{
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a') + 10;
    }
    return -1;
}

static void id16_to_str(const uint8_t id[16], char out[VAULT_ID_MAX + 1])
{
    static const char hexd[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        out[2 * i] = hexd[id[i] >> 4];
        out[2 * i + 1] = hexd[id[i] & 0x0Fu];
    }
    out[VAULT_ID_MAX] = '\0';
}

/* 严格 32 位小写十六进制 id；其余返回 INVALID */
static vault_err_t parse_id16(const char *id, uint8_t out[16])
{
    if (id == NULL) {
        return VAULT_ERR_INVALID;
    }
    if (bounded_len(id, VAULT_ID_MAX + 1) != VAULT_ID_MAX) {
        return VAULT_ERR_INVALID;
    }
    for (size_t i = 0; i < 16; i++) {
        int hi = hexval_lower((uint8_t)id[2 * i]);
        int lo = hexval_lower((uint8_t)id[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return VAULT_ERR_INVALID;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return VAULT_OK;
}

/* 合法 UTF-8（拒绝 0 字节、过长编码、代理区及 U+10FFFF 以上码点） */
static bool utf8_valid(const char *s, size_t len)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t i = 0;
    while (i < len) {
        uint8_t c = p[i];
        if (c < 0x80) {
            if (c == 0) {
                return false;
            }
            i++;
            continue;
        }
        size_t need;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) {
            need = 1;
            cp = c & 0x1Fu;
        } else if ((c & 0xF0) == 0xE0) {
            need = 2;
            cp = c & 0x0Fu;
        } else if ((c & 0xF8) == 0xF0) {
            need = 3;
            cp = c & 0x07u;
        } else {
            return false;
        }
        if (i + need >= len) {
            return false;
        }
        for (size_t k = 1; k <= need; k++) {
            uint8_t cc = p[i + k];
            if ((cc & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (uint32_t)(cc & 0x3F);
        }
        if (need == 1 && cp < 0x80) {
            return false;
        }
        if (need == 2 && cp < 0x800) {
            return false;
        }
        if (need == 3 && cp < 0x10000) {
            return false;
        }
        if (cp > 0x10FFFF) {
            return false;
        }
        if (cp >= 0xD800 && cp <= 0xDFFF) {
            return false;
        }
        i += need + 1;
    }
    return true;
}

static bool text_field_valid(const char *s, size_t max_len)
{
    size_t len = bounded_len(s, max_len + 1);
    if (len > max_len) {
        return false;
    }
    return utf8_valid(s, len);
}

static bool password_field_valid(const char *s, size_t max_len)
{
    size_t len = bounded_len(s, max_len + 1);
    if (len > max_len) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

static bool title_has_content(const char *s)
{
    for (const char *p = s; *p != '\0'; p++) {
        if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            return true;
        }
    }
    return false;
}

static vault_err_t validate_record_input(const vault_record_t *rec)
{
    if (rec == NULL) {
        return VAULT_ERR_INVALID;
    }
    if (!text_field_valid(rec->title, VAULT_TITLE_MAX) || !title_has_content(rec->title)) {
        return VAULT_ERR_INVALID;
    }
    if (!text_field_valid(rec->username, VAULT_USERNAME_MAX)) {
        return VAULT_ERR_INVALID;
    }
    if (!password_field_valid(rec->password, VAULT_PASSWORD_MAX)) {
        return VAULT_ERR_INVALID;
    }
    if (!text_field_valid(rec->url, VAULT_URL_MAX)) {
        return VAULT_ERR_INVALID;
    }
    if (!text_field_valid(rec->tags, VAULT_TAGS_MAX)) {
        return VAULT_ERR_INVALID;
    }
    if (!text_field_valid(rec->notes, VAULT_NOTES_MAX)) {
        return VAULT_ERR_INVALID;
    }
    return VAULT_OK;
}

/* ---------- Flash 访问 ---------- */

static vault_err_t part_read(uint32_t off, void *buf, size_t len)
{
    if (s_part == NULL || off > s_part->size || len > s_part->size - off) {
        return VAULT_ERR_IO;
    }
    esp_err_t err = esp_partition_read(s_part, (size_t)off, buf, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flash read fail off=0x%lx len=%u err=%d",
                 (unsigned long)off, (unsigned)len, (int)err);
        return VAULT_ERR_IO;
    }
    return VAULT_OK;
}

static vault_err_t part_write(uint32_t off, const void *buf, size_t len)
{
    if (s_part == NULL || off > s_part->size || len > s_part->size - off) {
        return VAULT_ERR_IO;
    }
    esp_err_t err = esp_partition_write(s_part, (size_t)off, buf, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flash write fail off=0x%lx len=%u err=%d",
                 (unsigned long)off, (unsigned)len, (int)err);
        return VAULT_ERR_IO;
    }
    return VAULT_OK;
}

static vault_err_t part_erase(uint32_t off, uint32_t len)
{
    if (s_part == NULL || len == 0 || (off & (VAULT_SECTOR_SIZE - 1u)) != 0 ||
        (len & (VAULT_SECTOR_SIZE - 1u)) != 0 || off > s_part->size || len > s_part->size - off) {
        return VAULT_ERR_IO;
    }
    esp_err_t err = esp_partition_erase_range(s_part, (size_t)off, (size_t)len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flash erase fail off=0x%lx len=%u err=%d",
                 (unsigned long)off, (unsigned)len, (int)err);
        return VAULT_ERR_IO;
    }
    return VAULT_OK;
}

/* ---------- 密码学 ---------- */

static int kdf_password(const char *password, const uint8_t salt[16], uint32_t iterations,
                        uint8_t out[32])
{
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)password,
                                         strlen(password), salt, 16, (unsigned int)iterations,
                                         32u, out);
}

/* 原始 AES-256-GCM 加密（in/out 可相同，长度可为 0） */
static int gcm_enc_raw(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad,
                       size_t aad_len, const uint8_t *in, size_t len, uint8_t *out,
                       uint8_t tag[16])
{
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int ret = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (ret == 0) {
        ret = mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, len, iv, 12, aad, aad_len,
                                        in, out, 16, tag);
    }
    mbedtls_gcm_free(&ctx);
    return ret;
}

/* 原始 AES-256-GCM 解密校验（in/out 不可重叠） */
static int gcm_dec_raw(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad,
                       size_t aad_len, const uint8_t *in, size_t len, const uint8_t tag[16],
                       uint8_t *out)
{
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int ret = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (ret == 0) {
        ret = mbedtls_gcm_auth_decrypt(&ctx, len, iv, 12, aad, aad_len, tag, 16, in, len > 0 ? out : NULL);
    }
    mbedtls_gcm_free(&ctx);
    return ret;
}

/*
 * wrapped_dek 的 GCM AAD（56B）：SB 字节 0..47（magic..salt）|| 108..115（vault_id）。
 * 注意：字面字节 0..47 里的 seq(12..15)、active_slot(20..23)、active_generation(24..27)
 * 会在每次槽提交（put/delete/compact/恢复）时改变，而 wrapped_dek/wrap_tag 必须原样保留
 * （恢复时没有备份主密码，无法重新包裹 DEK）。若把这三个可变字段纳入认证，任何提交后
 * 的超级块都无法再用主密码解包。因此 AAD 中这三个字段固定置零，其余字段保持不变。
 * 备份仍直接复制 Flash 中的 128 字节超级块，格式不受影响。
 */
static void wrap_aad(const uint8_t sb[VAULT_SB_PAYLOAD], uint8_t aad[56])
{
    memcpy(aad, sb, 48);
    memset(aad + 12, 0, 4); /* seq：可变，排除认证 */
    memset(aad + 20, 0, 8); /* active_slot / active_generation：可变，排除认证 */
    memcpy(aad + 48, sb + 108, 8);
}

static bool sb_valid(const uint8_t sb[VAULT_SB_PAYLOAD])
{
    if (memcmp(sb, "PMSB0001", 8) != 0) {
        return false;
    }
    if (rd32(sb + 8) != 1u) {
        return false;
    }
    if (rd32(sb + 28) != 0u) {
        return false;
    }
    uint32_t iter = rd32(sb + 16);
    if (iter < 1u || iter > VAULT_KDF_ITER_MAX) {
        return false;
    }
    if (rd32(sb + 20) > 1u) {
        return false;
    }
    for (int i = 116; i < 124; i++) {
        if (sb[i] != 0) {
            return false;
        }
    }
    return rd32(sb + 124) == vault_crc32(sb, 124);
}

/* ---------- 槽与记录的低层校验 ---------- */

static uint32_t slot_base(uint32_t slot)
{
    return (slot == 0) ? VAULT_SLOT0_OFF : VAULT_SLOT1_OFF;
}

/* 读取并校验槽头（magic/version/reserved/CRC/边界）。IO 只代表读失败，结构问题为 FORMAT */
static vault_err_t slot_read_header(uint32_t base, uint8_t hdr[VAULT_SLOT_HDR], slot_hdr_t *out)
{
    vault_err_t e = part_read(base, hdr, VAULT_SLOT_HDR);
    if (e != VAULT_OK) {
        return e;
    }
    if (memcmp(hdr, "PMSLOT01", 8) != 0) {
        return VAULT_ERR_FORMAT;
    }
    if (rd32(hdr + 8) != 1u) {
        return VAULT_ERR_FORMAT;
    }
    for (int i = 24; i < 32; i++) {
        if (hdr[i] != 0) {
            return VAULT_ERR_FORMAT;
        }
    }
    if (rd32(hdr + 60) != vault_crc32(hdr, 60)) {
        return VAULT_ERR_FORMAT;
    }
    uint32_t gen = rd32(hdr + 12);
    uint32_t cnt = rd32(hdr + 16);
    uint32_t end = rd32(hdr + 20);
    if (end < VAULT_SLOT_HDR || end > VAULT_SLOT_SIZE) {
        return VAULT_ERR_FORMAT;
    }
    if (cnt > VAULT_MAX_INDEX) {
        return VAULT_ERR_FORMAT;
    }
    if ((uint64_t)cnt * VAULT_REC_HDR > (uint64_t)(end - VAULT_SLOT_HDR)) {
        return VAULT_ERR_FORMAT;
    }
    if (out != NULL) {
        out->generation = gen;
        out->record_count = cnt;
        out->data_end = end;
    }
    return VAULT_OK;
}

/* 扫描槽内全部记录头。fill=true 时写入 s_idx 并更新 s_count；要求记录总长恰好等于 data_end */
static vault_err_t slot_scan_records(uint32_t base, const slot_hdr_t *sh, bool fill)
{
    uint32_t off = VAULT_SLOT_HDR;
    if (fill) {
        s_count = 0;
    }
    for (uint32_t i = 0; i < sh->record_count; i++) {
        if ((uint64_t)off + VAULT_REC_HDR > (uint64_t)sh->data_end) {
            return VAULT_ERR_FORMAT;
        }
        uint8_t h[VAULT_REC_HDR];
        vault_err_t e = part_read(base + off, h, VAULT_REC_HDR);
        if (e != VAULT_OK) {
            return e;
        }
        if (memcmp(h, "PMRECD01", 8) != 0 || rd32(h + 8) != 1u || rd32(h + 52) != 0u) {
            return VAULT_ERR_FORMAT;
        }
        if (vault_crc32(h, 84) != rd32(h + 84)) {
            return VAULT_ERR_FORMAT;
        }
        uint32_t clen = rd32(h + 48);
        if (clen > VAULT_MAX_PLAINTEXT) {
            return VAULT_ERR_FORMAT;
        }
        if ((uint64_t)off + VAULT_REC_HDR + clen > (uint64_t)sh->data_end) {
            return VAULT_ERR_FORMAT;
        }
        if (fill) {
            vidx_t *ent = &s_idx[i];
            memset(ent, 0, sizeof(*ent));
            memcpy(ent->id, h + 16, 16);
            ent->updated = rd64(h + 32);
            ent->offset = off;
            ent->cipher_len = (uint16_t)clen;
            ent->flags = (uint8_t)(rd32(h + 12) & 1u);
            ent->corrupt = 0;
            s_count = (size_t)i + 1;
        }
        off += VAULT_REC_HDR + clen;
    }
    if (off != sh->data_end) {
        return VAULT_ERR_FORMAT;
    }
    return VAULT_OK;
}

/* 用 DEK 校验槽头空明文 GCM tag（nonce=iv，AAD=槽头 0..31） */
static vault_err_t slot_tag_verify_locked(const uint8_t dek[32], const uint8_t hdr[VAULT_SLOT_HDR],
                                          bool *ok)
{
    uint8_t tag[16];
    uint8_t dummy = 0;
    *ok = false;
    int r = gcm_enc_raw(dek, hdr + 32, hdr, 32, &dummy, 0, &dummy, tag);
    if (r != 0) {
        return VAULT_ERR_CRYPTO;
    }
    *ok = ct_equal(tag, hdr + 44, 16);
    return VAULT_OK;
}

/* 按索引读取并交叉校验活动槽中的记录头 */
static vault_err_t read_record_header_checked(uint32_t base, const vidx_t *ent,
                                              uint8_t hdr[VAULT_REC_HDR])
{
    if (ent->offset < VAULT_SLOT_HDR ||
        (uint64_t)ent->offset + VAULT_REC_HDR + ent->cipher_len > (uint64_t)s_data_end) {
        return VAULT_ERR_FORMAT;
    }
    vault_err_t e = part_read(base + ent->offset, hdr, VAULT_REC_HDR);
    if (e != VAULT_OK) {
        return e;
    }
    if (memcmp(hdr, "PMRECD01", 8) != 0 || rd32(hdr + 8) != 1u || rd32(hdr + 52) != 0u) {
        return VAULT_ERR_FORMAT;
    }
    if (vault_crc32(hdr, 84) != rd32(hdr + 84)) {
        return VAULT_ERR_FORMAT;
    }
    if (rd32(hdr + 48) != (uint32_t)ent->cipher_len) {
        return VAULT_ERR_FORMAT;
    }
    if (memcmp(hdr + 16, ent->id, 16) != 0) {
        return VAULT_ERR_FORMAT;
    }
    if (rd64(hdr + 32) != ent->updated) {
        return VAULT_ERR_FORMAT;
    }
    if ((rd32(hdr + 12) & 1u) != (uint32_t)(ent->flags & 1u)) {
        return VAULT_ERR_FORMAT;
    }
    return VAULT_OK;
}

/* 回读校验刚写入的新槽：头结构 + 记录头 CRC/边界 + 槽头 GCM tag。任何不一致按 IO 返回 */
static vault_err_t slot_verify_written(uint32_t base, uint32_t gen, uint32_t count, uint32_t end)
{
    uint8_t hdr[VAULT_SLOT_HDR];
    slot_hdr_t sh;
    vault_err_t e = slot_read_header(base, hdr, &sh);
    if (e != VAULT_OK) {
        return VAULT_ERR_IO;
    }
    if (sh.generation != gen || sh.record_count != count || sh.data_end != end) {
        return VAULT_ERR_IO;
    }
    bool tag_ok = false;
    e = slot_tag_verify_locked(s_dek, hdr, &tag_ok);
    if (e != VAULT_OK || !tag_ok) {
        return VAULT_ERR_IO;
    }
    e = slot_scan_records(base, &sh, false);
    if (e != VAULT_OK) {
        return VAULT_ERR_IO;
    }
    return VAULT_OK;
}

/* ---------- 索引 ---------- */

static int idx_find(const uint8_t id[16])
{
    for (size_t i = 0; i < s_count; i++) {
        if (memcmp(s_idx[i].id, id, 16) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* 排序键：updated 升序；updated 相同时按 offset 降序。
 * 堆排序后再整体反转，最终为 updated 降序、相同 updated 时保持槽内顺序（offset 升序）。
 * 正常路径下 updated 由单调逻辑时钟保证唯一；槽内顺序本身已保留了历史排序，
 * 因此无需在 RAM 索引中保存 created，也无需在比较器中读 Flash。 */
static bool idx_key_less(const vidx_t *a, const vidx_t *b)
{
    if (a->updated != b->updated) {
        return a->updated < b->updated;
    }
    return a->offset > b->offset;
}

static void idx_sift(vidx_t *arr, size_t n, size_t root)
{
    for (;;) {
        size_t child = root * 2 + 1;
        if (child >= n) {
            break;
        }
        if (child + 1 < n && idx_key_less(&arr[child], &arr[child + 1])) {
            child++;
        }
        if (!idx_key_less(&arr[root], &arr[child])) {
            break;
        }
        vidx_t tmp = arr[root];
        arr[root] = arr[child];
        arr[child] = tmp;
        root = child;
    }
}

static void idx_heapsort_asc(vidx_t *arr, size_t n)
{
    if (n < 2) {
        return;
    }
    for (size_t i = n / 2; i-- > 0;) {
        idx_sift(arr, n, i);
    }
    for (size_t end = n - 1; end > 0; end--) {
        vidx_t tmp = arr[0];
        arr[0] = arr[end];
        arr[end] = tmp;
        idx_sift(arr, end, 0);
    }
}

static void sort_index_locked(void)
{
    if (s_count > 1) {
        idx_heapsort_asc(s_idx, s_count);
        size_t i = 0;
        size_t j = s_count - 1;
        while (i < j) {
            vidx_t tmp = s_idx[i];
            s_idx[i] = s_idx[j];
            s_idx[j] = tmp;
            i++;
            j--;
        }
    }
    uint32_t off = VAULT_SLOT_HDR;
    for (size_t i = 0; i < s_count; i++) {
        s_idx[i].offset = off;
        off += VAULT_REC_HDR + s_idx[i].cipher_len;
    }
    s_data_end = off;
}

/* ---------- 状态辅助（调用方必须已持锁） ---------- */

static void restore_reset_locked(void)
{
    s_restore_active = false;
    s_restore_total = 0;
    s_restore_written = 0;
    s_restore_target = 0;
    secure_zero(s_restore_sb, sizeof(s_restore_sb));
}

static void wipe_secrets_locked(void)
{
    secure_zero(s_kek, sizeof(s_kek));
    secure_zero(s_dek, sizeof(s_dek));
    secure_zero(s_idx, sizeof(s_idx));
    secure_zero(s_buf_a, sizeof(s_buf_a));
    secure_zero(s_buf_b, sizeof(s_buf_b));
    s_clock = 0;
    s_count = 0;
    s_data_end = 0;
    restore_reset_locked();
}

static vault_err_t mount_locked(void)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_ANY,
                                                        VAULT_PART_LABEL);
    if (p == NULL || p->size < VAULT_PART_MIN_SIZE) {
        s_part = NULL;
        s_state = VS_UNAVAILABLE;
        s_mount_err = VAULT_ERR_IO;
        return s_mount_err;
    }
    s_part = p;

    uint8_t sb_a[VAULT_SB_PAYLOAD];
    uint8_t sb_b[VAULT_SB_PAYLOAD];
    vault_err_t e = part_read(VAULT_SB_A_OFF, sb_a, sizeof(sb_a));
    if (e == VAULT_OK) {
        e = part_read(VAULT_SB_B_OFF, sb_b, sizeof(sb_b));
    }
    if (e != VAULT_OK) {
        /* 读失败保持 VS_UNINIT，下次 vault_init 可重试 */
        return e;
    }

    bool a_ff = all_ff(sb_a, sizeof(sb_a));
    bool b_ff = all_ff(sb_b, sizeof(sb_b));
    bool a_ok = sb_valid(sb_a);
    bool b_ok = sb_valid(sb_b);

    if (!a_ok && !b_ok) {
        if (a_ff && b_ff) {
            s_state = VS_NO_VAULT;
            s_mount_err = VAULT_OK;
        } else {
            s_state = VS_FAULT;
            s_mount_err = VAULT_ERR_FORMAT;
        }
        return s_mount_err;
    }

    int chosen;
    if (a_ok && b_ok) {
        chosen = (rd32(sb_b + 12) > rd32(sb_a + 12)) ? 1 : 0; /* seq 相等取 A */
    } else {
        chosen = a_ok ? 0 : 1;
    }
    memcpy(s_sb, chosen == 0 ? sb_a : sb_b, VAULT_SB_PAYLOAD);
    s_sb_sector = (uint8_t)chosen;

    uint32_t slot = rd32(s_sb + 20);
    uint32_t gen = rd32(s_sb + 24);
    uint8_t sh[VAULT_SLOT_HDR];
    slot_hdr_t shd;
    e = slot_read_header(slot_base(slot), sh, &shd);
    if (e == VAULT_ERR_IO) {
        return e;
    }
    if (e != VAULT_OK || shd.generation != gen) {
        s_state = VS_FAULT;
        s_mount_err = VAULT_ERR_FORMAT;
        return s_mount_err;
    }
    e = slot_scan_records(slot_base(slot), &shd, false);
    if (e == VAULT_ERR_IO) {
        return e;
    }
    if (e != VAULT_OK) {
        s_state = VS_FAULT;
        s_mount_err = VAULT_ERR_FORMAT;
        return s_mount_err;
    }
    s_state = VS_LOCKED;
    s_mount_err = VAULT_OK;
    s_count = 0;
    s_data_end = 0;
    s_clock = 0;
    return VAULT_OK;
}

static vault_err_t init_locked(void)
{
    if (s_state == VS_UNAVAILABLE) {
        s_state = VS_UNINIT;
        s_mount_err = VAULT_OK;
    }
    if (s_state == VS_UNINIT) {
        return mount_locked();
    }
    return s_mount_err;
}

static vault_err_t ensure_mounted_locked(void)
{
    if (s_state == VS_UNINIT) {
        return mount_locked();
    }
    if (s_state == VS_UNAVAILABLE) {
        return VAULT_ERR_IO;
    }
    return (s_state == VS_FAULT) ? s_mount_err : VAULT_OK;
}

static vault_err_t require_unlocked_locked(void)
{
    if (s_state == VS_UNINIT) {
        vault_err_t e = mount_locked();
        if (e == VAULT_ERR_IO) {
            return VAULT_ERR_IO;
        }
    } else if (s_state == VS_UNAVAILABLE) {
        return VAULT_ERR_IO;
    }
    return (s_state == VS_UNLOCKED) ? VAULT_OK : VAULT_ERR_LOCKED;
}

static vault_err_t require_unlocked_idle_locked(void)
{
    vault_err_t e = require_unlocked_locked();
    if (e != VAULT_OK) {
        return e;
    }
    if (s_restore_active) {
        return VAULT_ERR_STATE;
    }
    return VAULT_OK;
}

/* ---------- 记录 JSON ---------- */

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
} jw_t;

static bool jw_put(jw_t *w, const void *data, size_t n)
{
    if (n > w->cap - w->len) {
        return false;
    }
    memcpy(w->buf + w->len, data, n);
    w->len += n;
    return true;
}

static bool jw_str(jw_t *w, const char *s)
{
    static const char hexd[] = "0123456789abcdef";
    if (!jw_put(w, "\"", 1)) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        unsigned char c = *p;
        switch (c) {
        case '"':
            if (!jw_put(w, "\\\"", 2)) {
                return false;
            }
            break;
        case '\\':
            if (!jw_put(w, "\\\\", 2)) {
                return false;
            }
            break;
        case '\b':
            if (!jw_put(w, "\\b", 2)) {
                return false;
            }
            break;
        case '\f':
            if (!jw_put(w, "\\f", 2)) {
                return false;
            }
            break;
        case '\n':
            if (!jw_put(w, "\\n", 2)) {
                return false;
            }
            break;
        case '\r':
            if (!jw_put(w, "\\r", 2)) {
                return false;
            }
            break;
        case '\t':
            if (!jw_put(w, "\\t", 2)) {
                return false;
            }
            break;
        default:
            if (c < 0x20) {
                uint8_t esc[6] = {'\\', 'u', '0', '0', (uint8_t)hexd[c >> 4],
                                  (uint8_t)hexd[c & 0x0Fu]};
                if (!jw_put(w, esc, sizeof(esc))) {
                    return false;
                }
            } else {
                if (!jw_put(w, &c, 1)) {
                    return false;
                }
            }
            break;
        }
    }
    return jw_put(w, "\"", 1);
}

/* 输出紧凑 JSON：{"title":...,"username":...,"password":...,"url":...,"tags":...,"notes":...} */
static vault_err_t json_serialize(const vault_record_t *rec, uint8_t *buf, size_t cap,
                                  size_t *out_len)
{
    jw_t w;
    w.buf = buf;
    w.cap = cap;
    w.len = 0;
    bool ok = jw_put(&w, "{\"title\":", 9) && jw_str(&w, rec->title) &&
              jw_put(&w, ",\"username\":", 12) && jw_str(&w, rec->username) &&
              jw_put(&w, ",\"password\":", 12) && jw_str(&w, rec->password) &&
              jw_put(&w, ",\"url\":", 7) && jw_str(&w, rec->url) &&
              jw_put(&w, ",\"tags\":", 8) && jw_str(&w, rec->tags) &&
              jw_put(&w, ",\"notes\":", 9) && jw_str(&w, rec->notes) && jw_put(&w, "}", 1);
    if (!ok) {
        return VAULT_ERR_FULL;
    }
    *out_len = w.len;
    return VAULT_OK;
}

typedef struct {
    const uint8_t *p;
    size_t len;
    size_t pos;
} jr_t;

static void jr_skip_ws(jr_t *r)
{
    while (r->pos < r->len) {
        uint8_t c = r->p[r->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            r->pos++;
        } else {
            break;
        }
    }
}

static bool jr_expect(jr_t *r, uint8_t ch)
{
    jr_skip_ws(r);
    if (r->pos >= r->len || r->p[r->pos] != ch) {
        return false;
    }
    r->pos++;
    return true;
}

/* 解析 JSON 字符串到 out（含结尾 NUL）；拒绝控制字符、内嵌 NUL、代理区之外的非法码点 */
static bool jr_parse_string(jr_t *r, char *out, size_t out_cap)
{
    if (out_cap == 0 || r->pos >= r->len || r->p[r->pos] != '"') {
        return false;
    }
    r->pos++;
    size_t n = 0;
    while (r->pos < r->len) {
        uint8_t c = r->p[r->pos++];
        if (c == '"') {
            if (n >= out_cap) {
                return false;
            }
            out[n] = '\0';
            return true;
        }
        if (c < 0x20) {
            return false;
        }
        if (c == '\\') {
            if (r->pos >= r->len) {
                return false;
            }
            uint8_t esc = r->p[r->pos++];
            uint8_t lit;
            switch (esc) {
            case '"':
                lit = '"';
                break;
            case '\\':
                lit = '\\';
                break;
            case '/':
                lit = '/';
                break;
            case 'b':
                lit = '\b';
                break;
            case 'f':
                lit = '\f';
                break;
            case 'n':
                lit = '\n';
                break;
            case 'r':
                lit = '\r';
                break;
            case 't':
                lit = '\t';
                break;
            case 'u': {
                if (r->len - r->pos < 4) {
                    return false;
                }
                uint32_t cp = 0;
                for (int i = 0; i < 4; i++) {
                    int hv = hexval_any(r->p[r->pos++]);
                    if (hv < 0) {
                        return false;
                    }
                    cp = (cp << 4) | (uint32_t)hv;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (r->len - r->pos < 6 || r->p[r->pos] != '\\' || r->p[r->pos + 1] != 'u') {
                        return false;
                    }
                    r->pos += 2;
                    uint32_t lo = 0;
                    for (int i = 0; i < 4; i++) {
                        int hv = hexval_any(r->p[r->pos++]);
                        if (hv < 0) {
                            return false;
                        }
                        lo = (lo << 4) | (uint32_t)hv;
                    }
                    if (lo < 0xDC00 || lo > 0xDFFF) {
                        return false;
                    }
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return false;
                }
                if (cp == 0) {
                    return false;
                }
                uint8_t ub[4];
                size_t un;
                if (cp < 0x80) {
                    ub[0] = (uint8_t)cp;
                    un = 1;
                } else if (cp < 0x800) {
                    ub[0] = (uint8_t)(0xC0u | (cp >> 6));
                    ub[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
                    un = 2;
                } else if (cp < 0x10000) {
                    ub[0] = (uint8_t)(0xE0u | (cp >> 12));
                    ub[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                    ub[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
                    un = 3;
                } else {
                    ub[0] = (uint8_t)(0xF0u | (cp >> 18));
                    ub[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
                    ub[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                    ub[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
                    un = 4;
                }
                if (un > out_cap - 1 - n) {
                    return false;
                }
                memcpy(out + n, ub, un);
                n += un;
                continue;
            }
            default:
                return false;
            }
            if (n + 1 >= out_cap) {
                return false;
            }
            out[n++] = (char)lit;
            continue;
        }
        if (n + 1 >= out_cap) {
            return false;
        }
        out[n++] = (char)c;
    }
    return false;
}

/* 严格解析六个字符串字段的 JSON 对象；任何缺失/重复/未知键/非法值均返回 false */
static bool parse_record_json(const uint8_t *buf, size_t len, vault_record_t *rec)
{
    jr_t r;
    r.p = buf;
    r.len = len;
    r.pos = 0;
    memset(rec, 0, sizeof(*rec));
    if (!jr_expect(&r, '{')) {
        return false;
    }
    unsigned seen = 0;
    jr_skip_ws(&r);
    if (r.pos < r.len && r.p[r.pos] == '}') {
        r.pos++;
    } else {
        for (;;) {
            jr_skip_ws(&r);
            char key[16];
            if (!jr_parse_string(&r, key, sizeof(key))) {
                return false;
            }
            if (!jr_expect(&r, ':')) {
                return false;
            }
            jr_skip_ws(&r);
            int field;
            if (strcmp(key, "title") == 0) {
                field = 0;
            } else if (strcmp(key, "username") == 0) {
                field = 1;
            } else if (strcmp(key, "password") == 0) {
                field = 2;
            } else if (strcmp(key, "url") == 0) {
                field = 3;
            } else if (strcmp(key, "tags") == 0) {
                field = 4;
            } else if (strcmp(key, "notes") == 0) {
                field = 5;
            } else {
                return false;
            }
            if ((seen & (1u << field)) != 0) {
                return false;
            }
            char *dst;
            size_t cap;
            switch (field) {
            case 0:
                dst = rec->title;
                cap = sizeof(rec->title);
                break;
            case 1:
                dst = rec->username;
                cap = sizeof(rec->username);
                break;
            case 2:
                dst = rec->password;
                cap = sizeof(rec->password);
                break;
            case 3:
                dst = rec->url;
                cap = sizeof(rec->url);
                break;
            case 4:
                dst = rec->tags;
                cap = sizeof(rec->tags);
                break;
            default:
                dst = rec->notes;
                cap = sizeof(rec->notes);
                break;
            }
            if (!jr_parse_string(&r, dst, cap)) {
                return false;
            }
            seen |= (1u << field);
            jr_skip_ws(&r);
            if (r.pos >= r.len) {
                return false;
            }
            uint8_t c = r.p[r.pos];
            if (c == ',') {
                r.pos++;
                continue;
            }
            if (c == '}') {
                r.pos++;
                break;
            }
            return false;
        }
    }
    jr_skip_ws(&r);
    if (r.pos != r.len) {
        return false;
    }
    if (seen != 0x3Fu) {
        return false;
    }
    return validate_record_input(rec) == VAULT_OK;
}

/* ---------- 槽重写（put/delete/favorite/compact 共用） ---------- */

typedef enum {
    RW_PUT_NEW = 0,
    RW_PUT_UPDATE,
    RW_FAVORITE,
    RW_DELETE,
    RW_COMPACT,
    RW_CLEAR,
} rw_kind_t;

typedef struct {
    rw_kind_t kind;
    uint32_t target; /* 旧索引中的目标下标（更新/收藏/删除） */
    uint8_t rec_hdr[VAULT_REC_HDR];
    uint32_t new_len;
} rw_plan_t;

/* 新索引中第 new_pos 项对应的旧索引下标（PUT/FAVORITE 新记录固定在索引 0） */
static size_t rw_old_pos(const rw_plan_t *p, uint32_t new_pos, bool *is_new)
{
    *is_new = false;
    switch (p->kind) {
    case RW_PUT_NEW:
        if (new_pos == 0) {
            *is_new = true;
            return 0;
        }
        return (size_t)(new_pos - 1);
    case RW_PUT_UPDATE:
    case RW_FAVORITE: {
        if (new_pos == 0) {
            *is_new = true;
            return 0;
        }
        uint32_t j = new_pos - 1;
        return (size_t)((j < p->target) ? j : j + 1);
    }
    case RW_DELETE:
        return (size_t)((new_pos < p->target) ? new_pos : new_pos + 1);
    case RW_COMPACT:
    default:
        return (size_t)new_pos;
    }
}

static vault_err_t rw_compute_layout(const rw_plan_t *p, uint32_t *new_count, uint32_t *new_end)
{
    uint32_t n = (uint32_t)s_count;
    uint32_t end = s_data_end;
    switch (p->kind) {
    case RW_PUT_NEW:
        if (n >= VAULT_MAX_INDEX) {
            return VAULT_ERR_FULL;
        }
        if ((uint64_t)end + VAULT_REC_HDR + p->new_len > VAULT_SLOT_SIZE) {
            return VAULT_ERR_FULL;
        }
        *new_count = n + 1;
        *new_end = end + VAULT_REC_HDR + p->new_len;
        break;
    case RW_PUT_UPDATE:
    case RW_FAVORITE: {
        if (p->target >= n) {
            return VAULT_ERR_NOT_FOUND;
        }
        uint32_t old_len = s_idx[p->target].cipher_len;
        uint64_t ne = (uint64_t)end - (VAULT_REC_HDR + old_len) + (VAULT_REC_HDR + p->new_len);
        if (ne > VAULT_SLOT_SIZE) {
            return VAULT_ERR_FULL;
        }
        *new_count = n;
        *new_end = (uint32_t)ne;
        break;
    }
    case RW_DELETE: {
        if (p->target >= n) {
            return VAULT_ERR_NOT_FOUND;
        }
        uint32_t old_len = s_idx[p->target].cipher_len;
        *new_count = n - 1;
        *new_end = end - (VAULT_REC_HDR + old_len);
        break;
    }
    case RW_COMPACT:
        *new_count = n;
        *new_end = end;
        break;
    case RW_CLEAR:
        *new_count = 0;
        *new_end = VAULT_SLOT_HDR;
        break;
    default:
        return VAULT_ERR_STATE;
    }
    return VAULT_OK;
}

/* 成功提交后按 plan 更新内存索引（仅当新 SB 回读校验通过后调用） */
static void idx_apply_plan(const rw_plan_t *p)
{
    uint32_t n = (uint32_t)s_count;
    switch (p->kind) {
    case RW_PUT_NEW: {
        memmove(&s_idx[1], &s_idx[0], (size_t)n * sizeof(vidx_t));
        memset(&s_idx[0], 0, sizeof(vidx_t));
        memcpy(s_idx[0].id, p->rec_hdr + 16, 16);
        s_idx[0].updated = rd64(p->rec_hdr + 32);
        s_idx[0].cipher_len = (uint16_t)p->new_len;
        s_idx[0].flags = (uint8_t)(rd32(p->rec_hdr + 12) & 1u);
        s_idx[0].corrupt = 0;
        s_count = (size_t)n + 1;
        break;
    }
    case RW_PUT_UPDATE:
    case RW_FAVORITE: {
        if (p->target > 0) {
            memmove(&s_idx[1], &s_idx[0], (size_t)p->target * sizeof(vidx_t));
        }
        memset(&s_idx[0], 0, sizeof(vidx_t));
        memcpy(s_idx[0].id, p->rec_hdr + 16, 16);
        s_idx[0].updated = rd64(p->rec_hdr + 32);
        s_idx[0].cipher_len = (uint16_t)p->new_len;
        s_idx[0].flags = (uint8_t)(rd32(p->rec_hdr + 12) & 1u);
        s_idx[0].corrupt = 0;
        break;
    }
    case RW_DELETE: {
        if (p->target + 1 < n) {
            memmove(&s_idx[p->target], &s_idx[p->target + 1],
                    (size_t)(n - p->target - 1) * sizeof(vidx_t));
        }
        s_count = (size_t)n - 1;
        memset(&s_idx[s_count], 0, sizeof(vidx_t));
        break;
    }
    case RW_CLEAR:
        memset(s_idx, 0, sizeof(s_idx));
        s_count = 0;
        break;
    case RW_COMPACT:
    default:
        break;
    }
    uint32_t off = VAULT_SLOT_HDR;
    for (size_t i = 0; i < s_count; i++) {
        s_idx[i].offset = off;
        off += VAULT_REC_HDR + s_idx[i].cipher_len;
    }
    s_data_end = off;
}

/*
 * 写新槽并原子切换超级块：
 *   擦/写新槽 -> 回读校验 -> 擦目标 SB 扇区 -> 写新 SB -> 回读校验 -> 更新内存索引
 * 任一步失败都不会改动旧提交与内存索引。新槽密文由调用方放在 s_buf_b。
 */
static vault_err_t rewrite_slot_locked(const rw_plan_t *p, uint32_t new_gen)
{
    if (p == NULL || new_gen == 0) {
        return VAULT_ERR_STATE;
    }
    uint32_t new_count = 0;
    uint32_t new_end = 0;
    vault_err_t e = rw_compute_layout(p, &new_count, &new_end);
    if (e != VAULT_OK) {
        return e;
    }

    uint32_t cur_slot = rd32(s_sb + 20);
    uint32_t new_slot = 1u - cur_slot;
    uint32_t old_base = slot_base(cur_slot);
    uint32_t new_base = slot_base(new_slot);

    uint8_t sh[VAULT_SLOT_HDR];
    memset(sh, 0, sizeof(sh));
    memcpy(sh, "PMSLOT01", 8);
    wr32(sh + 8, 1u);
    wr32(sh + 12, new_gen);
    wr32(sh + 16, new_count);
    wr32(sh + 20, new_end);
    esp_fill_random(sh + 32, 12);
    uint8_t slot_tag[16];
    uint8_t dummy = 0;
    if (gcm_enc_raw(s_dek, sh + 32, sh, 32, &dummy, 0, &dummy, slot_tag) != 0) {
        return VAULT_ERR_CRYPTO;
    }
    memcpy(sh + 44, slot_tag, 16);
    wr32(sh + 60, vault_crc32(sh, 60));

    uint32_t erase_len = (new_end + VAULT_SECTOR_SIZE - 1u) & ~(VAULT_SECTOR_SIZE - 1u);
    if (erase_len == 0 || erase_len > VAULT_SLOT_SIZE) {
        return VAULT_ERR_STATE;
    }
    e = part_erase(new_base, erase_len);
    if (e != VAULT_OK) {
        return e;
    }

    uint32_t wpos = VAULT_SLOT_HDR;
    for (uint32_t np = 0; np < new_count; np++) {
        bool is_new = false;
        size_t op = rw_old_pos(p, np, &is_new);
        const uint8_t *rh = NULL;
        uint32_t rlen = 0;
        uint8_t old_hdr[VAULT_REC_HDR];
        if (is_new) {
            rh = p->rec_hdr;
            rlen = p->new_len;
        } else {
            if (op >= s_count) {
                return VAULT_ERR_STATE;
            }
            const vidx_t *ent = &s_idx[op];
            e = read_record_header_checked(old_base, ent, old_hdr);
            if (e != VAULT_OK) {
                return e;
            }
            rlen = ent->cipher_len;
            if (rlen > 0) {
                e = part_read(old_base + ent->offset + VAULT_REC_HDR, s_buf_a, rlen);
                if (e != VAULT_OK) {
                    return e;
                }
            }
            rh = old_hdr;
        }
        if ((uint64_t)wpos + VAULT_REC_HDR + rlen > (uint64_t)new_end) {
            return VAULT_ERR_STATE;
        }
        e = part_write(new_base + wpos, rh, VAULT_REC_HDR);
        if (e != VAULT_OK) {
            return e;
        }
        wpos += VAULT_REC_HDR;
        if (rlen > 0) {
            e = part_write(new_base + wpos, is_new ? s_buf_b : s_buf_a, rlen);
            if (e != VAULT_OK) {
                return e;
            }
            wpos += rlen;
        }
    }
    if (wpos != new_end) {
        return VAULT_ERR_STATE;
    }
    e = part_write(new_base, sh, VAULT_SLOT_HDR);
    if (e != VAULT_OK) {
        return e;
    }
    e = slot_verify_written(new_base, new_gen, new_count, new_end);
    if (e != VAULT_OK) {
        return e;
    }

    /* 写另一个（当前非有效的）超级块扇区 */
    uint32_t old_seq = rd32(s_sb + 12);
    if (old_seq >= 0xFFFFFFF0u) {
        return VAULT_ERR_STATE;
    }
    uint8_t sb_new[VAULT_SB_PAYLOAD];
    memcpy(sb_new, s_sb, sizeof(sb_new));
    wr32(sb_new + 12, old_seq + 1u);
    wr32(sb_new + 20, new_slot);
    wr32(sb_new + 24, new_gen);
    wr32(sb_new + 124, vault_crc32(sb_new, 124));

    uint32_t target_sb = 1u - (uint32_t)s_sb_sector;
    uint32_t sb_off = (target_sb == 0) ? VAULT_SB_A_OFF : VAULT_SB_B_OFF;
    e = part_erase(sb_off, VAULT_SECTOR_SIZE);
    if (e != VAULT_OK) {
        return e;
    }
    e = part_write(sb_off, sb_new, VAULT_SB_PAYLOAD);
    if (e != VAULT_OK) {
        return e;
    }
    uint8_t sb_rd[VAULT_SB_PAYLOAD];
    e = part_read(sb_off, sb_rd, sizeof(sb_rd));
    if (e != VAULT_OK) {
        return e;
    }
    if (memcmp(sb_rd, sb_new, sizeof(sb_rd)) != 0 || !sb_valid(sb_rd)) {
        return VAULT_ERR_IO;
    }

    memcpy(s_sb, sb_new, sizeof(s_sb));
    s_sb_sector = (uint8_t)target_sb;
    idx_apply_plan(p);
    return VAULT_OK;
}

/* ---------- 单条记录读取与密码校验 ---------- */

static vault_err_t read_entry_locked(size_t index, vault_record_t *out)
{
    if (out == NULL) {
        return VAULT_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));
    if (index >= s_count) {
        return VAULT_ERR_NOT_FOUND;
    }
    vidx_t *ent = &s_idx[index];
    if (ent->corrupt) {
        return VAULT_ERR_CORRUPT;
    }
    uint32_t base = slot_base(rd32(s_sb + 20));
    uint8_t hdr[VAULT_REC_HDR];
    vault_err_t e = read_record_header_checked(base, ent, hdr);
    if (e != VAULT_OK) {
        return e;
    }
    uint32_t clen = ent->cipher_len;
    if (clen == 0 || clen > VAULT_MAX_PLAINTEXT) {
        ent->corrupt = 1;
        return VAULT_ERR_CORRUPT;
    }
    e = part_read(base + ent->offset + VAULT_REC_HDR, s_buf_a, clen);
    if (e != VAULT_OK) {
        return e;
    }
    int r = gcm_dec_raw(s_dek, hdr + 56, hdr, 56, s_buf_a, clen, hdr + 68, s_buf_b);
    secure_zero(s_buf_a, clen);
    if (r != 0) {
        secure_zero(s_buf_b, clen);
        ent->corrupt = 1;
        memset(out, 0, sizeof(*out));
        return VAULT_ERR_CORRUPT;
    }
    bool ok = parse_record_json(s_buf_b, clen, out);
    secure_zero(s_buf_b, clen);
    if (!ok) {
        ent->corrupt = 1;
        memset(out, 0, sizeof(*out));
        return VAULT_ERR_CORRUPT;
    }
    id16_to_str(ent->id, out->id);
    out->favorite = (ent->flags & 1u) != 0;
    out->created = rd64(hdr + 40); /* created 不在 RAM 索引中，取自已校验 CRC 的记录头 */
    out->updated = ent->updated;
    return VAULT_OK;
}

/* 用当前 SB 的 salt/kdf_iter 重算 KEK，解包 wrapped_dek 并与内存 DEK 常数时间比较。
 * 不修改任何状态；密码不匹配返回 AUTH。 */
static vault_err_t verify_password_with_sb_locked(const char *password)
{
    if (password == NULL) {
        return VAULT_ERR_INVALID;
    }
    if (!vault_password_valid(password)) {
        return VAULT_ERR_AUTH;
    }
    uint32_t iter = rd32(s_sb + 16);
    if (iter < 1u || iter > VAULT_KDF_ITER_MAX) {
        return VAULT_ERR_FORMAT;
    }
    uint8_t kek[32] = {0};
    uint8_t dek[32] = {0};
    vault_err_t e = VAULT_OK;
    if (kdf_password(password, s_sb + 32, iter, kek) != 0) {
        e = VAULT_ERR_CRYPTO;
    } else {
        uint8_t aad[56];
        wrap_aad(s_sb, aad);
        int r = gcm_dec_raw(kek, s_sb + 48, aad, 56, s_sb + 60, 32, s_sb + 92, dek);
        if (r == MBEDTLS_ERR_GCM_AUTH_FAILED) {
            e = VAULT_ERR_AUTH;
        } else if (r != 0) {
            e = VAULT_ERR_CRYPTO;
        } else if (!ct_equal(dek, s_dek, 32)) {
            e = VAULT_ERR_AUTH;
        }
        secure_zero(dek, sizeof(dek));
    }
    secure_zero(kek, sizeof(kek));
    return e;
}

static vault_err_t put_locked(vault_record_t *rec)
{
    if (rec == NULL) {
        return VAULT_ERR_INVALID;
    }
    vault_err_t e = validate_record_input(rec);
    if (e != VAULT_OK) {
        return e;
    }
    bool is_new = (rec->id[0] == '\0');
    uint8_t id16[16];
    int found = -1;
    if (!is_new) {
        e = parse_id16(rec->id, id16);
        if (e != VAULT_OK) {
            return e;
        }
        found = idx_find(id16);
        if (found < 0) {
            return VAULT_ERR_NOT_FOUND;
        }
    }
    if (s_clock == UINT64_MAX) {
        return VAULT_ERR_FULL;
    }
    uint64_t new_updated = s_clock + 1u;
    uint64_t created;
    uint32_t base = slot_base(rd32(s_sb + 20));
    if (is_new) {
        bool unique = false;
        for (int attempt = 0; attempt < 16; attempt++) {
            esp_fill_random(id16, 16);
            if (idx_find(id16) < 0) {
                unique = true;
                break;
            }
        }
        if (!unique) {
            return VAULT_ERR_CRYPTO;
        }
        created = new_updated;
    } else {
        uint8_t old_hdr[VAULT_REC_HDR];
        e = read_record_header_checked(base, &s_idx[found], old_hdr);
        if (e != VAULT_OK) {
            return e;
        }
        created = rd64(old_hdr + 40);
    }

    size_t json_len = 0;
    e = json_serialize(rec, s_buf_a, VAULT_MAX_PLAINTEXT, &json_len);
    if (e != VAULT_OK) {
        secure_zero(s_buf_a, sizeof(s_buf_a));
        return e; /* FULL */
    }
    if (json_len > VAULT_MAX_PLAINTEXT) {
        secure_zero(s_buf_a, sizeof(s_buf_a));
        return VAULT_ERR_FULL;
    }

    rw_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.kind = is_new ? RW_PUT_NEW : RW_PUT_UPDATE;
    plan.target = is_new ? 0u : (uint32_t)found;
    plan.new_len = (uint32_t)json_len;
    uint8_t *h = plan.rec_hdr;
    memcpy(h, "PMRECD01", 8);
    wr32(h + 8, 1u);
    wr32(h + 12, rec->favorite ? 1u : 0u);
    memcpy(h + 16, id16, 16);
    wr64(h + 32, new_updated);
    wr64(h + 40, created);
    wr32(h + 48, (uint32_t)json_len);
    wr32(h + 52, 0u);
    esp_fill_random(h + 56, 12);
    uint8_t tag[16];
    int r = gcm_enc_raw(s_dek, h + 56, h, 56, s_buf_a, json_len, s_buf_b, tag);
    secure_zero(s_buf_a, json_len);
    if (r != 0) {
        secure_zero(s_buf_b, json_len);
        return VAULT_ERR_CRYPTO;
    }
    memcpy(h + 68, tag, 16);
    wr32(h + 84, vault_crc32(h, 84));

    uint32_t new_gen = rd32(s_sb + 24) + 1u;
    if (new_gen == 0) {
        secure_zero(s_buf_b, json_len);
        return VAULT_ERR_STATE;
    }
    e = rewrite_slot_locked(&plan, new_gen);
    secure_zero(s_buf_b, json_len);
    if (e != VAULT_OK) {
        return e;
    }
    s_clock = new_updated;
    id16_to_str(id16, rec->id);
    rec->favorite = rec->favorite ? true : false;
    rec->created = created;
    rec->updated = new_updated;
    return VAULT_OK;
}

static vault_err_t set_favorite_locked(const char *id, bool favorite)
{
    uint8_t id16[16];
    vault_err_t e = parse_id16(id, id16);
    if (e != VAULT_OK) {
        return e;
    }
    int found = idx_find(id16);
    if (found < 0) {
        return VAULT_ERR_NOT_FOUND;
    }
    vidx_t *ent = &s_idx[found];
    uint32_t want = favorite ? 1u : 0u;
    if ((uint32_t)(ent->flags & 1u) == want) {
        return VAULT_OK;
    }
    if (ent->corrupt) {
        return VAULT_ERR_CORRUPT;
    }
    if (s_clock == UINT64_MAX) {
        return VAULT_ERR_FULL;
    }
    uint32_t new_gen = rd32(s_sb + 24) + 1u;
    if (new_gen == 0) {
        return VAULT_ERR_STATE;
    }
    uint32_t base = slot_base(rd32(s_sb + 20));
    uint8_t oh[VAULT_REC_HDR];
    e = read_record_header_checked(base, ent, oh);
    if (e != VAULT_OK) {
        return e;
    }
    uint32_t clen = ent->cipher_len;
    if (clen == 0 || clen > VAULT_MAX_PLAINTEXT) {
        ent->corrupt = 1;
        return VAULT_ERR_CORRUPT;
    }
    e = part_read(base + ent->offset + VAULT_REC_HDR, s_buf_a, clen);
    if (e != VAULT_OK) {
        return e;
    }
    int r = gcm_dec_raw(s_dek, oh + 56, oh, 56, s_buf_a, clen, oh + 68, s_buf_b);
    secure_zero(s_buf_a, clen);
    if (r != 0) {
        secure_zero(s_buf_b, clen);
        ent->corrupt = 1;
        return VAULT_ERR_CORRUPT;
    }
    /* 解密到 s_buf_b 的明文移到 s_buf_a，再用新记录头重新加密到 s_buf_b */
    memcpy(s_buf_a, s_buf_b, clen);
    secure_zero(s_buf_b, clen);

    uint64_t new_updated = s_clock + 1u;
    uint8_t hdr[VAULT_REC_HDR];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "PMRECD01", 8);
    wr32(hdr + 8, 1u);
    wr32(hdr + 12, want);
    memcpy(hdr + 16, ent->id, 16);
    wr64(hdr + 32, new_updated);
    wr64(hdr + 40, rd64(oh + 40)); /* 原 created 从旧记录头原样保留 */
    wr32(hdr + 48, clen);
    wr32(hdr + 52, 0u);
    esp_fill_random(hdr + 56, 12);
    uint8_t tag[16];
    int r2 = gcm_enc_raw(s_dek, hdr + 56, hdr, 56, s_buf_a, clen, s_buf_b, tag);
    secure_zero(s_buf_a, clen);
    if (r2 != 0) {
        secure_zero(s_buf_b, clen);
        return VAULT_ERR_CRYPTO;
    }
    memcpy(hdr + 68, tag, 16);
    wr32(hdr + 84, vault_crc32(hdr, 84));

    rw_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    plan.kind = RW_FAVORITE;
    plan.target = (uint32_t)found;
    plan.new_len = clen;
    memcpy(plan.rec_hdr, hdr, sizeof(plan.rec_hdr));
    e = rewrite_slot_locked(&plan, new_gen);
    secure_zero(s_buf_b, clen);
    if (e != VAULT_OK) {
        return e;
    }
    s_clock = new_updated;
    return VAULT_OK;
}

/* 修改主密码核心：current 非 NULL 时先校验当前密码（AUTH 优先），再校验新密码规则 */
static vault_err_t change_password_core_locked(const char *current, const char *new_password)
{
    if (current != NULL) {
        vault_err_t e = verify_password_with_sb_locked(current);
        if (e != VAULT_OK) {
            return e;
        }
    }
    if (new_password == NULL || !vault_password_valid(new_password)) {
        return VAULT_ERR_INVALID;
    }
    uint32_t iter = rd32(s_sb + 16);
    if (iter < 1u || iter > VAULT_KDF_ITER_MAX) {
        return VAULT_ERR_FORMAT;
    }
    uint32_t seq = rd32(s_sb + 12);
    if (seq >= 0xFFFFFFF0u) {
        return VAULT_ERR_STATE;
    }

    uint8_t new_salt[16] = {0};
    uint8_t new_nonce[12] = {0};
    uint8_t kek_new[32] = {0};
    uint8_t wrapped[32] = {0};
    uint8_t wrap_tag[16] = {0};
    uint8_t dek_copy[32] = {0};
    uint8_t sb_new[VAULT_SB_PAYLOAD];
    vault_err_t e = VAULT_OK;

    esp_fill_random(new_salt, sizeof(new_salt));
    esp_fill_random(new_nonce, sizeof(new_nonce));
    if (kdf_password(new_password, new_salt, iter, kek_new) != 0) {
        e = VAULT_ERR_CRYPTO;
    } else {
        memcpy(sb_new, s_sb, sizeof(sb_new));
        memcpy(sb_new + 32, new_salt, 16);
        memcpy(sb_new + 48, new_nonce, 12);
        uint8_t aad[56];
        wrap_aad(sb_new, aad);
        memcpy(dek_copy, s_dek, 32);
        int r = gcm_enc_raw(kek_new, new_nonce, aad, 56, dek_copy, 32, wrapped, wrap_tag);
        secure_zero(dek_copy, sizeof(dek_copy));
        if (r != 0) {
            e = VAULT_ERR_CRYPTO;
        } else {
            memcpy(sb_new + 60, wrapped, 32);
            memcpy(sb_new + 92, wrap_tag, 16);
            wr32(sb_new + 12, seq + 1u);
            wr32(sb_new + 124, vault_crc32(sb_new, 124));

            uint32_t target_sb = 1u - (uint32_t)s_sb_sector;
            uint32_t sb_off = (target_sb == 0) ? VAULT_SB_A_OFF : VAULT_SB_B_OFF;
            e = part_erase(sb_off, VAULT_SECTOR_SIZE);
            if (e == VAULT_OK) {
                e = part_write(sb_off, sb_new, VAULT_SB_PAYLOAD);
            }
            if (e == VAULT_OK) {
                uint8_t rd[VAULT_SB_PAYLOAD];
                e = part_read(sb_off, rd, sizeof(rd));
                if (e == VAULT_OK &&
                    (memcmp(rd, sb_new, sizeof(rd)) != 0 || !sb_valid(rd))) {
                    e = VAULT_ERR_IO;
                }
            }
            if (e == VAULT_OK) {
                memcpy(s_sb, sb_new, sizeof(s_sb));
                s_sb_sector = (uint8_t)target_sb;
                memcpy(s_kek, kek_new, sizeof(s_kek));
            }
        }
    }
    secure_zero(new_salt, sizeof(new_salt));
    secure_zero(new_nonce, sizeof(new_nonce));
    secure_zero(kek_new, sizeof(kek_new));
    secure_zero(wrapped, sizeof(wrapped));
    secure_zero(wrap_tag, sizeof(wrap_tag));
    secure_zero(dek_copy, sizeof(dek_copy));
    return e;
}

/* ---------- 公开 API ---------- */

const char *vault_err_name(vault_err_t err)
{
    switch (err) {
    case VAULT_OK:
        return "ok";
    case VAULT_ERR_FORMAT:
        return "format";
    case VAULT_ERR_AUTH:
        return "invalid_password";
    case VAULT_ERR_CRYPTO:
        return "crypto";
    case VAULT_ERR_IO:
        return "io";
    case VAULT_ERR_FULL:
        return "full";
    case VAULT_ERR_NOT_FOUND:
        return "not_found";
    case VAULT_ERR_INVALID:
        return "invalid_argument";
    case VAULT_ERR_LOCKED:
        return "locked";
    case VAULT_ERR_EXISTS:
        return "exists";
    case VAULT_ERR_STATE:
        return "state";
    case VAULT_ERR_CORRUPT:
        return "corrupt";
    default:
        return "internal";
    }
}

bool vault_password_valid(const char *password)
{
    if (password == NULL) {
        return false;
    }
    size_t len = bounded_len(password, VAULT_PASSWORD_MAX_LEN + 1);
    if (len < VAULT_PASSWORD_MIN_LEN || len > VAULT_PASSWORD_MAX_LEN) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)password[i];
        if (c < 0x20 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

vault_err_t vault_init(void)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = init_locked();
    mu_unlock();
    return e;
}

bool vault_exists(void)
{
    if (!mu_lock()) {
        return false;
    }
    (void)ensure_mounted_locked();
    bool r = (s_state == VS_LOCKED || s_state == VS_UNLOCKED);
    mu_unlock();
    return r;
}

bool vault_is_fault(void)
{
    if (!mu_lock()) {
        return false;
    }
    (void)ensure_mounted_locked();
    bool r = (s_state == VS_FAULT);
    mu_unlock();
    return r;
}

bool vault_is_unlocked(void)
{
    if (!mu_lock()) {
        return false;
    }
    bool r = (s_state == VS_UNLOCKED);
    mu_unlock();
    return r;
}

uint32_t vault_kdf_iterations(void)
{
    if (!mu_lock()) {
        return VAULT_KDF_ITERATIONS_DEFAULT;
    }
    (void)ensure_mounted_locked();
    uint32_t r = VAULT_KDF_ITERATIONS_DEFAULT;
    if (s_state == VS_LOCKED || s_state == VS_UNLOCKED) {
        r = rd32(s_sb + 16);
    }
    mu_unlock();
    return r;
}

vault_err_t vault_create(const char *password)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = ensure_mounted_locked();
    if (e == VAULT_OK) {
        if (s_state == VS_LOCKED || s_state == VS_UNLOCKED) {
            e = VAULT_ERR_EXISTS;
        } else if (s_state != VS_NO_VAULT) {
            e = VAULT_ERR_STATE;
        }
    } else if (s_state == VS_FAULT) {
        /* fault 状态禁止创建，避免在损坏元数据上覆盖 */
        e = VAULT_ERR_STATE;
    }
    if (e != VAULT_OK) {
        mu_unlock();
        return e;
    }
    if (!vault_password_valid(password)) {
        mu_unlock();
        return VAULT_ERR_INVALID;
    }

    uint8_t salt[16], vid[8], dek[32], kek[32] = {0}, nonce[12];
    uint8_t wrapped[32] = {0};
    uint8_t wrap_tag[16] = {0};
    uint8_t slot_tag[16];
    uint8_t aad[56];
    uint8_t sb[VAULT_SB_PAYLOAD];
    uint8_t sh[VAULT_SLOT_HDR];
    uint8_t dummy = 0;

    esp_fill_random(salt, sizeof(salt));
    esp_fill_random(vid, sizeof(vid));
    esp_fill_random(dek, sizeof(dek));
    esp_fill_random(nonce, sizeof(nonce));

    memset(sh, 0, sizeof(sh));
    memcpy(sh, "PMSLOT01", 8);
    wr32(sh + 8, 1u);
    wr32(sh + 12, 1u);
    wr32(sh + 16, 0u);
    wr32(sh + 20, VAULT_SLOT_HDR);
    esp_fill_random(sh + 32, 12);

    e = VAULT_ERR_CRYPTO;
    if (gcm_enc_raw(dek, sh + 32, sh, 32, &dummy, 0, &dummy, slot_tag) == 0) {
        memcpy(sh + 44, slot_tag, 16);
        wr32(sh + 60, vault_crc32(sh, 60));

        memset(sb, 0, sizeof(sb));
        memcpy(sb, "PMSB0001", 8);
        wr32(sb + 8, 1u);
        wr32(sb + 12, 1u);
        wr32(sb + 16, VAULT_KDF_ITERATIONS_DEFAULT);
        wr32(sb + 20, 0u);
        wr32(sb + 24, 1u);
        wr32(sb + 28, 0u);
        memcpy(sb + 32, salt, 16);
        memcpy(sb + 48, nonce, 12);
        memcpy(sb + 108, vid, 8);
        wrap_aad(sb, aad);
        if (kdf_password(password, salt, VAULT_KDF_ITERATIONS_DEFAULT, kek) == 0 &&
            gcm_enc_raw(kek, nonce, aad, 56, dek, 32, wrapped, wrap_tag) == 0) {
            memcpy(sb + 60, wrapped, 32);
            memcpy(sb + 92, wrap_tag, 16);
            wr32(sb + 124, vault_crc32(sb, 124));

            e = part_erase(VAULT_SLOT0_OFF, VAULT_SECTOR_SIZE);
            if (e == VAULT_OK) {
                e = part_write(VAULT_SLOT0_OFF, sh, sizeof(sh));
            }
            uint8_t rd_slot[VAULT_SLOT_HDR];
            if (e == VAULT_OK) {
                e = part_read(VAULT_SLOT0_OFF, rd_slot, sizeof(rd_slot));
                if (e == VAULT_OK && memcmp(rd_slot, sh, sizeof(sh)) != 0) {
                    e = VAULT_ERR_IO;
                }
            }
            if (e == VAULT_OK) {
                e = part_erase(VAULT_SB_A_OFF, VAULT_SECTOR_SIZE);
            }
            if (e == VAULT_OK) {
                e = part_write(VAULT_SB_A_OFF, sb, sizeof(sb));
            }
            uint8_t rd_sb[VAULT_SB_PAYLOAD];
            if (e == VAULT_OK) {
                e = part_read(VAULT_SB_A_OFF, rd_sb, sizeof(rd_sb));
                if (e == VAULT_OK && (memcmp(rd_sb, sb, sizeof(sb)) != 0 || !sb_valid(rd_sb))) {
                    e = VAULT_ERR_IO;
                }
            }
            if (e == VAULT_OK) {
                memcpy(s_sb, sb, sizeof(s_sb));
                s_sb_sector = 0;
                s_state = VS_LOCKED;
                s_mount_err = VAULT_OK;
            }
        }
    }
    secure_zero(dek, sizeof(dek));
    secure_zero(kek, sizeof(kek));
    secure_zero(wrapped, sizeof(wrapped));
    secure_zero(wrap_tag, sizeof(wrap_tag));
    mu_unlock();
    return e;
}

vault_err_t vault_unlock(const char *password)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = ensure_mounted_locked();
    if (e != VAULT_OK) {
        if (s_state == VS_FAULT) {
            e = VAULT_ERR_STATE;
        }
        mu_unlock();
        return e;
    }
    if (s_state != VS_LOCKED) {
        mu_unlock();
        return VAULT_ERR_STATE;
    }
    if (password == NULL) {
        mu_unlock();
        return VAULT_ERR_INVALID;
    }
    if (!vault_password_valid(password)) {
        /* 不符合规则的输入不可能是已保存的有效主密码 */
        mu_unlock();
        return VAULT_ERR_AUTH;
    }
    uint32_t iter = rd32(s_sb + 16);
    if (iter < 1u || iter > VAULT_KDF_ITER_MAX) {
        mu_unlock();
        return VAULT_ERR_FORMAT;
    }

    uint8_t kek[32] = {0};
    uint8_t dek[32] = {0};
    uint8_t aad[56] = {0};
    vault_err_t res = VAULT_ERR_CRYPTO;
    if (kdf_password(password, s_sb + 32, iter, kek) != 0) {
        res = VAULT_ERR_CRYPTO;
    } else {
        wrap_aad(s_sb, aad);
        int r = gcm_dec_raw(kek, s_sb + 48, aad, 56, s_sb + 60, 32, s_sb + 92, dek);
        if (r == MBEDTLS_ERR_GCM_AUTH_FAILED) {
            res = VAULT_ERR_AUTH;
        } else if (r != 0) {
            res = VAULT_ERR_CRYPTO;
        } else {
            uint32_t slot = rd32(s_sb + 20);
            uint32_t base = slot_base(slot);
            uint8_t sh[VAULT_SLOT_HDR];
            slot_hdr_t sd;
            vault_err_t se = slot_read_header(base, sh, &sd);
            if (se == VAULT_ERR_IO) {
                res = VAULT_ERR_IO;
            } else if (se != VAULT_OK) {
                res = VAULT_ERR_FORMAT;
            } else if (sd.generation != rd32(s_sb + 24)) {
                res = VAULT_ERR_FORMAT;
            } else {
                bool tag_ok = false;
                se = slot_tag_verify_locked(dek, sh, &tag_ok);
                if (se != VAULT_OK) {
                    res = VAULT_ERR_CRYPTO;
                } else if (!tag_ok) {
                    res = VAULT_ERR_FORMAT;
                } else {
                    se = slot_scan_records(base, &sd, true);
                    if (se != VAULT_OK) {
                        res = se; /* IO 或 FORMAT */
                    } else {
                        sort_index_locked();
                        s_clock = (s_count > 0) ? s_idx[0].updated : 0;
                        memcpy(s_kek, kek, 32);
                        memcpy(s_dek, dek, 32);
                        restore_reset_locked();
                        s_state = VS_UNLOCKED;
                        res = VAULT_OK;
                    }
                }
            }
        }
    }
    secure_zero(kek, sizeof(kek));
    secure_zero(dek, sizeof(dek));
    secure_zero(aad, sizeof(aad));
    if (res != VAULT_OK) {
        /* 解锁失败：确保 RAM 不残留任何密钥或部分索引 */
        secure_zero(s_kek, sizeof(s_kek));
        secure_zero(s_dek, sizeof(s_dek));
        secure_zero(s_idx, sizeof(s_idx));
        s_count = 0;
        s_data_end = 0;
        s_clock = 0;
        restore_reset_locked();
    }
    mu_unlock();
    return res;
}

void vault_lock(void)
{
    if (!mu_lock()) {
        return;
    }
    wipe_secrets_locked();
    if (s_state == VS_UNLOCKED) {
        s_state = VS_LOCKED;
    }
    mu_unlock();
}

vault_err_t vault_change_password(const char *new_password)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_idle_locked();
    if (e == VAULT_OK) {
        e = change_password_core_locked(NULL, new_password);
    }
    mu_unlock();
    return e;
}

vault_err_t vault_change_password_checked(const char *current, const char *new_password)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_idle_locked();
    if (e == VAULT_OK && current == NULL) {
        e = VAULT_ERR_INVALID;
    }
    if (e == VAULT_OK) {
        e = change_password_core_locked(current, new_password);
    }
    mu_unlock();
    return e;
}

vault_err_t vault_verify_password(const char *password)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_locked();
    if (e == VAULT_OK) {
        if (s_restore_active) {
            e = VAULT_ERR_STATE;
        } else {
            e = verify_password_with_sb_locked(password);
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_destroy(void)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = ensure_mounted_locked();
    if (e != VAULT_OK && s_state != VS_FAULT) {
        mu_unlock();
        return e;
    }
    if (s_state == VS_NO_VAULT) {
        mu_unlock();
        return VAULT_ERR_STATE;
    }
    /* 先清 RAM（密钥、索引、恢复中间态），再按 A→B→两槽 顺序擦除 */
    wipe_secrets_locked();
    s_state = VS_LOCKED;

    vault_err_t first = VAULT_OK;
    if (part_erase(VAULT_SB_A_OFF, VAULT_SECTOR_SIZE) != VAULT_OK) {
        first = VAULT_ERR_IO;
    }
    if (first == VAULT_OK && part_erase(VAULT_SB_B_OFF, VAULT_SECTOR_SIZE) != VAULT_OK) {
        first = VAULT_ERR_IO;
    }
    if (first == VAULT_OK && part_erase(VAULT_SLOT0_OFF, VAULT_SLOT_SIZE) != VAULT_OK) {
        first = VAULT_ERR_IO;
    }
    if (first == VAULT_OK && part_erase(VAULT_SLOT1_OFF, VAULT_SLOT_SIZE) != VAULT_OK) {
        first = VAULT_ERR_IO;
    }
    if (first == VAULT_OK) {
        uint8_t a[VAULT_SB_PAYLOAD];
        uint8_t b[VAULT_SB_PAYLOAD];
        if (part_read(VAULT_SB_A_OFF, a, sizeof(a)) != VAULT_OK ||
            part_read(VAULT_SB_B_OFF, b, sizeof(b)) != VAULT_OK || !all_ff(a, sizeof(a)) ||
            !all_ff(b, sizeof(b))) {
            first = VAULT_ERR_IO;
        }
    }
    /* 依据 Flash 实际内容重建状态：擦除失败时旧提交可能仍有效，可重试 */
    s_state = VS_UNINIT;
    s_mount_err = VAULT_OK;
    (void)mount_locked();
    mu_unlock();
    return first;
}

size_t vault_count(void)
{
    if (!mu_lock()) {
        return 0;
    }
    size_t n = (s_state == VS_UNLOCKED) ? s_count : 0;
    mu_unlock();
    return n;
}

/* 容量单位均为字节：total = SLOT_SIZE - 64；used = data_end - 64（槽头不计数）；free = total - used */
size_t vault_capacity_total(void)
{
    if (!mu_lock()) {
        return 0;
    }
    size_t n = (s_state == VS_UNLOCKED) ? (size_t)(VAULT_SLOT_SIZE - VAULT_SLOT_HDR) : 0;
    mu_unlock();
    return n;
}

size_t vault_capacity_used(void)
{
    if (!mu_lock()) {
        return 0;
    }
    size_t n = 0;
    if (s_state == VS_UNLOCKED && s_data_end >= VAULT_SLOT_HDR && s_data_end <= VAULT_SLOT_SIZE) {
        n = (size_t)(s_data_end - VAULT_SLOT_HDR);
    }
    mu_unlock();
    return n;
}

size_t vault_capacity_free(void)
{
    if (!mu_lock()) {
        return 0;
    }
    size_t n = 0;
    if (s_state == VS_UNLOCKED && s_data_end >= VAULT_SLOT_HDR && s_data_end <= VAULT_SLOT_SIZE) {
        n = (size_t)(VAULT_SLOT_SIZE - s_data_end);
    }
    mu_unlock();
    return n;
}

vault_err_t vault_index_get(size_t index, vault_index_t *out)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_locked();
    if (e == VAULT_OK) {
        if (out == NULL) {
            e = VAULT_ERR_INVALID;
        } else {
            memset(out, 0, sizeof(*out));
            if (index >= s_count) {
                e = VAULT_ERR_NOT_FOUND;
            } else {
                const vidx_t *ent = &s_idx[index];
                id16_to_str(ent->id, out->id);
                out->updated = ent->updated;
                out->favorite = (ent->flags & 1u) != 0;
                out->corrupt = ent->corrupt != 0;
            }
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_read_at(size_t index, vault_record_t *out)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_locked();
    if (e == VAULT_OK) {
        if (out == NULL) {
            e = VAULT_ERR_INVALID;
        } else {
            e = read_entry_locked(index, out);
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_get(const char *id, vault_record_t *out)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_locked();
    if (e == VAULT_OK) {
        if (out == NULL) {
            e = VAULT_ERR_INVALID;
        } else {
            memset(out, 0, sizeof(*out));
            uint8_t id16[16];
            e = parse_id16(id, id16);
            if (e == VAULT_OK) {
                int found = idx_find(id16);
                if (found < 0) {
                    e = VAULT_ERR_NOT_FOUND;
                } else {
                    e = read_entry_locked((size_t)found, out);
                }
            }
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_put(vault_record_t *rec)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_idle_locked();
    if (e == VAULT_OK) {
        e = put_locked(rec);
    }
    mu_unlock();
    return e;
}

vault_err_t vault_delete(const char *id)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_idle_locked();
    if (e == VAULT_OK) {
        uint8_t id16[16];
        e = parse_id16(id, id16);
        if (e == VAULT_OK) {
            int found = idx_find(id16);
            if (found < 0) {
                e = VAULT_ERR_NOT_FOUND;
            } else {
                uint32_t new_gen = rd32(s_sb + 24) + 1u;
                if (new_gen == 0) {
                    e = VAULT_ERR_STATE;
                } else {
                    rw_plan_t plan;
                    memset(&plan, 0, sizeof(plan));
                    plan.kind = RW_DELETE;
                    plan.target = (uint32_t)found;
                    e = rewrite_slot_locked(&plan, new_gen);
                }
            }
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_clear_records(void)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_idle_locked();
    if (e == VAULT_OK) {
        uint32_t new_gen = rd32(s_sb + 24) + 1u;
        if (new_gen == 0) {
            e = VAULT_ERR_STATE;
        } else {
            rw_plan_t plan;
            memset(&plan, 0, sizeof(plan));
            plan.kind = RW_CLEAR;
            e = rewrite_slot_locked(&plan, new_gen);
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_set_favorite(const char *id, bool favorite)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_idle_locked();
    if (e == VAULT_OK) {
        e = set_favorite_locked(id, favorite);
    }
    mu_unlock();
    return e;
}

vault_err_t vault_compact(void)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_idle_locked();
    if (e == VAULT_OK) {
        rw_plan_t plan;
        memset(&plan, 0, sizeof(plan));
        plan.kind = RW_COMPACT;
        uint32_t new_gen = rd32(s_sb + 24) + 1u;
        if (new_gen == 0) {
            e = VAULT_ERR_STATE;
        } else {
            e = rewrite_slot_locked(&plan, new_gen);
        }
    }
    mu_unlock();
    return e;
}

/* 备份字节 = 当前 SB(128B) || 活动槽 [0, data_end)；未解锁返回 0 */
size_t vault_backup_size(void)
{
    if (!mu_lock()) {
        return 0;
    }
    size_t n = 0;
    if (s_state == VS_UNLOCKED) {
        n = VAULT_SB_PAYLOAD + (size_t)s_data_end;
    }
    mu_unlock();
    return n;
}

vault_err_t vault_backup_read(size_t offset, uint8_t *buf, size_t len, size_t *out_len)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    if (out_len == NULL) {
        mu_unlock();
        return VAULT_ERR_INVALID;
    }
    *out_len = 0;
    vault_err_t e = require_unlocked_locked();
    if (e == VAULT_OK) {
        size_t total = VAULT_SB_PAYLOAD + (size_t)s_data_end;
        if ((buf == NULL && len > 0) || offset > total) {
            e = VAULT_ERR_INVALID;
        } else {
            if (len > total - offset) {
                len = total - offset;
            }
            size_t pos = 0;
            if (offset < VAULT_SB_PAYLOAD && len > 0) {
                size_t n = VAULT_SB_PAYLOAD - offset;
                if (n > len) {
                    n = len;
                }
                memcpy(buf, s_sb + offset, n);
                pos = n;
            }
            if (pos < len) {
                uint32_t slot_off = (uint32_t)(offset + pos - VAULT_SB_PAYLOAD);
                e = part_read(slot_base(rd32(s_sb + 20)) + slot_off, buf + pos, len - pos);
            }
            if (e == VAULT_OK) {
                *out_len = len;
            }
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_restore_begin(size_t total_len)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = require_unlocked_locked();
    if (e == VAULT_OK) {
        if (s_restore_active) {
            e = VAULT_ERR_STATE;
        } else if (total_len < VAULT_SB_PAYLOAD + VAULT_SLOT_HDR ||
                   total_len > VAULT_SB_PAYLOAD + VAULT_SLOT_SIZE) {
            e = VAULT_ERR_INVALID;
        } else {
            /* 目标取非活动槽；整槽擦除 */
            uint32_t target = 1u - rd32(s_sb + 20);
            e = part_erase(slot_base(target), VAULT_SLOT_SIZE);
            if (e == VAULT_OK) {
                s_restore_active = true;
                s_restore_total = (uint32_t)total_len;
                s_restore_written = 0;
                s_restore_target = target;
                memset(s_restore_sb, 0, sizeof(s_restore_sb));
            } else {
                restore_reset_locked();
            }
        }
    }
    mu_unlock();
    return e;
}

vault_err_t vault_restore_write(size_t offset, const uint8_t *data, size_t len)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = VAULT_OK;
    if (s_state != VS_UNLOCKED) {
        e = VAULT_ERR_LOCKED;
    } else if (!s_restore_active) {
        e = VAULT_ERR_STATE;
    } else if (data == NULL || len == 0 || len > (size_t)s_restore_total ||
               offset > (size_t)s_restore_total - len || offset != (size_t)s_restore_written) {
        e = VAULT_ERR_INVALID;
    } else {
        size_t pos = 0;
        if (offset < VAULT_SB_PAYLOAD) {
            size_t n = VAULT_SB_PAYLOAD - offset;
            if (n > len) {
                n = len;
            }
            memcpy(s_restore_sb + offset, data, n);
            pos = n;
        }
        if (pos < len) {
            uint32_t slot_off = (uint32_t)(offset + pos - VAULT_SB_PAYLOAD);
            e = part_write(slot_base(s_restore_target) + slot_off, data + pos, pos < len ? len - pos : 0);
        }
        if (e == VAULT_OK) {
            s_restore_written += (uint32_t)len;
        }
    }
    if (e != VAULT_OK && s_state == VS_UNLOCKED) {
        /* 任一步失败后需重新 begin */
        restore_reset_locked();
    }
    mu_unlock();
    return e;
}

vault_err_t vault_restore_commit(void)
{
    if (!mu_lock()) {
        return VAULT_ERR_IO;
    }
    vault_err_t e = VAULT_OK;
    if (s_state != VS_UNLOCKED) {
        e = VAULT_ERR_LOCKED;
    } else if (!s_restore_active) {
        e = VAULT_ERR_STATE;
    } else if (s_restore_written != s_restore_total) {
        e = VAULT_ERR_STATE;
    } else {
        const uint8_t *sb_bk = s_restore_sb;
        uint32_t slot = s_restore_target;
        uint32_t base = slot_base(slot);
        e = VAULT_ERR_FORMAT;
        if (sb_valid(sb_bk)) {
            uint8_t sh[VAULT_SLOT_HDR];
            slot_hdr_t shd;
            vault_err_t se = slot_read_header(base, sh, &shd);
            if (se == VAULT_ERR_IO) {
                e = VAULT_ERR_IO;
            } else if (se == VAULT_OK) {
                if (shd.generation != rd32(sb_bk + 24) ||
                    (uint64_t)shd.data_end + VAULT_SB_PAYLOAD != (uint64_t)s_restore_total) {
                    e = VAULT_ERR_FORMAT;
                } else {
                    se = slot_scan_records(base, &shd, false);
                    if (se != VAULT_OK) {
                        e = se; /* IO 或 FORMAT */
                    } else {
                        uint32_t cur_seq = rd32(s_sb + 12);
                        if (cur_seq >= 0xFFFFFFF0u) {
                            e = VAULT_ERR_STATE;
                        } else {
                            uint8_t sb_new[VAULT_SB_PAYLOAD];
                            memcpy(sb_new, sb_bk, sizeof(sb_new));
                            wr32(sb_new + 12, cur_seq + 1u);
                            wr32(sb_new + 20, slot);
                            wr32(sb_new + 24, shd.generation);
                            wr32(sb_new + 124, vault_crc32(sb_new, 124));
                            if (!sb_valid(sb_new)) {
                                e = VAULT_ERR_FORMAT;
                            } else {
                                uint32_t target_sb = 1u - (uint32_t)s_sb_sector;
                                uint32_t sb_off =
                                    (target_sb == 0) ? VAULT_SB_A_OFF : VAULT_SB_B_OFF;
                                se = part_erase(sb_off, VAULT_SECTOR_SIZE);
                                if (se == VAULT_OK) {
                                    se = part_write(sb_off, sb_new, VAULT_SB_PAYLOAD);
                                }
                                if (se == VAULT_OK) {
                                    uint8_t rd[VAULT_SB_PAYLOAD];
                                    se = part_read(sb_off, rd, sizeof(rd));
                                    if (se == VAULT_OK &&
                                        (memcmp(rd, sb_new, sizeof(rd)) != 0 || !sb_valid(rd))) {
                                        se = VAULT_ERR_IO;
                                    }
                                }
                                if (se == VAULT_OK) {
                                    memcpy(s_sb, sb_new, sizeof(s_sb));
                                    s_sb_sector = (uint8_t)target_sb;
                                    /* 恢复成功：清空 RAM 并锁定（s_sb/s_sb_sector 保留） */
                                    wipe_secrets_locked();
                                    s_state = VS_LOCKED;
                                    e = VAULT_OK;
                                } else {
                                    e = se;
                                }
                            }
                        }
                    }
                }
            } else {
                e = VAULT_ERR_FORMAT;
            }
        }
    }
    if (e != VAULT_OK && s_state == VS_UNLOCKED) {
        /* 失败：保留原提交，清除恢复中间状态，保持解锁 */
        restore_reset_locked();
    }
    mu_unlock();
    return e;
}

void vault_restore_abort(void)
{
    if (!mu_lock()) {
        return;
    }
    restore_reset_locked();
    mu_unlock();
}
