#define _POSIX_C_SOURCE 200809L
// comrun.c をホストで試すための SGX API の代わり（2026-12-15、scripts/test_comrun.py）。
// ファイルはホストのパスをそのまま読み、標準入力・出力は本物の stdin/stdout を使う。
// cpu_guess は src/sgx/cpu_guess.c の判別ルーチンを ABI と同じ値へ直して返す。
#include "sgx_api.h"
#include "cpu_guess.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

static void h_term_write(const char *s, unsigned n) { fwrite(s, 1, n, stdout); }
static void h_term_write_err(const char *s, unsigned n) { fwrite(s, 1, n, stderr); }
static int h_stdin_read(void *buf, uint32_t max) {
    if (!buf || !max) return 0;
    return (int)fread(buf, 1, max, stdin);
}
static bool h_stdout_is_tty(void) { return isatty(1) != 0; }
static int h_stat(const char *path, sgx_stat_t *st) {
    struct stat sb;
    if (stat(path, &sb) != 0) return -1;
    memset(st, 0, sizeof *st);
    st->is_dir = S_ISDIR(sb.st_mode) ? true : false;
    st->size = (uint32_t)sb.st_size;
    return 0;
}
static int h_read_file(const char *path, void *dst, uint32_t max, uint32_t *got) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    const size_t n = fread(dst, 1, max, f);
    fclose(f);
    if (got) *got = (uint32_t)n;
    return 0;
}
// ファイルの書き込み・消す・名前の変更（comrun のゲストのファイル入出力の試し、2026-12-18）
static int h_write_file(const char *path, const void *src, uint32_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return SGX_EIO;
    const size_t n = fwrite(src, 1, len, f);
    fclose(f);
    return (n == len) ? 0 : SGX_EIO;
}
static int h_remove(const char *path) {
    return (remove(path) == 0) ? 0 : SGX_ENOENT;
}
static int h_rename(const char *from, const char *to) {
    return (rename(from, to) == 0) ? 0 : SGX_ENOENT;
}
static int h_key(bool wait) { (void)wait; return -1; }
static unsigned h_run_context(void) { return SGX_RUN_SHELL; }
static bool h_stop(void) { return false; }
static void h_yield(void) {}
static uint32_t h_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u +
                      (uint64_t)ts.tv_nsec / 1000000u);
}
// グラフィックブリッジの受け皿（320x200x8 のビットマップをホストにも持つ）
static uint8_t h_bm[320u * 200u];
static uint16_t h_pal[256];
static const char *h_set_mode(int mode) { (void)mode; return NULL; }
static uint8_t *h_bm_vram(void) { return h_bm; }
static void h_bm_palette(int i, uint16_t c) {
    if (i >= 0 && i < 256) h_pal[i] = c;
}
static uint16_t h_rgb(unsigned r, unsigned g, unsigned b) {
    return (uint16_t)((((r >> 3) & 31u) << 10) | (((g >> 3) & 31u) << 5) |
                      ((b >> 3) & 31u));
}
static void h_bm_flush(unsigned x, unsigned y, unsigned w, unsigned h) {
    (void)x; (void)y; (void)w; (void)h;
}
static int h_cpu_guess(const void *data, uint32_t len) {
    const int g = cpu_guess_binary((const uint8_t *)data, len);
    if (g == CPU_GUESS_X86) return SGX_CPU_X86;
    if (g == CPU_GUESS_6502) return SGX_CPU_6502;
    if (g == CPU_GUESS_Z80) return SGX_CPU_Z80;
    if (g == CPU_GUESS_68000) return SGX_CPU_68000;
    return SGX_CPU_UNKNOWN;
}
extern int sgx_main(const sgx_api_t *api, int argc, char **argv);
int main(int argc, char **argv) {
    static sgx_api_t api;
    api.abi_major = 5;
    api.abi_minor = 47;
    api.size = sizeof api;
    api.term_write = h_term_write;
    api.term_write_err = h_term_write_err;
    api.stdin_read = h_stdin_read;
    api.stdout_is_tty = h_stdout_is_tty;
    api.stat = h_stat;
    api.read_file = h_read_file;
    api.write_file = h_write_file;
    api.remove = h_remove;
    api.rename = h_rename;
    api.key = h_key;
    api.run_context = h_run_context;
    api.stop_requested = h_stop;
    api.yield = h_yield;
    api.ms = h_ms;
    api.set_mode = h_set_mode;
    api.bm_vram = h_bm_vram;
    api.bm_palette = h_bm_palette;
    api.rgb = h_rgb;
    api.bm_flush = h_bm_flush;
    api.cpu_guess = h_cpu_guess;
    return sgx_main(&api, argc, argv);
}
