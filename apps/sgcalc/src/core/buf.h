/* SGCALC — growable byte buffer (host and SGX). */
#ifndef SGCALC_BUF_H
#define SGCALC_BUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char *p;
    size_t len;
    size_t cap;
} Buf;

void buf_init(Buf *b);
void buf_free(Buf *b);
void buf_clear(Buf *b);
bool buf_reserve(Buf *b, size_t extra);
bool buf_putc(Buf *b, char c);
bool buf_write(Buf *b, const void *p, size_t n);
bool buf_puts(Buf *b, const char *s);
bool buf_printf(Buf *b, const char *fmt, ...);
/* Detach the contents as a NUL-terminated malloc'ed block. */
char *buf_take(Buf *b);

#endif
