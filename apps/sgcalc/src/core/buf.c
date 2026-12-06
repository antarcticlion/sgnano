/* SGCALC — growable byte buffer. */
#include "buf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void buf_init(Buf *b) {
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(Buf *b) {
    free(b->p);
    buf_init(b);
}

void buf_clear(Buf *b) {
    b->len = 0;
    if (b->p)
        b->p[0] = 0;
}

bool buf_reserve(Buf *b, size_t extra) {
    if ((extra > ((SIZE_MAX - b->len) - 1u)))
        return false;
    const size_t need = (((b->len + extra) + 1u));
    if ((need <= b->cap))
        return true;
    size_t cap = ((b->cap ? b->cap : 256u));
    while ((cap < need)) {
        if ((cap > (SIZE_MAX / 2u))) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    char *p = (char *)realloc(b->p, cap);
    if ((!p))
        return false;
    b->p = p;
    b->cap = cap;
    if ((b->len == 0))
        b->p[0] = 0;
    return true;
}

bool buf_putc(Buf *b, char c) {
    if ((!buf_reserve(b, 1u)))
        return false;
    b->p[(b->len++)] = c;
    b->p[b->len] = 0;
    return true;
}

bool buf_write(Buf *b, const void *p, size_t n) {
    if ((!n))
        return true;
    if ((!buf_reserve(b, n)))
        return false;
    memcpy((b->p + b->len), p, n);
    b->len += n;
    b->p[b->len] = 0;
    return true;
}

bool buf_puts(Buf *b, const char *s) {
    return ((s ? buf_write(b, s, strlen(s)) : true));
}

bool buf_printf(Buf *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if ((n < 0))
        return false;
    if (((size_t)n < sizeof tmp))
        return buf_write(b, tmp, (size_t)n);
    if ((!buf_reserve(b, (size_t)n)))
        return false;
    va_start(ap, fmt);
    n = vsnprintf((b->p + b->len), (b->cap - b->len), fmt, ap);
    va_end(ap);
    if ((n < 0))
        return false;
    size_t wrote = (size_t)n;
    if ((wrote >= (b->cap - b->len)))
        wrote = (((b->cap - b->len) - 1u));
    b->len += wrote;
    b->p[b->len] = 0;
    return true;
}

char *buf_take(Buf *b) {
    char *p = b->p;
    b->p = NULL;
    b->len = ((b->cap = 0));
    return p;
}
