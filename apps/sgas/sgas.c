// sgas.c — sgnano 自前 ARMv8-M (Cortex-M33 Thumb-2 / FPv5-SP / RP2350 DCP) アセンブラ
// 2026-12-14 (MIT License)
//   入力: .s アセンブリ（ユーザー .macro/.endm + RP2350 DCP 組み込みマクロ 95 種）
//   出力: sgnano .sgx 実行ファイル（既定）または --raw 生 Thumb-2 バイナリ
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sgx_api.h>
#include "sgas_obj.h"
#include "x86asm.h"
#include "sgas_pp.h"
#include "m6502asm.h"
#include "z80asm.h"
#include "m68kasm.h"

#define SGAS_VERSION "0.3.0"

// ---- 出力ヘルパ（SGX 実機は term_write/term_write_err、ホストは stdout/stderr）----
#ifndef SGAS_HOST_TEST
static const sgx_api_t *g_sgx = NULL;
#endif

static void sgas_out(const char *s, size_t len) {
#ifdef SGAS_HOST_TEST
    fwrite(s, 1, len, stdout);
#else
    if (g_sgx && g_sgx->term_write) g_sgx->term_write(s, (uint32_t)len);
#endif
}

static void sgas_err(const char *s, size_t len) {
#ifdef SGAS_HOST_TEST
    fwrite(s, 1, len, stderr);
#else
    if (g_sgx && g_sgx->term_write_err) g_sgx->term_write_err(s, (uint32_t)len);
    else if (g_sgx && g_sgx->term_write) g_sgx->term_write(s, (uint32_t)len);
#endif
}

static void sgas_printf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t l = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        sgas_out(buf, l);
    }
}

static void sgas_errf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t l = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        sgas_err(buf, l);
    }
}

static char *xstrdup_n(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char *xstrdup(const char *s) {
    return xstrdup_n(s, strlen(s));
}

static int ci_cmp(const char *a, const char *b) {
    while (*a && *b) {
        int da = tolower((unsigned char)*a++);
        int db = tolower((unsigned char)*b++);
        if (da != db) return da - db;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static int ci_ncmp(const char *a, const char *b, size_t n) {
    while (n-- > 0 && (*a || *b)) {
        int da = tolower((unsigned char)*a++);
        int db = tolower((unsigned char)*b++);
        if (da != db) return da - db;
    }
    return 0;
}

// ---- 動的バイトバッファ ----
typedef struct {
    uint8_t *data;
    uint32_t len, cap;
} buf_t;

static void buf_reserve(buf_t *b, uint32_t add) {
    if (b->len + add <= b->cap) return;
    uint32_t nc = b->cap ? b->cap * 2u : 4096u;
    while (nc < b->len + add) nc *= 2u;
    uint8_t *nd = (uint8_t *)realloc(b->data, nc);
    if (!nd) return;
    b->data = nd;
    b->cap = nc;
}

static void emit8(buf_t *b, uint8_t v) {
    buf_reserve(b, 1);
    b->data[b->len++] = v;
}

static void emit16(buf_t *b, uint16_t hw) {
    buf_reserve(b, 2);
    b->data[b->len++] = (uint8_t)(hw & 0xFFu);
    b->data[b->len++] = (uint8_t)((hw >> 8) & 0xFFu);
}

static void emit32_inst(buf_t *b, uint16_t hw1, uint16_t hw2) {
    emit16(b, hw1);
    emit16(b, hw2);
}

static void emit32_le(buf_t *b, uint32_t v) {
    buf_reserve(b, 4);
    b->data[b->len++] = (uint8_t)(v & 0xFFu);
    b->data[b->len++] = (uint8_t)((v >> 8) & 0xFFu);
    b->data[b->len++] = (uint8_t)((v >> 16) & 0xFFu);
    b->data[b->len++] = (uint8_t)((v >> 24) & 0xFFu);
}

static void patch16(buf_t *b, uint32_t off, uint16_t hw) {
    b->data[off]     = (uint8_t)(hw & 0xFFu);
    b->data[off + 1] = (uint8_t)((hw >> 8) & 0xFFu);
}

static void patch32_le(buf_t *b, uint32_t off, uint32_t v) {
    b->data[off]     = (uint8_t)(v & 0xFFu);
    b->data[off + 1] = (uint8_t)((v >> 8) & 0xFFu);
    b->data[off + 2] = (uint8_t)((v >> 16) & 0xFFu);
    b->data[off + 3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void align_code(buf_t *b, uint32_t al) {
    while (al > 1 && (b->len & (al - 1u)) != 0) {
        if ((b->len & 1u) == 0 && (b->len + 2u) <= ((b->len + al - 1u) & ~(al - 1u))) {
            emit16(b, 0xBF00u); // NOP
        } else {
            emit8(b, 0);
        }
    }
}

static void align_zero(buf_t *b, uint32_t al) {
    while (al > 1 && (b->len & (al - 1u)) != 0) emit8(b, 0);
}

// ---- Thumb-2 分岐/即値エンコーダ ----
enum {
    COND_EQ = 0x0, COND_NE = 0x1, COND_CS = 0x2, COND_CC = 0x3,
    COND_MI = 0x4, COND_PL = 0x5, COND_VS = 0x6, COND_VC = 0x7,
    COND_HI = 0x8, COND_LS = 0x9, COND_GE = 0xA, COND_LT = 0xB,
    COND_GT = 0xC, COND_LE = 0xD
};

static void t_movw(buf_t *b, int rd, uint16_t imm16) {
    uint16_t imm4 = (imm16 >> 12) & 0xFu;
    uint16_t i    = (imm16 >> 11) & 1u;
    uint16_t imm3 = (imm16 >> 8) & 7u;
    uint16_t imm8 = imm16 & 0xFFu;
    emit32_inst(b, (uint16_t)(0xF240u | (i << 10) | imm4),
                   (uint16_t)((imm3 << 12) | ((uint16_t)rd << 8) | imm8));
}

static void t_movt(buf_t *b, int rd, uint16_t imm16) {
    uint16_t imm4 = (imm16 >> 12) & 0xFu;
    uint16_t i    = (imm16 >> 11) & 1u;
    uint16_t imm3 = (imm16 >> 8) & 7u;
    uint16_t imm8 = imm16 & 0xFFu;
    emit32_inst(b, (uint16_t)(0xF2C0u | (i << 10) | imm4),
                   (uint16_t)((imm3 << 12) | ((uint16_t)rd << 8) | imm8));
}

static void t_mov_imm32(buf_t *b, int rd, uint32_t val) {
    if (val <= 255u && rd < 8) {
        emit16(b, (uint16_t)(0x2000u | ((uint16_t)rd << 8) | val));
    } else if (val <= 0xFFFFu) {
        t_movw(b, rd, (uint16_t)val);
    } else {
        t_movw(b, rd, (uint16_t)(val & 0xFFFFu));
        t_movt(b, rd, (uint16_t)(val >> 16));
    }
}

static void t_addw(buf_t *b, int rd, int rn, uint32_t imm12) {
    uint16_t i    = (uint16_t)((imm12 >> 11) & 1u);
    uint16_t imm3 = (uint16_t)((imm12 >> 8) & 7u);
    uint16_t imm8 = (uint16_t)(imm12 & 0xFFu);
    emit32_inst(b, (uint16_t)(0xF200u | (i << 10) | (uint16_t)rn),
                   (uint16_t)((imm3 << 12) | ((uint16_t)rd << 8) | imm8));
}

static void t_subw(buf_t *b, int rd, int rn, uint32_t imm12) {
    uint16_t i    = (uint16_t)((imm12 >> 11) & 1u);
    uint16_t imm3 = (uint16_t)((imm12 >> 8) & 7u);
    uint16_t imm8 = (uint16_t)(imm12 & 0xFFu);
    emit32_inst(b, (uint16_t)(0xF2A0u | (i << 10) | (uint16_t)rn),
                   (uint16_t)((imm3 << 12) | ((uint16_t)rd << 8) | imm8));
}

// Thumb-2 modified immediate (12-bit i:imm3:imm8) エンコード判定
static bool encode_t2_mod_imm(uint32_t val, uint32_t *out_i, uint32_t *out_imm3, uint32_t *out_imm8) {
    if (val <= 0xFFu) {
        *out_i = 0; *out_imm3 = 0; *out_imm8 = val;
        return true;
    }
    uint32_t lo = val & 0xFFu;
    if (val == ((lo << 16) | lo)) {
        *out_i = 0; *out_imm3 = 1; *out_imm8 = lo;
        return true;
    }
    uint32_t hi = (val >> 8) & 0xFFu;
    if (val == ((hi << 24) | (hi << 8))) {
        *out_i = 0; *out_imm3 = 2; *out_imm8 = hi;
        return true;
    }
    if (val == ((lo << 24) | (lo << 16) | (lo << 8) | lo)) {
        *out_i = 0; *out_imm3 = 3; *out_imm8 = lo;
        return true;
    }
    for (int rot = 8; rot < 32; rot++) {
        uint32_t r = (val << rot) | (val >> (32 - rot));
        if ((r & 0xFFFFFF00u) == 0 && (r & 0x80u) != 0) {
            uint32_t enc = ((uint32_t)rot << 7) | (r & 0x7Fu);
            *out_i    = (enc >> 11) & 1u;
            *out_imm3 = (enc >> 8) & 7u;
            *out_imm8 = enc & 0xFFu;
            return true;
        }
    }
    return false;
}

static void patch_bw(buf_t *b, uint32_t inst_off, uint32_t target_off, bool is_bl) {
    int32_t diff = (int32_t)target_off - (int32_t)(inst_off + 4u);
    uint32_t u = (uint32_t)diff;
    uint16_t S     = (uint16_t)((u >> 24) & 1u);
    uint16_t I1    = (uint16_t)((u >> 23) & 1u);
    uint16_t I2    = (uint16_t)((u >> 22) & 1u);
    uint16_t J1    = (uint16_t)((~(I1 ^ S)) & 1u);
    uint16_t J2    = (uint16_t)((~(I2 ^ S)) & 1u);
    uint16_t imm10 = (uint16_t)((u >> 12) & 0x3FFu);
    uint16_t imm11 = (uint16_t)((u >> 1) & 0x7FFu);
    uint16_t hw1   = (uint16_t)(0xF000u | (S << 10) | imm10);
    uint16_t hw2   = (uint16_t)((is_bl ? 0xD000u : 0x9000u) | (J1 << 13) | (J2 << 11) | imm11);
    patch16(b, inst_off, hw1);
    patch16(b, inst_off + 2u, hw2);
}

static void patch_bcond_w(buf_t *b, uint32_t inst_off, uint32_t target_off, int cond) {
    int32_t diff = (int32_t)target_off - (int32_t)(inst_off + 4u);
    uint32_t u = (uint32_t)diff;
    uint16_t S     = (uint16_t)((u >> 20) & 1u);
    uint16_t J2    = (uint16_t)((u >> 19) & 1u);
    uint16_t J1    = (uint16_t)((u >> 18) & 1u);
    uint16_t imm6  = (uint16_t)((u >> 12) & 0x3Fu);
    uint16_t imm11 = (uint16_t)((u >> 1) & 0x7FFu);
    uint16_t hw1   = (uint16_t)(0xF000u | (S << 10) | ((uint16_t)(cond & 0xF) << 6) | imm6);
    uint16_t hw2   = (uint16_t)(0x8000u | (J1 << 13) | (J2 << 11) | imm11);
    patch16(b, inst_off, hw1);
    patch16(b, inst_off + 2u, hw2);
}

static void patch_ldr_pc(buf_t *b, uint32_t inst_off, uint32_t lit_off, int rt) {
    uint32_t base = (inst_off + 4u) & ~3u;
    int32_t diff = (int32_t)lit_off - (int32_t)base;
    uint16_t U = (diff >= 0) ? 1u : 0u;
    uint32_t mag = (diff >= 0) ? (uint32_t)diff : (uint32_t)(-diff);
    patch16(b, inst_off, (uint16_t)(0xF85Fu | (U << 7)));
    patch16(b, inst_off + 2u, (uint16_t)(((uint16_t)rt << 12) | (mag & 0xFFFu)));
}

static void patch_adr_w(buf_t *b, uint32_t inst_off, uint32_t target_off, int rd) {
    uint32_t base = (inst_off + 4u) & ~3u;
    int32_t diff = (int32_t)target_off - (int32_t)base;
    bool sub = diff < 0;
    uint32_t mag = sub ? (uint32_t)(-diff) : (uint32_t)diff;
    uint16_t i    = (uint16_t)((mag >> 11) & 1u);
    uint16_t imm3 = (uint16_t)((mag >> 8) & 7u);
    uint16_t imm8 = (uint16_t)(mag & 0xFFu);
    patch16(b, inst_off, (uint16_t)((sub ? 0xF2AFu : 0xF20Fu) | (i << 10)));
    patch16(b, inst_off + 2u, (uint16_t)((imm3 << 12) | ((uint16_t)rd << 8) | imm8));
}

// ---- ARMv8-M コプロセッサ命令エンコーダ（RP2350 DCP CP4 用）----
static void emit_cdp(buf_t *b, bool is2, int cp, int opc1, int crd, int crn, int crm, int opc2) {
    uint16_t hw1 = (uint16_t)((is2 ? 0xFE00u : 0xEE00u) | (((uint16_t)opc1 & 0xFu) << 4) | ((uint16_t)crn & 0xFu));
    uint16_t hw2 = (uint16_t)((((uint16_t)crd & 0xFu) << 12) | (((uint16_t)cp & 0xFu) << 8) |
                              (((uint16_t)opc2 & 7u) << 5) | ((uint16_t)crm & 0xFu));
    emit32_inst(b, hw1, hw2);
}

static void emit_mrc_mcr(buf_t *b, bool is_mrc, bool is2, int cp, int opc1, int rt, int crn, int crm, int opc2) {
    uint16_t base = is_mrc ? (is2 ? 0xFE10u : 0xEE10u) : (is2 ? 0xFE00u : 0xEE00u);
    uint16_t hw1 = (uint16_t)(base | (((uint16_t)opc1 & 7u) << 5) | ((uint16_t)crn & 0xFu));
    uint16_t hw2 = (uint16_t)((((uint16_t)rt & 0xFu) << 12) | (((uint16_t)cp & 0xFu) << 8) |
                              (((uint16_t)opc2 & 7u) << 5) | 0x10u | ((uint16_t)crm & 0xFu));
    emit32_inst(b, hw1, hw2);
}

static void emit_mrrc_mcrr(buf_t *b, bool is_mrrc, bool is2, int cp, int opc1, int rt, int rt2, int crm) {
    uint16_t base = is_mrrc ? (is2 ? 0xFC50u : 0xEC50u) : (is2 ? 0xFC40u : 0xEC40u);
    uint16_t hw1 = (uint16_t)(base | ((uint16_t)rt2 & 0xFu));
    uint16_t hw2 = (uint16_t)((((uint16_t)rt & 0xFu) << 12) | (((uint16_t)cp & 0xFu) << 8) |
                              (((uint16_t)opc1 & 0xFu) << 4) | ((uint16_t)crm & 0xFu));
    emit32_inst(b, hw1, hw2);
}

// ---- シンボル / Fixup / マクロ管理 ----
typedef struct {
    char *name;
    uint32_t addr;
    bool is_const;  // .equ 定数
    bool is_func;   // .thumb_func 等（絶対アドレス取得時に Thumb ビット付与可）
} sym_t;

typedef struct {
    int num;
    uint32_t addr;
} local_lbl_t;

typedef enum {
    FX_B,
    FX_BL,
    FX_BCOND,
    FX_CBZ,
    FX_ADR,
    FX_LDR_LIT,
    FX_WORD_ABS
} fix_kind_t;

typedef struct {
    fix_kind_t kind;
    uint32_t inst_off;
    char *sym;
    int32_t addend;
    int cond;   // BCOND 用 / CBZ の場合は nz フラグ
    int reg;    // ADR / LDR_LIT / CBZ 用
    int line;
    int local_num;  // >=0 なら数値ローカルラベル (1f / 1b)
    bool local_fwd;
} fixup_t;

typedef struct {
    uint32_t inst_off;
    int rt;
    uint32_t imm;
    char *sym;      // 非 NULL ならシンボルのアドレスをリテラルプールに書く
    int line;
} lit_pool_t;

#define MAX_MACRO_PARAMS 16
#define MAX_MACRO_LINES  48

typedef struct macro_def {
    struct macro_def *next;
    char *name;
    char *params[MAX_MACRO_PARAMS];
    int n_params;
    char *lines[MAX_MACRO_LINES];
    int n_lines;
} macro_def_t;

typedef struct {
    buf_t img;
    sym_t *syms;
    int n_syms, cap_syms;
    local_lbl_t *llbls;
    int n_llbls, cap_llbls;
    fixup_t *fixups;
    int n_fixups, cap_fixups;
    lit_pool_t *lits;
    int n_lits, cap_lits;
    uint32_t *relocs;
    uint32_t n_relocs, cap_relocs;
    macro_def_t *macros;

    bool raw_mode;
    sgas_obj_t *obj; // -c のとき（raw_mode も立てる: 頭と実行時を付けない）
    uint32_t align;
    bool has_error;
    bool in_data;
    const char *filename;

    // 組み込みランタイムアドレス (.sgx モード用)
    uint32_t addr_sgx_api_var;
    uint32_t addr_rt_api;
    uint32_t addr_rt_putchar;
    uint32_t addr_rt_puts;
    uint32_t addr_rt_putint;
    uint32_t addr_rt_printf;
} as_ctx_t;

static void as_err(as_ctx_t *c, int line, const char *fmt, ...) {
    if (c->has_error) return;
    c->has_error = true;
    char msg[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (c->filename && line > 0) sgas_errf("sgas: %s:%d: error: %s\n", c->filename, line, msg);
    else sgas_errf("sgas: error: %s\n", msg);
}

static void reloc_push(as_ctx_t *c, uint32_t off) {
    if (c->n_relocs >= c->cap_relocs) {
        uint32_t nc = c->cap_relocs ? c->cap_relocs * 2u : 64u;
        uint32_t *nr = (uint32_t *)realloc(c->relocs, nc * sizeof(uint32_t));
        if (!nr) return;
        c->relocs = nr; c->cap_relocs = nc;
    }
    c->relocs[c->n_relocs++] = off;
}

static void define_sym(as_ctx_t *c, const char *name, uint32_t addr, bool is_const, bool is_func) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) {
            c->syms[i].addr = addr;
            c->syms[i].is_const = is_const;
            c->syms[i].is_func = is_func;
            return;
        }
    }
    if (c->n_syms >= c->cap_syms) {
        int nc = c->cap_syms ? c->cap_syms * 2 : 64;
        sym_t *ns = (sym_t *)realloc(c->syms, (size_t)nc * sizeof(sym_t));
        if (!ns) return;
        c->syms = ns; c->cap_syms = nc;
    }
    c->syms[c->n_syms].name = xstrdup(name);
    c->syms[c->n_syms].addr = addr;
    c->syms[c->n_syms].is_const = is_const;
    c->syms[c->n_syms].is_func = is_func;
    c->n_syms++;
}

static sym_t *find_sym(as_ctx_t *c, const char *name) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) return &c->syms[i];
    }
    return NULL;
}

static void add_local_lbl(as_ctx_t *c, int num, uint32_t addr) {
    if (c->n_llbls >= c->cap_llbls) {
        int nc = c->cap_llbls ? c->cap_llbls * 2 : 32;
        local_lbl_t *nl = (local_lbl_t *)realloc(c->llbls, (size_t)nc * sizeof(local_lbl_t));
        if (!nl) return;
        c->llbls = nl; c->cap_llbls = nc;
    }
    c->llbls[c->n_llbls].num = num;
    c->llbls[c->n_llbls].addr = addr;
    c->n_llbls++;
}

static void add_fixup(as_ctx_t *c, fix_kind_t kind, uint32_t off, const char *sym,
                      int32_t addend, int cond, int reg, int line) {
    if (c->n_fixups >= c->cap_fixups) {
        int nc = c->cap_fixups ? c->cap_fixups * 2 : 64;
        fixup_t *nf = (fixup_t *)realloc(c->fixups, (size_t)nc * sizeof(fixup_t));
        if (!nf) return;
        c->fixups = nf; c->cap_fixups = nc;
    }
    fixup_t *fx = &c->fixups[c->n_fixups++];
    memset(fx, 0, sizeof(*fx));
    fx->kind = kind;
    fx->inst_off = off;
    fx->addend = addend;
    fx->cond = cond;
    fx->reg = reg;
    fx->line = line;
    fx->local_num = -1;
    // 数値ローカルラベル参照 (1f / 1b) チェック
    if (sym && isdigit((unsigned char)sym[0])) {
        size_t l = strlen(sym);
        if (l >= 2 && (sym[l - 1] == 'f' || sym[l - 1] == 'F' || sym[l - 1] == 'b' || sym[l - 1] == 'B')) {
            bool all_dig = true;
            for (size_t i = 0; i + 1 < l; i++) {
                if (!isdigit((unsigned char)sym[i])) { all_dig = false; break; }
            }
            if (all_dig) {
                fx->local_num = atoi(sym);
                fx->local_fwd = (sym[l - 1] == 'f' || sym[l - 1] == 'F');
                return;
            }
        }
    }
    fx->sym = sym ? xstrdup(sym) : NULL;
}

static void add_lit_req(as_ctx_t *c, uint32_t inst_off, int rt, uint32_t imm, const char *sym, int line) {
    if (c->n_lits >= c->cap_lits) {
        int nc = c->cap_lits ? c->cap_lits * 2 : 32;
        lit_pool_t *nl = (lit_pool_t *)realloc(c->lits, (size_t)nc * sizeof(lit_pool_t));
        if (!nl) return;
        c->lits = nl; c->cap_lits = nc;
    }
    lit_pool_t *lq = &c->lits[c->n_lits++];
    lq->inst_off = inst_off;
    lq->rt = rt;
    lq->imm = imm;
    lq->sym = sym ? xstrdup(sym) : NULL;
    lq->line = line;
}

static void flush_lit_pool(as_ctx_t *c) {
    if (c->n_lits == 0) return;
    align_zero(&c->img, 4);
    for (int i = 0; i < c->n_lits; i++) {
        uint32_t loff = c->img.len;
        emit32_le(&c->img, c->lits[i].imm);
        patch_ldr_pc(&c->img, c->lits[i].inst_off, loff, c->lits[i].rt);
        if (c->lits[i].sym) {
            add_fixup(c, FX_WORD_ABS, loff, c->lits[i].sym, 0, 0, 0, c->lits[i].line);
            free(c->lits[i].sym);
        }
    }
    c->n_lits = 0;
}

// ---- 組み込み RP2350 DCP マクロ定義 ----
static const char *const k_builtin_dcp_macros =
    // 低レベル DCP 命令マクロ (全 73 種, CP4)
    ".macro INIT\n cdp p4, #0, c0, c0, c0, #0\n.endm\n"
    ".macro ADD0\n cdp p4, #0, c0, c0, c1, #0\n.endm\n"
    ".macro ADD1\n cdp p4, #1, c0, c0, c1, #0\n.endm\n"
    ".macro SUB1\n cdp p4, #1, c0, c0, c1, #1\n.endm\n"
    ".macro SQR0\n cdp p4, #2, c0, c0, c1, #0\n.endm\n"
    ".macro NORM\n cdp p4, #8, c0, c0, c2, #0\n.endm\n"
    ".macro NRDF\n cdp p4, #8, c0, c0, c2, #1\n.endm\n"
    ".macro NRDD\n cdp p4, #8, c0, c0, c0, #1\n.endm\n"
    ".macro NTDC\n cdp p4, #8, c0, c0, c0, #2\n.endm\n"
    ".macro NRDC\n cdp p4, #8, c0, c0, c0, #3\n.endm\n"
    ".macro WXMD rl, rh\n mcrr p4, #0, \\rl, \\rh, c0\n.endm\n"
    ".macro WYMD rl, rh\n mcrr p4, #0, \\rl, \\rh, c1\n.endm\n"
    ".macro WEFD rl, rh\n mcrr p4, #0, \\rl, \\rh, c2\n.endm\n"
    ".macro WXUP rl, rh\n mcrr p4, #1, \\rl, \\rh, c0\n.endm\n"
    ".macro WYUP rl, rh\n mcrr p4, #1, \\rl, \\rh, c1\n.endm\n"
    ".macro WXYU rl, rh\n mcrr p4, #1, \\rl, \\rh, c2\n.endm\n"
    ".macro WXMS rl, rh\n mcrr p4, #2, \\rl, \\rh, c0\n.endm\n"
    ".macro WXMO rl, rh\n mcrr p4, #3, \\rl, \\rh, c0\n.endm\n"
    ".macro WXDD rl, rh\n mcrr p4, #4, \\rl, \\rh, c0\n.endm\n"
    ".macro WXDQ rl, rh\n mcrr p4, #5, \\rl, \\rh, c0\n.endm\n"
    ".macro WXUC rl, rh\n mcrr p4, #6, \\rl, \\rh, c0\n.endm\n"
    ".macro WXIC rl, rh\n mcrr p4, #7, \\rl, \\rh, c0\n.endm\n"
    ".macro WXDC rl, rh\n mcrr p4, #8, \\rl, \\rh, c0\n.endm\n"
    ".macro WXFC rl, rh\n mcrr p4, #9, \\rl, \\rh, c2\n.endm\n"
    ".macro WXFM rl, rh\n mcrr p4, #10, \\rl, \\rh, c0\n.endm\n"
    ".macro WXFD rl, rh\n mcrr p4, #11, \\rl, \\rh, c0\n.endm\n"
    ".macro WXFQ rl, rh\n mcrr p4, #12, \\rl, \\rh, c0\n.endm\n"
    ".macro RXVD rt\n mrc p4, #0, \\rt, c0, c0, #0\n.endm\n"
    ".macro RCMP rt\n mrc p4, #0, \\rt, c0, c0, #1\n.endm\n"
    ".macro RDFA rt\n mrc p4, #0, \\rt, c0, c2, #0\n.endm\n"
    ".macro RDFS rt\n mrc p4, #0, \\rt, c0, c2, #1\n.endm\n"
    ".macro RDFM rt\n mrc p4, #0, \\rt, c0, c2, #2\n.endm\n"
    ".macro RDFD rt\n mrc p4, #0, \\rt, c0, c2, #3\n.endm\n"
    ".macro RDFQ rt\n mrc p4, #0, \\rt, c0, c2, #4\n.endm\n"
    ".macro RDFG rt\n mrc p4, #0, \\rt, c0, c2, #5\n.endm\n"
    ".macro RDIC rt\n mrc p4, #0, \\rt, c0, c3, #0\n.endm\n"
    ".macro RDUC rt\n mrc p4, #0, \\rt, c0, c3, #1\n.endm\n"
    ".macro RXMD rl, rh\n mrrc p4, #0, \\rl, \\rh, c8\n.endm\n"
    ".macro RYMD rl, rh\n mrrc p4, #0, \\rl, \\rh, c9\n.endm\n"
    ".macro REFD rl, rh\n mrrc p4, #0, \\rl, \\rh, c10\n.endm\n"
    ".macro RXMS rl, rh, s\n mrrc p4, #\\s, \\rl, \\rh, c4\n.endm\n"
    ".macro RYMS rl, rh, s\n mrrc p4, #\\s, \\rl, \\rh, c5\n.endm\n"
    ".macro RXYH rl, rh\n mrrc p4, #1, \\rl, \\rh, c1\n.endm\n"
    ".macro RYMR rl, rh\n mrrc p4, #2, \\rl, \\rh, c1\n.endm\n"
    ".macro RXMQ rl, rh\n mrrc p4, #4, \\rl, \\rh, c1\n.endm\n"
    ".macro RDDA rl, rh\n mrrc p4, #1, \\rl, \\rh, c0\n.endm\n"
    ".macro RDDS rl, rh\n mrrc p4, #3, \\rl, \\rh, c0\n.endm\n"
    ".macro RDDM rl, rh\n mrrc p4, #5, \\rl, \\rh, c0\n.endm\n"
    ".macro RDDD rl, rh\n mrrc p4, #7, \\rl, \\rh, c0\n.endm\n"
    ".macro RDDQ rl, rh\n mrrc p4, #9, \\rl, \\rh, c0\n.endm\n"
    ".macro RDDG rl, rh\n mrrc p4, #11, \\rl, \\rh, c0\n.endm\n"
    // 非破壊読み出し (P* 系 24 種: mrc2 / mrrc2)
    ".macro PXVD rt\n mrc2 p4, #0, \\rt, c0, c0, #0\n.endm\n"
    ".macro PCMP rt\n mrc2 p4, #0, \\rt, c0, c0, #1\n.endm\n"
    ".macro PDFA rt\n mrc2 p4, #0, \\rt, c0, c2, #0\n.endm\n"
    ".macro PDFS rt\n mrc2 p4, #0, \\rt, c0, c2, #1\n.endm\n"
    ".macro PDFM rt\n mrc2 p4, #0, \\rt, c0, c2, #2\n.endm\n"
    ".macro PDFD rt\n mrc2 p4, #0, \\rt, c0, c2, #3\n.endm\n"
    ".macro PDFQ rt\n mrc2 p4, #0, \\rt, c0, c2, #4\n.endm\n"
    ".macro PDFG rt\n mrc2 p4, #0, \\rt, c0, c2, #5\n.endm\n"
    ".macro PDIC rt\n mrc2 p4, #0, \\rt, c0, c3, #0\n.endm\n"
    ".macro PDUC rt\n mrc2 p4, #0, \\rt, c0, c3, #1\n.endm\n"
    ".macro PXMD rl, rh\n mrrc2 p4, #0, \\rl, \\rh, c8\n.endm\n"
    ".macro PYMD rl, rh\n mrrc2 p4, #0, \\rl, \\rh, c9\n.endm\n"
    ".macro PEFD rl, rh\n mrrc2 p4, #0, \\rl, \\rh, c10\n.endm\n"
    ".macro PXMS rl, rh, s\n mrrc2 p4, #\\s, \\rl, \\rh, c4\n.endm\n"
    ".macro PYMS rl, rh, s\n mrrc2 p4, #\\s, \\rl, \\rh, c5\n.endm\n"
    ".macro PXYH rl, rh\n mrrc2 p4, #1, \\rl, \\rh, c1\n.endm\n"
    ".macro PYMR rl, rh\n mrrc2 p4, #2, \\rl, \\rh, c1\n.endm\n"
    ".macro PXMQ rl, rh\n mrrc2 p4, #4, \\rl, \\rh, c1\n.endm\n"
    ".macro PDDA rl, rh\n mrrc2 p4, #1, \\rl, \\rh, c0\n.endm\n"
    ".macro PDDS rl, rh\n mrrc2 p4, #3, \\rl, \\rh, c0\n.endm\n"
    ".macro PDDM rl, rh\n mrrc2 p4, #5, \\rl, \\rh, c0\n.endm\n"
    ".macro PDDD rl, rh\n mrrc2 p4, #7, \\rl, \\rh, c0\n.endm\n"
    ".macro PDDQ rl, rh\n mrrc2 p4, #9, \\rl, \\rh, c0\n.endm\n"
    ".macro PDDG rl, rh\n mrrc2 p4, #11, \\rl, \\rh, c0\n.endm\n"
    // 高レベル DCP 複合演算マクロ (dcp_* および pico-sdk 互換 dcp_*_m)
    ".macro dcp_fadd rz, rx, ry\n WXYU \\rx, \\ry\n ADD0\n ADD1\n NRDF\n RDFA \\rz\n.endm\n"
    ".macro dcp_fadd_m rz, rx, ry\n dcp_fadd \\rz, \\rx, \\ry\n.endm\n"
    ".macro dcp_fsub rz, rx, ry\n WXYU \\rx, \\ry\n ADD0\n SUB1\n NRDF\n RDFS \\rz\n.endm\n"
    ".macro dcp_fsub_m rz, rx, ry\n dcp_fsub \\rz, \\rx, \\ry\n.endm\n"
    ".macro dcp_fmul rz, rx, ry, ra, rb\n WXYU \\rx, \\ry\n RXYH \\ra, \\rb\n umull \\ra, \\rb, \\ra, \\rb\n WXFM \\ra, \\rb\n NRDF\n RDFM \\rz\n.endm\n"
    ".macro dcp_fmul_m rz, rx, ry, ra, rb\n dcp_fmul \\rz, \\rx, \\ry, \\ra, \\rb\n.endm\n"
    ".macro dcp_fxprod rzl, rzh, rx, ry, ra, rb\n WXYU \\rx, \\ry\n RXYH \\ra, \\rb\n umull \\ra, \\rb, \\ra, \\rb\n WXMO \\ra, \\rb\n NRDD\n RDDM \\rzl, \\rzh\n.endm\n"
    ".macro dcp_fxprod_m rzl, rzh, rx, ry, ra, rb\n dcp_fxprod \\rzl, \\rzh, \\rx, \\ry, \\ra, \\rb\n.endm\n"
    ".macro dcp_fclassify rz, rx\n WXYU \\rx, \\rx\n RXVD \\rz\n.endm\n"
    ".macro dcp_fclassify_m rz, rx\n dcp_fclassify \\rz, \\rx\n.endm\n"
    ".macro dcp_fcmp rz, rx, ry\n WXYU \\rx, \\ry\n ADD0\n RCMP \\rz\n.endm\n"
    ".macro dcp_fcmp_m rz, rx, ry\n dcp_fcmp \\rz, \\rx, \\ry\n.endm\n"
    ".macro dcp_dadd rzl, rzh, rxl, rxh, ryl, ryh\n WXUP \\rxl, \\rxh\n WYUP \\ryl, \\ryh\n ADD0\n ADD1\n NRDD\n RDDA \\rzl, \\rzh\n.endm\n"
    ".macro dcp_dadd_m rzl, rzh, rxl, rxh, ryl, ryh\n dcp_dadd \\rzl, \\rzh, \\rxl, \\rxh, \\ryl, \\ryh\n.endm\n"
    ".macro dcp_dsub rzl, rzh, rxl, rxh, ryl, ryh\n WXUP \\rxl, \\rxh\n WYUP \\ryl, \\ryh\n ADD0\n SUB1\n NRDD\n RDDS \\rzl, \\rzh\n.endm\n"
    ".macro dcp_dsub_m rzl, rzh, rxl, rxh, ryl, ryh\n dcp_dsub \\rzl, \\rzh, \\rxl, \\rxh, \\ryl, \\ryh\n.endm\n"
    ".macro dcp_dclassify rz, rxl, rxh\n WXUP \\rxl, \\rxh\n RXVD \\rz\n.endm\n"
    ".macro dcp_dclassify_m rz, rxl, rxh\n dcp_dclassify \\rz, \\rxl, \\rxh\n.endm\n"
    ".macro dcp_dcmp rz, rxl, rxh, ryl, ryh\n WXUP \\rxl, \\rxh\n WYUP \\ryl, \\ryh\n ADD0\n RCMP \\rz\n.endm\n"
    ".macro dcp_dcmp_m rz, rxl, rxh, ryl, ryh\n dcp_dcmp \\rz, \\rxl, \\rxh, \\ryl, \\ryh\n.endm\n"
    ".macro dcp_float2double rzl, rzh, rx\n WXYU \\rx, \\rx\n NRDD\n RDDG \\rzl, \\rzh\n.endm\n"
    ".macro dcp_float2double_m rzl, rzh, rx\n dcp_float2double \\rzl, \\rzh, \\rx\n.endm\n"
    ".macro dcp_double2float rz, rxl, rxh\n WXUP \\rxl, \\rxh\n NRDF\n RDFG \\rz\n.endm\n"
    ".macro dcp_double2float_m rz, rxl, rxh\n dcp_double2float \\rz, \\rxl, \\rxh\n.endm\n"
    ".macro dcp_int2double rzl, rzh, rx\n WXIC \\rx, \\rx\n ADD0\n SUB1\n NRDD\n RDDS \\rzl, \\rzh\n.endm\n"
    ".macro dcp_int2double_m rzl, rzh, rx\n dcp_int2double \\rzl, \\rzh, \\rx\n.endm\n"
    ".macro dcp_uint2double rzl, rzh, rx\n WXUC \\rx, \\rx\n ADD0\n SUB1\n NRDD\n RDDS \\rzl, \\rzh\n.endm\n"
    ".macro dcp_uint2double_m rzl, rzh, rx\n dcp_uint2double \\rzl, \\rzh, \\rx\n.endm\n"
    ".macro dcp_int2float rz, rx\n WXIC \\rx, \\rx\n ADD0\n SUB1\n NRDF\n RDFS \\rz\n.endm\n"
    ".macro dcp_int2float_m rz, rx\n dcp_int2float \\rz, \\rx\n.endm\n"
    ".macro dcp_uint2float rz, rx\n WXUC \\rx, \\rx\n ADD0\n SUB1\n NRDF\n RDFS \\rz\n.endm\n"
    ".macro dcp_uint2float_m rz, rx\n dcp_uint2float \\rz, \\rx\n.endm\n"
    ".macro dcp_double2int rz, rxl, rxh\n WXDC \\rxl, \\rxh\n ADD0\n ADD1\n NTDC\n RDIC \\rz\n.endm\n"
    ".macro dcp_double2int_m rz, rxl, rxh\n dcp_double2int \\rz, \\rxl, \\rxh\n.endm\n"
    ".macro dcp_double2uint rz, rxl, rxh\n WXDC \\rxl, \\rxh\n ADD0\n ADD1\n NTDC\n RDUC \\rz\n.endm\n"
    ".macro dcp_double2uint_m rz, rxl, rxh\n dcp_double2uint \\rz, \\rxl, \\rxh\n.endm\n"
    ".macro dcp_double2int_r rz, rxl, rxh\n WXDC \\rxl, \\rxh\n ADD0\n ADD1\n NRDC\n RDIC \\rz\n.endm\n"
    ".macro dcp_double2int_r_m rz, rxl, rxh\n dcp_double2int_r \\rz, \\rxl, \\rxh\n.endm\n"
    ".macro dcp_double2uint_r rz, rxl, rxh\n WXDC \\rxl, \\rxh\n ADD0\n ADD1\n NRDC\n RDUC \\rz\n.endm\n"
    ".macro dcp_double2uint_r_m rz, rxl, rxh\n dcp_double2uint_r \\rz, \\rxl, \\rxh\n.endm\n"
    ".macro dcp_float2int rz, rx\n WXFC \\rx, \\rx\n ADD0\n ADD1\n NTDC\n RDIC \\rz\n.endm\n"
    ".macro dcp_float2int_m rz, rx\n dcp_float2int \\rz, \\rx\n.endm\n"
    ".macro dcp_float2uint rz, rx\n WXFC \\rx, \\rx\n ADD0\n ADD1\n NTDC\n RDUC \\rz\n.endm\n"
    ".macro dcp_float2uint_m rz, rx\n dcp_float2uint \\rz, \\rx\n.endm\n";

// ---- 文字列・オペランドパースヘルパ ----
static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
    return s;
}

static void strip_comment(char *s) {
    bool in_str = false;
    char q = 0;
    for (char *p = s; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) in_str = false;
            continue;
        }
        if (*p == '"' || *p == '\'') { in_str = true; q = *p; continue; }
        if (*p == '@' || *p == ';' || (p[0] == '/' && p[1] == '/')) {
            *p = '\0';
            return;
        }
    }
}

// カンマ区切りオペランド分割（[ ... ] や { ... } や "..." の中のカンマは無視）
static int split_operands(char *s, char **out, int max_ops) {
    int n = 0;
    char *p = s;
    while (*p && n < max_ops) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char *start = p;
        int brk = 0, brc = 0;
        bool in_str = false;
        while (*p) {
            if (in_str) {
                if (*p == '\\' && p[1]) { p += 2; continue; }
                if (*p == '"') in_str = false;
                p++; continue;
            }
            if (*p == '"') { in_str = true; p++; continue; }
            if (*p == '[') brk++;
            else if (*p == ']') brk--;
            else if (*p == '{') brc++;
            else if (*p == '}') brc--;
            else if (*p == ',' && brk == 0 && brc == 0) {
                *p++ = '\0';
                break;
            }
            p++;
        }
        out[n++] = trim_ws(start);
    }
    return n;
}

static int parse_reg(const char *s) {
    if (!s || !*s) return -1;
    if (ci_cmp(s, "sp") == 0) return 13;
    if (ci_cmp(s, "lr") == 0) return 14;
    if (ci_cmp(s, "pc") == 0) return 15;
    if (ci_cmp(s, "ip") == 0) return 12;
    if (ci_cmp(s, "fp") == 0) return 11;
    if (ci_cmp(s, "sl") == 0) return 10;
    if ((s[0] == 'r' || s[0] == 'R') && isdigit((unsigned char)s[1])) {
        char *end = NULL;
        long v = strtol(s + 1, &end, 10);
        if (end && *end == '\0' && v >= 0 && v <= 15) return (int)v;
    }
    return -1;
}

static int parse_sreg(const char *s) {
    if (!s || (s[0] != 's' && s[0] != 'S') || !isdigit((unsigned char)s[1])) return -1;
    char *end = NULL;
    long v = strtol(s + 1, &end, 10);
    if (end && *end == '\0' && v >= 0 && v <= 31) return (int)v;
    return -1;
}

static int parse_creg(const char *s) {
    if (!s) return -1;
    if ((s[0] == 'c' || s[0] == 'C') && (s[1] == 'r' || s[1] == 'R')) s += 2;
    else if (s[0] == 'c' || s[0] == 'C') s += 1;
    else return -1;
    if (!isdigit((unsigned char)*s)) return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end && *end == '\0' && v >= 0 && v <= 15) return (int)v;
    return -1;
}

static int parse_cp(const char *s) {
    if (!s) return -1;
    if (s[0] == 'p' || s[0] == 'P') s++;
    if (!isdigit((unsigned char)*s)) return -1;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end && *end == '\0' && v >= 0 && v <= 15) return (int)v;
    return -1;
}

static bool parse_imm(as_ctx_t *c, const char *s, int64_t *out) {
    if (!s) return false;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '#') s++;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return false;
    if (s[0] == '\'' && s[1] && s[2] == '\'') {
        *out = (unsigned char)s[1];
        return true;
    }
    // 簡易加減算式 (例: sym + 4)
    char *end = NULL;
    long long v = strtoll(s, &end, 0);
    if (end != s && *end == '\0') {
        *out = (int64_t)v;
        return true;
    }
    sym_t *sym = find_sym(c, s);
    if (sym && sym->is_const) {
        *out = (int64_t)(int32_t)sym->addr;
        return true;
    }
    return false;
}

// {r0, r1, r4-r7, lr} -> ビットマスク
static bool parse_reglist(const char *s, uint16_t *out_mask) {
    if (!s || *s != '{') return false;
    const char *e = strchr(s, '}');
    if (!e) return false;
    char *inner = xstrdup_n(s + 1, (size_t)(e - (s + 1)));
    if (!inner) return false;
    uint16_t mask = 0;
    char *toks[32];
    int n = split_operands(inner, toks, 32);
    bool ok = (n > 0);
    for (int i = 0; i < n && ok; i++) {
        char *dash = strchr(toks[i], '-');
        if (dash) {
            *dash = '\0';
            int r1 = parse_reg(trim_ws(toks[i]));
            int r2 = parse_reg(trim_ws(dash + 1));
            if (r1 < 0 || r2 < 0 || r1 > r2) { ok = false; break; }
            for (int r = r1; r <= r2; r++) mask |= (uint16_t)(1u << r);
        } else {
            int r = parse_reg(trim_ws(toks[i]));
            if (r < 0) { ok = false; break; }
            mask |= (uint16_t)(1u << r);
        }
    }
    free(inner);
    *out_mask = mask;
    return ok;
}

// [rn] または [rn, #imm] または [rn, rm]
static bool parse_mem(as_ctx_t *c, const char *s, int *rn, int *rm, int32_t *imm, bool *has_rm) {
    if (!s || *s != '[') return false;
    const char *e = strchr(s, ']');
    if (!e) return false;
    char *inner = xstrdup_n(s + 1, (size_t)(e - (s + 1)));
    if (!inner) return false;
    char *ops[4];
    int n = split_operands(inner, ops, 4);
    *rn = -1; *rm = -1; *imm = 0; *has_rm = false;
    bool ok = false;
    if (n >= 1) {
        *rn = parse_reg(ops[0]);
        if (*rn >= 0) {
            ok = true;
            if (n >= 2) {
                int r2 = parse_reg(ops[1]);
                if (r2 >= 0) {
                    *rm = r2; *has_rm = true;
                } else {
                    int64_t v = 0;
                    if (parse_imm(c, ops[1], &v)) *imm = (int32_t)v;
                    else ok = false;
                }
            }
        }
    }
    free(inner);
    return ok;
}

static int parse_cond(const char *s) {
    if (ci_cmp(s, "eq") == 0) return COND_EQ;
    if (ci_cmp(s, "ne") == 0) return COND_NE;
    if (ci_cmp(s, "cs") == 0 || ci_cmp(s, "hs") == 0) return COND_CS;
    if (ci_cmp(s, "cc") == 0 || ci_cmp(s, "lo") == 0) return COND_CC;
    if (ci_cmp(s, "mi") == 0) return COND_MI;
    if (ci_cmp(s, "pl") == 0) return COND_PL;
    if (ci_cmp(s, "vs") == 0) return COND_VS;
    if (ci_cmp(s, "vc") == 0) return COND_VC;
    if (ci_cmp(s, "hi") == 0) return COND_HI;
    if (ci_cmp(s, "ls") == 0) return COND_LS;
    if (ci_cmp(s, "ge") == 0) return COND_GE;
    if (ci_cmp(s, "lt") == 0) return COND_LT;
    if (ci_cmp(s, "gt") == 0) return COND_GT;
    if (ci_cmp(s, "le") == 0) return COND_LE;
    return -1;
}

// ---- マクロ登録・検索 ----
static macro_def_t *find_macro(as_ctx_t *c, const char *name) {
    for (macro_def_t *m = c->macros; m; m = m->next) {
        if (ci_cmp(m->name, name) == 0) return m;
    }
    return NULL;
}

static void add_macro(as_ctx_t *c, macro_def_t *m) {
    m->next = c->macros;
    c->macros = m;
}

static void register_macros_from_text(as_ctx_t *c, const char *text) {
    const char *p = text;
    macro_def_t *cur = NULL;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        char *line = xstrdup_n(p, l);
        if (!line) break;
        p = nl ? nl + 1 : p + l;
        strip_comment(line);
        char *s = trim_ws(line);
        if (!*s) { free(line); continue; }
        if (!cur) {
            if (strncmp(s, ".macro", 6) == 0 && (s[6] == ' ' || s[6] == '\t')) {
                char *q = trim_ws(s + 6);
                char *sp = q;
                while (*sp && !isspace((unsigned char)*sp) && *sp != ',') sp++;
                cur = (macro_def_t *)calloc(1, sizeof(macro_def_t));
                if (cur) {
                    cur->name = xstrdup_n(q, (size_t)(sp - q));
                    char *rest = trim_ws(sp);
                    if (*rest == ',') rest = trim_ws(rest + 1);
                    if (*rest) {
                        char *ps[MAX_MACRO_PARAMS];
                        int np = split_operands(rest, ps, MAX_MACRO_PARAMS);
                        for (int i = 0; i < np; i++) cur->params[cur->n_params++] = xstrdup(ps[i]);
                    }
                }
            }
        } else {
            if (ci_cmp(s, ".endm") == 0) {
                add_macro(c, cur);
                cur = NULL;
            } else if (cur->n_lines < MAX_MACRO_LINES) {
                cur->lines[cur->n_lines++] = xstrdup(s);
            }
        }
        free(line);
    }
    if (cur) add_macro(c, cur);
}

// ---- 1 行アセンブル本体 ----
static void assemble_line(as_ctx_t *c, const char *raw_line, int line_no, int depth);

static void expand_macro_call(as_ctx_t *c, macro_def_t *m, char **args, int n_args, int line_no, int depth) {
    if (depth > 16) {
        as_err(c, line_no, "macro expansion depth exceeded for '%s'", m->name);
        return;
    }
    if (n_args != m->n_params) {
        as_err(c, line_no, "macro '%s' expects %d args, got %d", m->name, m->n_params, n_args);
        return;
    }
    for (int li = 0; li < m->n_lines && !c->has_error; li++) {
        char buf[512];
        size_t o = 0;
        const char *s = m->lines[li];
        while (*s && o + 2 < sizeof(buf)) {
            if (*s == '\\') {
                s++;
                const char *id_s = s;
                while (*s && (isalnum((unsigned char)*s) || *s == '_')) s++;
                size_t id_l = (size_t)(s - id_s);
                bool matched = false;
                for (int pi = 0; pi < m->n_params; pi++) {
                    if (strlen(m->params[pi]) == id_l && memcmp(m->params[pi], id_s, id_l) == 0) {
                        size_t al = strlen(args[pi]);
                        if (o + al < sizeof(buf) - 1) {
                            memcpy(buf + o, args[pi], al);
                            o += al;
                        }
                        matched = true;
                        break;
                    }
                }
                if (!matched && o + id_l + 1 < sizeof(buf)) {
                    buf[o++] = '\\';
                    memcpy(buf + o, id_s, id_l);
                    o += id_l;
                }
            } else {
                buf[o++] = *s++;
            }
        }
        buf[o] = '\0';
        assemble_line(c, buf, line_no, depth + 1);
    }
}

static void emit_str_bytes(buf_t *b, const char *s, bool nul_term) {
    if (*s == '"') s++;
    while (*s && *s != '"') {
        if (*s == '\\' && s[1]) {
            s++;
            switch (*s++) {
            case 'n': emit8(b, '\n'); break;
            case 'r': emit8(b, '\r'); break;
            case 't': emit8(b, '\t'); break;
            case '0': emit8(b, '\0'); break;
            case '\\': emit8(b, '\\'); break;
            case '"': emit8(b, '"'); break;
            default: emit8(b, (uint8_t)s[-1]); break;
            }
        } else {
            emit8(b, (uint8_t)*s++);
        }
    }
    if (nul_term) emit8(b, 0);
}

static void assemble_line(as_ctx_t *c, const char *raw_line, int line_no, int depth) {
    if (c->has_error) return;
    char *copy = xstrdup(raw_line);
    if (!copy) return;
    strip_comment(copy);
    char *s = trim_ws(copy);
    if (!*s) { free(copy); return; }

    // ラベル定義チェック（先頭から ':' まで空白がない場合）
    for (;;) {
        char *colon = strchr(s, ':');
        if (!colon) break;
        bool valid_lbl = (colon > s);
        for (char *q = s; q < colon; q++) {
            if (isspace((unsigned char)*q) || *q == '"' || *q == '\'') { valid_lbl = false; break; }
        }
        if (!valid_lbl) break;
        *colon = '\0';
        char *lname = trim_ws(s);
        bool all_dig = true;
        for (char *q = lname; *q; q++) if (!isdigit((unsigned char)*q)) { all_dig = false; break; }
        if (all_dig) {
            add_local_lbl(c, atoi(lname), c->img.len);
        } else {
            define_sym(c, lname, c->img.len, false, !c->in_data);
        }
        s = trim_ws(colon + 1);
        if (!*s) { free(copy); return; }
    }

    // ニーモニック（or ディレクティブ）切り出し
    char *sp = s;
    while (*sp && !isspace((unsigned char)*sp)) sp++;
    char mnem[64];
    size_t ml = (size_t)(sp - s);
    if (ml >= sizeof(mnem)) ml = sizeof(mnem) - 1;
    memcpy(mnem, s, ml);
    mnem[ml] = '\0';
    char *rest = trim_ws(sp);

    char *ops[16];
    int nops = split_operands(rest, ops, 16);

    // ---- ディレクティブ ----
    if (mnem[0] == '.') {
        if (ci_cmp(mnem, ".text") == 0) {
            c->in_data = false;
            align_code(&c->img, 4);
        } else if (ci_cmp(mnem, ".data") == 0 || ci_cmp(mnem, ".rodata") == 0 || ci_cmp(mnem, ".bss") == 0) {
            flush_lit_pool(c);
            c->in_data = true;
            align_zero(&c->img, 4);
        } else if (c->obj && (ci_cmp(mnem, ".global") == 0 || ci_cmp(mnem, ".globl") == 0)) {
            for (int i = 0; i < nops; i++) sgas_obj_global(c->obj, ops[i]);
        } else if (ci_cmp(mnem, ".global") == 0 || ci_cmp(mnem, ".globl") == 0 ||
                   ci_cmp(mnem, ".extern") == 0 ||
                   ci_cmp(mnem, ".thumb") == 0 || ci_cmp(mnem, ".thumb_func") == 0 ||
                   ci_cmp(mnem, ".syntax") == 0 || ci_cmp(mnem, ".cpu") == 0 ||
                   ci_cmp(mnem, ".fpu") == 0 || ci_cmp(mnem, ".arch") == 0 ||
                   ci_cmp(mnem, ".type") == 0 || ci_cmp(mnem, ".size") == 0) {
            // メタディレクティブ（無視してOK）
        } else if (ci_cmp(mnem, ".ltorg") == 0 || ci_cmp(mnem, ".pool") == 0) {
            flush_lit_pool(c);
        } else if (ci_cmp(mnem, ".align") == 0 || ci_cmp(mnem, ".p2align") == 0) {
            int64_t p2 = 2;
            if (nops >= 1) (void)parse_imm(c, ops[0], &p2);
            uint32_t al = (p2 >= 0 && p2 <= 8) ? (1u << (uint32_t)p2) : 4u;
            if (al > c->align) c->align = al;
            if (c->in_data) align_zero(&c->img, al); else align_code(&c->img, al);
        } else if (ci_cmp(mnem, ".balign") == 0) {
            int64_t al = 4;
            if (nops >= 1) (void)parse_imm(c, ops[0], &al);
            if (al < 1) al = 1;
            if ((uint32_t)al > c->align) c->align = (uint32_t)al;
            if (c->in_data) align_zero(&c->img, (uint32_t)al); else align_code(&c->img, (uint32_t)al);
        } else if (ci_cmp(mnem, ".equ") == 0 || ci_cmp(mnem, ".set") == 0) {
            int64_t v = 0;
            if (nops == 2 && parse_imm(c, ops[1], &v)) {
                define_sym(c, ops[0], (uint32_t)v, true, false);
            } else {
                as_err(c, line_no, "invalid .equ/.set");
            }
        } else if (ci_cmp(mnem, ".byte") == 0) {
            for (int i = 0; i < nops; i++) {
                int64_t v = 0;
                if (!parse_imm(c, ops[i], &v)) { as_err(c, line_no, "invalid .byte '%s'", ops[i]); break; }
                emit8(&c->img, (uint8_t)v);
            }
        } else if (ci_cmp(mnem, ".hword") == 0 || ci_cmp(mnem, ".short") == 0 || ci_cmp(mnem, ".2byte") == 0) {
            for (int i = 0; i < nops; i++) {
                int64_t v = 0;
                if (!parse_imm(c, ops[i], &v)) { as_err(c, line_no, "invalid .hword '%s'", ops[i]); break; }
                emit16(&c->img, (uint16_t)v);
            }
        } else if (ci_cmp(mnem, ".word") == 0 || ci_cmp(mnem, ".long") == 0 || ci_cmp(mnem, ".4byte") == 0) {
            for (int i = 0; i < nops; i++) {
                int64_t v = 0;
                if (parse_imm(c, ops[i], &v)) {
                    emit32_le(&c->img, (uint32_t)v);
                } else {
                    add_fixup(c, FX_WORD_ABS, c->img.len, ops[i], 0, 0, 0, line_no);
                    emit32_le(&c->img, 0);
                }
            }
        } else if (ci_cmp(mnem, ".quad") == 0) {
            for (int i = 0; i < nops; i++) {
                uint64_t v = strtoull(ops[i], NULL, 0);
                emit32_le(&c->img, (uint32_t)(v & 0xFFFFFFFFu));
                emit32_le(&c->img, (uint32_t)(v >> 32));
            }
        } else if (ci_cmp(mnem, ".ascii") == 0) {
            for (int i = 0; i < nops; i++) emit_str_bytes(&c->img, ops[i], false);
        } else if (ci_cmp(mnem, ".asciz") == 0 || ci_cmp(mnem, ".string") == 0) {
            for (int i = 0; i < nops; i++) emit_str_bytes(&c->img, ops[i], true);
        } else if (ci_cmp(mnem, ".space") == 0 || ci_cmp(mnem, ".zero") == 0) {
            int64_t cnt = 0, fill = 0;
            if (nops >= 1 && parse_imm(c, ops[0], &cnt)) {
                if (nops >= 2) (void)parse_imm(c, ops[1], &fill);
                for (int64_t i = 0; i < cnt; i++) emit8(&c->img, (uint8_t)fill);
            } else {
                as_err(c, line_no, "invalid .space/.zero");
            }
        } else {
            as_err(c, line_no, "unknown directive '%s'", mnem);
        }
        free(copy);
        return;
    }

    // ---- マクロ呼び出しチェック（ユーザー定義 + 組み込み DCP マクロ）----
    macro_def_t *mac = find_macro(c, mnem);
    if (mac) {
        expand_macro_call(c, mac, ops, nops, line_no, depth);
        free(copy);
        return;
    }

    // ニーモニックから .w / .n 幅修飾子を剥がして判定しやすくする
    char base_m[64];
    size_t bl = strlen(mnem);
    memcpy(base_m, mnem, bl + 1);
    if (bl > 2 && base_m[bl - 2] == '.' && (base_m[bl - 1] == 'w' || base_m[bl - 1] == 'W' ||
                                            base_m[bl - 1] == 'n' || base_m[bl - 1] == 'N')) {
        base_m[bl - 2] = '\0';
    }

    // ---- ARMv8-M コプロセッサ命令 (RP2350 DCP CP4 生命令) ----
    if (ci_cmp(base_m, "cdp") == 0 || ci_cmp(base_m, "cdp2") == 0) {
        bool is2 = (ci_cmp(base_m, "cdp2") == 0);
        int cp, crd, crn, crm;
        int64_t opc1 = 0, opc2 = 0;
        if (nops == 6 && (cp = parse_cp(ops[0])) >= 0 && parse_imm(c, ops[1], &opc1) &&
            (crd = parse_creg(ops[2])) >= 0 && (crn = parse_creg(ops[3])) >= 0 &&
            (crm = parse_creg(ops[4])) >= 0 && parse_imm(c, ops[5], &opc2)) {
            emit_cdp(&c->img, is2, cp, (int)opc1, crd, crn, crm, (int)opc2);
        } else {
            as_err(c, line_no, "invalid %s operands", mnem);
        }
        free(copy); return;
    }
    if (ci_cmp(base_m, "mrc") == 0 || ci_cmp(base_m, "mrc2") == 0 ||
        ci_cmp(base_m, "mcr") == 0 || ci_cmp(base_m, "mcr2") == 0) {
        bool is_mrc = (tolower((unsigned char)base_m[1]) == 'r' && tolower((unsigned char)base_m[2]) == 'c');
        bool is2 = (base_m[3] == '2');
        int cp, rt, crn, crm;
        int64_t opc1 = 0, opc2 = 0;
        if ((nops == 5 || nops == 6) && (cp = parse_cp(ops[0])) >= 0 && parse_imm(c, ops[1], &opc1) &&
            (rt = parse_reg(ops[2])) >= 0 && (crn = parse_creg(ops[3])) >= 0 &&
            (crm = parse_creg(ops[4])) >= 0 && (nops == 5 || parse_imm(c, ops[5], &opc2))) {
            emit_mrc_mcr(&c->img, is_mrc, is2, cp, (int)opc1, rt, crn, crm, (int)opc2);
        } else {
            as_err(c, line_no, "invalid %s operands", mnem);
        }
        free(copy); return;
    }
    if (ci_cmp(base_m, "mrrc") == 0 || ci_cmp(base_m, "mrrc2") == 0 ||
        ci_cmp(base_m, "mcrr") == 0 || ci_cmp(base_m, "mcrr2") == 0) {
        bool is_mrrc = (tolower((unsigned char)base_m[1]) == 'r');
        bool is2 = (base_m[4] == '2');
        int cp, rt, rt2, crm;
        int64_t opc1 = 0;
        if (nops == 5 && (cp = parse_cp(ops[0])) >= 0 && parse_imm(c, ops[1], &opc1) &&
            (rt = parse_reg(ops[2])) >= 0 && (rt2 = parse_reg(ops[3])) >= 0 &&
            (crm = parse_creg(ops[4])) >= 0) {
            emit_mrrc_mcrr(&c->img, is_mrrc, is2, cp, (int)opc1, rt, rt2, crm);
        } else {
            as_err(c, line_no, "invalid %s operands", mnem);
        }
        free(copy); return;
    }

    // ---- FPv5-SP FPU 命令 ----
    if (ci_cmp(base_m, "vmov") == 0 && nops == 2) {
        int s0 = parse_sreg(ops[0]), r1 = parse_reg(ops[1]);
        int r0 = parse_reg(ops[0]), s1 = parse_sreg(ops[1]);
        if (s0 >= 0 && r1 >= 0) {
            uint16_t vn = (uint16_t)(s0 >> 1), nbit = (uint16_t)(s0 & 1);
            emit32_inst(&c->img, (uint16_t)(0xEE00u | vn), (uint16_t)(((uint16_t)r1 << 12) | 0x0A10u | (nbit << 7)));
            free(copy); return;
        }
        if (r0 >= 0 && s1 >= 0) {
            uint16_t vn = (uint16_t)(s1 >> 1), nbit = (uint16_t)(s1 & 1);
            emit32_inst(&c->img, (uint16_t)(0xEE10u | vn), (uint16_t)(((uint16_t)r0 << 12) | 0x0A10u | (nbit << 7)));
            free(copy); return;
        }
    }
    if ((ci_cmp(mnem, "vadd.f32") == 0 || ci_cmp(mnem, "vsub.f32") == 0 ||
         ci_cmp(mnem, "vmul.f32") == 0 || ci_cmp(mnem, "vdiv.f32") == 0) && nops == 3) {
        int sd = parse_sreg(ops[0]), sn = parse_sreg(ops[1]), sm = parse_sreg(ops[2]);
        if (sd >= 0 && sn >= 0 && sm >= 0) {
            uint16_t D = (uint16_t)(sd & 1), Vd = (uint16_t)(sd >> 1);
            uint16_t N = (uint16_t)(sn & 1), Vn = (uint16_t)(sn >> 1);
            uint16_t M = (uint16_t)(sm & 1), Vm = (uint16_t)(sm >> 1);
            uint16_t op1 = 0xEE30u, op2 = 0x0A00u;
            if (ci_cmp(mnem, "vsub.f32") == 0) { op1 = 0xEE30u; op2 = 0x0A40u; }
            else if (ci_cmp(mnem, "vmul.f32") == 0) { op1 = 0xEE20u; op2 = 0x0A00u; }
            else if (ci_cmp(mnem, "vdiv.f32") == 0) { op1 = 0xEE80u; op2 = 0x0A00u; }
            emit32_inst(&c->img, (uint16_t)(op1 | (D << 6) | Vn),
                                 (uint16_t)((Vd << 12) | op2 | (N << 7) | (M << 5) | Vm));
            free(copy); return;
        }
    }
    if ((ci_cmp(mnem, "vneg.f32") == 0 || ci_cmp(mnem, "vabs.f32") == 0 ||
         ci_cmp(mnem, "vsqrt.f32") == 0) && nops == 2) {
        int sd = parse_sreg(ops[0]), sm = parse_sreg(ops[1]);
        if (sd >= 0 && sm >= 0) {
            uint16_t D = (uint16_t)(sd & 1), Vd = (uint16_t)(sd >> 1);
            uint16_t M = (uint16_t)(sm & 1), Vm = (uint16_t)(sm >> 1);
            uint16_t hw1 = 0xEEB1u, hw2 = 0x0A40u;
            if (ci_cmp(mnem, "vabs.f32") == 0)  { hw1 = 0xEEB0u; hw2 = 0x0AC0u; }
            else if (ci_cmp(mnem, "vsqrt.f32") == 0) { hw1 = 0xEEB1u; hw2 = 0x0AC0u; }
            emit32_inst(&c->img, (uint16_t)(hw1 | (D << 6)), (uint16_t)((Vd << 12) | hw2 | (M << 5) | Vm));
            free(copy); return;
        }
    }
    if (ci_cmp(mnem, "vcmp.f32") == 0 && nops == 2) {
        int sd = parse_sreg(ops[0]), sm = parse_sreg(ops[1]);
        if (sd >= 0 && sm >= 0) {
            uint16_t D = (uint16_t)(sd & 1), Vd = (uint16_t)(sd >> 1);
            uint16_t M = (uint16_t)(sm & 1), Vm = (uint16_t)(sm >> 1);
            emit32_inst(&c->img, (uint16_t)(0xEEB4u | (D << 6)), (uint16_t)((Vd << 12) | 0x0A40u | (M << 5) | Vm));
            free(copy); return;
        }
    }
    if (ci_cmp(base_m, "vmrs") == 0 && nops == 2 && ci_cmp(ops[1], "fpscr") == 0) {
        int rt = (ci_cmp(ops[0], "apsr_nzcv") == 0) ? 15 : parse_reg(ops[0]);
        if (rt >= 0) { emit32_inst(&c->img, 0xEEF1u, (uint16_t)(((uint16_t)rt << 12) | 0x0A10u)); free(copy); return; }
    }
    if (ci_cmp(base_m, "vmsr") == 0 && nops == 2 && ci_cmp(ops[0], "fpscr") == 0) {
        int rt = parse_reg(ops[1]);
        if (rt >= 0) { emit32_inst(&c->img, 0xEEE1u, (uint16_t)(((uint16_t)rt << 12) | 0x0A10u)); free(copy); return; }
    }

    // ---- システム / ヒント命令 ----
    if (ci_cmp(base_m, "nop") == 0)  { emit16(&c->img, 0xBF00u); free(copy); return; }
    if (ci_cmp(base_m, "wfe") == 0)  { emit16(&c->img, 0xBF20u); free(copy); return; }
    if (ci_cmp(base_m, "wfi") == 0)  { emit16(&c->img, 0xBF30u); free(copy); return; }
    if (ci_cmp(base_m, "sev") == 0)  { emit16(&c->img, 0xBF40u); free(copy); return; }
    if (ci_cmp(base_m, "dsb") == 0)  { emit32_inst(&c->img, 0xF3BFu, 0x8F4Fu); free(copy); return; }
    if (ci_cmp(base_m, "dmb") == 0)  { emit32_inst(&c->img, 0xF3BFu, 0x8F5Fu); free(copy); return; }
    if (ci_cmp(base_m, "isb") == 0)  { emit32_inst(&c->img, 0xF3BFu, 0x8F6Fu); free(copy); return; }
    if (ci_cmp(base_m, "bkpt") == 0) {
        int64_t v = 0;
        if (nops >= 1) (void)parse_imm(c, ops[0], &v);
        emit16(&c->img, (uint16_t)(0xBE00u | ((uint16_t)v & 0xFFu)));
        free(copy); return;
    }

    // ---- 分岐命令 ----
    if (ci_cmp(base_m, "bx") == 0 && nops == 1) {
        int rm = parse_reg(ops[0]);
        if (rm >= 0) { emit16(&c->img, (uint16_t)(0x4700u | ((uint16_t)rm << 3))); free(copy); return; }
    }
    if (ci_cmp(base_m, "blx") == 0 && nops == 1) {
        int rm = parse_reg(ops[0]);
        if (rm >= 0) { emit16(&c->img, (uint16_t)(0x4780u | ((uint16_t)rm << 3))); free(copy); return; }
    }
    if (ci_cmp(base_m, "b") == 0 && nops == 1) {
        add_fixup(c, FX_B, c->img.len, ops[0], 0, 0, 0, line_no);
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        free(copy); return;
    }
    if (ci_cmp(base_m, "bl") == 0 && nops == 1) {
        add_fixup(c, FX_BL, c->img.len, ops[0], 0, 0, 0, line_no);
        emit32_inst(&c->img, 0xF000u, 0xD000u);
        free(copy); return;
    }
    if ((base_m[0] == 'b' || base_m[0] == 'B') && strlen(base_m) == 3 && nops == 1) {
        int cond = parse_cond(base_m + 1);
        if (cond >= 0) {
            add_fixup(c, FX_BCOND, c->img.len, ops[0], 0, cond, 0, line_no);
            emit32_inst(&c->img, 0xF000u, 0x8000u);
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "cbz") == 0 || ci_cmp(base_m, "cbnz") == 0) && nops == 2) {
        int rn = parse_reg(ops[0]);
        if (rn >= 0 && rn < 8) {
            int nz = (ci_cmp(base_m, "cbnz") == 0) ? 1 : 0;
            add_fixup(c, FX_CBZ, c->img.len, ops[1], 0, nz, rn, line_no);
            emit16(&c->img, (uint16_t)(0xB100u | (nz << 11) | (uint16_t)rn));
            free(copy); return;
        }
    }

    // ---- PUSH / POP / LDMIA / STMIA ----
    if ((ci_cmp(base_m, "push") == 0 || ci_cmp(base_m, "pop") == 0) && nops == 1) {
        uint16_t mask = 0;
        bool is_pop = (ci_cmp(base_m, "pop") == 0);
        if (parse_reglist(ops[0], &mask)) {
            bool can16 = is_pop ? ((mask & 0x7F00u) == 0) : ((mask & 0xBF00u) == 0);
            if (can16) {
                uint16_t extra = is_pop ? ((mask >> 15) & 1u) : ((mask >> 14) & 1u);
                emit16(&c->img, (uint16_t)((is_pop ? 0xBC00u : 0xB400u) | (extra << 8) | (mask & 0xFFu)));
            } else {
                emit32_inst(&c->img, is_pop ? 0xE8BDu : 0xE92Du, mask);
            }
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "ldmia") == 0 || ci_cmp(base_m, "stmia") == 0) && nops == 2) {
        bool is_ld = (ci_cmp(base_m, "ldmia") == 0);
        char *rb = xstrdup(ops[0]);
        bool wb = false;
        size_t rl = strlen(rb);
        if (rl > 0 && rb[rl - 1] == '!') { wb = true; rb[rl - 1] = '\0'; }
        int rn = parse_reg(trim_ws(rb));
        free(rb);
        uint16_t mask = 0;
        if (rn >= 0 && parse_reglist(ops[1], &mask)) {
            emit32_inst(&c->img, (uint16_t)((is_ld ? 0xE890u : 0xE880u) | (wb ? 0x20u : 0u) | (uint16_t)rn), mask);
            free(copy); return;
        }
    }

    // ---- ADR / LDR / STR ----
    if (ci_cmp(base_m, "adr") == 0 && nops == 2) {
        int rd = parse_reg(ops[0]);
        if (rd >= 0) {
            add_fixup(c, FX_ADR, c->img.len, ops[1], 0, 0, rd, line_no);
            emit32_inst(&c->img, 0xF20Fu, (uint16_t)((uint16_t)rd << 8));
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "ldr") == 0 || ci_cmp(base_m, "ldrb") == 0 || ci_cmp(base_m, "ldrh") == 0 ||
         ci_cmp(base_m, "ldrsb") == 0 || ci_cmp(base_m, "ldrsh") == 0 ||
         ci_cmp(base_m, "str") == 0 || ci_cmp(base_m, "strb") == 0 || ci_cmp(base_m, "strh") == 0) && nops == 2) {
        int rt = parse_reg(ops[0]);
        if (rt >= 0 && ci_cmp(base_m, "ldr") == 0 && ops[1][0] == '=') {
            int64_t v = 0;
            if (parse_imm(c, ops[1] + 1, &v)) {
                add_lit_req(c, c->img.len, rt, (uint32_t)v, NULL, line_no);
            } else {
                add_lit_req(c, c->img.len, rt, 0, ops[1] + 1, line_no);
            }
            emit32_inst(&c->img, 0xF8DFu, (uint16_t)((uint16_t)rt << 12));
            free(copy); return;
        }
        int rn = -1, rm = -1;
        int32_t imm = 0;
        bool has_rm = false;
        if (rt >= 0 && parse_mem(c, ops[1], &rn, &rm, &imm, &has_rm)) {
            uint16_t op_base = 0;
            if (ci_cmp(base_m, "ldr") == 0)   op_base = 0xF850u;
            else if (ci_cmp(base_m, "ldrb") == 0)  op_base = 0xF810u;
            else if (ci_cmp(base_m, "ldrh") == 0)  op_base = 0xF830u;
            else if (ci_cmp(base_m, "ldrsb") == 0) op_base = 0xF910u;
            else if (ci_cmp(base_m, "ldrsh") == 0) op_base = 0xF930u;
            else if (ci_cmp(base_m, "str") == 0)   op_base = 0xF840u;
            else if (ci_cmp(base_m, "strb") == 0)  op_base = 0xF800u;
            else if (ci_cmp(base_m, "strh") == 0)  op_base = 0xF820u;
            if (has_rm) {
                emit32_inst(&c->img, (uint16_t)(op_base | (uint16_t)rn),
                                     (uint16_t)(((uint16_t)rt << 12) | (uint16_t)rm));
                free(copy); return;
            }
            if (imm >= 0 && imm <= 4095) {
                emit32_inst(&c->img, (uint16_t)(op_base | 0x0080u | (uint16_t)rn),
                                     (uint16_t)(((uint16_t)rt << 12) | ((uint16_t)imm & 0xFFFu)));
                free(copy); return;
            }
            if (imm < 0 && imm >= -255) {
                emit32_inst(&c->img, (uint16_t)(op_base | (uint16_t)rn),
                                     (uint16_t)(((uint16_t)rt << 12) | 0x0C00u | ((uint16_t)(-imm) & 0xFFu)));
                free(copy); return;
            }
        }
    }

    // ---- MOV / MOVS / MOVW / MOVT / MVN / NEG / 拡張 / ビット操作 ----
    if (ci_cmp(base_m, "movw") == 0 && nops == 2) {
        int rd = parse_reg(ops[0]); int64_t v = 0;
        if (rd >= 0 && parse_imm(c, ops[1], &v)) { t_movw(&c->img, rd, (uint16_t)v); free(copy); return; }
    }
    if (ci_cmp(base_m, "movt") == 0 && nops == 2) {
        int rd = parse_reg(ops[0]); int64_t v = 0;
        if (rd >= 0 && parse_imm(c, ops[1], &v)) { t_movt(&c->img, rd, (uint16_t)v); free(copy); return; }
    }
    if ((ci_cmp(base_m, "mov") == 0 || ci_cmp(base_m, "movs") == 0) && nops == 2) {
        bool sets = (ci_cmp(base_m, "movs") == 0);
        int rd = parse_reg(ops[0]);
        int rm = parse_reg(ops[1]);
        int64_t v = 0;
        if (rd >= 0 && rm >= 0) {
            if (!sets) {
                emit16(&c->img, (uint16_t)(0x4600u | ((rd & 8) << 4) | (rm << 3) | (rd & 7)));
            } else {
                emit32_inst(&c->img, 0xEA5Fu, (uint16_t)(((uint16_t)rd << 8) | (uint16_t)rm));
            }
            free(copy); return;
        }
        if (rd >= 0 && parse_imm(c, ops[1], &v)) {
            uint32_t i, i3, i8;
            if (!sets && v >= 0 && v <= 0xFFFF) {
                t_movw(&c->img, rd, (uint16_t)v);
            } else if (encode_t2_mod_imm((uint32_t)v, &i, &i3, &i8)) {
                emit32_inst(&c->img, (uint16_t)(0xF04Fu | (sets ? 0x0010u : 0u) | (i << 10)),
                                     (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | i8));
            } else {
                t_mov_imm32(&c->img, rd, (uint32_t)v);
            }
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "mvn") == 0 || ci_cmp(base_m, "mvns") == 0) && nops == 2) {
        bool sets = (ci_cmp(base_m, "mvns") == 0);
        int rd = parse_reg(ops[0]), rm = parse_reg(ops[1]);
        int64_t v = 0;
        if (rd >= 0 && rm >= 0) {
            emit32_inst(&c->img, (uint16_t)(0xEA6Fu | (sets ? 0x0010u : 0u)),
                                 (uint16_t)(((uint16_t)rd << 8) | (uint16_t)rm));
            free(copy); return;
        }
        if (rd >= 0 && parse_imm(c, ops[1], &v)) {
            uint32_t i, i3, i8;
            if (encode_t2_mod_imm((uint32_t)v, &i, &i3, &i8)) {
                emit32_inst(&c->img, (uint16_t)(0xF06Fu | (sets ? 0x0010u : 0u) | (i << 10)),
                                     (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | i8));
                free(copy); return;
            }
        }
    }
    if ((ci_cmp(base_m, "neg") == 0 || ci_cmp(base_m, "negs") == 0) && nops == 2) {
        int rd = parse_reg(ops[0]), rn = parse_reg(ops[1]);
        bool sets = (ci_cmp(base_m, "negs") == 0);
        if (rd >= 0 && rn >= 0) {
            emit32_inst(&c->img, (uint16_t)(0xF1C0u | (sets ? 0x0010u : 0u) | (uint16_t)rn),
                                 (uint16_t)((uint16_t)rd << 8));
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "sxtb") == 0 || ci_cmp(base_m, "sxth") == 0 ||
         ci_cmp(base_m, "uxtb") == 0 || ci_cmp(base_m, "uxth") == 0) && nops == 2) {
        int rd = parse_reg(ops[0]), rm = parse_reg(ops[1]);
        if (rd >= 0 && rm >= 0) {
            uint16_t op = 0xFA4Fu;
            if (ci_cmp(base_m, "sxth") == 0) op = 0xFA0Fu;
            else if (ci_cmp(base_m, "uxtb") == 0) op = 0xFA5Fu;
            else if (ci_cmp(base_m, "uxth") == 0) op = 0xFA1Fu;
            emit32_inst(&c->img, op, (uint16_t)(0xF080u | ((uint16_t)rd << 8) | (uint16_t)rm));
            free(copy); return;
        }
    }
    if (ci_cmp(base_m, "clz") == 0 && nops == 2) {
        int rd = parse_reg(ops[0]), rm = parse_reg(ops[1]);
        if (rd >= 0 && rm >= 0) {
            emit32_inst(&c->img, (uint16_t)(0xFAB0u | (uint16_t)rm),
                                 (uint16_t)(0xF080u | ((uint16_t)rd << 8) | (uint16_t)rm));
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "rev") == 0 || ci_cmp(base_m, "rev16") == 0 || ci_cmp(base_m, "rbit") == 0) && nops == 2) {
        int rd = parse_reg(ops[0]), rm = parse_reg(ops[1]);
        if (rd >= 0 && rm >= 0) {
            uint16_t sub = (ci_cmp(base_m, "rev") == 0) ? 0x80u : ((ci_cmp(base_m, "rev16") == 0) ? 0x90u : 0xA0u);
            emit32_inst(&c->img, (uint16_t)(0xFA90u | (uint16_t)rm),
                                 (uint16_t)(0xF000u | ((uint16_t)rd << 8) | sub | (uint16_t)rm));
            free(copy); return;
        }
    }

    // ---- 乗算・除算 (MUL / MLA / MLS / UMULL / UMLAL / SMULL / SDIV / UDIV) ----
    if ((ci_cmp(base_m, "mul") == 0 || ci_cmp(base_m, "muls") == 0) && (nops == 2 || nops == 3)) {
        int rd = parse_reg(ops[0]);
        int rn = (nops == 3) ? parse_reg(ops[1]) : rd;
        int rm = parse_reg(ops[nops - 1]);
        if (rd >= 0 && rn >= 0 && rm >= 0) {
            emit32_inst(&c->img, (uint16_t)(0xFB00u | (uint16_t)rn),
                                 (uint16_t)(0xF000u | ((uint16_t)rd << 8) | (uint16_t)rm));
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "mla") == 0 || ci_cmp(base_m, "mls") == 0) && nops == 4) {
        int rd = parse_reg(ops[0]), rn = parse_reg(ops[1]), rm = parse_reg(ops[2]), ra = parse_reg(ops[3]);
        if (rd >= 0 && rn >= 0 && rm >= 0 && ra >= 0) {
            uint16_t sub = (ci_cmp(base_m, "mls") == 0) ? 0x0010u : 0x0000u;
            emit32_inst(&c->img, (uint16_t)(0xFB00u | (uint16_t)rn),
                                 (uint16_t)(((uint16_t)ra << 12) | ((uint16_t)rd << 8) | sub | (uint16_t)rm));
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "umull") == 0 || ci_cmp(base_m, "umlal") == 0 || ci_cmp(base_m, "smull") == 0) && nops == 4) {
        int rdlo = parse_reg(ops[0]), rdhi = parse_reg(ops[1]), rn = parse_reg(ops[2]), rm = parse_reg(ops[3]);
        if (rdlo >= 0 && rdhi >= 0 && rn >= 0 && rm >= 0) {
            uint16_t op = 0xFBA0u;
            if (ci_cmp(base_m, "umlal") == 0) op = 0xFBE0u;
            else if (ci_cmp(base_m, "smull") == 0) op = 0xFB80u;
            emit32_inst(&c->img, (uint16_t)(op | (uint16_t)rn),
                                 (uint16_t)(((uint16_t)rdlo << 12) | ((uint16_t)rdhi << 8) | (uint16_t)rm));
            free(copy); return;
        }
    }
    if ((ci_cmp(base_m, "sdiv") == 0 || ci_cmp(base_m, "udiv") == 0) && nops == 3) {
        int rd = parse_reg(ops[0]), rn = parse_reg(ops[1]), rm = parse_reg(ops[2]);
        if (rd >= 0 && rn >= 0 && rm >= 0) {
            uint16_t op = (ci_cmp(base_m, "udiv") == 0) ? 0xFBB0u : 0xFB90u;
            emit32_inst(&c->img, (uint16_t)(op | (uint16_t)rn),
                                 (uint16_t)(0xF0F0u | ((uint16_t)rd << 8) | (uint16_t)rm));
            free(copy); return;
        }
    }

    // ---- シフト (LSL / LSR / ASR / ROR) ----
    if ((ci_cmp(base_m, "lsl") == 0 || ci_cmp(base_m, "lsls") == 0 ||
         ci_cmp(base_m, "lsr") == 0 || ci_cmp(base_m, "lsrs") == 0 ||
         ci_cmp(base_m, "asr") == 0 || ci_cmp(base_m, "asrs") == 0 ||
         ci_cmp(base_m, "ror") == 0 || ci_cmp(base_m, "rors") == 0) && (nops == 2 || nops == 3)) {
        bool sets = (tolower((unsigned char)base_m[3]) == 's');
        int rd = parse_reg(ops[0]);
        int rn = (nops == 3) ? parse_reg(ops[1]) : rd;
        int rm = parse_reg(ops[nops - 1]);
        int64_t sh = 0;
        uint16_t stype = 0;
        if (tolower((unsigned char)base_m[0]) == 'l' && tolower((unsigned char)base_m[2]) == 'r') stype = 1;
        else if (tolower((unsigned char)base_m[0]) == 'a') stype = 2;
        else if (tolower((unsigned char)base_m[0]) == 'r') stype = 3;
        if (rd >= 0 && rn >= 0 && rm >= 0) {
            emit32_inst(&c->img, (uint16_t)(0xFA00u | (stype << 5) | (sets ? 0x0010u : 0u) | (uint16_t)rn),
                                 (uint16_t)(0xF000u | ((uint16_t)rd << 8) | (uint16_t)rm));
            free(copy); return;
        }
        if (rd >= 0 && rn >= 0 && parse_imm(c, ops[nops - 1], &sh) && sh >= 0 && sh <= 31) {
            uint16_t i3 = (uint16_t)((sh >> 2) & 7u);
            uint16_t i2 = (uint16_t)(sh & 3u);
            emit32_inst(&c->img, (uint16_t)(0xEA4Fu | (sets ? 0x0010u : 0u)),
                                 (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | (i2 << 6) | (stype << 4) | (uint16_t)rn));
            free(copy); return;
        }
    }

    // ---- 比較 (CMP / CMN / TST / TEQ) ----
    if ((ci_cmp(base_m, "cmp") == 0 || ci_cmp(base_m, "cmn") == 0 ||
         ci_cmp(base_m, "tst") == 0 || ci_cmp(base_m, "teq") == 0) && nops == 2) {
        int rn = parse_reg(ops[0]);
        int rm = parse_reg(ops[1]);
        int64_t v = 0;
        uint16_t op_r = 0xEBB0u, op_i = 0xF1B0u; // CMP
        if (ci_cmp(base_m, "cmn") == 0)      { op_r = 0xEB10u; op_i = 0xF110u; }
        else if (ci_cmp(base_m, "tst") == 0) { op_r = 0xEA10u; op_i = 0xF010u; }
        else if (ci_cmp(base_m, "teq") == 0) { op_r = 0xEA90u; op_i = 0xF090u; }
        if (rn >= 0 && rm >= 0) {
            emit32_inst(&c->img, (uint16_t)(op_r | (uint16_t)rn), (uint16_t)(0x0F00u | (uint16_t)rm));
            free(copy); return;
        }
        if (rn >= 0 && parse_imm(c, ops[1], &v)) {
            uint32_t i, i3, i8;
            if (encode_t2_mod_imm((uint32_t)v, &i, &i3, &i8)) {
                emit32_inst(&c->img, (uint16_t)(op_i | (i << 10) | (uint16_t)rn),
                                     (uint16_t)((i3 << 12) | 0x0F00u | i8));
                free(copy); return;
            }
        }
    }

    // ---- 算術・論理二項命令 (ADD / SUB / ADC / SBC / RSB / AND / ORR / EOR / BIC) ----
    {
        uint16_t op_r = 0, op_i = 0;
        bool sets = false;
        const char *m = base_m;
        size_t ml2 = strlen(m);
        if (ml2 == 4 && (m[3] == 's' || m[3] == 'S')) sets = true;
        if (ci_ncmp(m, "add", 3) == 0 && (ml2 == 3 || sets))      { op_r = 0xEB00u; op_i = 0xF100u; }
        else if (ci_ncmp(m, "sub", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEBA0u; op_i = 0xF1A0u; }
        else if (ci_ncmp(m, "adc", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEB40u; op_i = 0xF140u; }
        else if (ci_ncmp(m, "sbc", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEB60u; op_i = 0xF160u; }
        else if (ci_ncmp(m, "rsb", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEBC0u; op_i = 0xF1C0u; }
        else if (ci_ncmp(m, "and", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA00u; op_i = 0xF000u; }
        else if (ci_ncmp(m, "orr", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA40u; op_i = 0xF040u; }
        else if (ci_ncmp(m, "eor", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA80u; op_i = 0xF080u; }
        else if (ci_ncmp(m, "bic", 3) == 0 && (ml2 == 3 || sets)) { op_r = 0xEA20u; op_i = 0xF020u; }
        if (op_r != 0 && (nops == 2 || nops == 3)) {
            int rd = parse_reg(ops[0]);
            int rn = (nops == 3) ? parse_reg(ops[1]) : rd;
            int rm = parse_reg(ops[nops - 1]);
            int64_t v = 0;
            if (rd >= 0 && rn >= 0 && rm >= 0) {
                emit32_inst(&c->img, (uint16_t)(op_r | (sets ? 0x0010u : 0u) | (uint16_t)rn),
                                     (uint16_t)(((uint16_t)rd << 8) | (uint16_t)rm));
                free(copy); return;
            }
            if (rd >= 0 && rn >= 0 && parse_imm(c, ops[nops - 1], &v)) {
                uint32_t i, i3, i8;
                if (encode_t2_mod_imm((uint32_t)v, &i, &i3, &i8)) {
                    emit32_inst(&c->img, (uint16_t)(op_i | (sets ? 0x0010u : 0u) | (i << 10) | (uint16_t)rn),
                                         (uint16_t)((i3 << 12) | ((uint16_t)rd << 8) | i8));
                    free(copy); return;
                }
                if (!sets && op_i == 0xF100u && v >= 0 && v < 4096) {
                    t_addw(&c->img, rd, rn, (uint32_t)v);
                    free(copy); return;
                }
                if (!sets && op_i == 0xF1A0u && v >= 0 && v < 4096) {
                    t_subw(&c->img, rd, rn, (uint32_t)v);
                    free(copy); return;
                }
            }
        }
    }

    as_err(c, line_no, "unsupported instruction or operands: '%s %s'", mnem, rest);
    free(copy);
}

// ---- .sgx スタートアップ & 最小ランタイム (puts / putchar / putint / printf / __sgx_api) ----
static void emit_sgx_runtime(as_ctx_t *c, uint32_t *out_entry, const char *entry_sym) {
    align_code(&c->img, 4);
    *out_entry = c->img.len;
    emit16(&c->img, 0xB510u); // PUSH {r4, lr}
    add_lit_req(c, c->img.len, 3, 0, "__sgx_api_var", 0);
    emit32_inst(&c->img, 0xF8DFu, 0x3000u);
    emit16(&c->img, 0x6018u); // STR r0, [r3, #0]
    emit16(&c->img, 0x4608u); // MOV r0, r1 (argc)
    emit16(&c->img, 0x4611u); // MOV r1, r2 (argv)
    add_fixup(c, FX_BL, c->img.len, entry_sym, 0, 0, 0, 0);
    emit32_inst(&c->img, 0xF000u, 0xD000u);
    emit16(&c->img, 0xBD10u); // POP {r4, pc}
    flush_lit_pool(c);

    // __sgx_api()
    align_code(&c->img, 4);
    c->addr_rt_api = c->img.len;
    add_lit_req(c, c->img.len, 0, 0, "__sgx_api_var", 0);
    emit32_inst(&c->img, 0xF8DFu, 0x0000u);
    emit16(&c->img, 0x6800u); // LDR r0, [r0, #0]
    emit16(&c->img, 0x4770u); // BX lr
    flush_lit_pool(c);

    // putchar(int ch)
    align_code(&c->img, 4);
    c->addr_rt_putchar = c->img.len;
    emit16(&c->img, 0xB510u);
    emit16(&c->img, 0xB403u); // PUSH {r0, r1}
    add_lit_req(c, c->img.len, 3, 0, "__sgx_api_var", 0);
    emit32_inst(&c->img, 0xF8DFu, 0x3000u);
    emit16(&c->img, 0x681Bu);
    t_addw(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, term_write));
    emit16(&c->img, 0x681Bu);
    emit16(&c->img, 0x4668u); // MOV r0, sp
    emit16(&c->img, 0x2101u); // MOVS r1, #1
    emit16(&c->img, 0x4798u); // BLX r3
    emit16(&c->img, 0xBC03u);
    emit16(&c->img, 0xBD10u);
    flush_lit_pool(c);

    // puts(const char *s)
    align_code(&c->img, 4);
    c->addr_rt_puts = c->img.len;
    emit16(&c->img, 0xB570u); // PUSH {r4, r5, r6, lr}
    emit16(&c->img, 0x4604u); // MOV r4, r0
    emit16(&c->img, 0x2500u); // MOVS r5, #0
    uint32_t lp = c->img.len;
    emit16(&c->img, 0x5D60u); // LDRB r0, [r4, r5]
    emit16(&c->img, 0x2800u); // CMP r0, #0
    uint32_t j_done = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    emit16(&c->img, 0x3501u); // ADDS r5, #1
    uint32_t b_lp = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x9000u);
    uint32_t lbl_done = c->img.len;
    patch_bcond_w(&c->img, j_done, lbl_done, COND_EQ);
    patch_bw(&c->img, b_lp, lp, false);
    add_lit_req(c, c->img.len, 3, 0, "__sgx_api_var", 0);
    emit32_inst(&c->img, 0xF8DFu, 0x3000u);
    emit16(&c->img, 0x681Bu);
    t_addw(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, term_write));
    emit16(&c->img, 0x681Bu);
    emit16(&c->img, 0x4620u); // MOV r0, r4
    emit16(&c->img, 0x4629u); // MOV r1, r5
    emit16(&c->img, 0x4798u); // BLX r3
    emit16(&c->img, 0x200Au); // MOVS r0, #10
    uint32_t bl_pc = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0xD000u);
    patch_bw(&c->img, bl_pc, c->addr_rt_putchar, true);
    emit16(&c->img, 0x2000u);
    emit16(&c->img, 0xBD70u);
    flush_lit_pool(c);

    // putint(int v)
    align_code(&c->img, 4);
    c->addr_rt_putint = c->img.len;
    emit16(&c->img, 0xB570u);
    emit16(&c->img, 0xB084u); // SUB sp, #16
    emit16(&c->img, 0x4604u); // MOV r4, r0
    emit16(&c->img, 0x2500u); // MOVS r5, #0
    emit16(&c->img, 0x2C00u); // CMP r4, #0
    uint32_t j_pos = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    emit16(&c->img, 0x2501u);
    emit16(&c->img, 0x4264u); // RSBS r4, r4, #0
    uint32_t lbl_pos = c->img.len;
    patch_bcond_w(&c->img, j_pos, lbl_pos, COND_GE);
    emit16(&c->img, 0x466Eu); // MOV r6, sp
    emit16(&c->img, 0x3610u); // ADDS r6, #16
    emit16(&c->img, 0x220Au); // MOVS r2, #10
    uint32_t lp_dig = c->img.len;
    emit32_inst(&c->img, 0xFBB4u, 0xF0F2u); // UDIV r0, r4, r2
    emit32_inst(&c->img, 0xFB00u, 0x4112u); // MLS r1, r0, r2, r4
    emit16(&c->img, 0x3130u);
    emit16(&c->img, 0x3E01u);
    emit16(&c->img, 0x7031u);
    emit16(&c->img, 0x4604u);
    emit16(&c->img, 0x2C00u);
    uint32_t j_more = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    patch_bcond_w(&c->img, j_more, lp_dig, COND_NE);
    emit16(&c->img, 0x2D00u);
    uint32_t j_nosign = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    emit16(&c->img, 0x3E01u);
    emit16(&c->img, 0x212Du);
    emit16(&c->img, 0x7031u);
    uint32_t lbl_nosign = c->img.len;
    patch_bcond_w(&c->img, j_nosign, lbl_nosign, COND_EQ);
    emit16(&c->img, 0x4669u);
    emit16(&c->img, 0x3110u);
    emit16(&c->img, 0x1B89u);
    emit16(&c->img, 0x4630u);
    add_lit_req(c, c->img.len, 3, 0, "__sgx_api_var", 0);
    emit32_inst(&c->img, 0xF8DFu, 0x3000u);
    emit16(&c->img, 0x681Bu);
    t_addw(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, term_write));
    emit16(&c->img, 0x681Bu);
    emit16(&c->img, 0x4798u);
    emit16(&c->img, 0xB004u);
    emit16(&c->img, 0x2000u);
    emit16(&c->img, 0xBD70u);
    flush_lit_pool(c);

    // printf(const char *fmt, ...)
    align_code(&c->img, 4);
    c->addr_rt_printf = c->img.len;
    emit16(&c->img, 0xB40Eu); // PUSH {r1, r2, r3}
    emit16(&c->img, 0x466Bu); // MOV r3, sp
    emit16(&c->img, 0xB570u); // PUSH {r4, r5, r6, lr}
    t_subw(&c->img, 13, 13, 260u);
    emit16(&c->img, 0x4604u); // MOV r4, r0
    emit16(&c->img, 0x461Du); // MOV r5, r3
    add_lit_req(c, c->img.len, 6, 0, "__sgx_api_var", 0);
    emit32_inst(&c->img, 0xF8DFu, 0x6000u);
    emit16(&c->img, 0x6836u);
    t_addw(&c->img, 3, 6, (uint32_t)offsetof(sgx_api_t, vsnprintf));
    emit16(&c->img, 0x681Bu);
    emit16(&c->img, 0x4668u);
    t_mov_imm32(&c->img, 1, 256u);
    emit16(&c->img, 0x4622u);
    emit16(&c->img, 0x461Cu);
    emit16(&c->img, 0x462Bu);
    emit16(&c->img, 0x47A0u);
    emit16(&c->img, 0x2800u);
    uint32_t j_pf_done = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    emit16(&c->img, 0x28FFu);
    uint32_t j_pf_wr = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    emit16(&c->img, 0x20FFu);
    uint32_t lbl_pf_wr = c->img.len;
    patch_bcond_w(&c->img, j_pf_wr, lbl_pf_wr, COND_LE);
    emit16(&c->img, 0x4605u);
    emit16(&c->img, 0x4601u);
    emit16(&c->img, 0x4668u);
    t_addw(&c->img, 3, 6, (uint32_t)offsetof(sgx_api_t, term_write));
    emit16(&c->img, 0x681Bu);
    emit16(&c->img, 0x4798u);
    emit16(&c->img, 0x4628u);
    uint32_t lbl_pf_done = c->img.len;
    patch_bcond_w(&c->img, j_pf_done, lbl_pf_done, COND_LE);
    t_addw(&c->img, 13, 13, 260u);
    emit16(&c->img, 0xBC70u);
    emit16(&c->img, 0xBC02u);
    emit16(&c->img, 0xB003u);
    emit16(&c->img, 0x4708u);
    flush_lit_pool(c);

    define_sym(c, "__sgx_api", c->addr_rt_api, false, true);
    define_sym(c, "putchar",   c->addr_rt_putchar, false, true);
    define_sym(c, "puts",      c->addr_rt_puts, false, true);
    define_sym(c, "putint",    c->addr_rt_putint, false, true);
    define_sym(c, "printf",    c->addr_rt_printf, false, true);
}


static void free_ctx(as_ctx_t *c) {
    free(c->img.data);
    for (int i = 0; i < c->n_syms; i++) free(c->syms[i].name);
    free(c->syms);
    free(c->llbls);
    for (int i = 0; i < c->n_fixups; i++) free(c->fixups[i].sym);
    free(c->fixups);
    for (int i = 0; i < c->n_lits; i++) free(c->lits[i].sym);
    free(c->lits);
    free(c->relocs);
    macro_def_t *m = c->macros;
    while (m) {
        macro_def_t *nxt = m->next;
        free(m->name);
        for (int i = 0; i < m->n_params; i++) free(m->params[i]);
        for (int i = 0; i < m->n_lines; i++) free(m->lines[i]);
        free(m);
        m = nxt;
    }
}

static void sgas_x86_err_cb(const char *msg);

static bool assemble_file(const char *in_path, const char *out_path, bool raw_mode, bool obj,
                          const char *entry_opt) {
    // .include は共通の前処理で差し込む（2026-12-18、E-2）。.macro はこのあと自分で扱う
    bool pp_reported = false;
    char *src = sgas_pp_load_include(in_path, sgas_x86_err_cb, &pp_reported);
    if (!src && pp_reported) return false;
    if (!src) {
        sgas_errf("sgas: cannot open '%s'\n", in_path);
        return false;
    }

    as_ctx_t c = {0};
    if (obj) raw_mode = true;
    c.raw_mode = raw_mode;
    c.filename = in_path;
    c.align = 4u;
    if (obj) {
        c.obj = sgas_obj_new(SGAS_EM_ARM, 0x05000000u, false);
        if (!c.obj) as_err(&c, 0, "out of memory");
    }

    // 1. 組み込み RP2350 DCP マクロを事前登録
    register_macros_from_text(&c, k_builtin_dcp_macros);

    // 2. ヘッダ & スタートアップ領域確保 (.sgx モード)
    uint32_t entry_off = 0;
    const char *entry_sym = entry_opt ? entry_opt : "main";
    if (!raw_mode) {
        buf_reserve(&c.img, sizeof(sgx_header_t));
        memset(c.img.data, 0, sizeof(sgx_header_t));
        c.img.len = (uint32_t)sizeof(sgx_header_t);
        emit_sgx_runtime(&c, &entry_off, entry_sym);
        align_code(&c.img, 4);
    }

    // 3. ソース行を走査（ユーザー .macro/.endm を収集しつつ各行をアセンブル）
    const char *p = src;
    int line_no = 0;
    macro_def_t *cur_mac = NULL;
    while (*p && !c.has_error) {
        line_no++;
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        char *line = xstrdup_n(p, l);
        if (!line) break;
        p = nl ? nl + 1 : p + l;

        char *chk = xstrdup(line);
        if (chk) {
            strip_comment(chk);
            char *t = trim_ws(chk);
            if (cur_mac) {
                if (ci_cmp(t, ".endm") == 0) {
                    add_macro(&c, cur_mac);
                    cur_mac = NULL;
                } else if (*t && cur_mac->n_lines < MAX_MACRO_LINES) {
                    cur_mac->lines[cur_mac->n_lines++] = xstrdup(t);
                }
                free(chk); free(line); continue;
            }
            if (strncmp(t, ".macro", 6) == 0 && (t[6] == ' ' || t[6] == '\t')) {
                char *q = trim_ws(t + 6);
                char *sp = q;
                while (*sp && !isspace((unsigned char)*sp) && *sp != ',') sp++;
                cur_mac = (macro_def_t *)calloc(1, sizeof(macro_def_t));
                if (cur_mac) {
                    cur_mac->name = xstrdup_n(q, (size_t)(sp - q));
                    char *rest = trim_ws(sp);
                    if (*rest == ',') rest = trim_ws(rest + 1);
                    if (*rest) {
                        char *ps[MAX_MACRO_PARAMS];
                        int np = split_operands(rest, ps, MAX_MACRO_PARAMS);
                        for (int i = 0; i < np; i++) cur_mac->params[cur_mac->n_params++] = xstrdup(ps[i]);
                    }
                }
                free(chk); free(line); continue;
            }
            free(chk);
        }
        assemble_line(&c, line, line_no, 0);
        free(line);
    }
    free(src);

    // 残りのリテラルプールを掃き出し
    if (!c.has_error) flush_lit_pool(&c);

    // .sgx モード時、_start が定義されていて entry_opt 未指定ならエントリを _start に切替
    if (!raw_mode && !entry_opt && find_sym(&c, "_start") && !find_sym(&c, "main")) {
        for (int i = 0; i < c.n_fixups; i++) {
            if (c.fixups[i].kind == FX_BL && c.fixups[i].sym && strcmp(c.fixups[i].sym, "main") == 0 &&
                c.fixups[i].line == 0) {
                free(c.fixups[i].sym);
                c.fixups[i].sym = xstrdup("_start");
            }
        }
    }

    // .bss (__sgx_api_var) をイメージ末尾へ配置
    align_zero(&c.img, 4);
    uint32_t image_size = c.img.len;
    uint32_t bss_size = 0;
    if (!raw_mode) {
        c.addr_sgx_api_var = image_size;
        define_sym(&c, "__sgx_api_var", c.addr_sgx_api_var, false, false);
        bss_size = 4u;
    }

    // 4. Pass 2: 全 fixup 解決
    for (int i = 0; i < c.n_fixups && !c.has_error; i++) {
        fixup_t *fx = &c.fixups[i];
        uint32_t target = 0;
        bool is_func = false;
        bool is_const = false;
        if (c.obj && fx->local_num < 0 && !find_sym(&c, fx->sym)) {
            // -c: よそで定義される名前。命令の形を作ってから再配置を付ける
            uint32_t type = SGAS_R_ARM_ABS32;
            if (fx->kind == FX_B || fx->kind == FX_BL) {
                patch_bw(&c.img, fx->inst_off, fx->inst_off + 4u, fx->kind == FX_BL);
                type = (fx->kind == FX_BL) ? SGAS_R_ARM_THM_CALL : SGAS_R_ARM_THM_JUMP24;
            } else if (fx->kind == FX_BCOND) {
                patch_bcond_w(&c.img, fx->inst_off, fx->inst_off + 4u, fx->cond);
                type = SGAS_R_ARM_THM_JUMP19;
            } else if (fx->kind != FX_WORD_ABS) {
                as_err(&c, fx->line, "'%s' must be defined in this file (adr, cbz, cbnz)", fx->sym);
                break;
            }
            sgas_obj_reloc(c.obj, fx->inst_off, type, fx->sym, fx->addend);
            continue;
        }
        if (fx->local_num >= 0) {
            bool found = false;
            if (fx->local_fwd) {
                for (int j = 0; j < c.n_llbls; j++) {
                    if (c.llbls[j].num == fx->local_num && c.llbls[j].addr > fx->inst_off) {
                        target = c.llbls[j].addr; found = true; break;
                    }
                }
            } else {
                for (int j = c.n_llbls - 1; j >= 0; j--) {
                    if (c.llbls[j].num == fx->local_num && c.llbls[j].addr <= fx->inst_off) {
                        target = c.llbls[j].addr; found = true; break;
                    }
                }
            }
            if (!found) { as_err(&c, fx->line, "undefined local label %d%c", fx->local_num, fx->local_fwd ? 'f' : 'b'); break; }
        } else {
            sym_t *sym = find_sym(&c, fx->sym);
            if (!sym) { as_err(&c, fx->line, "undefined symbol '%s'", fx->sym ? fx->sym : ""); break; }
            target = (uint32_t)((int32_t)sym->addr + fx->addend);
            is_func = sym->is_func;
            is_const = sym->is_const;
        }
        switch (fx->kind) {
        case FX_B:     patch_bw(&c.img, fx->inst_off, target, false); break;
        case FX_BL:    patch_bw(&c.img, fx->inst_off, target, true); break;
        case FX_BCOND: patch_bcond_w(&c.img, fx->inst_off, target, fx->cond); break;
        case FX_ADR:   patch_adr_w(&c.img, fx->inst_off, target, fx->reg); break;
        case FX_CBZ: {
            int32_t diff = (int32_t)target - (int32_t)(fx->inst_off + 4u);
            if (diff < 0 || diff > 126 || (diff & 1)) {
                as_err(&c, fx->line, "cbz/cbnz target out of range (%d)", diff);
                break;
            }
            uint16_t i_bit = (uint16_t)(((uint32_t)diff >> 6) & 1u);
            uint16_t imm5  = (uint16_t)(((uint32_t)diff >> 1) & 0x1Fu);
            patch16(&c.img, fx->inst_off,
                    (uint16_t)(0xB100u | ((uint16_t)fx->cond << 11) | (i_bit << 9) | (imm5 << 3) | (uint16_t)fx->reg));
            break;
        }
        case FX_WORD_ABS:
            if (is_func) target |= 1u;
            if (c.obj && !is_const) {
                sgas_obj_reloc(c.obj, fx->inst_off, SGAS_R_ARM_ABS32, "$text", (int32_t)target);
                break;
            }
            patch32_le(&c.img, fx->inst_off, target);
            if (!raw_mode) reloc_push(&c, fx->inst_off);
            break;
        default: break;
        }
    }

    bool ok = !c.has_error;
    if (ok && c.obj) {
        sgas_obj_define(c.obj, "$text", SGAS_SEC_TEXT, 0u, false);
        for (int i = 0; i < c.n_syms; i++) {
            const sym_t *s = &c.syms[i];
            sgas_obj_define(c.obj, s->name, s->is_const ? SGAS_SEC_ABS : SGAS_SEC_TEXT,
                            (s->addr | ((s->is_func && !s->is_const) ? 1u : 0u)),
                            (s->is_func && !s->is_const));
        }
        ok = sgas_obj_write(c.obj, c.img.data, c.img.len, c.align, 0u, out_path, sgas_x86_err_cb);
    } else if (ok) {
        if (!raw_mode) {
            reloc_push(&c, (uint32_t)offsetof(sgx_header_t, entry));
            sgx_header_t hdr;
            memset(&hdr, 0, sizeof(hdr));
            hdr.magic = SGX_MAGIC;
            hdr.abi_major = SGX_ABI_MAJOR;
            hdr.abi_minor = 43;
            hdr.header_size = (uint32_t)sizeof(sgx_header_t);
            hdr.link_base = SGX_LINK_BASE;
            hdr.image_size = image_size;
            hdr.bss_size = bss_size;
            hdr.entry = entry_off | 1u;
            snprintf(hdr.name, sizeof(hdr.name), "sgas_app");
            hdr.reloc_count = c.n_relocs;
            memcpy(c.img.data, &hdr, sizeof(hdr));
        }

        FILE *fp = fopen(out_path, "wb");
        if (!fp) {
            sgas_errf("sgas: cannot open '%s' for writing\n", out_path);
            ok = false;
        } else {
            if (image_size > 0 && fwrite(c.img.data, 1, image_size, fp) != image_size) ok = false;
            if (!raw_mode) {
                for (uint32_t i = 0; ok && i < c.n_relocs; i++) {
                    uint8_t le[4] = {
                        (uint8_t)(c.relocs[i] & 0xFFu),
                        (uint8_t)((c.relocs[i] >> 8) & 0xFFu),
                        (uint8_t)((c.relocs[i] >> 16) & 0xFFu),
                        (uint8_t)((c.relocs[i] >> 24) & 0xFFu)
                    };
                    if (fwrite(le, 1, 4, fp) != 4) ok = false;
                }
            }
            fclose(fp);
        }
    }

    sgas_obj_free(c.obj);
    free_ctx(&c);
    return ok;
}

static void print_usage(void) {
    sgas_printf(
        "sgas %s - ARMv8-M (Cortex-M33 / RP2350 DCP) + x86 (8086/186/286) + 6502/65C02 + Z80 + 68000 assembler\n"
        "Usage: sgas [options] <input.s> [-o <output>]\n"
        "  -o <file>           Output file path (default: <input>.sgx/.com/.bin)\n"
        "  --target=<name>     m33-sgx (default), x86, 6502, z80 or 68000\n"
        "  --cpu=<name>        x86: 8086 (default), 186, 286; 6502: 6502 (default), 65c02\n"
        "  --fpu=<name>        x86 FPU: none (default), 8087, 287\n"
        "  -c                  ELF object (link with sgcc), <input>.o\n"
        "  --raw               Raw binary (Thumb-2, x86/6502/68000 flat, origin 0)\n"
        "  -e <sym>            ARM entry symbol (default: _start or main)\n"
        "  --list-targets      List available target backends\n"
        "  --list-dcp          List built-in RP2350 DCP coprocessor macros\n"
        "  -h, --help          Show this help\n"
        "  --version           Show version\n",
        SGAS_VERSION);
}

static void sgas_x86_err_cb(const char *msg) {
    if (msg) sgas_err(msg, strlen(msg));
}

static void print_targets(void) {
    sgas_printf(
        "m33-sgx  ARMv8-M Cortex-M33 Thumb-2/FPv5-SP/RP2350 DCP -> .sgx\n"
        "x86      Intel 8086/80186/80286 + 8087/287 -> DOS .COM\n"
        "6502     MOS 6502/65C02 -> CP/M-65 relocatable .COM\n"
        "z80      Zilog Z80 -> CP/M-80 .COM\n"
        "68000    Motorola 68000 -> flat binary\n");
}

static void print_dcp_macros(void) {
    sgas_printf(
        "Built-in RP2350 DCP (CP4) macros:\n"
        "  Low-level (73): INIT ADD0 ADD1 SUB1 SQR0 NORM NRDF NRDD NTDC NRDC\n"
        "    WXMD WYMD WEFD WXUP WYUP WXYU WXMS WXMO WXDD WXDQ WXUC WXIC WXDC WXFC WXFM WXFD WXFQ\n"
        "    RXVD RCMP RDFA RDFS RDFM RDFD RDFQ RDFG RDIC RDUC RXMD RYMD REFD RXMS RYMS RXYH RYMR RXMQ\n"
        "    RDDA RDDS RDDM RDDD RDDQ RDDG + non-destructive P* variants (PXVD..PDDG)\n"
        "  High-level (22, with optional _m suffix):\n"
        "    dcp_fadd dcp_fsub dcp_fmul dcp_fxprod dcp_fcmp dcp_fclassify\n"
        "    dcp_dadd dcp_dsub dcp_dcmp dcp_dclassify\n"
        "    dcp_int2double dcp_uint2double dcp_double2int dcp_double2uint\n"
        "    dcp_double2int_r dcp_double2uint_r dcp_int2float dcp_uint2float\n"
        "    dcp_float2int dcp_float2uint dcp_float2double dcp_double2float\n");
}

static int sgas_run(int argc, char **argv) {
    const char *in_path = NULL;
    const char *out_path = NULL;
    const char *entry_sym = NULL;
    const char *target_name = NULL;
    const char *cpu_name = NULL;
    const char *fpu_name = NULL;
    bool raw_mode = false;
    bool obj_mode = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(); return 0;
        }
        if (strcmp(argv[i], "--version") == 0) {
            sgas_printf("sgas %s (ARMv8-M Cortex-M33/RP2350 DCP + x86 8086/186/286+8087/287 + 6502/65C02 + Z80 + 68000)\n", SGAS_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--list-dcp") == 0) {
            print_dcp_macros(); return 0;
        }
        if (strcmp(argv[i], "--list-targets") == 0) {
            print_targets(); return 0;
        }
        if (strcmp(argv[i], "-c") == 0) {
            obj_mode = true; continue;
        }
        if (strcmp(argv[i], "--raw") == 0) {
            raw_mode = true; continue;
        }
        if (strncmp(argv[i], "--target=", 9) == 0) {
            target_name = argv[i] + 9; continue;
        }
        if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            target_name = argv[++i]; continue;
        }
        if (strncmp(argv[i], "--cpu=", 6) == 0) {
            cpu_name = argv[i] + 6; continue;
        }
        if (strcmp(argv[i], "--cpu") == 0 && i + 1 < argc) {
            cpu_name = argv[++i]; continue;
        }
        if (strncmp(argv[i], "--fpu=", 6) == 0) {
            fpu_name = argv[i] + 6; continue;
        }
        if (strcmp(argv[i], "--fpu") == 0 && i + 1 < argc) {
            fpu_name = argv[++i]; continue;
        }
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out_path = argv[++i]; continue;
        }
        if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
            entry_sym = argv[++i]; continue;
        }
        if (argv[i][0] == '-') {
            sgas_errf("sgas: unknown option '%s'\n", argv[i]);
            return 1;
        }
        in_path = argv[i];
    }

    if (!in_path) {
        print_usage();
        return 1;
    }

    int target_kind = 0; // 0 = m33-sgx, 1 = x86, 2 = 6502
    int m68k_fmt = 0;    // -c の形式: 0 フラット・1 Human68k・2 CP/M-68K・3 OS-9
    if (target_name && ci_cmp(target_name, "68000-human") == 0) m68k_fmt = 1;
    else if (target_name && ci_cmp(target_name, "68000-cpm") == 0) m68k_fmt = 2;
    else if (target_name && ci_cmp(target_name, "68000-os9") == 0) m68k_fmt = 3;
    if (m68k_fmt != 0) {
        if (!obj_mode) {
            sgas_errf("sgas: --target=%s needs -c (link the object with sgcc)\n", target_name);
            return 1;
        }
        target_name = "68000";
    }
    if (obj_mode && raw_mode) {
        sgas_errf("sgas: -c and --raw cannot be used together\n");
        return 1;
    }
    if (!target_name || !*target_name || ci_cmp(target_name, "m33-sgx") == 0 ||
        ci_cmp(target_name, "arm") == 0) {
        target_kind = 0;
    } else if (ci_cmp(target_name, "x86") == 0) {
        target_kind = 1;
    } else if (ci_cmp(target_name, "6502") == 0 || ci_cmp(target_name, "m6502") == 0 ||
               ci_cmp(target_name, "cpm65") == 0 || ci_cmp(target_name, "cpm65-6502") == 0) {
        target_kind = 2;
    } else if (ci_cmp(target_name, "z80") == 0 || ci_cmp(target_name, "cpm80") == 0 ||
               ci_cmp(target_name, "cpm-z80") == 0) {
        target_kind = 3;
    } else if (ci_cmp(target_name, "68000") == 0 || ci_cmp(target_name, "m68k") == 0 ||
               ci_cmp(target_name, "mc68000") == 0 || ci_cmp(target_name, "68k") == 0) {
        target_kind = 4;
    } else {
        sgas_errf("sgas: unknown target '%s' (use m33-sgx, x86, 6502, z80 or 68000)\n", target_name);
        return 1;
    }

    if (target_kind == 0 && ((cpu_name && *cpu_name) || (fpu_name && *fpu_name))) {
        sgas_errf("sgas: --cpu/--fpu are only for --target=x86, 6502, z80 or 68000\n");
        return 1;
    }
    if ((target_kind == 2 || target_kind == 3 || target_kind == 4) && fpu_name && *fpu_name) {
        sgas_errf("sgas: --fpu is only for --target=x86\n");
        return 1;
    }
    if (target_kind == 4 && cpu_name && *cpu_name &&
        !(ci_cmp(cpu_name, "68000") == 0 || ci_cmp(cpu_name, "m68000") == 0 ||
          ci_cmp(cpu_name, "mc68000") == 0 || ci_cmp(cpu_name, "68k") == 0)) {
        sgas_errf("sgas: 68000: unknown CPU '%s' (use 68000)\n", cpu_name);
        return 1;
    }
    if (target_kind == 3 && cpu_name && *cpu_name &&
        !(ci_cmp(cpu_name, "z80") == 0 || ci_cmp(cpu_name, "zilog") == 0)) {
        sgas_errf("sgas: z80: unknown CPU '%s' (use z80)\n", cpu_name);
        return 1;
    }

    int x86_cpu = XASM_CPU_8086;
    int x86_fpu = XASM_FPU_NONE;
    int m6502_cpu = M6502_CPU_6502;
    if (target_kind == 1) {
        if (cpu_name && *cpu_name) {
            if (ci_cmp(cpu_name, "8086") == 0 || ci_cmp(cpu_name, "i8086") == 0 || ci_cmp(cpu_name, "86") == 0) {
                x86_cpu = XASM_CPU_8086;
            } else if (ci_cmp(cpu_name, "186") == 0 || ci_cmp(cpu_name, "80186") == 0 || ci_cmp(cpu_name, "i186") == 0) {
                x86_cpu = XASM_CPU_186;
            } else if (ci_cmp(cpu_name, "286") == 0 || ci_cmp(cpu_name, "80286") == 0 || ci_cmp(cpu_name, "i286") == 0) {
                x86_cpu = XASM_CPU_286;
            } else {
                sgas_errf("sgas: x86: unknown CPU '%s' (use 8086, 186 or 286)\n", cpu_name);
                return 1;
            }
        }
        if (fpu_name && *fpu_name) {
            if (ci_cmp(fpu_name, "none") == 0 || ci_cmp(fpu_name, "no") == 0 ||
                ci_cmp(fpu_name, "off") == 0 || ci_cmp(fpu_name, "0") == 0) {
                x86_fpu = XASM_FPU_NONE;
            } else if (ci_cmp(fpu_name, "8087") == 0) {
                x86_fpu = XASM_FPU_8087;
            } else if (ci_cmp(fpu_name, "87") == 0 || ci_cmp(fpu_name, "on") == 0 ||
                       ci_cmp(fpu_name, "yes") == 0 || ci_cmp(fpu_name, "1") == 0) {
                x86_fpu = (x86_cpu == XASM_CPU_286) ? XASM_FPU_287 : XASM_FPU_8087;
            } else if (ci_cmp(fpu_name, "287") == 0) {
                x86_fpu = XASM_FPU_287;
            } else {
                sgas_errf("sgas: x86: unknown FPU '%s' (use none, 8087 or 287)\n", fpu_name);
                return 1;
            }
        }
    } else if (target_kind == 2) {
        if (cpu_name && *cpu_name) {
            if (ci_cmp(cpu_name, "6502") == 0 || ci_cmp(cpu_name, "nmos6502") == 0 ||
                ci_cmp(cpu_name, "mos6502") == 0) {
                m6502_cpu = M6502_CPU_6502;
            } else if (ci_cmp(cpu_name, "65c02") == 0 || ci_cmp(cpu_name, "w65c02") == 0 ||
                       ci_cmp(cpu_name, "cmos6502") == 0 || ci_cmp(cpu_name, "65sc02") == 0) {
                m6502_cpu = M6502_CPU_65C02;
            } else if (ci_cmp(cpu_name, "65816") == 0 || ci_cmp(cpu_name, "65c816") == 0) {
                sgas_errf("sgas: 6502: 65816 is not supported yet (future work)\n");
                return 1;
            } else {
                sgas_errf("sgas: 6502: unknown CPU '%s' (use 6502 or 65c02)\n", cpu_name);
                return 1;
            }
        }
    }

    char default_out[256];
    if (!out_path) {
        size_t l = strlen(in_path);
        const char *dot = strrchr(in_path, '.');
        size_t base_l = (dot && dot > in_path) ? (size_t)(dot - in_path) : l;
        if (base_l > sizeof(default_out) - 6) base_l = sizeof(default_out) - 6;
        memcpy(default_out, in_path, base_l);
        const char *ext = obj_mode ? ".o" : raw_mode ? ".bin" : (target_kind == 4 ? ".bin" :
                                               (target_kind != 0 ? ".com" : ".sgx"));
        strcpy(default_out + base_l, ext);
        out_path = default_out;
    }

    if (target_kind == 1) {
        return x86asm_assemble_file(in_path, out_path, x86_cpu, x86_fpu, raw_mode, obj_mode, sgas_x86_err_cb) ? 0 : 1;
    }
    if (target_kind == 2) {
        return m6502asm_assemble_file(in_path, out_path, m6502_cpu, raw_mode, obj_mode, sgas_x86_err_cb) ? 0 : 1;
    }
    if (target_kind == 3) {
        return z80asm_assemble_file(in_path, out_path, raw_mode, obj_mode, sgas_x86_err_cb) ? 0 : 1;
    }
    if (target_kind == 4) {
        return m68kasm_assemble_file(in_path, out_path, raw_mode, obj_mode ? (m68k_fmt + 1) : 0, sgas_x86_err_cb) ? 0 : 1;
    }
    return assemble_file(in_path, out_path, raw_mode, obj_mode, entry_sym) ? 0 : 1;
}

#ifdef SGAS_HOST_TEST
int main(int argc, char **argv) {
    return sgas_run(argc, argv);
}
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    g_sgx = api;
    return sgas_run(argc, argv);
}
#endif
