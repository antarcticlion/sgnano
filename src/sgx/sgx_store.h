// SGX のブロックストア（ABI 4.0、2026-11-06）。口の決まりは sdk/sgx/include/sgx_api.h と docs/sgx_abi.md §5.16。
// sgx.c の a_store_* がパスを直してから呼ぶ。owner はプログラムの番号（終わるときにまとめて閉じる）
#ifndef SGNANO_SGX_STORE_H
#define SGNANO_SGX_STORE_H

#include <stdint.h>
#include "sgx_api.h"

void sgx_store_lock_init(
    void); // 起動のとき 1 回（rbfs_lock_init のあと。2026-11-07）
void sgx_store_reset(void); // セッションの始め
int sgx_store_open(int owner, const char *abs, const sgx_store_config_t *cfg);
int sgx_store_close(int id);
void *sgx_store_get(int id, uint32_t block);
int sgx_store_release(const void *p, int dirty);
int sgx_store_prefetch(int id, uint32_t block, uint32_t count);
int sgx_store_flush(int id);
int sgx_store_stats(int id, sgx_store_stats_t *out);
int sgx_store_error(int id);
void sgx_store_close_owner(
    int owner); // ふつうに終わった: 書き戻して閉じる（プログラムのタスクから）
void sgx_store_drop_owner(
    int owner); // 後片づけ: 書き戻さずに捨てる（-1 = 全部）

#endif
