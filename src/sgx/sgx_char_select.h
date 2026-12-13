// SGX 共通の文字選択ダイアログ（ABI 5.41、2026-12-12）。
#ifndef SGNANO_SGX_CHAR_SELECT_H
#define SGNANO_SGX_CHAR_SELECT_H

#include "sgx_api.h"
#include <stdint.h>

// ファームの中の口（sgx.c が渡す）
typedef struct {
    void *(*alloc)(uint32_t bytes);
    void (*free)(void *p);
    // 第 16 面（GJ の字）を予備のフォントの cmap から並べる。
    // out が NULL なら数だけ
    uint32_t (*pup_list)(uint32_t *out, uint32_t max);
    // cp の異体字のセレクタを並べる（いまの FB のフォントの索引）。
    // vs が NULL なら数だけ
    unsigned (*ivs)(uint32_t cp, uint32_t *vs, unsigned max);
} sgx_cs_env_t;

// 戻り値: 書いた UTF-8 のバイト数（> 0）、0 = やめた、負 = -SGX_E*
int sgx_char_select_run(const sgx_api_t *api, const sgx_cs_env_t *env,
                        const char *title, uint32_t cp, uint32_t flags,
                        char *out, uint32_t out_size);

#endif
