// SGX の libc の口（2026-10-24、docs/sgx_abi.md）。newlib の libc（文字列・数学など、OS に頼らないもの）はそのまま使い、
// OS に頼るものだけ API へ向ける: printf の仲間（ファームの書式化）・malloc の仲間（PSRAM の置き場に先頭適合）・exit・abort。
// ファイルの stdio（fopen など）は無い（API の read_file / ra_* を使う。Doom は自分の口で包む）
#include "sgx_api.h"
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

extern const sgx_api_t *sgx;

// ---- 書式化 ----
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
    return sgx->vsnprintf(buf, n, fmt, ap);
}
int snprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}
int vsprintf(char *buf, const char *fmt, va_list ap) {
    return vsnprintf(buf, 0x7FFFFFFF, fmt, ap);
}
int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vsprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}
int vprintf(const char *fmt, va_list ap) {
    char b[256];
    const int r = vsnprintf(b, sizeof b, fmt, ap);
    sgx->log(b, ((r < 0)
                     ? 0u
                     : (((unsigned)r < sizeof b) ? (unsigned)r
                                                 : ((unsigned)sizeof b - 1u))));
    return r;
}
int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}
int puts(const char *s) {
    sgx->log(s, (unsigned)strlen(s));
    sgx->log("\n", 1);
    return 1;
}
int putchar(int c) {
    const char ch = (char)c;
    sgx->log((&ch), 1);
    return c;
}

// ---- malloc（sgx_heap.c の 256KB 単位ヒープへ）----
#include "sgx_heap.h"

void *malloc(size_t n) {
    return sgx_heap_malloc(n);
}
void free(void *p) {
    sgx_heap_free(p);
}
void *calloc(size_t a, size_t b) {
    return sgx_heap_calloc(a, b);
}
void *realloc(void *p, size_t n) {
    return sgx_heap_realloc(p, n);
}
uint32_t sgx_heap_peak(void) {
    return sgx_heap_peak_bytes();
}

// ---- 終わり ----
void exit(int code) {
    sgx->exit(code);
    for (;;) {
    }
}
void _exit(int code) {
    sgx->exit(code);
    for (;;) {
    }
}
void abort(void) {
    sgx->log("abort\n", 6);
    sgx->exit(134);
    for (;;) {
    }
}
void __assert_func(const char *file, int line, const char *fn,
                   const char *expr) {
    printf("assertion failed: %s (%s:%d %s)\n", expr, file, line,
           (fn ? fn : ""));
    sgx->exit(134);
    for (;;) {
    }
}
// newlib の中身が頼む口（使わない）
void *_sbrk(ptrdiff_t n) {
    (void)n;
    errno = ENOMEM;
    return (void *)-1;
}
int _write(int fd, const char *p, int n) {
    (void)fd;
    sgx->log(p, (unsigned)n);
    return n;
}
int _read(int fd, char *p, int n) {
    (void)fd;
    (void)p;
    (void)n;
    return 0;
}
int _close(int fd) {
    (void)fd;
    return -1;
}
int _lseek(int fd, int o, int w) {
    (void)fd;
    (void)o;
    (void)w;
    return -1;
}
int _fstat(int fd, void *st) {
    (void)fd;
    (void)st;
    return -1;
}
int _isatty(int fd) {
    (void)fd;
    return 1;
}
int _getpid(void) {
    return 1;
}
int _kill(int pid, int sig) {
    (void)pid;
    (void)sig;
    return -1;
}

// 倍精度の計算の表（sgx_dmath.S が見る）。ファームが 1.1 以上で、表の数が SDK の並び以上なら使い、そうでなければ NULL（素のソフトウェアの計算）
enum {
#define SGX_DF(n) SGX_DF_N_##n,
#include "sgx_dfuncs.inc"
#undef SGX_DF
    SGX_DF_COUNT
};
const void *const *__sgx_dtab;
void sgx_libc_init(const sgx_api_t *api) {
    __sgx_dtab = 0;
    if (((((api->abi_major >= 2u) || (api->abi_minor >= 1u)) &&
          (api->size >=
           (offsetof(sgx_api_t, double_funcs) + sizeof api->double_funcs))) &&
         api->double_funcs)) {
        unsigned n = 0;
        const void *const *t = api->double_funcs((&n));
        if ((t && (n >= SGX_DF_COUNT)))
            __sgx_dtab = t;
    }
}

// newlib の再入用の確保の口（2026-10-31）: strdup・asprintf などは中で _malloc_r を呼ぶ。用意していないと NULL が返った（sgbasic の LOAD が失敗）
struct _reent;
void *_malloc_r(struct _reent *r, size_t n) {
    (void)r;
    return malloc(n);
}
void _free_r(struct _reent *r, void *p) {
    (void)r;
    free(p);
}
void *_realloc_r(struct _reent *r, void *p, size_t n) {
    (void)r;
    return realloc(p, n);
}
void *_calloc_r(struct _reent *r, size_t a, size_t b) {
    (void)r;
    return calloc(a, b);
}
