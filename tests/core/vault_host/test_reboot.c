/*
 * 断电/重启原子性主机测试：每次操作都在全新进程中完成（模拟重启后静态 RAM 清空），
 * 通过内存 NOR Flash 桩注入擦除/写入失败并保存 Flash 镜像，再由新的进程重新挂载、解锁、校验。
 * 用法：test_reboot.exe --suite
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vault.h"
#include "test_stub.h"

static const char *PW1 = "correct horse battery";
static const char *PW2 = "another pass phrase 42";
static const char *IMG = "vault_crash_tmp.img";

static void fill_rec(vault_record_t *r, const char *title) {
  memset(r, 0, sizeof(*r));
  snprintf(r->title, sizeof(r->title), "%s", title);
  snprintf(r->username, sizeof(r->username), "user_%s", title);
  snprintf(r->password, sizeof(r->password), "pass_%s", title);
  snprintf(r->url, sizeof(r->url), "https://example.invalid/%s", title);
  snprintf(r->tags, sizeof(r->tags), "tag,%s", title);
  snprintf(r->notes, sizeof(r->notes), "note for %s", title);
}

static int save_image(void) {
  FILE *f = fopen(IMG, "wb");
  if (!f) return -1;
  size_t n = test_flash_size();
  int ok = fwrite(test_flash_ptr(), 1, n, f) == n;
  fclose(f);
  return ok ? 0 : -1;
}

static int load_image(void) {
  FILE *f = fopen(IMG, "rb");
  if (!f) return -1;
  size_t cap = test_flash_size();
  uint8_t *buf = malloc(cap);
  if (!buf) { fclose(f); return -1; }
  size_t n = fread(buf, 1, cap, f);
  fclose(f);
  test_flash_load(buf, n);
  free(buf);
  return n > 0 ? 0 : -1;
}

static int put_title(vault_record_t *rec_out, const char *title) {
  vault_record_t r;
  fill_rec(&r, title);
  int e = vault_put(&r);
  if (e == VAULT_OK && rec_out) *rec_out = r;
  return e;
}

/* 公共初始状态：密码 PW1，记录 A、B。返回 A/B 的 id。 */
static int setup_two(char ida[33], char idb[33]) {
  vault_record_t a, b;
  if (vault_init() != VAULT_OK) return -1;
  if (vault_create(PW1) != VAULT_OK) return -1;
  if (vault_unlock(PW1) != VAULT_OK) return -1;
  if (put_title(&a, "A") != VAULT_OK) return -1;
  if (put_title(&b, "B") != VAULT_OK) return -1;
  snprintf(ida, 33, "%s", a.id);
  snprintf(idb, 33, "%s", b.id);
  return 0;
}

/* --do op kind idx：执行一次带故障注入的操作并保存镜像。退出码 0=操作成功，1=操作失败(IO)，2=异常，3=初始化失败。 */
static int do_op(const char *op, const char *kind_s, int idx) {
  int kind = (strcmp(kind_s, "erase") == 0) ? 3 : (strcmp(kind_s, "write") == 0 ? 2 : 1);
  char ida[33] = "", idb[33] = "";
  vault_record_t rec;
  uint8_t *bk = NULL;
  size_t bklen = 0;
  test_flash_init();
  test_srand(0x33334444u);

  if (strcmp(op, "create") == 0) {
    if (vault_init() != VAULT_OK) return 3;
  } else if (strcmp(op, "restore") == 0) {
    size_t ol = 0;
    vault_record_t c;
    if (setup_two(ida, idb) != 0) return 3;
    bklen = vault_backup_size();
    bk = malloc(bklen);
    if (!bk || vault_backup_read(0, bk, bklen, &ol) != VAULT_OK || ol != bklen) return 3;
    if (vault_change_password_checked(PW1, PW2) != VAULT_OK) return 3;
    if (put_title(&c, "C") != VAULT_OK) return 3;
    if (vault_restore_begin(bklen) != VAULT_OK) return 3;
    if (vault_restore_write(0, bk, bklen) != VAULT_OK) return 3;
    free(bk);
    bk = NULL;
  } else {
    if (setup_two(ida, idb) != 0) return 3;
  }

  test_fail_set(kind, idx);
  vault_err_t e = VAULT_OK;
  if (strcmp(op, "put") == 0) {
    fill_rec(&rec, "D");
    e = vault_put(&rec);
  } else if (strcmp(op, "delete") == 0) {
    e = vault_delete(ida);
  } else if (strcmp(op, "fav") == 0) {
    e = vault_set_favorite(idb, true);
  } else if (strcmp(op, "compact") == 0) {
    e = vault_compact();
  } else if (strcmp(op, "clear") == 0) {
    e = vault_clear_records();
  } else if (strcmp(op, "changepw") == 0) {
    e = vault_change_password_checked(PW1, PW2);
  } else if (strcmp(op, "restore") == 0) {
    e = vault_restore_commit();
  } else if (strcmp(op, "destroy") == 0) {
    e = vault_destroy();
  } else if (strcmp(op, "create") == 0) {
    e = vault_create(PW1);
  } else {
    return 2;
  }
  test_fail_clear();
  if (save_image() != 0) return 2;
  return (e == VAULT_OK) ? 0 : (e == VAULT_ERR_IO ? 1 : 2);
}

/* 在当前解锁状态下检查某标题记录是否存在且内容完整。 */
static int has_title(const char *title, int *fav_out) {
  vault_index_t ix;
  vault_record_t r;
  size_t n = vault_count();
  for (size_t i = 0; i < n; i++) {
    if (vault_index_get(i, &ix) != VAULT_OK) return -1;
    if (vault_get(ix.id, &r) != VAULT_OK) return -1;
    if (strcmp(r.title, title) == 0) {
      if (fav_out) *fav_out = r.favorite ? 1 : 0;
      return 1;
    }
  }
  return 0;
}

static int fail(const char *op, const char *why) {
  fprintf(stderr, "VERIFY FAIL op=%s: %s\n", op, why);
  return 1;
}

/* --verify op：在全新进程中挂载已保存的 Flash 镜像，检查只能看到旧提交或完整新提交。 */
static int verify_op(const char *op) {
  if (load_image() != 0) return fail(op, "load image");
  if (vault_init() != VAULT_OK) return fail(op, "vault_init");

  if (strcmp(op, "create") == 0) {
    if (vault_is_fault()) {
      if (vault_create(PW1) != VAULT_ERR_STATE) return fail(op, "fault state allowed create");
      if (vault_destroy() != VAULT_OK) return fail(op, "destroy after fault");
      if (vault_exists() || vault_is_fault()) return fail(op, "not cleared after destroy");
      return 0;
    }
    if (vault_exists()) {
      if (vault_unlock(PW1) != VAULT_OK) return fail(op, "unlock created vault");
      if (vault_count() != 0) return fail(op, "created vault not empty");
      return 0;
    }
    if (vault_create(PW1) != VAULT_OK) return fail(op, "NO_VAULT retry create");
    if (!vault_exists()) return fail(op, "exists after retry create");
    return 0;
  }

  if (strcmp(op, "changepw") == 0) {
    vault_err_t e1 = vault_unlock(PW1);
    if (e1 == VAULT_OK) {
      if (vault_verify_password(PW2) != VAULT_ERR_AUTH) return fail(op, "old pw valid but new pw also valid");
      if (vault_count() != 2 || has_title("A", NULL) != 1 || has_title("B", NULL) != 1) return fail(op, "old state records");
      return 0;
    }
    if (e1 != VAULT_ERR_AUTH) return fail(op, "unlock old pw returned unexpected error");
    if (vault_unlock(PW2) != VAULT_OK) return fail(op, "neither old nor new password unlocks");
    if (vault_verify_password(PW1) != VAULT_ERR_AUTH) return fail(op, "new pw valid but old pw also valid");
    if (vault_count() != 2 || has_title("A", NULL) != 1 || has_title("B", NULL) != 1) return fail(op, "new state records");
    return 0;
  }

  if (strcmp(op, "restore") == 0) {
    vault_err_t e2 = vault_unlock(PW2);
    if (e2 == VAULT_OK) {
      /* 旧提交：当前密码 PW2，记录 A、B、C */
      if (vault_count() != 3) return fail(op, "old commit count != 3");
      if (has_title("A", NULL) != 1 || has_title("B", NULL) != 1 || has_title("C", NULL) != 1) return fail(op, "old commit records");
      return 0;
    }
    if (e2 != VAULT_ERR_AUTH) return fail(op, "unlock PW2 unexpected error");
    if (vault_unlock(PW1) != VAULT_OK) return fail(op, "restore commit neither old nor new password");
    if (vault_count() != 2) return fail(op, "restored count != 2");
    if (has_title("A", NULL) != 1 || has_title("B", NULL) != 1) return fail(op, "restored records");
    if (has_title("C", NULL) != 0) return fail(op, "restored has C");
    return 0;
  }

  if (strcmp(op, "destroy") == 0) {
    if (!vault_exists()) {
      if (vault_is_fault()) return fail(op, "destroy left fault without valid SB");
      if (vault_create(PW1) != VAULT_OK) return fail(op, "create after NO_VAULT");
      return 0;
    }
    if (vault_unlock(PW1) != VAULT_OK) return fail(op, "unlock after failed destroy");
    size_t n = vault_count();
    if (n < 1 || n > 2) return fail(op, "unexpected count after failed destroy");
    if (has_title("A", NULL) != 1) return fail(op, "A missing after failed destroy");
    if (n == 2 && has_title("B", NULL) != 1) return fail(op, "B missing after failed destroy");
    return 0;
  }

  if (strcmp(op, "clear") == 0) {
    if (!vault_exists() || vault_is_fault()) return fail(op, "vault missing or fault");
    if (vault_unlock(PW1) != VAULT_OK) return fail(op, "unlock PW1");
    if (vault_verify_password(PW1) != VAULT_OK) return fail(op, "master password changed");
    size_t n = vault_count();
    if (n == 2) {
      if (has_title("A", NULL) != 1 || has_title("B", NULL) != 1) return fail(op, "old commit records");
      return 0;
    }
    if (n == 0) return 0;
    return fail(op, "clear left partial record set");
  }

  /* put/delete/fav/compact：回到旧提交或看到完整新提交 */
  if (!vault_exists() || vault_is_fault()) return fail(op, "vault missing or fault");
  if (vault_unlock(PW1) != VAULT_OK) return fail(op, "unlock PW1");
  if (strcmp(op, "put") == 0) {
    size_t n = vault_count();
    if (has_title("A", NULL) != 1 || has_title("B", NULL) != 1) return fail(op, "A/B missing");
    if (n == 2) {
      if (has_title("D", NULL) != 0) return fail(op, "old commit contains D");
      return 0;
    }
    if (n == 3) {
      if (has_title("D", NULL) != 1) return fail(op, "new commit missing D");
      return 0;
    }
    return fail(op, "unexpected count for put");
  }
  if (strcmp(op, "delete") == 0) {
    size_t n = vault_count();
    if (has_title("B", NULL) != 1) return fail(op, "B missing");
    if (n == 2) {
      if (has_title("A", NULL) != 1) return fail(op, "old commit missing A");
      return 0;
    }
    if (n == 1) {
      if (has_title("A", NULL) != 0) return fail(op, "new commit still has A");
      return 0;
    }
    return fail(op, "unexpected count for delete");
  }
  if (strcmp(op, "fav") == 0) {
    int fa = -1, fb = -1;
    if (vault_count() != 2) return fail(op, "count != 2");
    if (has_title("A", &fa) != 1 || has_title("B", &fb) != 1) return fail(op, "records A/B");
    if (fa != 0) return fail(op, "A unexpectedly favorite");
    if (fb != 0 && fb != 1) return fail(op, "B favorite flag invalid");
    return 0;
  }
  if (strcmp(op, "compact") == 0) {
    if (vault_count() != 2 || has_title("A", NULL) != 1 || has_title("B", NULL) != 1) return fail(op, "compacted records");
    return 0;
  }
  return fail(op, "unknown op");
}

static int run_child(const char *self, const char *args) {
  char cmd[1400];
  snprintf(cmd, sizeof(cmd), "\"%s\" %s", self, args);
  return system(cmd);
}

static int suite(const char *self) {
  static const char *ops[] = { "put", "delete", "fav", "compact", "clear", "changepw", "restore", "destroy", "create" };
  static const char *kinds[] = { "erase", "write" };
  int total_runs = 0, injected = 0, clean = 0, total_ops = 0;
  for (size_t oi = 0; oi < sizeof(ops) / sizeof(ops[0]); oi++) {
    for (size_t ki = 0; ki < 2; ki++) {
      int idx = 0;
      for (; idx < 24; idx++) {
        char args[160];
        snprintf(args, sizeof(args), "--do %s %s %d", ops[oi], kinds[ki], idx);
        int rc = run_child(self, args);
        if (rc != 0 && rc != 1) {
          fprintf(stderr, "SUITE FAIL op=%s kind=%s idx=%d: child exit %d\n", ops[oi], kinds[ki], idx, rc);
          return 1;
        }
        char vargs[80];
        snprintf(vargs, sizeof(vargs), "--verify %s", ops[oi]);
        int vrc = run_child(self, vargs);
        if (vrc != 0) {
          fprintf(stderr, "SUITE FAIL op=%s kind=%s idx=%d: verify exit %d\n", ops[oi], kinds[ki], idx, vrc);
          return 1;
        }
        total_runs++;
        if (rc == 1) injected++; else clean++;
        if (rc == 0) { idx++; break; }
      }
      if (idx >= 24) {
        fprintf(stderr, "SUITE FAIL op=%s kind=%s: never reached success\n", ops[oi], kinds[ki]);
        return 1;
      }
      total_ops++;
    }
  }
  printf("CRASH SUITE PASSED: %d runs (%d injected failures, %d clean completions) across %d op/kind groups\n",
         total_runs, injected, clean, total_ops);
  remove(IMG);
  return 0;
}

int main(int argc, char **argv) {
  if (argc >= 2 && strcmp(argv[1], "--suite") == 0) return suite(argv[0]);
  if (argc == 5 && strcmp(argv[1], "--do") == 0) {
    int idx = atoi(argv[4]);
    return do_op(argv[2], argv[3], idx);
  }
  if (argc == 3 && strcmp(argv[1], "--verify") == 0) return verify_op(argv[2]);
  fprintf(stderr, "usage: %s --suite | --do <op> <erase|write|read> <idx> | --verify <op>\n", argv[0]);
  return 2;
}
