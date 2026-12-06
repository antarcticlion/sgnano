// 表計算のマクロ（SGX ABI 5.10、2026-11-15）: 言語のバインディング（mruby / MicroPython / SG BASIC の Sheet）が呼ぶ口。
// 本体は sgx.c（macro_run）。マクロを走らせている間だけ効き、ほかのときは -SGX_EINVAL（sgx_macro_active が false）。
// 行・列は 0 始まり。セルの参照は "A1" / "$A$1"（sgx_macro_parse_ref）
#ifndef SGNANO_SGX_MACRO_H
#define SGNANO_SGX_MACRO_H

#include <stdbool.h>
#include <stdint.h>
#include "sgx_api.h"

bool sgx_macro_active(void);
int sgx_macro_parse_ref(const char *ref, int *row,
                        int *col); // 0 = 読めた、-SGX_EINVAL = 形が違う・範囲外
void sgx_macro_ref_name(int row, int col, char *out,
                        unsigned n); // (0, 0) -> "A1"
int sgx_macro_get(int row, int col, sgx_macro_value_t *out);
int sgx_macro_set_number(int row, int col, double v);
int sgx_macro_set_text(int row, int col,
                       const char *text); // 先頭 '=' でも文字のまま
int sgx_macro_set_formula(int row, int col, const char *formula);
int sgx_macro_set(int row, int col,
                  const char *s); // 先頭 '=' なら数式、空なら消す、ほかは文字
int sgx_macro_clear(int row, int col);
int sgx_macro_formula(int row, int col, char *out, uint32_t n);
int sgx_macro_bounds(int *r0, int *c0, int *r1,
                     int *c1); // 1 = 使っている、0 = 空
void sgx_macro_recalc(void);
const char *sgx_macro_name(void);
const char *sgx_macro_source(
    void); // SG BASIC の --macro が読むソース（走らせている間だけ）
const char *sgx_macro_strerror(int e); // -SGX_E* の短い説明

#endif
