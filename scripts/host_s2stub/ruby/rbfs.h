// ホスト試験の代わり: ファイルの口（中身は試験の C が作る）
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef enum { RBFS_OK = 0, RBFS_ENOENT, RBFS_EIO } rbfs_err_t;
const char *rbfs_strerror(rbfs_err_t e);
rbfs_err_t rbfs_stat(const char *abs, bool *is_dir, uint32_t *size);
rbfs_err_t rbfs_read(const char *abs, uint8_t *buf, uint32_t size, uint32_t *got);
rbfs_err_t rbfs_write(const char *abs, const uint8_t *buf, uint32_t len);
void rbfs_finish(void);
