/* Host-side test stubs: in-memory Flash, fake-but-authenticated GCM, real PBKDF2-HMAC-SHA256 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_partition.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/gcm.h"
#include "mbedtls/pkcs5.h"
#include "test_stub.h"

/* ---------- SHA-256 ---------- */
typedef struct { uint32_t h[8]; uint64_t total; uint8_t buf[64]; size_t n; } sha256_ctx;
static const uint32_t K256[64] = {
0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
static uint32_t ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha256_block(sha256_ctx *c, const uint8_t *p) {
  uint32_t w[64], a, b, d, e, f, g, h, t1, t2, cc;
  for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[i*4]<<24)|((uint32_t)p[i*4+1]<<16)|((uint32_t)p[i*4+2]<<8)|p[i*4+3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ror32(w[i-15],7) ^ ror32(w[i-15],18) ^ (w[i-15]>>3);
    uint32_t s1 = ror32(w[i-2],17) ^ ror32(w[i-2],19) ^ (w[i-2]>>10);
    w[i] = w[i-16] + s0 + w[i-7] + s1;
  }
  a=c->h[0]; b=c->h[1]; cc=c->h[2]; d=c->h[3]; e=c->h[4]; f=c->h[5]; g=c->h[6]; h=c->h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t S1 = ror32(e,6) ^ ror32(e,11) ^ ror32(e,25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    t1 = h + S1 + ch + K256[i] + w[i];
    uint32_t S0 = ror32(a,2) ^ ror32(a,13) ^ ror32(a,22);
    uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
    t2 = S0 + maj;
    h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
  }
  c->h[0]+=a; c->h[1]+=b; c->h[2]+=cc; c->h[3]+=d; c->h[4]+=e; c->h[5]+=f; c->h[6]+=g; c->h[7]+=h;
}
static void sha256_init(sha256_ctx *c) {
  c->h[0]=0x6a09e667u; c->h[1]=0xbb67ae85u; c->h[2]=0x3c6ef372u; c->h[3]=0xa54ff53au;
  c->h[4]=0x510e527fu; c->h[5]=0x9b05688cu; c->h[6]=0x1f83d9abu; c->h[7]=0x5be0cd19u;
  c->total=0; c->n=0;
}
static void sha256_update(sha256_ctx *c, const void *data, size_t len) {
  const uint8_t *p = data;
  c->total += len;
  while (len > 0) {
    size_t take = 64 - c->n; if (take > len) take = len;
    memcpy(c->buf + c->n, p, take); c->n += take; p += take; len -= take;
    if (c->n == 64) { sha256_block(c, c->buf); c->n = 0; }
  }
}
static void sha256_final(sha256_ctx *c, uint8_t out[32]) {
  uint64_t bits = c->total * 8;
  uint8_t pad[72]; size_t padlen = (c->n < 56) ? (56 - c->n) : (120 - c->n);
  memset(pad, 0, sizeof(pad)); pad[0] = 0x80;
  sha256_update(c, pad, padlen);
  uint8_t lenb[8];
  for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - 8*i));
  sha256_update(c, lenb, 8);
  for (int i = 0; i < 8; i++) { out[i*4]=(uint8_t)(c->h[i]>>24); out[i*4+1]=(uint8_t)(c->h[i]>>16); out[i*4+2]=(uint8_t)(c->h[i]>>8); out[i*4+3]=(uint8_t)c->h[i]; }
}
static void hmac_sha256(const uint8_t *key, size_t klen, const uint8_t *d1, size_t l1, const uint8_t *d2, size_t l2, uint8_t out[32]) {
  uint8_t k[64], ip[64], op[64], inner[32];
  memset(k, 0, 64); if (klen > 64) { sha256_ctx t; sha256_init(&t); sha256_update(&t, key, klen); sha256_final(&t, k); } else memcpy(k, key, klen);
  for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5c; }
  sha256_ctx c; sha256_init(&c); sha256_update(&c, ip, 64); if (l1) sha256_update(&c, d1, l1); if (l2) sha256_update(&c, d2, l2); sha256_final(&c, inner);
  sha256_init(&c); sha256_update(&c, op, 64); sha256_update(&c, inner, 32); sha256_final(&c, out);
}

int mbedtls_pkcs5_pbkdf2_hmac_ext(mbedtls_md_type_t md_type, const unsigned char *password, size_t plen,
                                  const unsigned char *salt, size_t slen, unsigned int iteration_count,
                                  uint32_t key_length, unsigned char *output) {
  (void)md_type;
  unsigned int iter = iteration_count ? iteration_count : 1;
  uint32_t blocks = (key_length + 31) / 32;
  uint8_t *sb = malloc(slen + 4);
  if (!sb) return -1;
  memcpy(sb, salt, slen);
  for (uint32_t i = 1; i <= blocks; i++) {
    sb[slen] = (uint8_t)(i >> 24); sb[slen+1] = (uint8_t)(i >> 16); sb[slen+2] = (uint8_t)(i >> 8); sb[slen+3] = (uint8_t)i;
    uint8_t u[32], t[32];
    hmac_sha256(password, plen, sb, slen + 4, NULL, 0, u);
    memcpy(t, u, 32);
    for (unsigned int j = 1; j < iter; j++) {
      hmac_sha256(password, plen, u, 32, NULL, 0, u);
      for (int k = 0; k < 32; k++) t[k] ^= u[k];
    }
    uint32_t off = (i - 1) * 32; uint32_t n = key_length - off; if (n > 32) n = 32;
    memcpy(output + off, t, n);
  }
  free(sb);
  return 0;
}

/* ---------- fake authenticated GCM (not real AES; host logic test only) ---------- */
static void gcm_keystream(const uint8_t key[32], const uint8_t iv[12], uint32_t ctr, uint8_t out[32]) {
  uint8_t msg[16]; msg[0]='K'; msg[1]='S'; memcpy(msg + 2, iv, 12); msg[14]=(uint8_t)ctr; msg[15]=(uint8_t)(ctr>>8);
  uint8_t m2[44]; memcpy(m2, msg, 16); m2[14]=(uint8_t)(ctr>>16); m2[15]=(uint8_t)(ctr>>24);
  hmac_sha256(key, 32, m2, 16, NULL, 0, out);
}
static void gcm_tag(const uint8_t key[32], const uint8_t iv[12], const uint8_t *aad, size_t alen, const uint8_t *ct, size_t clen, uint8_t tag[32]) {
  uint8_t hdr[12 + 4 + 4]; memcpy(hdr, iv, 12);
  hdr[12]=(uint8_t)alen; hdr[13]=(uint8_t)(alen>>8); hdr[14]=(uint8_t)(alen>>16); hdr[15]=(uint8_t)(alen>>24);
  hdr[16]=(uint8_t)clen; hdr[17]=(uint8_t)(clen>>8); hdr[18]=(uint8_t)(clen>>16); hdr[19]=(uint8_t)(clen>>24);
  uint8_t a[32]; uint8_t *buf = malloc(32 + 4 + alen + clen);
  if (!buf) { memset(tag, 0, 32); return; }
  memcpy(buf, "TAG", 3); buf[3]=0; memcpy(buf + 4, hdr, 20); if (alen) memcpy(buf + 24, aad, alen); if (clen) memcpy(buf + 24 + alen, ct, clen);
  hmac_sha256(key, 32, buf, 24 + alen + clen, NULL, 0, a); memcpy(tag, a, 32); free(buf);
  (void)hdr;
}
void mbedtls_gcm_init(mbedtls_gcm_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }
void mbedtls_gcm_free(mbedtls_gcm_context *ctx) { memset(ctx, 0, sizeof(*ctx)); }
int mbedtls_gcm_setkey(mbedtls_gcm_context *ctx, mbedtls_cipher_id_t cipher, const unsigned char *key, unsigned int keybits) {
  (void)cipher; if (keybits != 256 || !key) return -1; memcpy(ctx->key, key, 32); ctx->has_key = 1; return 0;
}
static void gcm_xor(const uint8_t key[32], const uint8_t iv[12], const uint8_t *in, uint8_t *out, size_t len) {
  uint8_t ks[32]; uint32_t ctr = 0;
  for (size_t off = 0; off < len; off += 32) {
    gcm_keystream(key, iv, ctr++, ks);
    size_t n = len - off; if (n > 32) n = 32;
    for (size_t i = 0; i < n; i++) out[off + i] = in[off + i] ^ ks[i];
  }
}
int mbedtls_gcm_crypt_and_tag(mbedtls_gcm_context *ctx, int mode, size_t length,
                              const unsigned char *iv, size_t iv_len, const unsigned char *add,
                              size_t add_len, const unsigned char *input, unsigned char *output,
                              size_t tag_len, unsigned char *tag) {
  if (!ctx->has_key || iv_len != 12 || mode != MBEDTLS_GCM_ENCRYPT || tag_len > 16) return -0x0014;
  if (length && (!input || !output)) return -0x0014;
  gcm_xor(ctx->key, iv, input, output, length);
  uint8_t full[32]; gcm_tag(ctx->key, iv, add, add_len, output, length, full); memcpy(tag, full, tag_len);
  return 0;
}
int mbedtls_gcm_auth_decrypt(mbedtls_gcm_context *ctx, size_t length, const unsigned char *iv, size_t iv_len,
                             const unsigned char *add, size_t add_len, const unsigned char *tag, size_t tag_len,
                             const unsigned char *input, unsigned char *output) {
  if (!ctx->has_key || iv_len != 12 || tag_len > 16) return -0x0014;
  if (length && (!input || !output)) return -0x0014;
  uint8_t full[32]; gcm_tag(ctx->key, iv, add, add_len, input, length, full);
  uint8_t diff = 0; for (size_t i = 0; i < tag_len; i++) diff |= (uint8_t)(full[i] ^ tag[i]);
  if (diff) return MBEDTLS_ERR_GCM_AUTH_FAILED;
  gcm_xor(ctx->key, iv, input, output, length);
  return 0;
}

/* ---------- random / mutex ---------- */
static uint32_t g_rng = 0xC0FFEE01u;
void esp_fill_random(void *buf, size_t len) {
  uint8_t *p = buf;
  for (size_t i = 0; i < len; i++) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5; p[i] = (uint8_t)(g_rng >> 9); }
}
void test_srand(uint32_t s) { g_rng = s ? s : 1u; }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf) { buf->locked = 0; return buf; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, uint32_t ticks) { (void)ticks; if (m->locked) { fprintf(stderr, "DEADLOCK\n"); abort(); } m->locked = 1; return pdTRUE; }
BaseType_t xSemaphoreGive(SemaphoreHandle_t m) { if (!m->locked) { fprintf(stderr, "UNLOCK OF UNLOCKED\n"); abort(); } m->locked = 0; return pdTRUE; }

/* ---------- in-memory Flash ---------- */
#define FLASH_SIZE 0x1C0000u
static uint8_t g_flash[FLASH_SIZE];
static esp_partition_t g_part = { ESP_PARTITION_TYPE_DATA, 0x40, 0x210000u, FLASH_SIZE, 4096u };
static int g_read_n, g_write_n, g_erase_n;
static int g_fail_kind; /* 0 none, 1 read, 2 write, 3 erase */
static int g_fail_index = -1;
static char g_snap_dir[512];
static int g_snap_n;
static int g_snap_enabled;

void test_flash_init(void) { memset(g_flash, 0xFF, sizeof(g_flash)); g_read_n = g_write_n = g_erase_n = 0; g_fail_kind = 0; g_fail_index = -1; g_snap_dir[0] = 0; g_snap_n = 0; g_snap_enabled = 0; }
uint8_t *test_flash_ptr(void) { return g_flash; }
size_t test_flash_size(void) { return FLASH_SIZE; }
void test_flash_load(const uint8_t *img, size_t n) { if (n > FLASH_SIZE) n = FLASH_SIZE; memset(g_flash, 0xFF, sizeof(g_flash)); memcpy(g_flash, img, n); }
void test_fail_set(int kind, int index) { g_fail_kind = kind; g_fail_index = index; g_read_n = g_write_n = g_erase_n = 0; }
void test_fail_clear(void) { g_fail_kind = 0; g_fail_index = -1; g_read_n = g_write_n = g_erase_n = 0; }
void test_snapshot_set(const char *dir) { if (dir) { strncpy(g_snap_dir, dir, sizeof(g_snap_dir) - 1); g_snap_dir[sizeof(g_snap_dir)-1] = 0; g_snap_enabled = 1; g_snap_n = 0; } else { g_snap_enabled = 0; g_snap_dir[0] = 0; } }
static void snapshot(const char *op, size_t off, size_t len) {
  if (!g_snap_enabled) return;
  char path[700]; snprintf(path, sizeof(path), "%s/snap_%03d.bin", g_snap_dir, g_snap_n);
  FILE *f = fopen(path, "wb"); if (!f) return; fwrite(g_flash, 1, sizeof(g_flash), f); fclose(f);
  snprintf(path, sizeof(path), "%s/snap_%03d.txt", g_snap_dir, g_snap_n);
  f = fopen(path, "w"); if (f) { fprintf(f, "%s off=0x%zx len=0x%zx\n", op, off, len); fclose(f); }
  g_snap_n++;
}
static int take_fail(int kind, int *ctr) {
  int idx = (*ctr)++;
  return (g_fail_kind == kind && g_fail_index >= 0 && idx == g_fail_index);
}

const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label) {
  (void)subtype;
  if (type != ESP_PARTITION_TYPE_DATA || !label || strcmp(label, "vault") != 0) return NULL;
  return &g_part;
}
esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t size) {
  if (p != &g_part || off > FLASH_SIZE || size > FLASH_SIZE - off) return ESP_ERR_INVALID_SIZE;
  if (take_fail(1, &g_read_n)) return ESP_FAIL;
  memcpy(dst, g_flash + off, size); return ESP_OK;
}
esp_err_t esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t size) {
  if (p != &g_part || off > FLASH_SIZE || size > FLASH_SIZE - off) return ESP_ERR_INVALID_SIZE;
  if (take_fail(2, &g_write_n)) return ESP_FAIL;
  const uint8_t *s = src;
  for (size_t i = 0; i < size; i++) g_flash[off + i] &= s[i]; /* NOR: only 1->0 */
  snapshot("write", off, size);
  return ESP_OK;
}
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t size) {
  if (p != &g_part || size == 0 || (off & 4095) || (size & 4095) || off + size > FLASH_SIZE) return ESP_ERR_INVALID_SIZE;
  if (take_fail(3, &g_erase_n)) return ESP_FAIL;
  memset(g_flash + off, 0xFF, size);
  snapshot("erase", off, size);
  return ESP_OK;
}
int test_snap_count(void) { return g_snap_n; }
