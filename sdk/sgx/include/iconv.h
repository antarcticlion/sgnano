// iconv.h — POSIX iconv（FreeBSD libc iconv / Citrus Project 由来、SGX SDK）
// 2026-12-18。実装は sdk/sgx/sgx_iconv.c、ライセンスは ICONV_LICENSES.txt。
// 対応: UTF-8 / ASCII / Shift_JIS / ISO-2022-JP / EUC-JP / UTF-16LE / UTF-16BE
#ifndef SGNANO_ICONV_H
#define SGNANO_ICONV_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct __tag_iconv_t;
typedef struct __tag_iconv_t *iconv_t;

iconv_t iconv_open(const char *tocode, const char *fromcode);
size_t iconv(iconv_t cd, char **inbuf, size_t *inbytesleft,
             char **outbuf, size_t *outbytesleft);
int iconv_close(iconv_t cd);

#ifdef __cplusplus
}
#endif

#endif
