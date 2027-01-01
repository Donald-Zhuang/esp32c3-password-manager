#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vault.h"
#include "test_stub.h"
#include "mbedtls/pkcs5.h"

static int g_fail = 0;
static int g_checks = 0;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); g_checks++; if (_a != _b) { g_fail++; fprintf(stderr, "FAIL %s:%d: %s=%lld != %s=%lld\n", __FILE__, __LINE__, #a, _a, #b, _b); } } while (0)

static const char *PW1 = "correct horse battery";
static const char *PW2 = "another pass phrase 42";

static void fill_rec(vault_record_t *r, const char *title, const char *user, const char *pw, bool fav) {
  memset(r, 0, sizeof(*r));
  snprintf(r->title, sizeof(r->title), "%s", title);
  snprintf(r->username, sizeof(r->username), "%s", user);
  snprintf(r->password, sizeof(r->password), "%s", pw);
  snprintf(r->url, sizeof(r->url), "https://example.com/%s", user);
  snprintf(r->tags, sizeof(r->tags), "work,dev");
  snprintf(r->notes, sizeof(r->notes), "line1\nline2 \"quoted\" \\ back\ttab 中文");
  r->favorite = fav;
}

static int is_lower_hex32(const char *s) {
  if (strlen(s) != 32) return 0;
  for (int i = 0; i < 32; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
  return 1;
}

static void test_kdf_vectors(void) {
  /* RFC 7914 / 常见 PBKDF2-HMAC-SHA256 测试向量，用来验证桩里的自写 SHA-256/HMAC/PBKDF2 */
  static const char *expect1 = "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b";
  static const char *expect2 = "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43";
  uint8_t out[32]; char hex[65];
  CHECK(mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)"password", 8,
                                      (const unsigned char *)"salt", 4, 1, 32, out) == 0);
  for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", out[i]);
  CHECK(strcmp(hex, expect1) == 0);
  CHECK(mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, (const unsigned char *)"password", 8,
                                      (const unsigned char *)"salt", 4, 2, 32, out) == 0);
  for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", out[i]);
  CHECK(strcmp(hex, expect2) == 0);
}

static void test_password_rules(void) {
  CHECK(!vault_password_valid(NULL));
  CHECK(!vault_password_valid(""));
  CHECK(!vault_password_valid("short"));
  CHECK(!vault_password_valid("12345678901"));
  CHECK(vault_password_valid("123456789012"));
  CHECK(vault_password_valid(" with spaces 12 "));
  CHECK(!vault_password_valid("12345678901\t2"));
  CHECK(!vault_password_valid("12345678901\x7f"));
  CHECK(!vault_password_valid("!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_abcdefghijklmnopqrstuvwxyz{|}~")); /* 93 字符超长 */
  CHECK(vault_password_valid("!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_a")); /* 恰好 64 字符 */
  char all[200]; size_t pn = 0; for (int c = 0x20; c <= 0x7e; c++) all[pn++] = (char)c; all[pn] = 0;
  char s[70]; memcpy(s, all, 64); s[64] = 0; CHECK(vault_password_valid(s));
  memcpy(s, all + 31, 64); s[64] = 0; CHECK(vault_password_valid(s)); /* 含反引号 */
  memcpy(s, all, 65); s[65] = 0; CHECK(!vault_password_valid(s));
}

static void test_fault_mount(void) {
  /* 超级块区非全 FF 但没有任何有效超级块 -> fault：禁止创建，只允许 destroy 清除后重建 */
  test_flash_init();
  test_srand(0x7777);
  uint8_t *fl = test_flash_ptr();
  memcpy(fl, "BADMAGIC", 8); /* A 扇区留非 FF 垃圾，B 扇区保持全 FF */
  CHECK(vault_init() == VAULT_ERR_FORMAT);
  CHECK(vault_is_fault());
  CHECK(!vault_exists()); /* exists 仅表示存在有效保险库，fault 不算 */
  CHECK(!vault_is_unlocked());
  CHECK_EQ(vault_count(), 0);
  vault_record_t r; fill_rec(&r, "X", "u", "p", false);
  CHECK(vault_put(&r) == VAULT_ERR_LOCKED);
  CHECK(vault_unlock(PW1) == VAULT_ERR_STATE);
  CHECK(vault_verify_password(PW1) == VAULT_ERR_LOCKED);
  CHECK(vault_create(PW1) == VAULT_ERR_STATE);
  CHECK(vault_is_fault()); /* 失败的 create 不得改动损坏现场 */
  CHECK(vault_change_password(PW1) == VAULT_ERR_LOCKED);
  CHECK(vault_destroy() == VAULT_OK);
  CHECK(!vault_exists());
  CHECK(!vault_is_fault());
  CHECK(vault_create(PW1) == VAULT_OK);
  CHECK(vault_unlock(PW1) == VAULT_OK);
  CHECK_EQ(vault_count(), 0);
  CHECK(vault_destroy() == VAULT_OK);
  CHECK(!vault_exists());
  test_flash_init();
}

static void test_fresh_and_create(void) {
  test_flash_init();
  test_srand(0x1111);
  CHECK(vault_init() == VAULT_OK);
  CHECK(vault_init() == VAULT_OK);
  CHECK(!vault_exists());
  CHECK(!vault_is_fault());
  CHECK(!vault_is_unlocked());
  CHECK_EQ(vault_kdf_iterations(), VAULT_KDF_ITERATIONS_DEFAULT);
  CHECK_EQ(vault_count(), 0);
  CHECK_EQ(vault_capacity_total(), 0);
  CHECK_EQ(vault_backup_size(), 0);
  vault_record_t r; fill_rec(&r, "T", "u", "p", false);
  CHECK(vault_put(&r) == VAULT_ERR_LOCKED);
  vault_record_t out;
  CHECK(vault_get("00000000000000000000000000000000", &out) == VAULT_ERR_LOCKED);
  CHECK(vault_unlock(PW1) == VAULT_ERR_STATE);
  CHECK(vault_verify_password(PW1) == VAULT_ERR_LOCKED);
  size_t ol;
  uint8_t buf[300];
  CHECK(vault_backup_read(0, buf, 10, &ol) == VAULT_ERR_LOCKED);
  CHECK(vault_restore_begin(100) == VAULT_ERR_LOCKED);
  CHECK(vault_delete("x") == VAULT_ERR_LOCKED);
  CHECK(vault_compact() == VAULT_ERR_LOCKED);
  CHECK(vault_destroy() == VAULT_ERR_STATE);
  CHECK(vault_create("short") == VAULT_ERR_INVALID);
  CHECK(vault_create(NULL) == VAULT_ERR_INVALID);
  CHECK(!vault_exists());
  CHECK(vault_create(PW1) == VAULT_OK);
  CHECK(vault_is_unlocked() == false);
  CHECK(vault_exists());
  CHECK(!vault_is_fault());
  CHECK_EQ(vault_kdf_iterations(), VAULT_KDF_ITERATIONS_DEFAULT);
  CHECK(vault_create(PW2) == VAULT_ERR_EXISTS);
  CHECK(vault_unlock("wrong password 123") == VAULT_ERR_AUTH);
  CHECK(vault_unlock("short") == VAULT_ERR_AUTH);
  CHECK(vault_unlock(NULL) == VAULT_ERR_INVALID);
  CHECK(!vault_is_unlocked());
  CHECK(vault_unlock(PW1) == VAULT_OK);
  CHECK(vault_is_unlocked());
  CHECK_EQ(vault_count(), 0);
  CHECK_EQ(vault_kdf_iterations(), VAULT_KDF_ITERATIONS_DEFAULT);
  CHECK_EQ(vault_capacity_total(), 0xDF000 - 64);
  CHECK_EQ(vault_capacity_used(), 0);
  CHECK_EQ(vault_capacity_free(), 0xDF000 - 64);
  CHECK_EQ(vault_backup_size(), 128 + 64);
}

static void test_crud(void) {
  vault_record_t r, out; vault_index_t ix; size_t ol;
  uint8_t buf[5000];
  memset(&r, 0, sizeof(r));
  CHECK(vault_put(NULL) == VAULT_ERR_INVALID);
  fill_rec(&r, "   \t ", "u", "p", false); CHECK(vault_put(&r) == VAULT_ERR_INVALID);
  fill_rec(&r, "ok", "u", "bad\tpw", false); CHECK(vault_put(&r) == VAULT_ERR_INVALID);
  fill_rec(&r, "ok", "u", "密码", false); CHECK(vault_put(&r) == VAULT_ERR_INVALID);
  CHECK_EQ(vault_count(), 0);
  fill_rec(&r, "ok", "u", "", true); CHECK(vault_put(&r) == VAULT_OK);
  CHECK(vault_delete(r.id) == VAULT_OK);
  CHECK_EQ(vault_count(), 0);
  fill_rec(&r, "ok", "u", "p", false);
  r.notes[0] = (char)0xC3; r.notes[1] = (char)0x28; r.notes[2] = 0; CHECK(vault_put(&r) == VAULT_ERR_INVALID);
  fill_rec(&r, "ok", "u", "p", false);
  memset(r.title, 'A', sizeof(r.title)); CHECK(vault_put(&r) == VAULT_ERR_INVALID); /* 129 字符且无终止符 */
  fill_rec(&r, "ok", "u", "p", false);
  memset(r.notes, 'n', sizeof(r.notes)); CHECK(vault_put(&r) == VAULT_ERR_INVALID); /* 1025 字符且无终止符 */
  fill_rec(&r, "GitHub", "alice", "S3cret!pass", false);
  snprintf(r.url, sizeof(r.url), "https://github.com/alice");
  CHECK(vault_put(&r) == VAULT_OK);
  CHECK(is_lower_hex32(r.id));
  CHECK_EQ(r.created, 2); CHECK_EQ(r.updated, 2); /* 先前的空密码记录已消耗 1 */
  char id_a[33]; snprintf(id_a, sizeof(id_a), "%s", r.id);
  CHECK_EQ(vault_count(), 1);
  size_t used1 = vault_capacity_used();
  CHECK(used1 > 88 && used1 < 88 + 4096);
  CHECK_EQ(vault_capacity_free(), vault_capacity_total() - used1);
  CHECK(vault_get(id_a, &out) == VAULT_OK);
  CHECK(strcmp(out.title, "GitHub") == 0);
  CHECK(strcmp(out.username, "alice") == 0);
  CHECK(strcmp(out.password, "S3cret!pass") == 0);
  CHECK(strcmp(out.url, "https://github.com/alice") == 0);
  CHECK(strcmp(out.tags, "work,dev") == 0);
  CHECK(strcmp(out.notes, "line1\nline2 \"quoted\" \\ back\ttab 中文") == 0);
  CHECK(strcmp(out.id, id_a) == 0);
  CHECK_EQ(out.created, 2); CHECK_EQ(out.updated, 2);
  CHECK(!out.favorite);
  CHECK(vault_index_get(0, &ix) == VAULT_OK);
  CHECK(strcmp(ix.id, id_a) == 0); CHECK_EQ(ix.updated, 2); CHECK(!ix.favorite); CHECK(!ix.corrupt);
  CHECK(vault_index_get(1, &ix) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_get("not-an-id", &out) == VAULT_ERR_INVALID);
  CHECK(vault_get("00000000000000000000000000000000", &out) == VAULT_ERR_NOT_FOUND);
  char upper[33]; for (int i = 0; i < 32; i++) upper[i] = id_a[i] == '0' ? 'A' : (char)(id_a[i] - 32); upper[32] = 0;
  CHECK(vault_get(upper, &out) == VAULT_ERR_INVALID);
  vault_record_t r2; fill_rec(&r2, "Mail", "bob", "pw2", false);
  CHECK(vault_put(&r2) == VAULT_OK);
  CHECK_EQ(r2.created, 3); CHECK_EQ(r2.updated, 3);
  char id_b[33]; snprintf(id_b, sizeof(id_b), "%s", r2.id);
  CHECK(strcmp(id_a, id_b) != 0);
  CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_b) == 0); CHECK_EQ(ix.updated, 3);
  CHECK(vault_index_get(1, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_a) == 0); CHECK_EQ(ix.updated, 2);
  CHECK_EQ(vault_count(), 2);
  memset(&out, 0, sizeof(out));
  CHECK(vault_get(id_a, &out) == VAULT_OK);
  snprintf(out.title, sizeof(out.title), "GitHub - updated");
  out.favorite = true;
  CHECK(vault_put(&out) == VAULT_OK);
  CHECK_EQ(out.created, 2); CHECK_EQ(out.updated, 4);
  CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_a) == 0); CHECK_EQ(ix.updated, 4); CHECK(ix.favorite);
  CHECK(vault_index_get(1, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_b) == 0);
  vault_record_t g; CHECK(vault_get(id_a, &g) == VAULT_OK);
  CHECK(strcmp(g.title, "GitHub - updated") == 0); CHECK(g.favorite); CHECK_EQ(g.created, 2); CHECK_EQ(g.updated, 4);
  fill_rec(&g, "X", "u", "p", false); snprintf(g.id, sizeof(g.id), "%s", "0123456789abcdef0123456789abcdef");
  CHECK(vault_put(&g) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_set_favorite(id_b, true) == VAULT_OK);
  CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_b) == 0); CHECK_EQ(ix.updated, 5); CHECK(ix.favorite);
  CHECK(vault_index_get(1, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_a) == 0); CHECK_EQ(ix.updated, 4);
  CHECK(vault_get(id_b, &g) == VAULT_OK); CHECK(g.favorite); CHECK_EQ(g.updated, 5); CHECK_EQ(g.created, 3);
  CHECK(vault_set_favorite(id_b, true) == VAULT_OK);
  CHECK(vault_get(id_b, &g) == VAULT_OK); CHECK_EQ(g.updated, 5); /* 收藏位未变，不递增 */
  CHECK(vault_set_favorite("bad", true) == VAULT_ERR_INVALID);
  CHECK(vault_set_favorite("00000000000000000000000000000000", true) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_set_favorite(id_b, false) == VAULT_OK);
  CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_b) == 0); CHECK_EQ(ix.updated, 6); CHECK(!ix.favorite);
  size_t bsize = vault_backup_size();
  CHECK_EQ(bsize, 128 + vault_capacity_used() + 64);
  CHECK(vault_backup_read(0, buf, bsize, &ol) == VAULT_OK);
  CHECK_EQ(ol, bsize);
  const uint8_t *fl = test_flash_ptr();
  uint32_t sb_off = 0; if (memcmp(buf, fl + 0x1000, 128) == 0) sb_off = 0x1000; else CHECK(memcmp(buf, fl, 128) == 0);
  CHECK(memcmp(buf, fl + sb_off, 128) == 0);
  uint32_t active_slot = (uint32_t)buf[20] | ((uint32_t)buf[21] << 8) | ((uint32_t)buf[22] << 16) | ((uint32_t)buf[23] << 24);
  uint32_t slot_base_off = (active_slot == 0) ? 0x2000u : 0xE1000u;
  {
    const uint8_t *sh = fl + slot_base_off;
    uint32_t slot_end = (uint32_t)sh[20] | ((uint32_t)sh[21] << 8) | ((uint32_t)sh[22] << 16) | ((uint32_t)sh[23] << 24);
    CHECK(memcmp(buf + 128, sh, bsize - 128) == 0);
    CHECK_EQ(bsize, 128 + slot_end);
  }
  size_t ol2; uint8_t b2[5000];
  CHECK(vault_backup_read(bsize, b2, 10, &ol2) == VAULT_OK); CHECK_EQ(ol2, 0);
  CHECK(vault_backup_read(bsize + 1, b2, 10, &ol2) == VAULT_ERR_INVALID);
  CHECK(vault_backup_read(5, b2, 70000, &ol2) == VAULT_OK); CHECK_EQ(ol2, bsize - 5);
  CHECK(memcmp(b2, buf + 5, bsize - 5) == 0);
  CHECK(vault_backup_read(5, b2, 70000, NULL) == VAULT_ERR_INVALID);
  CHECK(vault_backup_read(5, NULL, 10, &ol2) == VAULT_ERR_INVALID);
  size_t pos = 0; int same = 1;
  while (pos < bsize) { size_t n; if (vault_backup_read(pos, b2, 1, &n) != VAULT_OK || n != 1) { same = 0; break; } if (b2[0] != buf[pos]) same = 0; pos++; }
  CHECK(same);
  size_t used_before = vault_capacity_used();
  CHECK(vault_delete(id_b) == VAULT_OK);
  CHECK_EQ(vault_count(), 1);
  CHECK(vault_capacity_used() < used_before);
  CHECK(vault_get(id_b, &out) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_delete(id_b) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_delete("zz") == VAULT_ERR_INVALID);
  CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_a) == 0); CHECK_EQ(ix.updated, 4);
  size_t used_pre = vault_capacity_used();
  CHECK(vault_compact() == VAULT_OK);
  CHECK(vault_is_unlocked());
  CHECK_EQ(vault_count(), 1);
  CHECK_EQ(vault_capacity_used(), used_pre);
  CHECK(vault_get(id_a, &g) == VAULT_OK);
  CHECK(strcmp(g.title, "GitHub - updated") == 0); CHECK_EQ(g.updated, 4); CHECK(g.favorite);
  CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id_a) == 0); CHECK_EQ(ix.updated, 4);
  vault_record_t big; memset(&big, 0, sizeof(big));
  memset(big.title, 'T', 128); big.title[128] = 0;
  memset(big.username, 'u', 128); big.username[128] = 0;
  memset(big.password, 'p', 128); big.password[128] = 0;
  memset(big.url, 'w', 256); big.url[256] = 0;
  memset(big.tags, 'g', 128); big.tags[128] = 0;
  memset(big.notes, 'n', 1024); big.notes[1024] = 0;
  CHECK(vault_put(&big) == VAULT_OK);
  vault_record_t bigout; CHECK(vault_get(big.id, &bigout) == VAULT_OK);
  CHECK(strlen(bigout.title) == 128 && strlen(bigout.notes) == 1024 && strlen(bigout.url) == 256);
  CHECK_EQ(bigout.created, 7);
  CHECK(vault_delete(big.id) == VAULT_OK);
  CHECK(strcmp(id_a, id_b) != 0);
}

static void test_change_password(void) {
  CHECK(vault_change_password_checked(NULL, PW2) == VAULT_ERR_INVALID);
  CHECK(vault_change_password_checked("wrong password!!", "short") == VAULT_ERR_AUTH);
  CHECK(vault_change_password_checked("wrong password!!", PW2) == VAULT_ERR_AUTH);
  CHECK(vault_change_password_checked(PW1, "short") == VAULT_ERR_INVALID);
  CHECK(vault_verify_password(PW1) == VAULT_OK);
  CHECK(vault_change_password_checked(PW1, PW2) == VAULT_OK);
  CHECK(vault_is_unlocked());
  CHECK(vault_verify_password(PW1) == VAULT_ERR_AUTH);
  CHECK(vault_verify_password(PW2) == VAULT_OK);
  vault_index_t ix; CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK_EQ(ix.updated, 4);
  vault_record_t g; CHECK(vault_get(ix.id, &g) == VAULT_OK); CHECK(strcmp(g.title, "GitHub - updated") == 0);
  vault_lock();
  CHECK(!vault_is_unlocked());
  CHECK(vault_unlock(PW1) == VAULT_ERR_AUTH);
  CHECK(vault_unlock(PW2) == VAULT_OK);
  CHECK(vault_change_password("bad") == VAULT_ERR_INVALID);
  CHECK(vault_is_unlocked());
  CHECK(memcmp(test_flash_ptr() + 0, test_flash_ptr() + 128, 128) != 0);
  CHECK(vault_change_password(PW1) == VAULT_OK);
  vault_lock(); CHECK(vault_unlock(PW1) == VAULT_OK);
  vault_record_t n; fill_rec(&n, "After", "carol", "p", false); CHECK(vault_put(&n) == VAULT_OK);
  CHECK_EQ(n.updated, 5); CHECK_EQ(n.created, 5); /* 重新解锁后从索引最大 updated=4 继续 */
  CHECK(vault_index_get(0, &ix) == VAULT_OK); CHECK(strcmp(ix.id, n.id) == 0); CHECK_EQ(ix.updated, 5);
  CHECK(vault_delete(n.id) == VAULT_OK);
  vault_index_t rest; CHECK(vault_index_get(0, &rest) == VAULT_OK);
  CHECK(vault_delete(rest.id) == VAULT_OK); /* 清空 test_crud 遗留记录，后续用例从空库开始 */
  CHECK_EQ(vault_count(), 0);
}

static void test_corrupt_record(void) {
  vault_record_t r; fill_rec(&r, "CorruptMe", "dave", "pw", false);
  CHECK(vault_put(&r) == VAULT_OK);
  char id[33]; snprintf(id, sizeof(id), "%s", r.id);
  uint64_t up = r.updated;
  const uint8_t *fl = test_flash_ptr();
  uint32_t sbA = *(const uint32_t *)(fl + 12), sbB = *(const uint32_t *)(fl + 0x1000 + 12);
  uint32_t sb_off = (sbB > sbA) ? 0x1000 : 0;
  uint32_t slot = *(const uint32_t *)(fl + sb_off + 20);
  uint32_t base = 0x2000 + slot * 0xDF000;
  uint32_t cipher_len = *(const uint32_t *)(fl + base + 64 + 48);
  CHECK(cipher_len > 0 && cipher_len <= 4096);
  test_flash_ptr()[base + 64 + 88 + 3] ^= 0x01;
  vault_record_t out; memset(&out, 0xAA, sizeof(out));
  CHECK(vault_get(id, &out) == VAULT_ERR_CORRUPT);
  int allzero = 1; const uint8_t *ob = (const uint8_t *)&out; for (size_t i = 0; i < sizeof(out); i++) if (ob[i]) allzero = 0;
  CHECK(allzero);
  vault_index_t ix; CHECK(vault_index_get(0, &ix) == VAULT_OK);
  CHECK(strcmp(ix.id, id) == 0); CHECK(ix.corrupt); CHECK_EQ(ix.updated, up);
  CHECK(vault_read_at(0, &out) == VAULT_ERR_CORRUPT);
  CHECK(vault_set_favorite(id, true) == VAULT_ERR_CORRUPT);
  vault_record_t other; fill_rec(&other, "Healthy", "erin", "pw3", false); CHECK(vault_put(&other) == VAULT_OK);
  CHECK(vault_index_get(1, &ix) == VAULT_OK); CHECK(strcmp(ix.id, id) == 0); CHECK(ix.corrupt); CHECK_EQ(ix.updated, up);
  vault_lock(); CHECK(vault_unlock(PW1) == VAULT_OK);
  int found = -1; vault_index_t ti;
  for (size_t i = 0; i < vault_count(); i++) { CHECK(vault_index_get(i, &ti) == VAULT_OK); if (strcmp(ti.id, id) == 0) { found = (int)i; CHECK(!ti.corrupt); } }
  CHECK(found >= 0);
  CHECK(vault_read_at((size_t)found, &out) == VAULT_ERR_CORRUPT);
  CHECK(vault_index_get((size_t)found, &ix) == VAULT_OK); CHECK(ix.corrupt);
  uint64_t clocksum_before = 0;
  for (size_t i = 0; i < vault_count(); i++) { vault_index_get(i, &ti); clocksum_before += ti.updated; }
  CHECK(vault_compact() == VAULT_OK);
  CHECK_EQ(vault_count(), 2);
  found = -1;
  for (size_t i = 0; i < vault_count(); i++) { CHECK(vault_index_get(i, &ti) == VAULT_OK); if (strcmp(ti.id, id) == 0) found = (int)i; }
  CHECK(found >= 0); CHECK(ti.corrupt);
  uint64_t clocksum_after = 0;
  for (size_t i = 0; i < vault_count(); i++) { vault_index_get(i, &ti); clocksum_after += ti.updated; }
  CHECK(clocksum_before == clocksum_after);
  vault_record_t fix; fill_rec(&fix, "Fixed", "dave", "newpw1", false); snprintf(fix.id, sizeof(fix.id), "%s", id);
  CHECK(vault_put(&fix) == VAULT_OK);
  CHECK_EQ(fix.created, up);
  CHECK(vault_get(id, &out) == VAULT_OK);
  CHECK(strcmp(out.title, "Fixed") == 0); CHECK(!out.favorite);
  CHECK(vault_delete(id) == VAULT_OK);
  CHECK(vault_delete(other.id) == VAULT_OK);
  CHECK_EQ(vault_count(), 0);
}

static void test_backup_restore(void) {
  vault_record_t a, b;
  fill_rec(&a, "A", "ua", "pa", true); CHECK(vault_put(&a) == VAULT_OK);
  fill_rec(&b, "B", "ub", "pb", false); CHECK(vault_put(&b) == VAULT_OK);
  char ida[33], idb[33]; snprintf(ida, sizeof(ida), "%s", a.id); snprintf(idb, sizeof(idb), "%s", b.id);
  CHECK(vault_change_password_checked(PW1, PW2) == VAULT_OK);
  size_t bsize = vault_backup_size();
  CHECK(bsize > 192);
  uint8_t *backup = malloc(bsize);
  size_t ol;
  CHECK(vault_backup_read(0, backup, bsize, &ol) == VAULT_OK && ol == bsize);
  CHECK(vault_delete(ida) == VAULT_OK);
  vault_record_t c; fill_rec(&c, "C", "uc", "pc", false); CHECK(vault_put(&c) == VAULT_OK);
  CHECK_EQ(vault_count(), 2);
  CHECK(vault_restore_begin(10) == VAULT_ERR_INVALID);
  CHECK(vault_restore_begin(128 + 0xDF000 + 1) == VAULT_ERR_INVALID);
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  uint8_t bad[192];
  memset(bad, 0, sizeof(bad));
  CHECK(vault_restore_write(0, bad, 128) == VAULT_OK);
  CHECK(vault_restore_write(0, bad, 10) == VAULT_ERR_INVALID);
  CHECK(vault_restore_commit() == VAULT_ERR_STATE);
  CHECK(vault_is_unlocked());
  CHECK(vault_get(idb, &b) == VAULT_OK);
  CHECK(vault_get(ida, &a) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  size_t off = 0, chunk = 1;
  while (off < bsize) {
    size_t n = chunk; if (n > bsize - off) n = bsize - off;
    CHECK(vault_restore_write(off, backup + off, n) == VAULT_OK);
    off += n; chunk = chunk * 3 + 7; if (chunk > 977) chunk = 977;
  }
  vault_record_t tmp; fill_rec(&tmp, "X", "u", "p", false);
  CHECK(vault_put(&tmp) == VAULT_ERR_STATE);
  CHECK(vault_delete(idb) == VAULT_ERR_STATE);
  CHECK(vault_set_favorite(idb, true) == VAULT_ERR_STATE);
  CHECK(vault_compact() == VAULT_ERR_STATE);
  CHECK(vault_change_password(PW1) == VAULT_ERR_STATE);
  CHECK(vault_change_password_checked(PW2, PW1) == VAULT_ERR_STATE);
  CHECK(vault_verify_password(PW2) == VAULT_ERR_STATE);
  CHECK(vault_restore_begin(bsize) == VAULT_ERR_STATE);
  CHECK(vault_restore_commit() == VAULT_OK);
  CHECK(!vault_is_unlocked());
  CHECK(vault_exists());
  CHECK(vault_unlock(PW1) == VAULT_ERR_AUTH);
  CHECK(vault_unlock(PW2) == VAULT_OK);
  CHECK_EQ(vault_count(), 2);
  CHECK(vault_get(ida, &a) == VAULT_OK && strcmp(a.title, "A") == 0 && a.favorite);
  CHECK(vault_get(idb, &b) == VAULT_OK && strcmp(b.title, "B") == 0 && !b.favorite);
  CHECK(vault_get(c.id, &tmp) == VAULT_ERR_NOT_FOUND);
  vault_record_t d; fill_rec(&d, "D", "ud", "pd", false); CHECK(vault_put(&d) == VAULT_OK);
  CHECK_EQ(d.updated, 11); CHECK_EQ(d.created, 11); /* 恢复后从备份索引最大 updated=10 继续 */
  uint8_t *bad2 = malloc(bsize); memcpy(bad2, backup, bsize);
  bad2[0] ^= 0x01;
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  off = 0; while (off < bsize) { size_t n = 500; if (n > bsize - off) n = bsize - off; CHECK(vault_restore_write(off, bad2 + off, n) == VAULT_OK); off += n; }
  CHECK(vault_restore_commit() == VAULT_ERR_FORMAT);
  CHECK(vault_is_unlocked());
  CHECK(vault_restore_commit() == VAULT_ERR_STATE);
  CHECK(vault_get(d.id, &tmp) == VAULT_OK && strcmp(tmp.title, "D") == 0);
  CHECK(vault_get(ida, &a) == VAULT_OK && strcmp(a.title, "A") == 0);
  CHECK(vault_put(&tmp) == VAULT_OK);
  CHECK_EQ(tmp.updated, 12);
  memcpy(bad2, backup, bsize);
  bad2[128 + 64 + 84] ^= 0x01;
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  off = 0; while (off < bsize) { size_t n = 1000; if (n > bsize - off) n = bsize - off; CHECK(vault_restore_write(off, bad2 + off, n) == VAULT_OK); off += n; }
  CHECK(vault_restore_commit() == VAULT_ERR_FORMAT);
  CHECK(vault_is_unlocked());
  CHECK(vault_get(tmp.id, &a) == VAULT_OK);
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  CHECK(vault_restore_write(0, backup, 64) == VAULT_OK);
  vault_restore_abort();
  CHECK(vault_restore_commit() == VAULT_ERR_STATE);
  CHECK(vault_is_unlocked());
  CHECK(vault_get(tmp.id, &a) == VAULT_OK);
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  CHECK(vault_restore_write(0, backup, 64) == VAULT_OK);
  vault_lock();
  CHECK(vault_restore_write(64, backup + 64, 64) == VAULT_ERR_LOCKED);
  CHECK(vault_restore_commit() == VAULT_ERR_LOCKED);
  CHECK(vault_unlock(PW2) == VAULT_OK);
  CHECK(vault_restore_commit() == VAULT_ERR_STATE);
  CHECK(vault_restore_write(0, backup, 64) == VAULT_ERR_STATE);
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  CHECK(vault_restore_write(0, backup, bsize) == VAULT_OK);
  CHECK(vault_restore_commit() == VAULT_OK);
  CHECK(!vault_is_unlocked());
  CHECK(vault_unlock(PW2) == VAULT_OK);
  CHECK_EQ(vault_count(), 2);
  CHECK(vault_get(ida, &a) == VAULT_OK);
  CHECK(vault_delete(ida) == VAULT_OK); CHECK(vault_delete(idb) == VAULT_OK);
  CHECK_EQ(vault_count(), 0);
  free(backup); free(bad2);
}

static void test_destroy_and_fault(void) {
  CHECK(vault_destroy() == VAULT_OK);
  CHECK(!vault_exists());
  CHECK(!vault_is_fault());
  CHECK(!vault_is_unlocked());
  CHECK_EQ(vault_capacity_total(), 0);
  CHECK_EQ(vault_kdf_iterations(), VAULT_KDF_ITERATIONS_DEFAULT);
  vault_record_t out;
  CHECK(vault_get("x", &out) == VAULT_ERR_LOCKED);
  CHECK(vault_destroy() == VAULT_ERR_STATE);
  CHECK(vault_unlock(PW2) == VAULT_ERR_STATE);
  CHECK(vault_create(PW1) == VAULT_OK);
  CHECK(vault_exists());
  CHECK(vault_unlock(PW1) == VAULT_OK);
  vault_record_t r; fill_rec(&r, "Keep", "u", "p", false); CHECK(vault_put(&r) == VAULT_OK);
  char id[33]; snprintf(id, sizeof(id), "%s", r.id);
  CHECK(vault_get(id, &out) == VAULT_OK);
}

static void test_io_failures(void) {
  CHECK(vault_destroy() == VAULT_OK);
  test_srand(0x2222);
  test_fail_set(3, 0);
  CHECK(vault_create(PW1) == VAULT_ERR_IO);
  test_fail_clear();
  CHECK(vault_create(PW1) == VAULT_OK);
  CHECK(vault_unlock(PW1) == VAULT_OK);
  vault_record_t a; fill_rec(&a, "A", "ua", "pa", false); CHECK(vault_put(&a) == VAULT_OK);
  char ida[33]; snprintf(ida, sizeof(ida), "%s", a.id);
  vault_record_t b; fill_rec(&b, "B", "ub", "pb", true); CHECK(vault_put(&b) == VAULT_OK);
  char idb[33]; snprintf(idb, sizeof(idb), "%s", b.id);
  size_t used_before = vault_capacity_used();
  test_fail_set(3, 0);
  vault_record_t c; fill_rec(&c, "C", "uc", "pc", false);
  CHECK(vault_put(&c) == VAULT_ERR_IO);
  test_fail_clear();
  CHECK_EQ(vault_count(), 2);
  CHECK_EQ(vault_capacity_used(), used_before);
  CHECK(vault_get(ida, &c) == VAULT_OK && strcmp(c.title, "A") == 0);
  CHECK(vault_get(idb, &c) == VAULT_OK && strcmp(c.title, "B") == 0);
  vault_record_t d; fill_rec(&d, "D", "ud", "pd", false);
  CHECK(vault_put(&d) == VAULT_OK); CHECK_EQ(d.updated, 3);
  vault_index_t ix0, ix1; CHECK(vault_index_get(0, &ix0) == VAULT_OK); CHECK(vault_index_get(1, &ix1) == VAULT_OK);
  test_snapshot_set(NULL);
  test_fail_set(2, 3);
  CHECK(vault_delete(ida) == VAULT_ERR_IO);
  test_fail_clear();
  CHECK_EQ(vault_count(), 3);
  vault_index_t j0, j1; CHECK(vault_index_get(0, &j0) == VAULT_OK); CHECK(vault_index_get(1, &j1) == VAULT_OK);
  CHECK(strcmp(j0.id, ix0.id) == 0 && j0.updated == ix0.updated);
  CHECK(strcmp(j1.id, ix1.id) == 0 && j1.updated == ix1.updated);
  CHECK(vault_get(ida, &c) == VAULT_OK && strcmp(c.title, "A") == 0);
  CHECK(vault_get(idb, &c) == VAULT_OK && strcmp(c.title, "B") == 0);
  CHECK(vault_get(d.id, &c) == VAULT_OK);
  vault_lock(); CHECK(vault_unlock(PW1) == VAULT_OK);
  CHECK_EQ(vault_count(), 3);
  CHECK(vault_get(ida, &c) == VAULT_OK && strcmp(c.title, "A") == 0);
  test_fail_set(2, 0);
  CHECK(vault_change_password_checked(PW1, PW2) == VAULT_ERR_IO);
  test_fail_clear();
  CHECK(vault_is_unlocked());
  CHECK(vault_verify_password(PW1) == VAULT_OK);
  vault_lock();
  CHECK(vault_unlock(PW2) == VAULT_ERR_AUTH);
  CHECK(vault_unlock(PW1) == VAULT_OK);
  CHECK_EQ(vault_count(), 3);
  size_t bsize = vault_backup_size();
  uint8_t *bk = malloc(bsize); size_t olen;
  CHECK(vault_backup_read(0, bk, bsize, &olen) == VAULT_OK && olen == bsize);
  vault_record_t e2; fill_rec(&e2, "E", "ue", "pe", false); CHECK(vault_put(&e2) == VAULT_OK);
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  CHECK(vault_restore_write(0, bk, bsize) == VAULT_OK);
  test_fail_set(3, 0);
  CHECK(vault_restore_commit() == VAULT_ERR_IO);
  test_fail_clear();
  CHECK(vault_is_unlocked());
  CHECK(vault_restore_commit() == VAULT_ERR_STATE);
  CHECK(vault_get(e2.id, &c) == VAULT_OK && strcmp(c.title, "E") == 0);
  CHECK(vault_get(d.id, &c) == VAULT_OK);
  free(bk);
  test_fail_set(3, 1);
  vault_err_t de = vault_destroy();
  test_fail_clear();
  CHECK(de == VAULT_ERR_IO);
  CHECK(!vault_is_unlocked());
  if (vault_exists()) {
    CHECK(vault_unlock(PW1) == VAULT_OK);
    CHECK(vault_destroy() == VAULT_OK);
    CHECK(!vault_exists());
  } else {
    CHECK(vault_is_fault());
    CHECK(vault_destroy() == VAULT_OK);
    CHECK(!vault_exists());
  }
}

static void check_three_records(const char *ida, const char *idb, const char *idc, size_t used) {
  CHECK_EQ(vault_count(), 3);
  CHECK_EQ(vault_capacity_used(), used);
  vault_record_t out;
  CHECK(vault_get(ida, &out) == VAULT_OK && strcmp(out.title, "A") == 0);
  CHECK(vault_get(idb, &out) == VAULT_OK && strcmp(out.title, "B") == 0 && out.favorite);
  CHECK(vault_get(idc, &out) == VAULT_OK && strcmp(out.title, "C") == 0);
}

static void test_clear_records(void) {
  /* 清空全部凭据：保留主密码/超级块/逻辑时钟，槽重写任一步失败不破坏旧提交。 */
  CHECK(!vault_exists());
  test_srand(0x3333);
  CHECK(vault_create(PW1) == VAULT_OK);
  CHECK(vault_unlock(PW1) == VAULT_OK);
  size_t total = vault_capacity_total();
  /* 空库也可清空，返回 OK 且容量/备份不变。 */
  CHECK(vault_clear_records() == VAULT_OK);
  CHECK_EQ(vault_count(), 0);
  CHECK_EQ(vault_capacity_used(), 0);
  CHECK_EQ(vault_capacity_free(), total);
  CHECK_EQ(vault_capacity_total(), total);
  CHECK_EQ(vault_backup_size(), 128 + 64);
  CHECK(vault_exists() && vault_is_unlocked() && !vault_is_fault());
  CHECK(vault_verify_password(PW1) == VAULT_OK);

  vault_record_t a, b, c;
  fill_rec(&a, "A", "ua", "pa", false); CHECK(vault_put(&a) == VAULT_OK);
  fill_rec(&b, "B", "ub", "pb", true); CHECK(vault_put(&b) == VAULT_OK);
  fill_rec(&c, "C", "uc", "pc", false); CHECK(vault_put(&c) == VAULT_OK);
  char ida[33], idb[33], idc[33];
  snprintf(ida, sizeof(ida), "%s", a.id);
  snprintf(idb, sizeof(idb), "%s", b.id);
  snprintf(idc, sizeof(idc), "%s", c.id);
  size_t used = vault_capacity_used();
  CHECK(used > 0);
  CHECK_EQ(vault_backup_size(), 128 + used + 64);

  /* 锁定与恢复期间不允许清空。 */
  vault_lock();
  CHECK(vault_clear_records() == VAULT_ERR_LOCKED);
  CHECK(vault_unlock(PW1) == VAULT_OK);
  size_t bsize = vault_backup_size();
  CHECK(vault_restore_begin(bsize) == VAULT_OK);
  CHECK(vault_clear_records() == VAULT_ERR_STATE);
  vault_restore_abort();
  check_three_records(ida, idb, idc, used);
  CHECK(vault_is_unlocked());

  /* 新槽擦除失败、槽头写失败、超级块擦除失败、新超级块写失败：旧提交全部保留。 */
  test_fail_set(3, 0);
  CHECK(vault_clear_records() == VAULT_ERR_IO);
  test_fail_clear();
  check_three_records(ida, idb, idc, used);
  CHECK(vault_is_unlocked());

  test_fail_set(2, 0);
  CHECK(vault_clear_records() == VAULT_ERR_IO);
  test_fail_clear();
  check_three_records(ida, idb, idc, used);

  test_fail_set(3, 1);
  CHECK(vault_clear_records() == VAULT_ERR_IO);
  test_fail_clear();
  check_three_records(ida, idb, idc, used);
  vault_lock(); CHECK(vault_unlock(PW1) == VAULT_OK);
  check_three_records(ida, idb, idc, used);

  test_fail_set(2, 1);
  CHECK(vault_clear_records() == VAULT_ERR_IO);
  test_fail_clear();
  check_three_records(ida, idb, idc, used);
  CHECK(vault_verify_password(PW1) == VAULT_OK);

  /* 成功清空：记录/索引/已用容量归零，备份只剩超级块+槽头。 */
  CHECK(vault_clear_records() == VAULT_OK);
  CHECK(vault_is_unlocked() && vault_exists() && !vault_is_fault());
  CHECK_EQ(vault_count(), 0);
  CHECK_EQ(vault_capacity_used(), 0);
  CHECK_EQ(vault_capacity_free(), total);
  CHECK_EQ(vault_capacity_total(), total);
  CHECK_EQ(vault_backup_size(), 128 + 64);
  vault_index_t ix; vault_record_t out;
  CHECK(vault_index_get(0, &ix) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_get(ida, &out) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_get(idb, &out) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_get(idc, &out) == VAULT_ERR_NOT_FOUND);
  CHECK(vault_verify_password(PW1) == VAULT_OK);
  /* 再次清空空库仍成功且幂等。 */
  CHECK(vault_clear_records() == VAULT_OK);
  CHECK_EQ(vault_count(), 0);

  /* 锁定后旧密码仍有效、错误密码被拒，重新解锁为空库。 */
  vault_lock();
  CHECK(vault_clear_records() == VAULT_ERR_LOCKED);
  CHECK(vault_unlock(PW2) == VAULT_ERR_AUTH);
  CHECK(vault_unlock(PW1) == VAULT_OK);
  CHECK_EQ(vault_count(), 0);
  CHECK_EQ(vault_capacity_used(), 0);

  /* 清空后新槽写入正常；空库重新解锁后逻辑时钟从 1 重新开始（与原空库解锁行为一致）。 */
  vault_record_t d; fill_rec(&d, "D", "ud", "pd", false); CHECK(vault_put(&d) == VAULT_OK);
  CHECK_EQ(vault_count(), 1);
  CHECK_EQ(d.created, 1); CHECK_EQ(d.updated, 1);
  CHECK(vault_get(d.id, &out) == VAULT_OK && strcmp(out.title, "D") == 0);
  CHECK(vault_compact() == VAULT_OK);
  CHECK_EQ(vault_count(), 1);
  CHECK(vault_get(d.id, &out) == VAULT_OK && strcmp(out.title, "D") == 0);
  /* 清理现场，保持后续用例从空库开始。 */
  CHECK(vault_clear_records() == VAULT_OK);
  CHECK_EQ(vault_count(), 0);
  CHECK(vault_destroy() == VAULT_OK);
  CHECK(!vault_exists());
}

int main(void) {
  test_kdf_vectors();
  test_fault_mount();
  test_password_rules();
  test_fresh_and_create();
  test_crud();
  test_change_password();
  test_corrupt_record();
  test_backup_restore();
  test_destroy_and_fault();
  test_io_failures();
  test_clear_records();
  printf("%s: %d checks, %d failures\n", g_fail ? "FAILED" : "ALL PASSED", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
