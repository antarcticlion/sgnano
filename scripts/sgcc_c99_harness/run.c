// QEMU mps2-an505 で sgcc の .sgx を走らせる最小のローダー（調査用）
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include "sgx_api.h"

extern uint32_t __bss_start, __bss_end, __stack_top;
extern const uint8_t sgx_bin[];
void reset_handler(void);
static void hard_fault(void);
extern uint8_t img[];
__attribute__((section(".vectors"), used)) static void (*const vectors[16])(void) = {
    (void (*)(void))&__stack_top, reset_handler, hard_fault, hard_fault, hard_fault, hard_fault, hard_fault, hard_fault,
};
static int semi(int op, void *arg) {
    register int r0 __asm("r0") = op; register void *r1 __asm("r1") = arg;
    __asm volatile ("bkpt 0xab" : "+r"(r0) : "r"(r1) : "memory");
    return r0;
}
static char ob[8192]; static unsigned on;
static void oflush(void) { ob[on] = 0; if (on) semi(0x04, ob); on = 0; }
static void oput(const char *s, unsigned n) { for (unsigned i = 0; i < n; i++) { if (on >= sizeof ob - 2) oflush(); if (s[i]) ob[on++] = s[i]; } }
__attribute__((noreturn)) static void qexit(int code) {
    char t[32]; int n = snprintf(t, sizeof t, "\n@@EXIT %d\n", code); oput(t, (unsigned)n); oflush();
    uint32_t a[2] = { 0x20026u, (uint32_t)code }; semi(0x20, a); for (;;) {}
}
void hf_c(uint32_t *sp) { char t[160]; int n = snprintf(t, sizeof t, "\n@@HARDFAULT pc=%08lx lr=%08lx cfsr=%08lx bfar=%08lx img=%08lx\n", (unsigned long)sp[6], (unsigned long)sp[5], (unsigned long)*(volatile uint32_t*)0xE000ED28u, (unsigned long)*(volatile uint32_t*)0xE000ED38u, (unsigned long)(uint32_t)img); oput(t,(unsigned)n); qexit(99); }
__attribute__((naked)) static void hard_fault(void) { __asm volatile("tst lr,#4\n ite eq\n mrseq r0,msp\n mrsne r0,psp\n b hf_c"); }
static void a_exit(int c) { qexit(c); }
static void a_term_write(const char *s, unsigned n) { oput(s, n); }
// newlib の printf は長さの z・t・j を知らず、実機（pico_printf）では正しいものが試しだけ
// 違って見えた（2026-12-19）。M33 で同じ幅の l・ll に読み替える
static int a_vsnprintf(char *b, size_t n, const char *f, va_list ap) {
    char g[1024]; size_t k = 0;
    for (; *f && k < sizeof g - 3; f++) {
        g[k++] = *f;
        if (*f != '%') continue;
        while (f[1] && strchr("-+ #0123456789.*", f[1]) && k < sizeof g - 3) g[k++] = *++f;
        if (f[1] == 'z' || f[1] == 't') { g[k++] = 'l'; f++; }
        else if (f[1] == 'j') { g[k++] = 'l'; g[k++] = 'l'; f++; }
        else if (f[1] == '%') g[k++] = *++f;
    }
    g[k] = 0;
    return vsnprintf(b, n, g, ap);
}
static uint32_t a_ms(void) { static uint32_t t; return t++; }
// グラフィックブリッジ（gfX M33・c99 の試し用）: モード 7 の 320x200x8 を模す
static unsigned char gfx_bm[320 * 200];
static uint16_t gfx_pal[256];
static const char *a_set_mode(int mode) { return ((mode & 7) == 7) ? NULL : "unsupported"; }
static uint8_t *a_bm_vram(void) { return gfx_bm; }
static void a_bm_palette(int i, uint16_t color) { if (i >= 0 && i < 256) gfx_pal[i] = color; }
static uint16_t a_rgb(unsigned r, unsigned g, unsigned b) {
    return (uint16_t)(((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
}
static void a_bm_flush(unsigned x, unsigned y, unsigned w, unsigned h) { (void)x; (void)y; (void)w; (void)h; }
static void a_yield(void) { }
static int a_key(bool wait) { (void)wait; return 32; }
static void *a_palloc(uint32_t b, uint32_t al) { return memalign(al < 8 ? 8 : al, b ? b : 1); }
static void a_pfree(void *p) { free(p); }
// 試験用の小さなメモリ内ファイル置き場（c-testsuite 00187 のファイル I/O 用）
#define VFS_MAX_FILES 8
#define VFS_MAX_SIZE 16384
static struct {
    int used;
    char path[64];
    uint32_t len;
    unsigned char data[VFS_MAX_SIZE];
} vfs[VFS_MAX_FILES];
static int vfs_find(const char *path) {
    for (int i = 0; i < VFS_MAX_FILES; i++)
        if (vfs[i].used && strcmp(vfs[i].path, path) == 0) return i;
    return -1;
}
static int a_read_file(const char *path, void *dst, uint32_t max, uint32_t *got) {
    int i = vfs_find(path);
    if (i < 0) return SGX_ENOENT;
    uint32_t n = vfs[i].len < max ? vfs[i].len : max;
    memcpy(dst, vfs[i].data, n);
    if (got) *got = n;
    return (vfs[i].len > max) ? SGX_EIO : 0; // 実機と同じく、入りきらなければ誤り（2026-12-19）
}
static int a_write_file(const char *path, const void *src, uint32_t len) {
    if (len > VFS_MAX_SIZE) return -1;
    int i = vfs_find(path);
    if (i < 0) {
        for (i = 0; i < VFS_MAX_FILES; i++) if (!vfs[i].used) break;
        if (i >= VFS_MAX_FILES) return -1;
        vfs[i].used = 1;
        strncpy(vfs[i].path, path, sizeof(vfs[i].path) - 1);
        vfs[i].path[sizeof(vfs[i].path) - 1] = 0;
    }
    memcpy(vfs[i].data, src, len);
    vfs[i].len = len;
    return 0;
}
static int a_remove(const char *path) {
    int i = vfs_find(path);
    if (i < 0) return -1;
    vfs[i].used = 0;
    return 0;
}
static int a_rename(const char *from, const char *to) {
    int i = vfs_find(from);
    if (i < 0) return -1;
    int j = vfs_find(to);
    if (j >= 0) vfs[j].used = 0;
    strncpy(vfs[i].path, to, sizeof(vfs[i].path) - 1);
    vfs[i].path[sizeof(vfs[i].path) - 1] = 0;
    return 0;
}
#define SGX_DF(n) extern void n(void);
#include "sgx_dfuncs.inc"
#undef SGX_DF
#define SGX_DF(n) (const void *)n,
static const void *const dtab[] = {
#include "sgx_dfuncs.inc"
};
static const void *const *a_dfuncs(unsigned *c) { *c = sizeof dtab / sizeof dtab[0]; return dtab; }
static sgx_api_t api;
uint8_t img[2u << 20] __attribute__((aligned(16)));
void reset_handler(void) {
    for (uint32_t *p = &__bss_start; p < &__bss_end; p++) *p = 0;
    *(volatile uint32_t *)0xE000ED88u |= 0xFu << 20;
    __asm volatile ("dsb\n isb");
    const sgx_header_t *h = (const sgx_header_t *)sgx_bin;
    memcpy(img, sgx_bin, h->image_size);
    memset(img + h->image_size, 0, h->bss_size);
    const uint32_t *rel = (const uint32_t *)(sgx_bin + h->image_size);
    for (uint32_t i = 0; i < h->reloc_count; i++) { uint32_t *w = (uint32_t *)(img + rel[i]); *w += (uint32_t)img - h->link_base; }
    api.exit = a_exit; api.term_write = a_term_write; api.vsnprintf = a_vsnprintf; api.ms = a_ms;
    api.set_mode = a_set_mode; api.rgb = a_rgb; api.bm_vram = a_bm_vram;
    api.bm_palette = a_bm_palette; api.bm_flush = a_bm_flush;
    api.key = a_key; api.yield = a_yield;
    api.psram_alloc = a_palloc; api.psram_free = a_pfree; api.double_funcs = a_dfuncs;
    api.read_file = a_read_file; api.write_file = a_write_file; api.remove = a_remove; api.rename = a_rename;
    static char *argv[] = { "prog", 0 };
    sgx_entry_t e = (sgx_entry_t)(img + (h->entry - h->link_base));
    __asm volatile ("dsb\n isb");
    qexit(e(&api, 1, argv));
}
