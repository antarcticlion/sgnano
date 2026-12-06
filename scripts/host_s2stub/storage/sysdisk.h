// ホスト試験の代わり: S: の部品（中身は試験の C が作る）
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef void (*sysdisk_done_fn)(bool ok);
bool sysdisk_ready(void);
bool sysdisk_busy(void);
bool sysdisk_find(const char *path, uint32_t *lba, uint32_t *size);
void sysdisk_read_block(uint32_t lba, uint8_t *dst);
bool sysdisk_io(bool write, uint32_t lba, uint32_t n, uint8_t *p, sysdisk_done_fn done);
