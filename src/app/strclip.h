// 切れてよい snprintf（2026-11-28）。画面・ログ・窓に出す文で、長いパスや名前は受け場に収まらなければ切って詰める作り。
// snprintf のままだと GCC の -Wformat-truncation が「切れるかもしれない」と警告するので、わざと切っている呼び出しはこれを使う。
// 動きは snprintf と同じ（終端を付けて切る。戻り値は切らなかったときの長さ）。書式と引数の型の検査（format(printf)）は効く
#ifndef SGNANO_APP_STRCLIP_H
#define SGNANO_APP_STRCLIP_H

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

static inline __attribute__((format(printf, 3, 4))) int
snprintf_clip(char *b, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(b, n, fmt, ap);
    va_end(ap);
    return r;
}

#endif
