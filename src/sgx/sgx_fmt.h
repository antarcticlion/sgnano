// SGX の vsnprintf（ABI の口）: 浮動小数点の変換を C のとおりに書く（2026-12-18、sgx_fmt.c）
#ifndef SGNANO_SGX_FMT_H
#define SGNANO_SGX_FMT_H
#include <stdarg.h>
#include <stddef.h>

int sgx_fmt_vsnprintf(char *buf, size_t n, const char *f, va_list ap);

#endif
