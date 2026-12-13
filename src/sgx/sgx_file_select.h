// SGX 共通ファイル選択ダイアログ（ABI 5.37、2026-12-06）。
#ifndef SGNANO_SGX_FILE_SELECT_H
#define SGNANO_SGX_FILE_SELECT_H

#include "sgx_api.h"
#include <stdint.h>

// 共通ファイル選択ダイアログを実行する。
// 戻り値: 1 = 選択確定, 0 = ESC 等で取り消し, 負 = -SGX_E*
int sgx_file_select_run(const sgx_api_t *api, const char *title,
                        const char *start_dir, const char *exts, uint32_t flags,
                        char *out_path, uint32_t out_size,
                        void *(*alloc_fn)(uint32_t bytes),
                        void (*free_fn)(void *ptr));

#endif
