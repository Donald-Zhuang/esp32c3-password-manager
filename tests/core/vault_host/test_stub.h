#pragma once
#include <stdint.h>
#include <stddef.h>
void test_flash_init(void);
uint8_t *test_flash_ptr(void);
size_t test_flash_size(void);
void test_flash_load(const uint8_t *img, size_t n);
void test_fail_set(int kind, int index);
void test_fail_clear(void);
void test_snapshot_set(const char *dir);
void test_srand(uint32_t s);
int test_snap_count(void);
