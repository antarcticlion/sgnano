// SGX のオーバーレイ（ABI 4.1、2026-11-06）: ファームの側。中身は sdk/sgx/sgx_overlay.c（sgx_ovl_fw.c が取り込む）
#ifndef SGNANO_SGX_OVL_FW_H
#define SGNANO_SGX_OVL_FW_H

#include <stdint.h>
#include "sgx_overlay.h"

struct sgx_ovl_fw;
struct sgx_ovl_fw *sgx_ovl_fw_new(void); // PSRAM に取る
int sgx_ovl_fw_open(struct sgx_ovl_fw *f, const char *abs,
                    const void *host); // 前のパックとスロットは閉じる
int sgx_ovl_fw_add_slot(struct sgx_ovl_fw *f,
                        uint32_t bytes); // ファームが PSRAM から取る
int sgx_ovl_fw_add_slot_mem(struct sgx_ovl_fw *f, void *base, uint32_t bytes);
sgx_ovl_t *sgx_ovl_fw_core(struct sgx_ovl_fw *f); // 開いていなければ NULL
void sgx_ovl_fw_close(struct sgx_ovl_fw *f);
void sgx_ovl_fw_free(struct sgx_ovl_fw *f);

#endif
