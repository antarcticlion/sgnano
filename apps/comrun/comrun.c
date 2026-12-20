// comrun.c — 拡張子 .com のプログラムを CPU エミュレーションで動かすハーネス（2026-12-15）
//
//   S:/bin/comrun.sgx [--cpu=auto|x86|6502|z80] file.com [args...]
//
// ファイルの中身を SGX ABI 5.46 の cpu_guess で判別し、x86 なら 16 ビット DOS の
// .COM、6502 なら CP/M-65 の再配置可能 .COM、z80 なら CP/M-80 の .COM として
// 読み込んで実行する。
// 入出力は term_write / term_write_err / stdin_read を通すので、シェルから
// パイプ・リダイレクト・バックグラウンドのタスクとして走らせると他のタスクに繋がる。
#include "sgx_api.h"
#include "m68krun.h"
#include "gfxbridge.h"
#include "cpu6502.h"
#include "cpu386.h"
#include "cpu_z80.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COM_MAX_SIZE 65536u
#define COMRUN_FILE_MAX 0x00100000u // 68000 の OS 形式も読む（1MB）

// ---- 状態 ----
static const sgx_api_t *A;
static uint8_t g_file[COMRUN_FILE_MAX];
static uint8_t g_mem[COM_MAX_SIZE];
static uint8_t g_low[4096];
static uint8_t g_stub[4096];

#include "comfile.inc"
static uint16_t g_cpm65_dma = 0x0080u; // CP/M-65 の DMA（読み込みでコマンド行の受け場にする）
static uint16_t g_z80_dma = 0x0080u;   // CP/M-80 の DMA

// CP/M のファイルの呼び出し（15〜36・40）を 64KB のゲストのメモリの FCB と DMA で
static bool cpm_is_file_func(uint8_t f) {
    return (f >= 15u && f <= 23u && f != 17u && f != 18u) ||
           (f >= 33u && f <= 36u) || f == 40u;
}
static uint8_t cpm_file_mem(uint8_t func, uint16_t fcb_at, uint16_t dma_at) {
    if (fcb_at > 0x10000u - 36u || dma_at > 0x10000u - 128u) return 0xFFu;
    return cpm_file_call(func, g_mem + fcb_at, g_mem + dma_at);
}

// ---- 画面・エラー出力 ----
#define OUT_CAP 512u
static char g_out[OUT_CAP];
static unsigned g_out_len;

static void out_flush(void) {
    if (g_out_len == 0u) return;
    if (A && A->term_write) A->term_write(g_out, g_out_len);
    g_out_len = 0u;
}
static void out_bytes(const char *s, unsigned n) {
    while (n > 0u) {
        unsigned k = (unsigned)OUT_CAP - g_out_len;
        if (k > n) k = n;
        memcpy(g_out + g_out_len, s, k);
        g_out_len += k;
        s += k;
        n -= k;
        if (g_out_len == OUT_CAP) out_flush();
    }
}
static void out_ch(int ch) {
    const char c = (char)ch;
    out_bytes(&c, 1u);
    if (ch == '\n') out_flush();
}
static void err_bytes(const char *s, unsigned n) {
    out_flush();
    if (A && A->term_write_err) A->term_write_err(s, n);
    else if (A && A->term_write) A->term_write(s, n);
}
static void err_str(const char *s) {
    if (s) err_bytes(s, (unsigned)strlen(s));
}
static void err_fmt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void err_fmt(const char *fmt, ...) {
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    const unsigned len = (unsigned)((n < (int)sizeof b) ? n : ((int)sizeof b - 1));
    err_bytes(b, len);
}

// ---- 標準入力（パイプ・リダイレクト・端末のキー）----
#define IN_RING 256u
static uint8_t g_in_data[IN_RING];
static uint8_t g_in_pipe_flag[IN_RING];
static unsigned g_in_head, g_in_tail;
static bool g_in_eof;
static bool g_stopped;

static bool in_has_data(void) { return g_in_head != g_in_tail; }
static void in_put(uint8_t b, bool from_pipe) {
    const unsigned next = (g_in_tail + 1u) % IN_RING;
    if (next == g_in_head) return;
    g_in_data[g_in_tail] = b;
    g_in_pipe_flag[g_in_tail] = from_pipe ? 1u : 0u;
    g_in_tail = next;
}
static uint8_t in_get_buffered(bool *from_pipe) {
    const uint8_t b = g_in_data[g_in_head];
    if (from_pipe) *from_pipe = g_in_pipe_flag[g_in_head] != 0u;
    g_in_head = (g_in_head + 1u) % IN_RING;
    return b;
}
static int in_fill(void) {
    if (g_in_eof) return -1;
    if (A && A->stdin_read) {
        uint8_t tmp[64];
        const int r = A->stdin_read(tmp, sizeof tmp);
        if (r > 0) {
            for (int i = 0; i < r; i++) in_put(tmp[i], true);
            return 1;
        }
        if (r == 0) {
            g_in_eof = true;
            return -1;
        }
        // -1: パイプ・リダイレクトの入力は繋がっていない
    }
    const unsigned ctx = (A && A->run_context) ? A->run_context() : SGX_RUN_SHELL;
    if (ctx == SGX_RUN_PIPE || ctx == SGX_RUN_CHILD) {
        g_in_eof = true;
        return -1;
    }
    // 端末・ファイラーからは SGX のキー入力を使う
    for (;;) {
        if ((A && A->stop_requested && A->stop_requested())) {
            g_stopped = true;
            return -2;
        }
        int k = A ? A->key(true) : -1;
        if (k < 0) {
            if (A && A->yield) A->yield();
            continue;
        }
        k &= ~SGX_KEY_UART;
        if (k == SGX_KEY_ENTER) k = 13;
        else if (k == SGX_KEY_BS) k = 8;
        else if (k == SGX_KEY_ESC) k = 27;
        else if (k == SGX_KEY_TAB) k = 9;
        else if (k == SGX_KEY_DEL) k = 127;
        if (k >= 0 && k <= 255) {
            in_put((uint8_t)k, false);
            return 1;
        }
    }
}
// 戻り値: 0..255 = 1 バイト、-1 = EOF、-2 = 止められた
static int in_get(bool *from_pipe) {
    out_flush();
    if (!in_has_data()) {
        const int r = in_fill();
        if (r < 0) return r;
    }
    return (int)in_get_buffered(from_pipe);
}
// 入力があるか（端末のキーは 1 つ先読みして持っておく）
static bool in_status(void) {
    if (in_has_data()) return true;
    if (g_in_eof) return false;
    if (A && A->stdin_read) {
        // パイプ・リダイレクトには「読まずに空かどうか」を聞く口が無いので、
        // 端末のときだけキーを見る。パイプは読み出しで待つ。
        const unsigned ctx = A->run_context ? A->run_context() : SGX_RUN_SHELL;
        if (ctx == SGX_RUN_PIPE || ctx == SGX_RUN_CHILD) return false;
    }
    if (A && A->key) {
        for (;;) {
            int k = A->key(false);
            if (k < 0) return false;
            k &= ~SGX_KEY_UART;
            if (k == SGX_KEY_ENTER) k = 13;
            else if (k == SGX_KEY_BS) k = 8;
            else if (k == SGX_KEY_ESC) k = 27;
            else if (k == SGX_KEY_TAB) k = 9;
            else if (k == SGX_KEY_DEL) k = 127;
            if (k >= 0 && k <= 255) {
                in_put((uint8_t)k, false);
                return true;
            }
        }
    }
    return false;
}

// ---- グラフィックブリッジ（2026-12-16、sgnano 専用）----
// sgcc の各 CPU 向け gfx_* 組み込みが、未使用の DOS 機能 / BDOS 機能 / TRAP #15 で
// 呼んでくる描画操作を、SGX API のモード 7（320x200x8 ビットマップ）へ転送する。
#define GFX_W 320u
#define GFX_H 200u
static uint8_t *g_gfx_bm;
static uint32_t g_gfx_ms_snap;
static uint32_t g_gfx_sum_snap;

static void gfx_pixel_set(int32_t x, int32_t y, uint32_t c) {
    if (!g_gfx_bm || x < 0 || y < 0 || x >= (int32_t)GFX_W ||
        y >= (int32_t)GFX_H)
        return;
    g_gfx_bm[(unsigned)y * GFX_W + (unsigned)x] = (uint8_t)c;
}
static void gfx_fill_rect_set(int32_t x, int32_t y, int32_t w, int32_t h,
                              uint32_t c) {
    if (!g_gfx_bm || w <= 0 || h <= 0) return;
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = x + w;
    int32_t y1 = y + h;
    if (x1 > (int32_t)GFX_W) x1 = (int32_t)GFX_W;
    if (y1 > (int32_t)GFX_H) y1 = (int32_t)GFX_H;
    if (x0 >= x1 || y0 >= y1) return;
    for (int32_t yy = y0; yy < y1; yy++)
        memset(g_gfx_bm + (unsigned)yy * GFX_W + (unsigned)x0, (int)(c & 0xFFu),
               (size_t)(x1 - x0));
}
static void gfx_line_set(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                         uint32_t c) {
    if (!g_gfx_bm) return;
    // 16 ビット CPU で負の座標を符号なしで受け取った場合も含め、極端な値は捨てる
    if (x0 < -2048 || x0 > 2048 || x1 < -2048 || x1 > 2048 ||
        y0 < -2048 || y0 > 2048 || y1 < -2048 || y1 > 2048)
        return;
    const int32_t dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    const int32_t sx = x0 < x1 ? 1 : -1;
    const int32_t dy = y1 >= y0 ? y0 - y1 : y1 - y0;
    const int32_t sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    for (;;) {
        gfx_pixel_set(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        const int32_t e2 = err * 2;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}
static uint32_t gfx_bridge_call(unsigned op, const uint32_t *a) {
    switch (op) {
    case COMRUN_GFX_OPEN: {
        if (!A || !A->set_mode || !A->bm_vram) return 0xFFFFFFFFu;
        const char *why =
            A->set_mode((unsigned)(SGX_MODE_TEXT_BM8 | SGX_MODE_NO_TEXT));
        if (why) return 0xFFFFFFFFu;
        g_gfx_bm = A->bm_vram();
        if (!g_gfx_bm) return 0xFFFFFFFFu;
        memset(g_gfx_bm, 0, GFX_W * GFX_H);
        if (A->bm_palette && A->rgb) {
            for (unsigned i = 0u; i < 256u; i++) {
                const unsigned r = ((i >> 5) & 7u) * 255u / 7u;
                const unsigned g = ((i >> 2) & 7u) * 255u / 7u;
                const unsigned b = (i & 3u) * 255u / 3u;
                A->bm_palette((int)i, A->rgb(r, g, b));
            }
        }
        return 0u;
    }
    case COMRUN_GFX_CLEAR:
        if (g_gfx_bm) memset(g_gfx_bm, (int)(a[0] & 0xFFu), GFX_W * GFX_H);
        return 0u;
    case COMRUN_GFX_PIXEL:
        gfx_pixel_set((int32_t)a[0], (int32_t)a[1], a[2]);
        return 0u;
    case COMRUN_GFX_LINE:
        gfx_line_set((int32_t)a[0], (int32_t)a[1], (int32_t)a[2],
                     (int32_t)a[3], a[4]);
        return 0u;
    case COMRUN_GFX_FILL_RECT:
        gfx_fill_rect_set((int32_t)a[0], (int32_t)a[1], (int32_t)a[2],
                          (int32_t)a[3], a[4]);
        return 0u;
    case COMRUN_GFX_PALETTE:
        if (A && A->bm_palette && A->rgb && a[0] < 256u)
            A->bm_palette((int)a[0], A->rgb(a[1] & 255u, a[2] & 255u,
                                           a[3] & 255u));
        return 0u;
    case COMRUN_GFX_PRESENT:
        if (g_gfx_bm && A && A->bm_flush)
            A->bm_flush(0u, 0u, GFX_W, GFX_H);
        return 0u;
    case COMRUN_GFX_MS_LO:
        g_gfx_ms_snap = (A && A->ms) ? A->ms() : 0u;
        return g_gfx_ms_snap & 0xFFFFu;
    case COMRUN_GFX_MS_HI:
        return (g_gfx_ms_snap >> 16) & 0xFFFFu;
    case COMRUN_GFX_KEY: {
        bool pipe = false;
        const int ch = in_get(&pipe);
        if (ch == -2) {
            g_stopped = true;
            return 0xFFFFFFFFu;
        }
        if (ch < 0) return 0xFFFFFFFFu;
        return (uint32_t)ch;
    }
    case COMRUN_GFX_SUM_LO: {
        uint32_t h = 2166136261u;
        if (g_gfx_bm) {
            for (unsigned i = 0u; i < GFX_W * GFX_H; i++) {
                h ^= g_gfx_bm[i];
                h *= 16777619u;
            }
        }
        g_gfx_sum_snap = h;
        return h & 0xFFFFu;
    }
    case COMRUN_GFX_SUM_HI:
        return (g_gfx_sum_snap >> 16) & 0xFFFFu;
    default:
        return 0u;
    }
}

// ---- 共通の小さな道具 ----
static uint8_t up_ascii(uint8_t c) {
    if (c >= 'a' && c <= 'z') return (uint8_t)(c - 'a' + 'A');
    return c;
}
static bool make_fcb(uint8_t *dst, const char *arg, unsigned offset) {
    for (unsigned i = 0; i < 16u; i++) dst[offset + i] = 0u;
    if (!arg || !*arg) return false;
    const char *p = arg;
    uint8_t drive = 0u;
    if (p[0] && p[1] == ':') {
        uint8_t c = up_ascii((uint8_t)p[0]);
        if (c >= 'A' && c <= 'Z') drive = (uint8_t)(c - 'A' + 1u);
        p += 2;
    }
    dst[offset + 0u] = drive;
    unsigned k = 0u;
    while (*p && *p != '.' && *p != '/' && *p != '\\' && k < 8u) {
        const uint8_t c = up_ascii((uint8_t)*p++);
        if (c >= 32u && c < 127u) dst[offset + 1u + (k++)] = c;
    }
    while (k < 8u) dst[offset + 1u + (k++)] = ' ';
    if (*p == '.') p++;
    k = 0u;
    while (*p && *p != '/' && *p != '\\' && k < 3u) {
        const uint8_t c = up_ascii((uint8_t)*p++);
        if (c >= 32u && c < 127u) dst[offset + 9u + (k++)] = c;
    }
    while (k < 3u) dst[offset + 9u + (k++)] = ' ';
    return true;
}
static void read_line_echo(bool *from_pipe, bool echo, uint8_t *buf, unsigned max,
                           unsigned *out_n) {
    unsigned n = 0u;
    for (;;) {
        bool pipe = false;
        const int ch = in_get(&pipe);
        if (ch == -2) break;
        if (ch < 0) break;
        if (ch == '\r' || ch == '\n') {
            if (echo && !pipe) {
                out_ch('\r');
                out_ch('\n');
            }
            break;
        }
        if (ch == 8 || ch == 127) {
            if (n > 0u) {
                n--;
                if (echo && !pipe) {
                    out_ch(8);
                    out_ch(' ');
                    out_ch(8);
                }
            }
            continue;
        }
        if (ch >= 32 && n < max) {
            buf[n++] = (uint8_t)ch;
            if (echo && !pipe) out_ch(ch);
        }
        if (from_pipe) *from_pipe = pipe;
    }
    *out_n = n;
}

// ============================================================
// 6502（CP/M-65 の再配置可能 .COM）
// ============================================================
#define CPM_BASE 0x0200u
#define CPM_BDOS 0xFF00u
#define CPM_EXIT 0xFF02u

static uint8_t m6502_rd_cb(void *ctx, uint16_t addr) {
    (void)ctx;
    return g_mem[addr];
}
static void m6502_wr_cb(void *ctx, uint16_t addr, uint8_t v) {
    (void)ctx;
    g_mem[addr] = v;
}

static bool cpm65_apply_reloc(const uint8_t *file, uint32_t len, uint32_t *pos,
                              uint8_t addend) {
    uint32_t off = 0u;
    bool done = false;
    while (!done) {
        if (*pos >= len) return false;
        const uint8_t b = file[(*pos)++];
        for (int half = 0; half < 2; half++) {
            const uint8_t nib = (half == 0) ? (uint8_t)(b >> 4) : (uint8_t)(b & 15u);
            if (nib == 0x0Fu) {
                done = true;
                break;
            }
            off += nib;
            if (nib != 0x0Eu) {
                if (off >= len) return false;
                const uint32_t a = CPM_BASE + off;
                if (a >= 0x10000u) return false;
                g_mem[a] = (uint8_t)(g_mem[a] + addend);
            }
        }
    }
    return true;
}

static bool cpm65_load(const uint8_t *file, uint32_t len, int argc, char **argv,
                       const char **why) {
    if (len < 8u || len > (uint32_t)(CPM_BDOS - CPM_BASE)) {
        *why = "not a CP/M-65 .COM (size)";
        return false;
    }
    if (file[4] != 0x4Cu) {
        *why = "not a CP/M-65 .COM (header)";
        return false;
    }
    const uint32_t pages = file[1];
    if (pages == 0u || (uint32_t)CPM_BASE + pages * 256u > CPM_BDOS) {
        *why = "CP/M-65 TPA size is out of range";
        return false;
    }
    const uint32_t rel = (uint32_t)file[2] | ((uint32_t)file[3] << 8);
    if (rel < 8u || rel >= len) {
        *why = "CP/M-65 relocation table is out of range";
        return false;
    }
    memset(g_mem, 0, sizeof g_mem);
    memcpy(g_mem + CPM_BASE, file, len);
    uint32_t pos = rel;
    if (!cpm65_apply_reloc(file, len, &pos, 0u) ||
        !cpm65_apply_reloc(file, len, &pos, (uint8_t)(CPM_BASE >> 8))) {
        *why = "bad CP/M-65 relocation table";
        return false;
    }
    // pblock（FCB 2 つとコマンド行）を再配置表の所へ置く
    const uint32_t pblock = CPM_BASE + rel;
    g_cpm65_dma = (uint16_t)(pblock + 37u); // 既定の DMA はコマンド行の受け場（CP/M 2.2 の 0080h と同じ役）
    if (pblock + 165u > CPM_BDOS) {
        *why = "CP/M-65 pblock is out of range";
        return false;
    }
    memset(g_mem + pblock, 0, 165u);
    if (argc > 0 && argv[0]) make_fcb(g_mem, argv[0], pblock);
    if (argc > 1 && argv[1]) make_fcb(g_mem, argv[1], pblock + 16u);
    uint8_t *cmd = g_mem + pblock + 38u;
    unsigned clen = 0u;
    for (int i = 0; i < argc; i++) {
        if (!argv[i]) continue;
        if (i > 0 && clen < 125u) cmd[clen++] = ' ';
        for (const char *p = argv[i]; *p && clen < 125u; p++) {
            cmd[clen++] = up_ascii((uint8_t)*p);
        }
    }
    g_mem[pblock + 37u] = (uint8_t)clen;
    if (clen < 127u) cmd[clen] = 0xE5u;
    // BDOS の入口（header+4 の JMP）と、終わりの番地
    g_mem[CPM_BASE + 4u] = 0x4Cu;
    g_mem[CPM_BASE + 5u] = (uint8_t)(CPM_BDOS & 0xFFu);
    g_mem[CPM_BASE + 6u] = (uint8_t)(CPM_BDOS >> 8);
    g_mem[CPM_EXIT] = 0x02u; // KIL（入口の RTS が来たら止まる）
    g_mem[0x01FEu] = (uint8_t)((CPM_EXIT - 1u) & 0xFFu);
    g_mem[0x01FFu] = (uint8_t)((CPM_EXIT - 1u) >> 8);
    return true;
}

static void cpm65_bdos_readline(uint16_t param) {
    uint8_t *b = g_mem;
    const unsigned max = b[param];
    uint8_t line[256];
    unsigned n = 0u;
    read_line_echo(NULL, true, line, (max > 0u) ? max : 0u, &n);
    if (param + 1u < 0x10000u) b[param + 1u] = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) {
        const unsigned a = (param + 2u + i) & 0xFFFFu;
        b[a] = line[i];
    }
}

static void cpm65_bdos(cpu6502_t *cpu, uint8_t func, bool *exited,
                       int *exit_code) {
    const uint8_t *m = g_mem;
    const uint16_t param = (uint16_t)cpu->a | ((uint16_t)cpu->x << 8);
    cpu->p &= (uint8_t)(~P_C);
    if (func >= 0x60u && func <= 0x6Cu) {
        uint32_t args[5] = {0u, 0u, 0u, 0u, 0u};
        for (unsigned i = 0u; i < 5u; i++) {
            const uint16_t at = (uint16_t)(param + i * 2u);
            args[i] = (uint32_t)m[at] | ((uint32_t)m[(uint16_t)(at + 1u)] << 8);
        }
        const uint32_t res = gfx_bridge_call((unsigned)(func - 0x60u), args);
        cpu->a = (uint8_t)(res & 0xFFu);
        cpu->x = (uint8_t)((res >> 8) & 0xFFu);
        return;
    }
    if (cpm_is_file_func(func)) {
        // CP/M-65 は A に結果、誤りはキャリー（0 以外の結果で立てる）
        cpu->a = cpm_file_mem(func, param, g_cpm65_dma);
        if (cpu->a != 0u) cpu->p |= P_C;
        return;
    }
    switch (func) {
    case 0:
        *exited = true;
        *exit_code = 0;
        break;
    case 1: {
        bool pipe = false;
        int ch = in_get(&pipe);
        if (ch == -2) {
            *exited = true;
            *exit_code = 130;
            break;
        }
        const bool eof = (ch < 0);
        if (eof) ch = 0x1A;
        if (!eof && !pipe && ch >= 32) out_ch(ch);
        cpu->a = (uint8_t)ch;
        break;
    }
    case 2:
        out_ch(cpu->a);
        break;
    case 6: {
        if (cpu->x == 0xFFu) {
            if (in_status()) {
                bool pipe = false;
                int ch = in_get(&pipe);
                cpu->a = (ch >= 0) ? (uint8_t)ch : 0u;
            } else {
                cpu->a = 0u;
            }
        } else if (cpu->x == 0xFDu) {
            bool pipe = false;
            int ch = in_get(&pipe);
            if (ch == -1) ch = 0x1A;
            if (ch == -2) {
                *exited = true;
                *exit_code = 130;
                break;
            }
            cpu->a = (uint8_t)ch;
        } else {
            out_ch(cpu->a);
        }
        break;
    }
    case 9: {
        uint16_t p = param;
        for (unsigned i = 0; i < 65536u; i++) {
            const uint8_t ch = m[p];
            if (ch == 0u || ch == '$') break;
            out_ch(ch);
            p++;
        }
        break;
    }
    case 10:
        cpm65_bdos_readline(param);
        break;
    case 11:
        cpu->a = in_status() ? 0xFFu : 0x00u;
        break;
    case 12:
        cpu->a = 0x22u; // CP/M 2.2 互換
        cpu->x = 0xF0u; // 6502
        break;
    case 26:
        g_cpm65_dma = param;
        cpu->a = 0u;
        break;
    case 13:
    case 14:
    case 32:
    case 37:
        cpu->a = 0u;
        break;
    case 25:
        cpu->a = 0u; // A:
        break;
    case 38:
        cpu->a = 0u;
        cpu->x = 0u;
        break;
    default:
        cpu->a = 0u;
        break;
    }
}

static int run_cpm65(const uint8_t *file, uint32_t len, int argc, char **argv) {
    const char *why = NULL;
    if (!cpm65_load(file, len, argc, argv, &why)) {
        err_fmt("comrun: %s\n", why ? why : "bad CP/M-65 image");
        return 2;
    }
    static cpu6502_t cpu;
    cpu6502_init(&cpu, m6502_rd_cb, m6502_wr_cb, NULL);
    cpu.is_65c02 = true; // 6502 と 65C02 の .COM を同じ器で動かす（公式 NMOS 命令はそのまま）
    for (unsigned i = 0; i < 256u; i++) {
        cpu.rd_page[i] = g_mem + i * 256u;
        cpu.wr_page[i] = g_mem + i * 256u;
    }
    cpu6502_reset(&cpu);
    cpu.sp = 0xFD;
    cpu.p = (uint8_t)(P_I | P_U);
    cpu.pc = (uint16_t)(CPM_BASE + 7u);
    cpu.stop_pc = CPM_BDOS;
    cpu.stop_pc_en = true;
    bool exited = false;
    int exit_code = 0;
    unsigned slices = 0u;
    while (!exited && !g_stopped) {
        if (A->stop_requested && A->stop_requested()) {
            g_stopped = true;
            break;
        }
        uint32_t used = cpu6502_run(&cpu, 200000u);
        if (cpu.jam) {
            if (cpu.pc == (uint16_t)(CPM_EXIT + 1u)) {
                exit_code = 0;
                break;
            }
            out_flush();
            err_fmt("comrun: 6502 jam at $%04x\n", (unsigned)cpu.pc);
            return 2;
        }
        if (cpu.pc == CPM_BDOS) {
            cpm65_bdos(&cpu, cpu.y, &exited, &exit_code);
            if (exited) break;
            const uint8_t sp = cpu.sp;
            const uint8_t lo = g_mem[0x100u + (uint8_t)(sp + 1u)];
            const uint8_t hi = g_mem[0x100u + (uint8_t)(sp + 2u)];
            cpu.sp = (uint8_t)(sp + 2u);
            cpu.pc = (uint16_t)(((uint16_t)lo | ((uint16_t)hi << 8)) + 1u);
            continue;
        }
        if (used == 0u) {
            out_flush();
            err_str("comrun: 6502 stopped unexpectedly\n");
            return 2;
        }
        if ((++slices & 15u) == 0u) {
            out_flush();
            if (A->yield) A->yield();
        }
    }
    out_flush();
    if (g_stopped) return 130;
    return exit_code;
}

// ============================================================
// Z80（CP/M-80 の .COM）
// ============================================================
static uint8_t z80_rd_cb(void *ctx, uint16_t addr) {
    (void)ctx;
    return g_mem[addr];
}
static void z80_wr_cb(void *ctx, uint16_t addr, uint8_t v) {
    (void)ctx;
    g_mem[addr] = v;
}

static void z80_bdos(cpu_z80_t *cpu, bool *exited, int *exit_code) {
    const uint8_t func = cpu->c;
    const uint16_t de = (uint16_t)(((uint16_t)cpu->d << 8) | cpu->e);
    if (func >= 0x60u && func <= 0x6Cu) {
        uint32_t args[5] = {0u, 0u, 0u, 0u, 0u};
        for (unsigned i = 0u; i < 5u; i++) {
            const uint16_t at = (uint16_t)(de + i * 2u);
            args[i] = (uint32_t)g_mem[at] |
                      ((uint32_t)g_mem[(uint16_t)(at + 1u)] << 8);
        }
        const uint32_t res = gfx_bridge_call((unsigned)(func - 0x60u), args);
        cpu->h = (uint8_t)((res >> 8) & 0xFFu);
        cpu->l = (uint8_t)(res & 0xFFu);
        return;
    }
    if (cpm_is_file_func(func)) {
        // CP/M 2.2 は A と L に結果、B と H は 0
        cpu->a = cpm_file_mem(func, de, g_z80_dma);
        cpu->l = cpu->a;
        cpu->b = 0u;
        cpu->h = 0u;
        return;
    }
    switch (func) {
    case 0:
        *exited = true;
        *exit_code = 0;
        break;
    case 1: {
        bool pipe = false;
        int ch = in_get(&pipe);
        if (ch == -2) {
            *exited = true;
            *exit_code = 130;
            break;
        }
        const bool eof = (ch < 0);
        if (eof) ch = 0x1A;
        if (!eof && !pipe && ch >= 32) out_ch(ch);
        cpu->a = (uint8_t)ch;
        break;
    }
    case 2:
        out_ch(cpu->e);
        break;
    case 6:
        if (cpu->e == 0xFFu) {
            if (in_status()) {
                bool pipe = false;
                int ch = in_get(&pipe);
                cpu->a = (ch >= 0) ? (uint8_t)ch : 0u;
            } else {
                cpu->a = 0u;
            }
        } else if (cpu->e == 0xFEu) {
            bool pipe = false;
            int ch = in_get(&pipe);
            if (ch == -1) ch = 0x1A;
            if (ch == -2) {
                *exited = true;
                *exit_code = 130;
                break;
            }
            cpu->a = (uint8_t)ch;
        } else {
            out_ch(cpu->e);
        }
        break;
    case 9: {
        uint16_t p = de;
        for (unsigned i = 0; i < 65536u; i++) {
            const uint8_t ch = g_mem[p];
            if (ch == 0u || ch == '$') break;
            out_ch(ch);
            p++;
        }
        break;
    }
    case 10: {
        const unsigned max = g_mem[de];
        uint8_t line[256];
        unsigned n = 0u;
        read_line_echo(NULL, true, line, (max > 0u) ? max - 1u : 0u, &n);
        g_mem[(uint16_t)(de + 1u)] = (uint8_t)n;
        for (unsigned i = 0; i < n; i++)
            g_mem[(uint16_t)(de + 2u + i)] = line[i];
        break;
    }
    case 11:
        cpu->a = in_status() ? 0xFFu : 0x00u;
        break;
    case 12:
        cpu->a = 0x22u; // CP/M 2.2
        cpu->b = 0u;
        break;
    case 26:
        g_z80_dma = de;
        cpu->a = 0u;
        break;
    case 13:
    case 14:
    case 32:
    case 37:
        cpu->a = 0u;
        break;
    case 25:
        cpu->a = 0u; // A:
        break;
    default:
        cpu->a = 0u;
        break;
    }
}

static int run_z80(const uint8_t *file, uint32_t len, int argc, char **argv) {
    if (len < 4u || len > 0xFD00u) {
        err_str("comrun: not a CP/M-80 .COM (size)\n");
        return 2;
    }
    memset(g_mem, 0, sizeof g_mem);
    memcpy(g_mem + 0x0100u, file, len);
    g_z80_dma = 0x0080u;
    // CP/M-80 のコマンド行（0x0080 に長さ、0x0081 から引数を空白でつなぐ）
    unsigned clen = 0u;
    for (int i = 0; i < argc && clen < 126u; i++) {
        if (!argv[i]) continue;
        if (clen > 0u && clen < 126u) g_mem[0x0081u + clen++] = ' ';
        for (const char *p = argv[i]; *p && clen < 126u; p++)
            g_mem[0x0081u + clen++] = (uint8_t)*p;
    }
    g_mem[0x0080u] = (uint8_t)clen;
    g_mem[0x0081u + clen] = 0u;
    // 0005h の BDOS の JP（CP/M 2.2 と同じ形）。プログラムは 0006h の番地を TPA の上端として読む
    // （sgcc の libc のヒープなど。2026-12-18）。呼び出し自体は stop_pc で受ける。0000h は 0 のまま
    // （0000h へ戻ったプログラムは NOP を進んで 0005h で BDOS 0 になる、今までの終わり方を変えない）
    g_mem[0x0005u] = 0xC3u;
    g_mem[0x0006u] = 0x00u;
    g_mem[0x0007u] = 0xFEu;
    static cpu_z80_t cpu;
    cpu_z80_init(&cpu, z80_rd_cb, z80_wr_cb, NULL);
    for (unsigned i = 0; i < 256u; i++) {
        cpu.rd_page[i] = g_mem + i * 256u;
        cpu.wr_page[i] = g_mem + i * 256u;
    }
    cpu_z80_reset(&cpu);
    cpu.sp = 0xFD00u;
    cpu.pc = 0x0100u;
    cpu.stop_pc = 0x0005u;
    cpu.stop_pc_en = true;
    bool exited = false;
    int exit_code = 0;
    unsigned slices = 0u;
    while (!exited && !g_stopped) {
        if (A->stop_requested && A->stop_requested()) {
            g_stopped = true;
            break;
        }
        uint32_t used = cpu_z80_run(&cpu, 200000u);
        if (cpu.pc == 0x0005u) {
            z80_bdos(&cpu, &exited, &exit_code);
            if (exited) break;
            const uint16_t sp = cpu.sp;
            const uint8_t lo = g_mem[sp];
            const uint8_t hi = g_mem[(uint16_t)(sp + 1u)];
            cpu.sp = (uint16_t)(sp + 2u);
            cpu.pc = (uint16_t)(lo | ((uint16_t)hi << 8));
            continue;
        }
        if (cpu.halted) {
            out_flush();
            err_fmt("comrun: Z80 halted at $%04x\n", (unsigned)cpu.pc);
            return 2;
        }
        if (cpu.pc == 0u) {
            out_flush();
            err_str("comrun: Z80 jumped to $0000\n");
            return 2;
        }
        if (used == 0u) {
            out_flush();
            err_str("comrun: Z80 stopped unexpectedly\n");
            return 2;
        }
        if ((++slices & 15u) == 0u) {
            out_flush();
            if (A->yield) A->yield();
        }
    }
    out_flush();
    if (g_stopped) return 130;
    return exit_code;
}

// ============================================================
// x86（16 ビット DOS の .COM）
// ============================================================
#define X86_SEG 0x1000u
#define X86_BASE (X86_SEG << 4)
#define X86_STOP 0xF0100u
#define X86_PAGE_MEM 0x10u
#define X86_PAGE_STUB 0xF0u

static uint8_t x86_rd_cb(void *ctx, uint32_t addr) {
    (void)ctx;
    if (addr < 0x1000u) return g_low[addr];
    if (addr >= X86_BASE && addr < X86_BASE + 0x10000u)
        return g_mem[addr - X86_BASE];
    if (addr >= 0xF0000u && addr < 0xF1000u) return g_stub[addr - 0xF0000u];
    return 0u;
}
static void x86_wr_cb(void *ctx, uint32_t addr, uint8_t v) {
    (void)ctx;
    if (addr < 0x1000u) {
        g_low[addr] = v;
        return;
    }
    if (addr >= X86_BASE && addr < X86_BASE + 0x10000u) {
        g_mem[addr - X86_BASE] = v;
        return;
    }
    if (addr >= 0xF0000u && addr < 0xF1000u) g_stub[addr - 0xF0000u] = v;
}

static uint8_t x86_guest_rd(cpu386_t *c, int seg, uint16_t off) {
    return cpu386_rd_lin(c, c->seg_base[seg] + (uint32_t)off);
}
static void x86_guest_wr(cpu386_t *c, int seg, uint16_t off, uint8_t v) {
    cpu386_wr_lin(c, c->seg_base[seg] + (uint32_t)off, v);
}
static uint16_t x86_guest_rd16(cpu386_t *c, uint32_t lin) {
    return (uint16_t)((uint16_t)cpu386_rd_lin(c, lin) |
                      ((uint16_t)cpu386_rd_lin(c, lin + 1u) << 8));
}
static void x86_set_seg(cpu386_t *c, int sr, uint16_t val) {
    c->sregs[sr] = val;
    c->seg_base[sr] = (uint32_t)val << 4;
    c->seg_limit[sr] = 0xFFFFu;
    c->seg_access[sr] = (uint8_t)((sr == CPU386_CS) ? 0x9Bu : 0x93u);
    c->seg_flags[sr] = 0u;
}
static void x86_set_ax(cpu386_t *c, uint16_t v) {
    c->regs[CPU386_EAX] = (c->regs[CPU386_EAX] & 0xFFFF0000u) | v;
}
static void x86_set_ax_hi(cpu386_t *c, uint8_t al, uint8_t ah) {
    x86_set_ax(c, (uint16_t)((uint16_t)al | ((uint16_t)ah << 8)));
}
static void x86_set_al(cpu386_t *c, uint8_t al) {
    c->regs[CPU386_EAX] = (c->regs[CPU386_EAX] & 0xFFFFFF00u) | al;
}
static void x86_set_cf(cpu386_t *c, bool on) {
    if (on) c->eflags |= CPU386_CF;
    else c->eflags &= ~CPU386_CF;
}
static void x86_set_zf(cpu386_t *c, bool on) {
    if (on) c->eflags |= CPU386_ZF;
    else c->eflags &= ~CPU386_ZF;
}
static void x86_dos_error(cpu386_t *c, uint16_t code) {
    x86_set_ax(c, code);
    x86_set_cf(c, true);
}
static void x86_dos_ok(cpu386_t *c) { x86_set_cf(c, false); }

static void x86_iret(cpu386_t *c) {
    uint16_t sp = (uint16_t)(c->regs[CPU386_ESP] & 0xFFFFu);
    const uint32_t base = c->seg_base[CPU386_SS];
    const uint16_t ip = x86_guest_rd16(c, base + sp);
    const uint16_t cs = x86_guest_rd16(c, base + (uint16_t)(sp + 2u));
    const uint16_t fl = x86_guest_rd16(c, base + (uint16_t)(sp + 4u));
    sp = (uint16_t)(sp + 6u);
    c->regs[CPU386_ESP] = (c->regs[CPU386_ESP] & 0xFFFF0000u) | sp;
    x86_set_seg(c, CPU386_CS, cs);
    c->eip = ip;
    c->eflags = ((uint32_t)fl & 0x0FD5u) | 0x0002u;
    c->int_shadow = 0u;
}

static void x86_dos_read_line(cpu386_t *c, uint16_t off) {
    const uint8_t max = x86_guest_rd(c, CPU386_DS, off);
    const unsigned limit = (max > 1u) ? (unsigned)(max - 1u) : 0u;
    uint8_t line[256];
    unsigned n = 0u;
    read_line_echo(NULL, true, line, limit, &n);
    x86_guest_wr(c, CPU386_DS, (uint16_t)(off + 1u), (uint8_t)n);
    for (unsigned i = 0; i < n; i++)
        x86_guest_wr(c, CPU386_DS, (uint16_t)(off + 2u + i), line[i]);
    if (n < max) x86_guest_wr(c, CPU386_DS, (uint16_t)(off + 2u + n), 0x0Du);
}

// DOS のファイルの口: 0〜4 は標準の口、5 から comfile の番号
#define DOS_H0 5u
static void x86_asciiz(cpu386_t *c, int seg, uint16_t off, char *out,
                       unsigned cap) {
    unsigned n = 0u;
    while (n + 1u < cap) {
        const uint8_t ch = x86_guest_rd(c, seg, (uint16_t)(off + n));
        if (ch == 0u) break;
        out[n++] = (char)ch;
    }
    out[n] = '\0';
}
static uint16_t dos_err(int cf_err) {
    switch (-cf_err) {
    case CF_ENOENT: return 2u;  // ファイルが見つからない
    case CF_EMFILE: return 4u;  // 開いているファイルが多すぎる
    case CF_EBADF: return 6u;   // 無効なハンドル
    case CF_EACCES: return 5u;  // アクセスが拒否された
    default: return 5u;
    }
}
static int dos_handle(uint16_t bx) {
    return (bx >= DOS_H0 && cf_get((int)(bx - DOS_H0))) ? (int)(bx - DOS_H0)
                                                        : -1;
}

static void x86_dos_int21(cpu386_t *c, bool *exited, int *exit_code) {
    const uint8_t ah = (uint8_t)((c->regs[CPU386_EAX] >> 8) & 0xFFu);
    const uint8_t al = (uint8_t)(c->regs[CPU386_EAX] & 0xFFu);
    const uint16_t dx = (uint16_t)(c->regs[CPU386_EDX] & 0xFFFFu);
    const uint16_t bx = (uint16_t)(c->regs[CPU386_EBX] & 0xFFFFu);
    const uint16_t cx = (uint16_t)(c->regs[CPU386_ECX] & 0xFFFFu);
    if (ah >= 0x60u && ah <= 0x6Cu) {
        uint32_t args[5] = {0u, 0u, 0u, 0u, 0u};
        for (unsigned i = 0u; i < 5u; i++) {
            const uint16_t at = (uint16_t)(bx + i * 2u);
            args[i] = (uint32_t)x86_guest_rd(c, CPU386_DS, at) |
                      ((uint32_t)x86_guest_rd(c, CPU386_DS, (uint16_t)(at + 1u))
                       << 8);
        }
        const uint32_t res = gfx_bridge_call((unsigned)(ah - 0x60u), args);
        x86_set_ax(c, (uint16_t)res);
        x86_dos_ok(c);
        return;
    }
    switch (ah) {
    case 0x00:
        *exited = true;
        *exit_code = 0;
        break;
    case 0x01: {
        bool pipe = false;
        int ch = in_get(&pipe);
        if (ch == -2) {
            *exited = true;
            *exit_code = 130;
            break;
        }
        const bool eof = (ch < 0);
        if (eof) ch = 0x1A;
        if (!eof && !pipe) out_ch(ch);
        x86_set_ax_hi(c, (uint8_t)ch, ah);
        x86_dos_ok(c);
        break;
    }
    case 0x02:
        out_ch(dx & 0xFFu);
        x86_set_ax_hi(c, (uint8_t)(dx & 0xFFu), ah);
        x86_dos_ok(c);
        break;
    case 0x06:
        if ((dx & 0xFFu) == 0xFFu) {
            if (in_status()) {
                bool pipe = false;
                const int ch = in_get(&pipe);
                x86_set_ax_hi(c, (ch >= 0) ? (uint8_t)ch : 0u, ah);
                x86_set_zf(c, ch < 0);
            } else {
                x86_set_ax_hi(c, 0u, ah);
                x86_set_zf(c, true);
            }
        } else {
            out_ch(dx & 0xFFu);
            x86_set_ax_hi(c, (uint8_t)(dx & 0xFFu), ah);
        }
        break;
    case 0x07:
    case 0x08: {
        bool pipe = false;
        int ch = in_get(&pipe);
        if (ch == -1) ch = 0x1A;
        if (ch == -2) {
            *exited = true;
            *exit_code = 130;
            break;
        }
        x86_set_ax_hi(c, (uint8_t)ch, ah);
        x86_dos_ok(c);
        break;
    }
    case 0x09: {
        uint16_t p = dx;
        for (unsigned i = 0; i < 65536u; i++) {
            const uint8_t ch = x86_guest_rd(c, CPU386_DS, p);
            if (ch == '$') break;
            out_ch(ch);
            p++;
        }
        x86_dos_ok(c);
        break;
    }
    case 0x0A:
        x86_dos_read_line(c, dx);
        x86_dos_ok(c);
        break;
    case 0x0B:
        x86_set_ax_hi(c, in_status() ? 0xFFu : 0x00u, ah);
        break;
    case 0x0C: {
        // 入力の待ちを捨ててから、AL の機能を呼ぶ
        g_in_head = g_in_tail = 0u;
        if (al == 0x01 || al == 0x06 || al == 0x07 || al == 0x08 || al == 0x0A) {
            c->regs[CPU386_EAX] = (c->regs[CPU386_EAX] & 0xFFFF00FFu) |
                                  ((uint32_t)al << 8);
            x86_dos_int21(c, exited, exit_code);
        }
        break;
    }
    case 0x0E:
        x86_set_ax_hi(c, 1u, ah); // ドライブ数 1
        x86_dos_ok(c);
        break;
    case 0x19:
        x86_set_ax_hi(c, 0u, ah); // 現在のドライブ = A:
        x86_dos_ok(c);
        break;
    case 0x1A:
        x86_dos_ok(c);
        break;
    case 0x25: { // 割り込みベクタを書く
        const uint16_t vec = (uint16_t)(al * 4u);
        const uint16_t off = dx;
        const uint16_t seg = (uint16_t)(c->sregs[CPU386_DS]);
        if (vec + 3u < 0x1000u) {
            g_low[vec] = (uint8_t)(off & 0xFFu);
            g_low[vec + 1u] = (uint8_t)(off >> 8);
            g_low[vec + 2u] = (uint8_t)(seg & 0xFFu);
            g_low[vec + 3u] = (uint8_t)(seg >> 8);
        }
        x86_dos_ok(c);
        break;
    }
    case 0x2A: {
        c->regs[CPU386_ECX] = (c->regs[CPU386_ECX] & 0xFFFF0000u) | 2026u;
        c->regs[CPU386_EDX] = (c->regs[CPU386_EDX] & 0xFFFF0000u) |
                              (uint32_t)((12u << 8) | 15u);
        x86_set_al(c, 2u); // 火曜日（0 = 日曜）
        x86_dos_ok(c);
        break;
    }
    case 0x2C: {
        const uint64_t ms = (A && A->ms) ? (uint64_t)A->ms() : 0u;
        const unsigned t = (unsigned)((ms / 1000u) % 86400u);
        const unsigned hr = t / 3600u;
        const unsigned mn = (t / 60u) % 60u;
        const unsigned sc = t % 60u;
        const unsigned hd = (unsigned)((ms % 1000u) / 10u);
        c->regs[CPU386_ECX] = (c->regs[CPU386_ECX] & 0xFFFF0000u) |
                              (uint32_t)((hr << 8) | mn);
        c->regs[CPU386_EDX] = (c->regs[CPU386_EDX] & 0xFFFF0000u) |
                              (uint32_t)((sc << 8) | hd);
        x86_dos_ok(c);
        break;
    }
    case 0x30:
        x86_set_ax(c, 0x0005u); // DOS 5.0
        x86_dos_ok(c);
        break;
    case 0x35: { // 割り込みベクタを読む
        const uint16_t vec = (uint16_t)(al * 4u);
        uint16_t off = 0u, seg = 0u;
        if (vec + 3u < 0x1000u) {
            off = (uint16_t)((uint16_t)g_low[vec] |
                             ((uint16_t)g_low[vec + 1u] << 8));
            seg = (uint16_t)((uint16_t)g_low[vec + 2u] |
                             ((uint16_t)g_low[vec + 3u] << 8));
        }
        c->regs[CPU386_EBX] = (c->regs[CPU386_EBX] & 0xFFFF0000u) | off;
        x86_set_seg(c, CPU386_ES, seg);
        x86_dos_ok(c);
        break;
    }
    case 0x3C:   // 作る（中身を捨てる）
    case 0x3D: { // 開く（AL の下 3 ビットは読み書きの別。どれでも読み書きできる形で開く）
        char path[CF_PATH];
        x86_asciiz(c, CPU386_DS, dx, path, sizeof path);
        const int h = cf_open(path, ah == 0x3Cu, ah == 0x3Cu);
        if (h < 0) {
            x86_dos_error(c, dos_err(h));
        } else {
            x86_set_ax(c, (uint16_t)(DOS_H0 + (unsigned)h));
            x86_dos_ok(c);
        }
        break;
    }
    case 0x3E: { // 閉じる
        if (bx < DOS_H0) {
            x86_dos_ok(c); // 標準の口を閉じるのは何もしない
            break;
        }
        const int h = dos_handle(bx);
        const int r = (h < 0) ? -CF_EBADF : cf_close(h);
        if (r < 0) x86_dos_error(c, dos_err(r));
        else x86_dos_ok(c);
        break;
    }
    case 0x41: { // 消す
        char path[CF_PATH];
        x86_asciiz(c, CPU386_DS, dx, path, sizeof path);
        const int r = cf_remove(path);
        if (r < 0) x86_dos_error(c, dos_err(r));
        else x86_dos_ok(c);
        break;
    }
    case 0x42: { // 位置を動かす（AL = 0 頭から・1 いまから・2 終わりから、CX:DX）
        const int h = dos_handle(bx);
        cf_t *f = (h < 0) ? NULL : cf_get(h);
        if (!f) {
            x86_dos_error(c, 6u);
            break;
        }
        const int32_t off = (int32_t)(((uint32_t)cx << 16) | dx);
        int64_t np = (al == 0u) ? 0 : (al == 1u) ? (int64_t)f->pos
                                                 : (int64_t)f->len;
        if (al > 2u) {
            x86_dos_error(c, 1u);
            break;
        }
        np += off;
        if (np < 0 || np > (int64_t)CF_LIMIT) {
            x86_dos_error(c, 0x19u); // シークの誤り
            break;
        }
        f->pos = (uint32_t)np;
        x86_set_ax(c, (uint16_t)(f->pos & 0xFFFFu));
        c->regs[CPU386_EDX] = (c->regs[CPU386_EDX] & 0xFFFF0000u) |
                              (f->pos >> 16);
        x86_dos_ok(c);
        break;
    }
    case 0x56: { // 名前を変える（DS:DX から ES:DI へ）
        char from[CF_PATH], to[CF_PATH];
        const uint16_t di = (uint16_t)(c->regs[CPU386_EDI] & 0xFFFFu);
        x86_asciiz(c, CPU386_DS, dx, from, sizeof from);
        x86_asciiz(c, CPU386_ES, di, to, sizeof to);
        const int r = cf_rename(from, to);
        if (r < 0) x86_dos_error(c, dos_err(r));
        else x86_dos_ok(c);
        break;
    }
    case 0x3F: { // 読む
        if (bx >= DOS_H0) {
            const int h = dos_handle(bx);
            cf_t *f = (h < 0) ? NULL : cf_get(h);
            if (!f) {
                x86_dos_error(c, 6u);
                break;
            }
            unsigned n = 0u;
            while (n < cx && f->pos < f->len) {
                x86_guest_wr(c, CPU386_DS, (uint16_t)(dx + n), f->buf[f->pos++]);
                n++;
            }
            x86_set_ax(c, (uint16_t)n);
            x86_dos_ok(c);
            break;
        }
        if (bx == 0u) {
            unsigned n = 0u;
            while (n < cx) {
                bool pipe = false;
                const int ch = in_get(&pipe);
                if (ch == -2) {
                    g_stopped = true;
                    break;
                }
                if (ch < 0) break;
                x86_guest_wr(c, CPU386_DS, (uint16_t)(dx + n), (uint8_t)ch);
                n++;
            }
            x86_set_ax(c, (uint16_t)n);
            x86_dos_ok(c);
        } else {
            x86_dos_error(c, 6u);
        }
        break;
    }
    case 0x40: { // 書く
        if (bx >= DOS_H0) {
            const int h = dos_handle(bx);
            cf_t *f = (h < 0) ? NULL : cf_get(h);
            if (!f) {
                x86_dos_error(c, 6u);
                break;
            }
            if (cx == 0u) { // 長さ 0 はその位置で切る
                (void)cf_truncate(h, f->pos);
                x86_set_ax(c, 0u);
                x86_dos_ok(c);
                break;
            }
            uint8_t tmp[256];
            unsigned done = 0u;
            bool bad = false;
            while (done < cx) {
                unsigned k = cx - done;
                if (k > sizeof tmp) k = sizeof tmp;
                for (unsigned i = 0; i < k; i++)
                    tmp[i] = x86_guest_rd(c, CPU386_DS,
                                          (uint16_t)(dx + done + i));
                if (cf_write_at(h, f->pos, tmp, k) < 0) {
                    bad = true;
                    break;
                }
                f->pos += k;
                done += k;
            }
            if (bad && done == 0u) {
                x86_dos_error(c, 5u);
            } else {
                x86_set_ax(c, (uint16_t)done); // 満杯なら書けた分だけ
                x86_dos_ok(c);
            }
            break;
        }
        if (bx == 1u || bx == 2u) {
            for (unsigned i = 0; i < cx; i++) {
                const uint8_t ch = x86_guest_rd(c, CPU386_DS, (uint16_t)(dx + i));
                if (bx == 1u) out_ch(ch);
                else {
                    out_flush();
                    err_bytes((const char *)&ch, 1u);
                }
            }
            x86_set_ax(c, cx);
            x86_dos_ok(c);
        } else {
            x86_dos_error(c, 6u);
        }
        break;
    }
    case 0x4A:
        x86_set_ax(c, 0u);
        x86_dos_ok(c);
        break;
    case 0x4C:
        *exited = true;
        *exit_code = (int)al;
        break;
    case 0x33:
    case 0x43:
    case 0x44:
    case 0x45:
    case 0x46:
    case 0x47:
    case 0x48:
    case 0x49:
    case 0x4B:
    case 0x4E:
    case 0x4F:
        x86_dos_error(c, 1u);
        break;
    default:
        x86_dos_error(c, 1u);
        break;
    }
}

static bool x86_load(const uint8_t *file, uint32_t len, int argc, char **argv,
                     const char **why) {
    if (len < 2u || len > 0xFD00u) {
        *why = "not a DOS .COM (size)";
        return false;
    }
    memset(g_mem, 0, sizeof g_mem);
    memset(g_low, 0, sizeof g_low);
    memset(g_stub, 0, sizeof g_stub);
    memcpy(g_mem + 0x100u, file, len);
    // PSP: 先頭に INT 20h、0x80 にコマンド行、0x5C/0x6C に FCB
    g_mem[0] = 0xCDu;
    g_mem[1] = 0x20u;
    if (argc > 0 && argv[0]) make_fcb(g_mem, argv[0], 0x5Cu);
    if (argc > 1 && argv[1]) make_fcb(g_mem, argv[1], 0x6Cu);
    unsigned n = 0u;
    for (int i = 0; i < argc && n < 126u; i++) {
        if (!argv[i]) continue;
        if (n > 0u && n < 126u) g_mem[0x81u + (n++)] = ' ';
        for (const char *p = argv[i]; *p && n < 126u; p++)
            g_mem[0x81u + (n++)] = (uint8_t)*p;
    }
    g_mem[0x80u] = (uint8_t)n;
    if (n < 127u) g_mem[0x81u + n] = 0x0Du;
    // IVT: INT 20h -> F000:0000（MOV AH,4C; INT 21h）、INT 21h -> F000:0100（停止）
    g_low[0x20u * 4u] = 0x00u;
    g_low[0x20u * 4u + 1u] = 0x00u;
    g_low[0x20u * 4u + 2u] = 0x00u;
    g_low[0x20u * 4u + 3u] = 0xF0u;
    g_low[0x21u * 4u] = 0x00u;
    g_low[0x21u * 4u + 1u] = 0x01u;
    g_low[0x21u * 4u + 2u] = 0x00u;
    g_low[0x21u * 4u + 3u] = 0xF0u;
    // F000:0000 の小さなスタブ（INT 20h の代わり）
    g_stub[0] = 0xB8u; // MOV AX,4C00h（RET で PSP:0 の INT 20h に来たときは 0 で終わる）
    g_stub[1] = 0x00u;
    g_stub[2] = 0x4Cu;
    g_stub[3] = 0xCDu;
    g_stub[4] = 0x21u;
    return true;
}

static int run_x86(const uint8_t *file, uint32_t len, int argc, char **argv) {
    const char *why = NULL;
    if (!x86_load(file, len, argc, argv, &why)) {
        err_fmt("comrun: %s\n", why ? why : "bad DOS .COM");
        return 2;
    }
    static cpu386_t cpu;
    cpu386_init(&cpu, x86_rd_cb, x86_wr_cb, NULL);
    cpu386_set_model(&cpu, CPU386_MODEL_486DX);
    cpu386_reset(&cpu);
    cpu.addr_mask = 0xFFFFFu;
    for (unsigned i = 0; i < 16u; i++) {
        cpu.rd_page[X86_PAGE_MEM + i] = g_mem + i * 4096u;
        cpu.wr_page[X86_PAGE_MEM + i] = g_mem + i * 4096u;
    }
    cpu.rd_page[0] = g_low;
    cpu.wr_page[0] = g_low;
    cpu.rd_page[X86_PAGE_STUB] = g_stub;
    cpu.wr_page[X86_PAGE_STUB] = g_stub;
    x86_set_seg(&cpu, CPU386_CS, X86_SEG);
    x86_set_seg(&cpu, CPU386_DS, X86_SEG);
    x86_set_seg(&cpu, CPU386_ES, X86_SEG);
    x86_set_seg(&cpu, CPU386_SS, X86_SEG);
    cpu.regs[CPU386_ESP] = 0x0000FFFEu;
    cpu.eip = 0x100u;
    cpu.eflags = 0x00000202u;
    cpu.cpl = 0u;
    cpu.halted = false;
    cpu.jam = false;
    cpu.faulted = false;
    cpu.stop_pc = X86_STOP;
    cpu.stop_pc_en = true;
    bool exited = false;
    int exit_code = 0;
    unsigned slices = 0u;
    while (!exited && !g_stopped) {
        if (A->stop_requested && A->stop_requested()) {
            g_stopped = true;
            break;
        }
        const uint32_t used = cpu386_run(&cpu, 200000u);
        if (cpu.jam) {
            out_flush();
            err_fmt("comrun: x86 jam at %04x:%04x\n",
                    (unsigned)cpu.sregs[CPU386_CS], (unsigned)cpu.eip);
            return 2;
        }
        if (cpu.faulted) {
            out_flush();
            err_fmt("comrun: x86 fault at %04x:%04x\n",
                    (unsigned)cpu.sregs[CPU386_CS], (unsigned)cpu.eip);
            return 2;
        }
        if (cpu.halted) {
            exit_code = 0;
            break;
        }
        if ((cpu.seg_base[CPU386_CS] + cpu.eip) == X86_STOP) {
            x86_dos_int21(&cpu, &exited, &exit_code);
            if (exited) break;
            if (g_stopped) break;
            // DOS は結果を CF（誤り）と ZF（AH=06h など）で返す。積んだフラグを IRET で戻すと
            // 呼び出しで立てた CF が消え、誤りがゲストに届かなかった（2026-12-18、E-4 の試しで判明）
            const uint32_t fl_dos = cpu.eflags & (uint32_t)(CPU386_CF | CPU386_ZF);
            x86_iret(&cpu);
            cpu.eflags = (cpu.eflags & ~(uint32_t)(CPU386_CF | CPU386_ZF)) | fl_dos;
            continue;
        }
        if (used == 0u) {
            out_flush();
            err_str("comrun: x86 stopped unexpectedly\n");
            return 2;
        }
        if ((++slices & 15u) == 0u) {
            out_flush();
            if (A->yield) A->yield();
        }
    }
    out_flush();
    if (g_stopped) return 130;
    return exit_code;
}


// ============================================================
// 68000（sgcc フラット・OS-9/68K・CP/M-68K・Human68k .X）
// ============================================================
static void m68k_out_ch(int ch) { out_ch(ch); }
static void m68k_err_bytes(const char *s, unsigned n) { err_bytes(s, n); }
static void m68k_err_str(const char *s) { err_str(s); }
static bool m68k_stop_cb(void) { return A && A->stop_requested && A->stop_requested(); }
static void m68k_yield_cb(void) { if (A && A->yield) A->yield(); }
static uint32_t m68k_ms_cb(void) { return (A && A->ms) ? A->ms() : 0u; }

static uint32_t m68k_gfx_call(unsigned op, const uint32_t *args) {
    return gfx_bridge_call(op, args);
}

_Static_assert((int)CF_ENOENT == (int)COMRUN_F_ENOENT && (int)CF_EACCES == (int)COMRUN_F_EACCES,
               "m68krun.h の誤りの並びが comfile.inc と違う");
static int32_t m68k_f_read(int h, uint8_t *dst, uint32_t n) {
    cf_t *f = cf_get(h);
    if (!f) return -CF_EBADF;
    const int32_t r = cf_read_at(h, f->pos, dst, n);
    if (r > 0) f->pos += (uint32_t)r;
    return r;
}
static int32_t m68k_f_write(int h, const uint8_t *src, uint32_t n) {
    cf_t *f = cf_get(h);
    if (!f) return -CF_EBADF;
    const int32_t r = cf_write_at(h, f->pos, src, n);
    if (r > 0) f->pos += (uint32_t)r;
    return r;
}
static int32_t m68k_f_seek(int h, int32_t off, int whence) {
    cf_t *f = cf_get(h);
    if (!f) return -CF_EBADF;
    const int64_t base = (whence == 0) ? 0 : ((whence == 1) ? (int64_t)f->pos : (int64_t)f->len);
    const int64_t np = base + off;
    if (np < 0 || np > (int64_t)CF_LIMIT) return -CF_EIO;
    f->pos = (uint32_t)np;
    return (int32_t)np;
}

static int run_m68k(const uint8_t *file, uint32_t len, int argc, char **argv) {
    comrun_io_t io;
    memset(&io, 0, sizeof io);
    io.out_ch = m68k_out_ch;
    io.out_flush = out_flush;
    io.err_bytes = m68k_err_bytes;
    io.err_str = m68k_err_str;
    io.in_get = in_get;
    io.in_status = in_status;
    io.read_line_echo = read_line_echo;
    io.stopped = &g_stopped;
    io.stop_requested = m68k_stop_cb;
    io.yield = m68k_yield_cb;
    io.ms = m68k_ms_cb;
    io.gfx_call = m68k_gfx_call;
    io.f_open = cf_open;
    io.f_close = cf_close;
    io.f_read = m68k_f_read;
    io.f_write = m68k_f_write;
    io.f_seek = m68k_f_seek;
    io.f_remove = cf_remove;
    io.f_rename = cf_rename;
    io.f_cpm = cpm_file_call;
    return comrun_run_m68k(file, len, argc, argv, &io);
}

// ---- 入口 ----
static void usage(bool to_err) {
    const char *msg =
        "usage: comrun [--cpu=auto|x86|6502|z80|68000] file [args...]\n"
        "  Runs DOS .COM (x86), CP/M-65 .COM (6502), CP/M-80 .COM (z80), or 68000\n"
        "  programs (sgcc image, OS-9 module, CP/M-68K .68K, Human68k .X).\n"
        "  The CPU is chosen by the SGX ABI cpu_guess unless --cpu is given.\n";
    if (to_err) err_str(msg);
    else out_bytes(msg, (unsigned)strlen(msg));
}
static void banner(void) {
    const char *msg =
        "comrun: runs DOS .COM (x86), CP/M-65 .COM (6502), CP/M-80 .COM (z80)\n"
        "  and 68000 programs (sgcc, OS-9, CP/M-68K, Human68k .X)\n"
        "  stdin/stdout/stderr connect to the shell's pipes and redirections.\n";
    out_bytes(msg, (unsigned)strlen(msg));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    A = api;
    g_out_len = 0u;
    g_in_head = g_in_tail = 0u;
    g_in_eof = false;
    g_stopped = false;
    const char *want_cpu = "auto";
    int ai = 1;
    for (; ai < argc; ai++) {
        const char *p = argv[ai];
        if (!p) continue;
        if (strcmp(p, "-h") == 0 || strcmp(p, "--help") == 0) {
            if (ai + 1 == argc) {
                banner();
                usage(false);
                out_flush();
                return 0;
            }
        }
        if (strncmp(p, "--cpu=", 6) == 0) {
            want_cpu = p + 6;
            continue;
        }
        if (strcmp(p, "--") == 0) {
            ai++;
            break;
        }
        if (p[0] == '-' && p[1] != '\0') {
            err_fmt("comrun: unknown option '%s'\n", p);
            usage(true);
            return 2;
        }
        break;
    }
    if (ai >= argc || !argv[ai]) {
        usage(true);
        return 2;
    }
    const char *path = argv[ai];
    int prog_argc = argc - ai - 1;
    char **prog_argv = argv + ai + 1;

    int cpu_sel = SGX_CPU_UNKNOWN;
    if (strcmp(want_cpu, "auto") != 0) {
        if (strcmp(want_cpu, "x86") == 0 || strcmp(want_cpu, "8086") == 0) cpu_sel = SGX_CPU_X86;
        else if (strcmp(want_cpu, "6502") == 0 || strcmp(want_cpu, "65c02") == 0) cpu_sel = SGX_CPU_6502;
        else if (strcmp(want_cpu, "z80") == 0 || strcmp(want_cpu, "cpm80") == 0) cpu_sel = SGX_CPU_Z80;
        else if (strcmp(want_cpu, "68000") == 0 || strcmp(want_cpu, "m68000") == 0 ||
                 strcmp(want_cpu, "m68k") == 0 || strcmp(want_cpu, "68k") == 0)
            cpu_sel = SGX_CPU_68000;
        else {
            err_fmt("comrun: unknown CPU '%s' (use auto, x86, 6502, z80 or 68000)\n", want_cpu);
            return 2;
        }
    }

    if (!A || !A->read_file || !A->stat) {
        err_str("comrun: SGX file API is not available\n");
        return 2;
    }
    sgx_stat_t st;
    if (A->stat(path, &st) != 0) {
        err_fmt("comrun: cannot open '%s'\n", path);
        return 2;
    }
    if (st.is_dir) {
        err_fmt("comrun: '%s' is a directory\n", path);
        return 2;
    }
    if (st.size < 2u || st.size > COMRUN_FILE_MAX) {
        err_fmt("comrun: '%s' is too large or empty (%u bytes)\n", path,
                (unsigned)st.size);
        return 2;
    }
    uint32_t got = 0u;
    const int re = A->read_file(path, g_file, sizeof g_file, &got);
    if (re != 0 || got < 2u) {
        err_fmt("comrun: could not read '%s'\n", path);
        return 2;
    }
    if (cpu_sel == SGX_CPU_UNKNOWN) {
        if (!A->cpu_guess) {
            err_str("comrun: cpu_guess is not available (SGX ABI 5.46 or later is needed)\n");
            return 2;
        }
        cpu_sel = A->cpu_guess(g_file, got);
    }
    int rc = 2;
    if (cpu_sel == SGX_CPU_6502) {
        rc = run_cpm65(g_file, got, prog_argc, prog_argv);
    } else if (cpu_sel == SGX_CPU_Z80) {
        rc = run_z80(g_file, got, prog_argc, prog_argv);
    } else if (cpu_sel == SGX_CPU_X86) {
        rc = run_x86(g_file, got, prog_argc, prog_argv);
    } else if (cpu_sel == SGX_CPU_68000) {
        rc = run_m68k(g_file, got, prog_argc, prog_argv);
    } else {
        err_fmt("comrun: unknown CPU for '%s' (use --cpu=... to choose)\n", path);
    }
    // 閉じ忘れたファイルも書き戻す（DOS・CP/M とも終わりで閉じたことになる）
    cf_close_all();
    return rc;
}
