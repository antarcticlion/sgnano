// target_68000.c — Motorola 68000（フラットバイナリ、ベクタ表付き）バックエンド
// 2026-12-15 (MIT License)
//
//   sgcc --target=68000 file.c -o file.bin
//
// 0x0000..0x00FF は固定のベクタ表（0: 初期 SSP、4: 初期 PC、0xBC: TRAP #15）。
// 0x0100 以降にコード・rodata・data を置き、.bss は起動コードが 0 で埋める。
// 初期 SSP は 0x000FF000（1MB の RAM の上寄り）。データはビッグエンディアン。
// int/long/ポインタは 32 ビット、short 16 ビット、char 8 ビット（符号なし）。
// 式の値は D0、関数呼び出しは引数を右から左へ 4 バイトずつ積み、呼ぶ側が片づける。
// ランタイムの文字出力と終了は TRAP #15（D0=0 終了、D1=状態 / D0=1 文字出力、D1=文字）。
#include "sgcc.h"
#include "sgcc_link.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define M68K_HEADER_SIZE 0x0100u
#define M68K_STACK_TOP 0x000FF000u
#define M68K_TRAP15_VECTOR 0x00BCu // 47 * 4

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
static void b8(buf_t *b, uint8_t v) {
    buf_reserve(b, 1);
    if (b->len < b->cap) b->data[b->len++] = v;
}

static bool eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char x = *a++, y = *b++;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}

static bool parse_cpu_opts(const sgcc_opts_t *opts, sgcc_diag_t *diag) {
    const char *s = (opts && opts->cpu_name) ? opts->cpu_name : NULL;
    if (!s || !*s || eq_ci(s, "68000") || eq_ci(s, "m68000") ||
        eq_ci(s, "mc68000") || eq_ci(s, "m68k") || eq_ci(s, "68k"))
        return true;
    static const char *const future[] = {
        "68008", "68010", "68020", "68030", "68040", "68060", "cpu32", NULL
    };
    for (int i = 0; future[i]; i++) {
        if (eq_ci(s, future[i])) {
            sgcc_error(diag, NULL, 0,
                       "68000: %s is not supported yet (future work)", s);
            return false;
        }
    }
    sgcc_error(diag, NULL, 0,
               "68000: unknown CPU '%s' (use 68000)", s);
    return false;
}

typedef enum {
    M68K_FMT_FLAT = 0,
    M68K_FMT_HUMAN,
    M68K_FMT_CPM,
    M68K_FMT_OS9
} m68k_fmt_t;

static m68k_fmt_t m68k_format_of(const sgcc_opts_t *opts) {
    const char *s = (opts && opts->target_name) ? opts->target_name : "";
    if (eq_ci(s, "68000-os9") || eq_ci(s, "os9") || eq_ci(s, "os9-68000") ||
        eq_ci(s, "m68k-os9") || eq_ci(s, "68000-os9k"))
        return M68K_FMT_OS9;
    if (eq_ci(s, "68000-human") || eq_ci(s, "human68k") ||
        eq_ci(s, "human68k-68000") || eq_ci(s, "68000-human68k") ||
        eq_ci(s, "x68000") || eq_ci(s, "68000-x"))
        return M68K_FMT_HUMAN;
    if (eq_ci(s, "68000-cpm") || eq_ci(s, "cpm68k") ||
        eq_ci(s, "cpm-68k") || eq_ci(s, "68000-cpm68k") ||
        eq_ci(s, "68000-cpm-68k"))
        return M68K_FMT_CPM;
    return M68K_FMT_FLAT;
}

static void m68k_err(sgcc_diag_t *diag, int line, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void m68k_err(sgcc_diag_t *diag, int line, const char *fmt, ...) {
    char msg[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    sgcc_error(diag, NULL, line, "%s", msg);
}

// ---- シンボル・fixup・断片 ----
typedef struct {
    char *name;
    uint32_t addr;
    bool defined;
    int chunk; // リンカースクリプト配置時の断片番号（-1 = 固定／ヘッダ）
    uint32_t chunk_off;
} sym_t;

enum { M68K_FIX_ABS32 = 0, M68K_FIX_PCREL16 = 1, M68K_FIX_A6D16 = 2,
       M68K_FIX_DATA_ABS32 = 3 };

typedef struct {
    uint32_t off; // 古いレイアウトでの位置（ヘッダ・コード・データ）
    char *sym;
    int32_t addend;
    int chunk;
    uint32_t chunk_off;
    uint8_t kind;
} fix_t;

typedef struct {
    char name[48];
    const sgcc_node_t *node;
} sw_label_t;

// 分岐と飛び越しの表の 1 項（sgcc_68000_opt.inc）
typedef struct {
    uint32_t at;   // 位置（縮める前）
    uint32_t to;   // 飛び先（縮める前）
    int label;
    int base;      // 表の頭の札
    uint8_t kind;  // 0 = BRA、1 = Bcc、2 = 表の項
    uint8_t old;   // 縮める前の長さ
    uint8_t now;   // いまの長さ
} mo_j_t;
typedef struct {
    const char *name; // goto の札（case なら NULL）
    const void *node;
    int label;
} mo_key_t;

typedef struct {
    const sgcc_unit_t *unit;
    sgcc_diag_t *diag;
    const sgcc_opts_t *opts;
    m68k_fmt_t fmt;
    bool pic;

    // -O1 / -Os の生成器の状態
    int opt;
    int near;       // 2 = 記号を PC 相対で読む・呼ぶ、1 = 呼ぶだけ、0 = 絶対番地
    bool too_far;   // near で届かなかった
    bool no_tab;
    bool bare_rts;  // 出口が RTS だけ
    uint32_t *ol;   // 札の位置
    int n_ol, cap_ol;
    mo_j_t *oj;
    int n_oj, cap_oj;
    mo_key_t *ok;
    int n_ok, cap_ok;
    int obrk[64], ocont[64];
    uint32_t zf_at, nf_at; // この位置なら、zf_r の値で Z（N）が立っている
    int zf_r;
    uint32_t dl_at;        // この位置なら、D[dl_r] にフレームの dl_d の値がある
    int dl_r, dl_d;

    buf_t img;
    buf_t data; // OS-9 用: 初期化データ（data_base+0 からの並び）
    sym_t *syms;
    int n_syms, cap_syms;
    fix_t *fixes;
    int n_fixes, cap_fixes;

    bool link_mode;
    bool object_mode; // ELF オブジェクト出力（-c）
    sgcc_link_script_t *link_script;
    sgcc_link_chunk_t *chunks;
    uint32_t *chunk_old;
    int n_chunks, cap_chunks;
    int cur_chunk;

    uint32_t bss_start_old, bss_end_old;

    int label_seq;
    int fn_seq;
    const sgcc_type_t *cur_ret_ty;
    uint32_t cur_va_off;
    char epi_name[48];

    int loop_depth;
    bool frame_switch[64];
    char break_name[64][48];
    char cont_name[64][48];

    sw_label_t *sw;
    int n_sw, cap_sw;

    bool need_mul, need_udiv, need_sdiv;
    bool need_copy_helper;
    bool need_putchar, need_puts, need_putint;
    bool need_exit, need_underscore_exit, need_abort;
    bool need_strlen, need_strcmp, need_strcpy, need_strncpy;
    bool need_memcpy_func, need_memset, need_memcmp;
    bool need_gfx;
    bool need_sys; // __sgcc_f_*・__sgcc_bdos（libc の下回り。2026-12-19）
} t68_ctx_t;

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    return p;
}
static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = (char *)xmalloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static int chunk_begin(t68_ctx_t *c, const char *name, const char *owner,
                       uint32_t align, uint32_t old_start, bool is_bss) {
    if (!c->link_mode && !c->object_mode) return -1;
    if (c->n_chunks >= c->cap_chunks) {
        int nc = c->cap_chunks ? c->cap_chunks * 2 : 32;
        sgcc_link_chunk_t *nch = (sgcc_link_chunk_t *)realloc(c->chunks, (size_t)nc * sizeof *nch);
        uint32_t *nold = (uint32_t *)realloc(c->chunk_old, (size_t)nc * sizeof *nold);
        if (!nch || !nold) {
            if (nch) c->chunks = nch;
            if (nold) c->chunk_old = nold;
            m68k_err(c->diag, 0, "68000: out of memory");
            return -1;
        }
        c->chunks = nch;
        c->chunk_old = nold;
        c->cap_chunks = nc;
    }
    int idx = c->n_chunks++;
    memset(&c->chunks[idx], 0, sizeof c->chunks[idx]);
    c->chunks[idx].name = name;
    c->chunks[idx].owner = owner;
    c->chunks[idx].align = align < 1 ? 1 : align;
    c->chunks[idx].is_bss = is_bss;
    c->chunk_old[idx] = old_start;
    c->cur_chunk = idx;
    return idx;
}
static void chunk_finish(t68_ctx_t *c, int idx, uint32_t size) {
    if (idx >= 0 && idx < c->n_chunks) c->chunks[idx].size = size;
    if (c->cur_chunk == idx) c->cur_chunk = -1;
}
static const char *obj_section_name(const sgcc_obj_t *g) {
    if (g->section && *g->section) return g->section;
    if (g->name && strncmp(g->name, ".Lstr_", 6) == 0) return ".rodata";
    if (g->has_init) return ".data";
    return ".bss";
}

static void sym_define(t68_ctx_t *c, const char *name, uint32_t addr) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) {
            if (c->syms[i].defined) {
                m68k_err(c->diag, 0, "68000: symbol '%s' is already defined", name);
                return;
            }
            c->syms[i].addr = addr;
            c->syms[i].defined = true;
            c->syms[i].chunk = c->cur_chunk;
            c->syms[i].chunk_off = (c->cur_chunk >= 0 && c->cur_chunk < c->n_chunks)
                ? addr - c->chunk_old[c->cur_chunk] : 0;
            return;
        }
    }
    if (c->n_syms >= c->cap_syms) {
        int nc = c->cap_syms ? c->cap_syms * 2 : 128;
        sym_t *ns = (sym_t *)realloc(c->syms, (size_t)nc * sizeof(sym_t));
        if (!ns) {
            m68k_err(c->diag, 0, "68000: out of memory");
            return;
        }
        c->syms = ns;
        c->cap_syms = nc;
    }
    c->syms[c->n_syms].name = xstrdup(name);
    c->syms[c->n_syms].addr = addr;
    c->syms[c->n_syms].defined = true;
    c->syms[c->n_syms].chunk = c->cur_chunk;
    c->syms[c->n_syms].chunk_off = (c->cur_chunk >= 0 && c->cur_chunk < c->n_chunks)
        ? addr - c->chunk_old[c->cur_chunk] : 0;
    c->n_syms++;
}
static sym_t *sym_find(t68_ctx_t *c, const char *name) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) return &c->syms[i];
    }
    return NULL;
}
static void fix_add_kind(t68_ctx_t *c, uint32_t off, uint8_t kind,
                         const char *sym, int32_t addend) {
    if (c->n_fixes >= c->cap_fixes) {
        int nc = c->cap_fixes ? c->cap_fixes * 2 : 128;
        fix_t *nf = (fix_t *)realloc(c->fixes, (size_t)nc * sizeof(fix_t));
        if (!nf) {
            m68k_err(c->diag, 0, "68000: out of memory");
            return;
        }
        c->fixes = nf;
        c->cap_fixes = nc;
    }
    fix_t *f = &c->fixes[c->n_fixes++];
    f->off = off;
    f->sym = xstrdup(sym);
    f->addend = addend;
    f->chunk = c->cur_chunk;
    f->chunk_off = (c->cur_chunk >= 0 && c->cur_chunk < c->n_chunks)
        ? off - c->chunk_old[c->cur_chunk] : off;
    f->kind = kind;
}
static void fix_add(t68_ctx_t *c, uint32_t off, const char *sym, int32_t addend) {
    fix_add_kind(c, off, M68K_FIX_ABS32, sym, addend);
}

// ---- 68000 の命令を出す小道具（すべてビッグエンディアン）----
static void w16(t68_ctx_t *c, uint16_t v) {
    b8(&c->img, (uint8_t)(v >> 8));
    b8(&c->img, (uint8_t)v);
}
static void w32(t68_ctx_t *c, uint32_t v) {
    b8(&c->img, (uint8_t)(v >> 24));
    b8(&c->img, (uint8_t)(v >> 16));
    b8(&c->img, (uint8_t)(v >> 8));
    b8(&c->img, (uint8_t)v);
}
static void emit_abs32(t68_ctx_t *c, const char *sym, int32_t addend) {
    uint32_t off = c->img.len;
    w32(c, 0);
    fix_add(c, off, sym, addend);
}

enum { R_D0 = 0, R_D1, R_D2, R_D3, R_D4, R_D5, R_D6, R_D7 };
enum { R_A0 = 0, R_A1, R_A2, R_A3, R_A4, R_A5, R_A6, R_A7 };

enum {
    CC_T = 0, CC_F = 1, CC_HI = 2, CC_LS = 3, CC_CC = 4, CC_CS = 5,
    CC_NE = 6, CC_EQ = 7, CC_VC = 8, CC_VS = 9, CC_PL = 10, CC_MI = 11,
    CC_GE = 12, CC_LT = 13, CC_GT = 14, CC_LE = 15
};
static int inv_cond(int cc) {
    static const int inv[16] = { 1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14 };
    return inv[cc & 15];
}

static uint16_t move_sz_bits(int sz) {
    return sz == 1 ? 0x1000u : (sz == 2 ? 0x3000u : 0x2000u);
}
static void e_move_reg_dn(t68_ctx_t *c, int sz, int src_mode, int src_reg, int dst_dn) {
    w16(c, (uint16_t)(move_sz_bits(sz) | ((uint32_t)(dst_dn & 7) << 9) |
                      ((uint32_t)(src_mode & 7) << 3) | (uint32_t)(src_reg & 7)));
}
static void e_move_dn_ea(t68_ctx_t *c, int sz, int src_dn, int dst_mode, int dst_reg) {
    w16(c, (uint16_t)(move_sz_bits(sz) | ((uint32_t)(dst_reg & 7) << 9) |
                      ((uint32_t)(dst_mode & 7) << 6) | (uint32_t)(src_dn & 7)));
}
static void e_move_ea_an(t68_ctx_t *c, int sz, int src_mode, int src_reg, int dst_an) {
    w16(c, (uint16_t)(move_sz_bits(sz) | ((uint32_t)(dst_an & 7) << 9) |
                      (1u << 6) | ((uint32_t)(src_mode & 7) << 3) |
                      (uint32_t)(src_reg & 7)));
}
static void e_moveq(t68_ctx_t *c, int dn, int imm) {
    w16(c, (uint16_t)(0x7000u | ((uint32_t)(dn & 7) << 9) | ((uint32_t)imm & 0xFFu)));
}
static void e_move_imm_l(t68_ctx_t *c, int dn, uint32_t v) {
    w16(c, (uint16_t)(0x203Cu | ((uint32_t)(dn & 7) << 9)));
    w32(c, v);
}
static void e_movea_imm_sym(t68_ctx_t *c, int an, const char *sym, int32_t addend) {
    w16(c, (uint16_t)(0x207Cu | ((uint32_t)(an & 7) << 9)));
    emit_abs32(c, sym, addend);
}
static void e_move_d16an_dn(t68_ctx_t *c, int sz, int an, int disp, int dn) {
    e_move_reg_dn(c, sz, 5, an, dn);
    w16(c, (uint16_t)disp);
}
static void e_move_dn_d16an(t68_ctx_t *c, int sz, int dn, int an, int disp) {
    e_move_dn_ea(c, sz, dn, 5, an);
    w16(c, (uint16_t)disp);
}
static void e_movea_d16an_an(t68_ctx_t *c, int src_an, int disp, int dst_an) {
    e_move_ea_an(c, 4, 5, src_an, dst_an);
    w16(c, (uint16_t)disp);
}
static void e_movea_postsp_an(t68_ctx_t *c, int an) {
    e_move_ea_an(c, 4, 3, R_A7, an);
}
static void e_move_dn_negsp(t68_ctx_t *c, int dn) {
    e_move_dn_ea(c, 4, dn, 4, R_A7);
}
static void e_move_postsp_dn(t68_ctx_t *c, int dn) {
    e_move_reg_dn(c, 4, 3, R_A7, dn);
}
static void e_move_dn_dn(t68_ctx_t *c, int dst, int src) {
    e_move_reg_dn(c, 4, 0, src, dst);
}
static void e_move_an_dn(t68_ctx_t *c, int dn, int an) {
    e_move_reg_dn(c, 4, 1, an, dn);
}
static void e_move_dn_an(t68_ctx_t *c, int an, int dn) {
    e_move_ea_an(c, 4, 0, dn, an);
}
static void e_move_ind_an_dn(t68_ctx_t *c, int sz, int an, int dn) {
    e_move_reg_dn(c, sz, 2, an, dn);
}
static void e_move_dn_ind_an(t68_ctx_t *c, int sz, int dn, int an) {
    e_move_dn_ea(c, sz, dn, 2, an);
}
static void e_move_an_postinc_dn(t68_ctx_t *c, int sz, int an, int dn) {
    e_move_reg_dn(c, sz, 3, an, dn);
}
static void e_move_dn_an_postinc(t68_ctx_t *c, int sz, int dn, int an) {
    e_move_dn_ea(c, sz, dn, 3, an);
}
static void e_lea_d16an_an(t68_ctx_t *c, int src_an, int disp, int dst_an) {
    w16(c, (uint16_t)(0x41C0u | ((uint32_t)(dst_an & 7) << 9) |
                      (5u << 3) | (uint32_t)(src_an & 7)));
    w16(c, (uint16_t)disp);
}
static void e_jmp(t68_ctx_t *c, const char *sym) {
    if (c->pic) {
        w16(c, 0x4EFAu); // JMP d16(PC)
        uint32_t off = c->img.len;
        w16(c, 0);
        fix_add_kind(c, off, M68K_FIX_PCREL16, sym, 0);
        return;
    }
    w16(c, 0x4EF9u);
    emit_abs32(c, sym, 0);
}
static void e_jsr(t68_ctx_t *c, const char *sym) {
    if (c->pic) {
        w16(c, 0x4EBAu); // JSR d16(PC)
        uint32_t off = c->img.len;
        w16(c, 0);
        fix_add_kind(c, off, M68K_FIX_PCREL16, sym, 0);
        return;
    }
    w16(c, 0x4EB9u);
    emit_abs32(c, sym, 0);
}
// cond が真なら sym へ飛ぶ（通常は逆条件の短い分岐で JMP 絶対を飛び越す）
static void e_jcc(t68_ctx_t *c, int cc, const char *sym) {
    if (c->pic) {
        w16(c, (uint16_t)(0x6000u | ((uint32_t)(cc & 15) << 8))); // Bcc.W
        uint32_t off = c->img.len;
        w16(c, 0);
        fix_add_kind(c, off, M68K_FIX_PCREL16, sym, 0);
        return;
    }
    w16(c, (uint16_t)(0x6000u | ((uint32_t)(inv_cond(cc) & 15) << 8) | 6u));
    w16(c, 0x4EF9u);
    emit_abs32(c, sym, 0);
}
static void e_scc_dn(t68_ctx_t *c, int cc, int dn) {
    w16(c, (uint16_t)(0x50C0u | ((uint32_t)(cc & 15) << 8) | (uint32_t)(dn & 7)));
}
static void e_link_a5(t68_ctx_t *c) {
    w16(c, 0x4E55u);
    w16(c, 0);
}
static void e_unlk_a5(t68_ctx_t *c) { w16(c, 0x4E5Du); }
static void e_rts(t68_ctx_t *c) { w16(c, 0x4E75u); }
static void e_rte(t68_ctx_t *c) { w16(c, 0x4E73u); }
static void e_trap15(t68_ctx_t *c) { w16(c, 0x4E4Fu); }
static void e_stop(t68_ctx_t *c) {
    w16(c, 0x4E72u);
    w16(c, 0x2700u);
}

static void e_add_l_dn_dn(t68_ctx_t *c, int dst, int src) {
    w16(c, (uint16_t)(0xD000u | ((uint32_t)(dst & 7) << 9) | 0x0080u | (uint32_t)(src & 7)));
}
static void e_sub_l_dn_dn(t68_ctx_t *c, int dst, int src) {
    w16(c, (uint16_t)(0x9000u | ((uint32_t)(dst & 7) << 9) | 0x0080u | (uint32_t)(src & 7)));
}
static void e_and_l_dn_dn(t68_ctx_t *c, int dst, int src) {
    w16(c, (uint16_t)(0xC000u | ((uint32_t)(dst & 7) << 9) | 0x0080u | (uint32_t)(src & 7)));
}
static void e_or_l_dn_dn(t68_ctx_t *c, int dst, int src) {
    w16(c, (uint16_t)(0x8000u | ((uint32_t)(dst & 7) << 9) | 0x0080u | (uint32_t)(src & 7)));
}
static void e_eor_l_dn_dn(t68_ctx_t *c, int dst, int src) {
    w16(c, (uint16_t)(0xB000u | ((uint32_t)(src & 7) << 9) | 0x0180u | (uint32_t)(dst & 7)));
}
static void e_cmp_l_dn_dn(t68_ctx_t *c, int dst, int src) {
    w16(c, (uint16_t)(0xB000u | ((uint32_t)(dst & 7) << 9) | 0x0080u | (uint32_t)(src & 7)));
}
static void e_cmp_b_dn_dn(t68_ctx_t *c, int dst, int src) {
    w16(c, (uint16_t)(0xB000u | ((uint32_t)(dst & 7) << 9) | (uint32_t)(src & 7)));
}
static void e_cmpa_l_an_an(t68_ctx_t *c, int dst_an, int src_an) {
    w16(c, (uint16_t)(0xB000u | ((uint32_t)(dst_an & 7) << 9) |
                      (7u << 6) | (1u << 3) | (uint32_t)(src_an & 7)));
}
static void e_addq_l_dn(t68_ctx_t *c, int imm, int dn) {
    w16(c, (uint16_t)(0x5000u | ((uint32_t)(imm & 7) << 9) | 0x0080u | (uint32_t)(dn & 7)));
}
static void e_subq_l_dn(t68_ctx_t *c, int imm, int dn) {
    w16(c, (uint16_t)(0x5100u | ((uint32_t)(imm & 7) << 9) | 0x0080u | (uint32_t)(dn & 7)));
}
static void e_addq_l_an(t68_ctx_t *c, int imm, int an) {
    w16(c, (uint16_t)(0x5000u | ((uint32_t)(imm & 7) << 9) | 0x0080u |
                      (1u << 3) | (uint32_t)(an & 7)));
}
static void e_addi_l_imm_dn(t68_ctx_t *c, int dn, uint32_t imm) {
    w16(c, (uint16_t)(0x0680u | (uint32_t)(dn & 7)));
    w32(c, imm);
}
static void e_andi_l_imm_dn(t68_ctx_t *c, int dn, uint32_t imm) {
    w16(c, (uint16_t)(0x0280u | (uint32_t)(dn & 7)));
    w32(c, imm);
}
static void e_cmpi_l_imm_dn(t68_ctx_t *c, int dn, uint32_t imm) {
    w16(c, (uint16_t)(0x0C80u | (uint32_t)(dn & 7)));
    w32(c, imm);
}
static void e_neg_l_dn(t68_ctx_t *c, int dn) {
    w16(c, (uint16_t)(0x4480u | (uint32_t)(dn & 7)));
}
static void e_not_l_dn(t68_ctx_t *c, int dn) {
    w16(c, (uint16_t)(0x4680u | (uint32_t)(dn & 7)));
}
static void e_tst_l_dn(t68_ctx_t *c, int dn) {
    w16(c, (uint16_t)(0x4A80u | (uint32_t)(dn & 7)));
}
static void e_tst_b_dn(t68_ctx_t *c, int dn) {
    w16(c, (uint16_t)(0x4A00u | (uint32_t)(dn & 7)));
}
static void e_ext_w_dn(t68_ctx_t *c, int dn) {
    w16(c, (uint16_t)(0x4880u | (uint32_t)(dn & 7)));
}
static void e_ext_l_dn(t68_ctx_t *c, int dn) {
    w16(c, (uint16_t)(0x48C0u | (uint32_t)(dn & 7)));
}
static void e_clr_b_postinc_an(t68_ctx_t *c, int an) {
    w16(c, (uint16_t)(0x4218u | (uint32_t)(an & 7)));
}
static void e_lsl_l_dreg_dn(t68_ctx_t *c, int cnt, int dst) {
    w16(c, (uint16_t)(0xE1A8u | ((uint32_t)(cnt & 7) << 9) | (uint32_t)(dst & 7)));
}
static void e_lsr_l_dreg_dn(t68_ctx_t *c, int cnt, int dst) {
    w16(c, (uint16_t)(0xE0A8u | ((uint32_t)(cnt & 7) << 9) | (uint32_t)(dst & 7)));
}
static void e_asr_l_dreg_dn(t68_ctx_t *c, int cnt, int dst) {
    w16(c, (uint16_t)(0xE0A0u | ((uint32_t)(cnt & 7) << 9) | (uint32_t)(dst & 7)));
}
static void e_jsr_an(t68_ctx_t *c, int an) {
    w16(c, (uint16_t)(0x4E80u | (2u << 3) | (uint32_t)(an & 7)));
}

// ---- 型・値 ----
static bool ty_is_mem(const sgcc_type_t *t) {
    return t && (t->kind == TY_LLONG || t->kind == TY_FLOAT ||
                 t->kind == TY_DOUBLE || t->kind == TY_COMPLEX);
}
static bool ty_is_agg(const sgcc_type_t *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_UNION ||
                 t->kind == TY_ARRAY || t->kind == TY_FUNC ||
                 t->kind == TY_LLONG || t->kind == TY_FLOAT ||
                 t->kind == TY_DOUBLE || t->kind == TY_COMPLEX);
}
static bool ty_is_fp(const sgcc_type_t *t) {
    return t && (t->kind == TY_FLOAT || t->kind == TY_DOUBLE);
}
static bool ty_is_i64(const sgcc_type_t *t) {
    return t && t->kind == TY_LLONG;
}
static bool ty_unsigned(const sgcc_type_t *t) {
    if (!t) return false;
    if (t->kind == TY_PTR || t->kind == TY_ARRAY || t->kind == TY_FUNC ||
        t->kind == TY_BOOL)
        return true;
    return t->is_unsigned;
}
static int val_size(const sgcc_type_t *t) {
    if (!t) return -1;
    if (ty_is_agg(t)) return 4;
    if (t->size <= 1) return 1;
    if (t->size <= 2) return 2;
    if (t->size <= 4) return 4;
    return -1;
}
static void unsupported_type(t68_ctx_t *c, const sgcc_type_t *t, int line) {
    if (t && ty_is_fp(t))
        m68k_err(c->diag, line, "68000: floating point is not supported");
    else if (t && ty_is_i64(t))
        m68k_err(c->diag, line, "68000: long long is not implemented");
    else
        m68k_err(c->diag, line, "68000: type size %d is not supported",
                 t ? t->size : 0);
}
static bool check_expr_type(t68_ctx_t *c, const sgcc_type_t *t, int line) {
    if (!ty_is_agg(t) && val_size(t) < 0) {
        unsupported_type(c, t, line);
        return false;
    }
    return true;
}

static const sgcc_type_t k_ty_i32_s = { .kind = TY_INT, .size = 4, .align = 2 };
static const sgcc_type_t k_ty_i32_u = { .kind = TY_INT, .size = 4, .align = 2,
                                        .is_unsigned = true };
static const sgcc_type_t k_ty_ptr32 = { .kind = TY_PTR, .size = 4, .align = 2,
                                        .is_unsigned = true };

// D0 の値を型 t の幅・符号に合わせる（1/2 バイトは符号拡張または 0 埋め）
static void emit_norm_d0(t68_ctx_t *c, const sgcc_type_t *t) {
    if (!t || ty_is_agg(t)) return;
    int sz = t->size;
    bool u = ty_unsigned(t);
    if (sz <= 1) {
        if (u) {
            e_andi_l_imm_dn(c, R_D0, 0xFFu);
        } else {
            e_ext_w_dn(c, R_D0);
            e_ext_l_dn(c, R_D0);
        }
    } else if (sz <= 2) {
        if (u) e_andi_l_imm_dn(c, R_D0, 0xFFFFu);
        else e_ext_l_dn(c, R_D0);
    }
}

static void emit_convert(t68_ctx_t *c, const sgcc_type_t *from,
                         const sgcc_type_t *to, int line) {
    (void)c; (void)line;
    if (!from || !to) return;
    if (to->kind == TY_VOID) return;
    if (ty_is_agg(from) || ty_is_agg(to)) return;
    if (to->kind == TY_BOOL) {
        e_tst_l_dn(c, R_D0);
        e_scc_dn(c, CC_NE, R_D0);
        e_andi_l_imm_dn(c, R_D0, 1);
        return;
    }
    int ts = val_size(to);
    if (ts < 1) {
        unsupported_type(c, to, line);
        return;
    }
    if (ts >= 4) return;
    emit_norm_d0(c, to);
}

static const sgcc_type_t *common_op_type(const sgcc_type_t *a,
                                         const sgcc_type_t *b, bool *is_u) {
    bool ua = ty_unsigned(a), ub = ty_unsigned(b);
    int sa = val_size(a), sb = val_size(b);
    if (sa < 4) { sa = 4; ua = false; }
    if (sb < 4) { sb = 4; ub = false; }
    bool u = ua || ub;
    *is_u = u;
    (void)sa; (void)sb;
    return u ? &k_ty_i32_u : &k_ty_i32_s;
}

static void emit_load_a0_to_d0(t68_ctx_t *c, const sgcc_type_t *ty, int line) {
    if (ty_is_agg(ty)) {
        e_move_an_dn(c, R_D0, R_A0);
        return;
    }
    int sz = val_size(ty);
    if (sz < 1) {
        unsupported_type(c, ty, line);
        return;
    }
    if (sz == 1) {
        e_move_ind_an_dn(c, 1, R_A0, R_D0);
        emit_norm_d0(c, ty);
    } else if (sz == 2) {
        e_move_ind_an_dn(c, 2, R_A0, R_D0);
        emit_norm_d0(c, ty);
    } else {
        e_move_ind_an_dn(c, 4, R_A0, R_D0);
    }
}
static void emit_store_d0_to_a0(t68_ctx_t *c, const sgcc_type_t *ty, int line) {
    int sz = val_size(ty);
    if (sz < 1) {
        unsupported_type(c, ty, line);
        return;
    }
    e_move_dn_ind_an(c, sz, R_D0, R_A0);
}

static void gen_expr(t68_ctx_t *c, const sgcc_node_t *n);
static void gen_stmt(t68_ctx_t *c, const sgcc_node_t *n);
static void gen_addr(t68_ctx_t *c, const sgcc_node_t *n);

static uint32_t align_up_u32(uint32_t v, uint32_t a) {
    if (a <= 1) return v;
    return (v + a - 1u) & ~(a - 1u);
}

static char *new_label_name(t68_ctx_t *c, char buf[48]) {
    snprintf(buf, 48, ".__L%d", c->label_seq++);
    return buf;
}
static void define_label(t68_ctx_t *c, const char *name) {
    sym_define(c, name, c->img.len);
}

// ---- 番地の計算（結果は A0）----
static void emit_local_addr_a0(t68_ctx_t *c, int off) {
    if (off <= 32767) {
        e_lea_d16an_an(c, R_A5, -off, R_A0);
    } else {
        e_move_an_dn(c, R_D0, R_A5);
        e_move_imm_l(c, R_D1, (uint32_t)off);
        e_sub_l_dn_dn(c, R_D0, R_D1);
        e_move_dn_an(c, R_A0, R_D0);
    }
}
static bool sym_is_code(const t68_ctx_t *c, const char *sym) {
    if (!sym) return true;
    if (strncmp(sym, ".Lstr_", 6) == 0) return false;
    if (strcmp(sym, "__bss_start") == 0 || strcmp(sym, "__bss_end") == 0)
        return false;
    for (const sgcc_obj_t *g = c->unit->globals; g; g = g->next)
        if (strcmp(g->name, sym) == 0) return g->is_func;
    if (sym[0] == '.') return true; // 関数内ラベル
    return true;                    // ランタイムの関数・組み込み
}
static void emit_sym_addr_an(t68_ctx_t *c, int an, const char *sym,
                             int32_t addend) {
    if (c->pic) {
        if (sym_is_code(c, sym)) {
            w16(c, (uint16_t)(0x41C0u | ((uint32_t)(an & 7) << 9) | (7u << 3) |
                              2u)); // LEA d16(PC),An
        } else {
            w16(c, (uint16_t)(0x41C0u | ((uint32_t)(an & 7) << 9) | (5u << 3) |
                              (uint32_t)R_A6)); // LEA d16(A6),An
        }
        uint32_t off = c->img.len;
        w16(c, 0);
        fix_add_kind(c, off, sym_is_code(c, sym) ? M68K_FIX_PCREL16
                                                 : M68K_FIX_A6D16,
                     sym, addend);
        return;
    }
    e_movea_imm_sym(c, an, sym, addend);
}
static void emit_sym_addr_a0(t68_ctx_t *c, const char *sym, int32_t addend) {
    emit_sym_addr_an(c, R_A0, sym, addend);
}
static void emit_add_a0_imm(t68_ctx_t *c, int off) {
    if (off == 0) return;
    if (off <= 32767) {
        e_lea_d16an_an(c, R_A0, off, R_A0);
    } else {
        e_move_an_dn(c, R_D0, R_A0);
        e_move_imm_l(c, R_D1, (uint32_t)off);
        e_add_l_dn_dn(c, R_D0, R_D1);
        e_move_dn_an(c, R_A0, R_D0);
    }
}

static void gen_addr(t68_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (n->kind == ND_VAR && n->var) {
        if (n->var->is_local) emit_local_addr_a0(c, n->var->offset);
        else emit_sym_addr_a0(c, n->var->name, 0);
        return;
    }
    if (n->kind == ND_DEREF) {
        gen_expr(c, n->lhs);
        e_move_dn_an(c, R_A0, R_D0);
        return;
    }
    if (n->kind == ND_MEMBER && n->member) {
        gen_addr(c, n->lhs);
        if (n->member->offset > 0) emit_add_a0_imm(c, n->member->offset);
        return;
    }
    if (n->kind == ND_CPART) {
        gen_expr(c, n->lhs);
        if (n->ival != 0) {
            int sz = (n->lhs && n->lhs->ty && n->lhs->ty->base) ? n->lhs->ty->base->size : 8;
            e_move_dn_an(c, R_A0, R_D0);
            emit_add_a0_imm(c, sz);
            e_move_an_dn(c, R_D0, R_A0);
        }
        return;
    }
    if (n->kind == ND_COMMA) {
        gen_expr(c, n->lhs);
        gen_addr(c, n->rhs);
        return;
    }
    if ((n->kind == ND_CALL || n->kind == ND_COND || n->kind == ND_STMT_EXPR) &&
        n->ty && (ty_is_mem(n->ty) || n->ty->kind == TY_STRUCT ||
                  n->ty->kind == TY_UNION)) {
        gen_expr(c, n);
        return;
    }
    m68k_err(c->diag, n->line, "68000: not an lvalue");
}

// ---- 呼び出し・組み込み ----
static const sgcc_type_t *call_func_type(const sgcc_node_t *n) {
    const sgcc_type_t *t = NULL;
    if (n->var && n->var->ty) t = n->var->ty;
    else if (n->lhs && n->lhs->ty) t = n->lhs->ty;
    if (t && t->kind == TY_PTR) t = t->base;
    return (t && t->kind == TY_FUNC) ? t : NULL;
}
static bool user_defines_func(const t68_ctx_t *c, const char *name) {
    for (const sgcc_obj_t *g = c->unit->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && strcmp(g->name, name) == 0)
            return true;
    }
    return false;
}
static bool is_gfx_name(const char *name) {
    static const char *const names[] = {
        "gfx_open", "gfx_clear", "gfx_pixel", "gfx_line", "gfx_fill_rect",
        "gfx_palette", "gfx_present", "gfx_ms", "gfx_key", "gfx_checksum"
    };
    for (unsigned i = 0; i < (sizeof names / sizeof names[0]); i++)
        if (strcmp(name, names[i]) == 0) return true;
    return false;
}
// libc（sgcc_libc_rt.inc）の下回り。形式ごとの OS の呼び出しを 1 つずつ包む（2026-12-19）
static bool is_sys_name(const char *name) {
    return (strncmp(name, "__sgcc_f_", 9) == 0) || (strcmp(name, "__sgcc_bdos") == 0);
}
static void mark_builtin(t68_ctx_t *c, const char *name) {
    if (strcmp(name, "putchar") == 0) c->need_putchar = true;
    else if (strcmp(name, "puts") == 0) c->need_puts = true;
    else if (strcmp(name, "putint") == 0) c->need_putint = true;
    else if (strcmp(name, "exit") == 0) c->need_exit = true;
    else if (strcmp(name, "_exit") == 0) c->need_underscore_exit = true;
    else if (strcmp(name, "abort") == 0) c->need_abort = true;
    else if (strcmp(name, "strlen") == 0) c->need_strlen = true;
    else if (strcmp(name, "strcmp") == 0) c->need_strcmp = true;
    else if (strcmp(name, "strcpy") == 0) c->need_strcpy = true;
    else if (strcmp(name, "strncpy") == 0) c->need_strncpy = true;
    else if (strcmp(name, "memcpy") == 0) c->need_memcpy_func = true;
    else if (strcmp(name, "memset") == 0) c->need_memset = true;
    else if (strcmp(name, "memcmp") == 0) c->need_memcmp = true;
    else if (is_gfx_name(name)) c->need_gfx = true;
    else if (is_sys_name(name)) c->need_sys = true;
}
static bool is_builtin_name(const char *name) {
    return strcmp(name, "putchar") == 0 || strcmp(name, "puts") == 0 ||
           strcmp(name, "putint") == 0 || strcmp(name, "exit") == 0 ||
           strcmp(name, "_exit") == 0 || strcmp(name, "abort") == 0 ||
           strcmp(name, "strlen") == 0 || strcmp(name, "strcmp") == 0 ||
           strcmp(name, "strcpy") == 0 || strcmp(name, "strncpy") == 0 ||
           strcmp(name, "memcpy") == 0 || strcmp(name, "memset") == 0 ||
           strcmp(name, "memcmp") == 0 || is_gfx_name(name) ||
           is_sys_name(name);
}

static void gen_call(t68_ctx_t *c, const sgcc_node_t *n) {
    bool indirect = (n->func_name == NULL);
    if (!indirect && strcmp(n->func_name, "__sgcc_va_start") == 0) {
        e_lea_d16an_an(c, R_A5, (int)c->cur_va_off, R_A0);
        e_move_an_dn(c, R_D0, R_A0);
        return;
    }
    const sgcc_type_t *fty = call_func_type(n);
    const sgcc_node_t *argv[16];
    const sgcc_type_t *aty[16];
    int argc = 0;
    for (const sgcc_node_t *a = n->args; a; a = a->next) {
        if (argc >= 16) {
            m68k_err(c->diag, n->line, "68000: too many arguments");
            return;
        }
        argv[argc++] = a;
    }
    for (int i = 0; i < argc; i++) {
        const sgcc_type_t *t = argv[i]->ty;
        if (fty && fty->has_proto && i < fty->n_params && fty->param_tys && fty->param_tys[i]) {
            t = fty->param_tys[i];
        } else if (t && t->kind == TY_ARRAY) {
            t = &k_ty_ptr32;
        } else if (t && t->size < 4 && !ty_is_agg(t)) {
            t = &k_ty_i32_s;
        }
        if (!t) t = &k_ty_i32_s;
        if (!ty_is_mem(t) && !ty_is_agg(t) && val_size(t) < 1) {
            unsupported_type(c, t, argv[i]->line);
            return;
        }
        aty[i] = t;
    }
    bool ret_mem = n->ty && (ty_is_mem(n->ty) ||
                             n->ty->kind == TY_STRUCT ||
                             n->ty->kind == TY_UNION);
    if (indirect) {
        gen_expr(c, n->lhs);
        e_move_dn_negsp(c, R_D0);
    }
    for (int i = argc - 1; i >= 0; i--) {
        gen_expr(c, argv[i]);
        if (!ty_is_mem(aty[i]))
            emit_convert(c, argv[i]->ty, aty[i], argv[i]->line);
        e_move_dn_negsp(c, R_D0);
    }
    if (ret_mem) {
        if (!n->ret_var) {
            m68k_err(c->diag, n->line, "68000: missing hidden return storage");
            return;
        }
        emit_local_addr_a0(c, n->ret_var->offset);
        e_move_an_dn(c, R_D0, R_A0);
        e_move_dn_negsp(c, R_D0);
    }
    if (indirect) {
        int off = (argc + (ret_mem ? 1 : 0)) * 4;
        if (off <= 32767) e_movea_d16an_an(c, R_A7, off, R_A0);
        else {
            e_move_imm_l(c, R_D0, (uint32_t)off);
            e_movea_d16an_an(c, R_A7, 0, R_A0);
        }
        e_jsr_an(c, R_A0);
    } else if (n->func_name) {
        if (!user_defines_func(c, n->func_name) && is_gfx_name(n->func_name) &&
            c->fmt != M68K_FMT_FLAT) {
            m68k_err(c->diag, n->line,
                     "68000: gfx_* bridge is only available for flat images in comrun");
            return;
        }
        if (!user_defines_func(c, n->func_name) && is_builtin_name(n->func_name))
            mark_builtin(c, n->func_name);
        e_jsr(c, n->func_name);
    }
    int slots = argc + (indirect ? 1 : 0) + (ret_mem ? 1 : 0);
    if (slots > 0) e_lea_d16an_an(c, R_A7, slots * 4, R_A7);
    if (n->ty && n->ty->kind != TY_VOID) {
        if (ret_mem) {
            if (n->ret_var) {
                emit_local_addr_a0(c, n->ret_var->offset);
                e_move_an_dn(c, R_D0, R_A0);
            }
            return;
        }
        emit_norm_d0(c, n->ty);
    }
}

// ---- 式 ----
static void gen_expr(t68_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (!check_expr_type(c, n->ty, n->line)) return;
    switch (n->kind) {
    case ND_NUM:
        if (n->ival >= -128 && n->ival <= 127) {
            e_moveq(c, R_D0, (int)n->ival);
        } else {
            e_move_imm_l(c, R_D0, (uint32_t)n->ival);
        }
        emit_norm_d0(c, n->ty);
        return;
    case ND_VAR:
    case ND_DEREF:
    case ND_MEMBER:
    case ND_STR:
    case ND_CPART:
        gen_addr(c, n);
        if (n->ty && ty_is_agg(n->ty)) e_move_an_dn(c, R_D0, R_A0);
        else emit_load_a0_to_d0(c, n->ty, n->line);
        return;
    case ND_ADDR:
        gen_addr(c, n->lhs);
        e_move_an_dn(c, R_D0, R_A0);
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
        return;
    case ND_CAST:
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty, n->line);
        return;
    case ND_NEG:
        if (n->ty && ty_is_mem(n->ty)) {
            m68k_err(c->diag, n->line, "68000: unlowered memory-type negation");
            return;
        }
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty, n->line);
        e_neg_l_dn(c, R_D0);
        emit_norm_d0(c, n->ty);
        return;
    case ND_BITNOT:
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty, n->line);
        e_not_l_dn(c, R_D0);
        emit_norm_d0(c, n->ty);
        return;
    case ND_LOGNOT:
        gen_expr(c, n->lhs);
        e_tst_l_dn(c, R_D0);
        e_scc_dn(c, CC_EQ, R_D0);
        e_andi_l_imm_dn(c, R_D0, 1);
        return;
    case ND_COMMA:
        gen_expr(c, n->lhs);
        gen_expr(c, n->rhs);
        return;
    case ND_COND: {
        char l_else[48], l_end[48];
        new_label_name(c, l_else);
        new_label_name(c, l_end);
        gen_expr(c, n->cond);
        e_tst_l_dn(c, R_D0);
        e_jcc(c, CC_EQ, l_else);
        gen_expr(c, n->then_br);
        emit_convert(c, n->then_br->ty, n->ty, n->line);
        e_jmp(c, l_end);
        define_label(c, l_else);
        gen_expr(c, n->else_br);
        emit_convert(c, n->else_br->ty, n->ty, n->line);
        define_label(c, l_end);
        return;
    }
    case ND_LOGAND:
    case ND_LOGOR: {
        bool is_and = (n->kind == ND_LOGAND);
        char l_true[48], l_false[48], l_end[48];
        new_label_name(c, l_true);
        new_label_name(c, l_false);
        new_label_name(c, l_end);
        gen_expr(c, n->lhs);
        e_tst_l_dn(c, R_D0);
        if (is_and) e_jcc(c, CC_EQ, l_false);
        else e_jcc(c, CC_NE, l_true);
        gen_expr(c, n->rhs);
        e_tst_l_dn(c, R_D0);
        if (is_and) e_jcc(c, CC_EQ, l_false);
        else e_jcc(c, CC_NE, l_true);
        if (is_and) {
            e_moveq(c, R_D0, 1);
            e_jmp(c, l_end);
            define_label(c, l_false);
            e_moveq(c, R_D0, 0);
            define_label(c, l_end);
        } else {
            e_moveq(c, R_D0, 0);
            e_jmp(c, l_end);
            define_label(c, l_true);
            e_moveq(c, R_D0, 1);
            define_label(c, l_end);
        }
        return;
    }
    case ND_ASSIGN: {
        if (n->lhs->ty && (n->lhs->ty->kind == TY_STRUCT ||
                           n->lhs->ty->kind == TY_UNION ||
                           n->lhs->ty->kind == TY_ARRAY ||
                           ty_is_mem(n->lhs->ty))) {
            int sz = n->lhs->ty->size;
            gen_expr(c, n->rhs);
            e_move_dn_negsp(c, R_D0);
            gen_addr(c, n->lhs);
            e_movea_postsp_an(c, R_A1);
            if (sz > 0) {
                e_move_imm_l(c, R_D0, (uint32_t)sz);
                c->need_copy_helper = true;
                e_jsr(c, "__m68k_memcpy_regs");
            } else {
                e_move_an_dn(c, R_D0, R_A0);
            }
            return;
        }
        int sz = val_size(n->lhs->ty);
        if (sz < 1) {
            unsupported_type(c, n->lhs->ty, n->line);
            return;
        }
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, n->lhs->ty, n->line);
        e_move_dn_negsp(c, R_D0);
        gen_addr(c, n->lhs);
        e_move_postsp_dn(c, R_D0);
        emit_store_d0_to_a0(c, n->lhs->ty, n->line);
        return;
    }
    case ND_CALL:
        gen_call(c, n);
        return;
    default:
        break;
    }

    if (n->kind == ND_SHL || n->kind == ND_SHR) {
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty, n->line);
        e_move_dn_negsp(c, R_D0);
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, &k_ty_i32_s, n->line);
        e_move_dn_dn(c, R_D1, R_D0);
        e_move_postsp_dn(c, R_D0);
        if (n->kind == ND_SHL) e_lsl_l_dreg_dn(c, R_D1, R_D0);
        else if (ty_unsigned(n->ty)) e_lsr_l_dreg_dn(c, R_D1, R_D0);
        else e_asr_l_dreg_dn(c, R_D1, R_D0);
        emit_norm_d0(c, n->ty);
        return;
    }

    bool cmp = (n->kind == ND_EQ || n->kind == ND_NE ||
                n->kind == ND_LT || n->kind == ND_LE);
    if (cmp) {
        bool is_u = false;
        const sgcc_type_t *ct = common_op_type(n->lhs->ty, n->rhs->ty, &is_u);
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, ct, n->line);
        e_move_dn_negsp(c, R_D0);
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, ct, n->line);
        e_move_dn_dn(c, R_D1, R_D0);
        e_move_postsp_dn(c, R_D0);
        e_cmp_l_dn_dn(c, R_D0, R_D1);
        int cc;
        if (n->kind == ND_EQ) cc = CC_EQ;
        else if (n->kind == ND_NE) cc = CC_NE;
        else if (n->kind == ND_LT) cc = is_u ? CC_CS : CC_LT;
        else cc = is_u ? CC_LS : CC_LE;
        e_scc_dn(c, cc, R_D0);
        e_andi_l_imm_dn(c, R_D0, 1);
        return;
    }

    const sgcc_type_t *opty = n->ty;
    if (!opty || ty_is_mem(opty)) {
        unsupported_type(c, opty, n->line);
        return;
    }
    if (val_size(opty) < 1) {
        unsupported_type(c, opty, n->line);
        return;
    }
    gen_expr(c, n->lhs);
    emit_convert(c, n->lhs->ty, opty, n->line);
    e_move_dn_negsp(c, R_D0);
    gen_expr(c, n->rhs);
    emit_convert(c, n->rhs->ty, opty, n->line);
    e_move_dn_dn(c, R_D1, R_D0);
    e_move_postsp_dn(c, R_D0);
    switch (n->kind) {
    case ND_ADD: e_add_l_dn_dn(c, R_D0, R_D1); break;
    case ND_SUB: e_sub_l_dn_dn(c, R_D0, R_D1); break;
    case ND_BITAND: e_and_l_dn_dn(c, R_D0, R_D1); break;
    case ND_BITOR: e_or_l_dn_dn(c, R_D0, R_D1); break;
    case ND_BITXOR: e_eor_l_dn_dn(c, R_D0, R_D1); break;
    case ND_MUL:
        c->need_mul = true;
        e_jsr(c, "__m68k_mul32");
        break;
    case ND_DIV:
    case ND_MOD:
        if (ty_unsigned(opty)) {
            c->need_udiv = true;
            e_jsr(c, "__m68k_udiv32");
        } else {
            c->need_sdiv = true;
            e_jsr(c, "__m68k_sdiv32");
        }
        if (n->kind == ND_MOD) e_move_dn_dn(c, R_D0, R_D1);
        break;
    default:
        m68k_err(c->diag, n->line, "68000: unsupported expression node %d",
                 (int)n->kind);
        break;
    }
    emit_norm_d0(c, opty);
}

// ---- 文 ----
static void fn_label_name(const t68_ctx_t *c, const char *name, char *out,
                          size_t cap) {
    snprintf(out, cap, ".__F%d_%s", c->fn_seq, name ? name : "");
}
static void sw_add(t68_ctx_t *c, const sgcc_node_t *node, const char *name) {
    if (c->n_sw >= c->cap_sw) {
        int nc = c->cap_sw ? c->cap_sw * 2 : 32;
        sw_label_t *na = (sw_label_t *)realloc(c->sw, (size_t)nc * sizeof(sw_label_t));
        if (!na) {
            m68k_err(c->diag, 0, "68000: out of memory");
            return;
        }
        c->sw = na;
        c->cap_sw = nc;
    }
    sw_label_t *sl = &c->sw[c->n_sw++];
    snprintf(sl->name, sizeof sl->name, "%s", name);
    sl->node = node;
}
static const char *sw_find(t68_ctx_t *c, const sgcc_node_t *node) {
    for (int i = c->n_sw - 1; i >= 0; i--) {
        if (c->sw[i].node == node) return c->sw[i].name;
    }
    return NULL;
}
static void loop_push(t68_ctx_t *c, bool is_switch, const char *brk,
                      const char *cont) {
    if (c->loop_depth >= 64) {
        m68k_err(c->diag, 0, "68000: too deeply nested loops");
        return;
    }
    int d = c->loop_depth++;
    c->frame_switch[d] = is_switch;
    snprintf(c->break_name[d], sizeof c->break_name[d], "%s", brk ? brk : "");
    snprintf(c->cont_name[d], sizeof c->cont_name[d], "%s", cont ? cont : "");
}
static void loop_pop(t68_ctx_t *c) {
    if (c->loop_depth > 0) c->loop_depth--;
}

#include "sgcc_inline_68000.inc"
static int alloc_type_size(t68_ctx_t *c, const sgcc_type_t *t, int line);
static int param_size(t68_ctx_t *c, const sgcc_type_t *t, int line);
static void mo_jsr(t68_ctx_t *c, const char *name);
#include "sgcc_68000_opt.inc"

static void gen_stmt(t68_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    switch (n->kind) {
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
        return;
    case ND_ASM:
        emit_inline_asm_68000(c, n->asm_text, n->line);
        return;
    case ND_EXPR_STMT:
        gen_expr(c, n->lhs);
        return;
    case ND_RETURN:
        if (n->lhs) {
            gen_expr(c, n->lhs);
            if (c->cur_ret_ty && c->cur_ret_ty->kind != TY_VOID) {
                emit_convert(c, n->lhs->ty, c->cur_ret_ty, n->line);
            }
        }
        e_jmp(c, c->epi_name);
        return;
    case ND_BREAK:
        if (c->loop_depth <= 0) {
            m68k_err(c->diag, n->line, "68000: break outside loop");
            return;
        }
        e_jmp(c, c->break_name[c->loop_depth - 1]);
        return;
    case ND_CONTINUE: {
        int d = c->loop_depth - 1;
        while (d >= 0 && c->frame_switch[d]) d--;
        if (d < 0) {
            m68k_err(c->diag, n->line, "68000: continue outside loop");
            return;
        }
        e_jmp(c, c->cont_name[d]);
        return;
    }
    case ND_LABEL: {
        if (n->label_name) {
            char lb[64];
            fn_label_name(c, n->label_name, lb, sizeof lb);
            define_label(c, lb);
        }
        gen_stmt(c, n->lhs);
        return;
    }
    case ND_GOTO: {
        if (n->label_name) {
            char lb[64];
            fn_label_name(c, n->label_name, lb, sizeof lb);
            e_jmp(c, lb);
        }
        return;
    }
    case ND_IF: {
        char l_else[48], l_end[48];
        new_label_name(c, l_else);
        new_label_name(c, l_end);
        gen_expr(c, n->cond);
        e_tst_l_dn(c, R_D0);
        e_jcc(c, CC_EQ, l_else);
        gen_stmt(c, n->then_br);
        if (n->else_br) {
            e_jmp(c, l_end);
            define_label(c, l_else);
            gen_stmt(c, n->else_br);
            define_label(c, l_end);
        } else {
            define_label(c, l_else);
        }
        return;
    }
    case ND_WHILE: {
        char l_top[48], l_end[48];
        new_label_name(c, l_top);
        new_label_name(c, l_end);
        define_label(c, l_top);
        gen_expr(c, n->cond);
        e_tst_l_dn(c, R_D0);
        e_jcc(c, CC_EQ, l_end);
        loop_push(c, false, l_end, l_top);
        gen_stmt(c, n->then_br);
        loop_pop(c);
        e_jmp(c, l_top);
        define_label(c, l_end);
        return;
    }
    case ND_DO: {
        char l_top[48], l_cond[48], l_end[48];
        new_label_name(c, l_top);
        new_label_name(c, l_cond);
        new_label_name(c, l_end);
        define_label(c, l_top);
        loop_push(c, false, l_end, l_cond);
        gen_stmt(c, n->then_br);
        loop_pop(c);
        define_label(c, l_cond);
        gen_expr(c, n->cond);
        e_tst_l_dn(c, R_D0);
        e_jcc(c, CC_NE, l_top);
        define_label(c, l_end);
        return;
    }
    case ND_FOR: {
        char l_cond[48], l_inc[48], l_end[48];
        new_label_name(c, l_cond);
        new_label_name(c, l_inc);
        new_label_name(c, l_end);
        if (n->init) gen_stmt(c, n->init);
        define_label(c, l_cond);
        if (n->cond) {
            gen_expr(c, n->cond);
            e_tst_l_dn(c, R_D0);
            e_jcc(c, CC_EQ, l_end);
        }
        loop_push(c, false, l_end, l_inc);
        gen_stmt(c, n->then_br);
        loop_pop(c);
        define_label(c, l_inc);
        if (n->inc) gen_expr(c, n->inc);
        e_jmp(c, l_cond);
        define_label(c, l_end);
        return;
    }
    case ND_SWITCH: {
        gen_expr(c, n->cond);
        if (n->cond && n->cond->ty && n->cond->ty->size < 4)
            emit_convert(c, n->cond->ty, &k_ty_i32_s, n->line);
        e_move_dn_dn(c, R_D2, R_D0);
        char l_end[48];
        new_label_name(c, l_end);
        for (const sgcc_node_t *cs = n->case_next; cs; cs = cs->case_next) {
            char nm[48];
            new_label_name(c, nm);
            sw_add(c, cs, nm);
        }
        char l_def[48];
        if (n->default_case) {
            new_label_name(c, l_def);
            sw_add(c, n->default_case, l_def);
        } else {
            snprintf(l_def, sizeof l_def, "%s", l_end);
        }
        for (const sgcc_node_t *cs = n->case_next; cs; cs = cs->case_next) {
            const char *lbl = sw_find(c, cs);
            e_cmpi_l_imm_dn(c, R_D2, (uint32_t)cs->ival);
            if (lbl) e_jcc(c, CC_EQ, lbl);
        }
        e_jmp(c, l_def);
        loop_push(c, true, l_end, NULL);
        gen_stmt(c, n->then_br);
        loop_pop(c);
        define_label(c, l_end);
        return;
    }
    case ND_CASE:
    case ND_DEFAULT: {
        const char *lbl = sw_find(c, n);
        if (lbl) define_label(c, lbl);
        gen_stmt(c, n->lhs);
        return;
    }
    default:
        m68k_err(c->diag, n->line, "68000: unsupported statement node %d",
                 (int)n->kind);
        return;
    }
}

// ---- 関数 ----
static int alloc_type_size(t68_ctx_t *c, const sgcc_type_t *t, int line) {
    if (!t) return 1;
    if (ty_is_agg(t)) {
        if (t->kind == TY_FUNC) return 4;
        if (t->kind == TY_ARRAY) return t->size > 0 ? t->size : 4;
        return t->size > 0 ? t->size : 1;
    }
    int s = val_size(t);
    if (s < 1) {
        unsupported_type(c, t, line);
        return 0;
    }
    return s;
}
static int param_size(t68_ctx_t *c, const sgcc_type_t *t, int line) {
    if (t && (t->kind == TY_ARRAY || t->kind == TY_FUNC)) return 4;
    if (t && (t->kind == TY_STRUCT || t->kind == TY_UNION)) {
        m68k_err(c->diag, line, "68000: struct/union arguments are not supported");
        return 0;
    }
    return alloc_type_size(c, t, line);
}

static void emit_enter_frame(t68_ctx_t *c, uint32_t frame) {
    e_link_a5(c);
    if (frame > 0) {
        if (frame <= 32767) {
            e_lea_d16an_an(c, R_A5, -(int)frame, R_A7);
        } else {
            e_move_an_dn(c, R_D0, R_A5);
            e_move_imm_l(c, R_D1, frame);
            e_sub_l_dn_dn(c, R_D0, R_D1);
            e_move_dn_an(c, R_A7, R_D0);
        }
    }
}
static void emit_leave_frame(t68_ctx_t *c) {
    e_unlk_a5(c);
    e_rts(c);
}

static void emit_function(t68_ctx_t *c, sgcc_obj_t *fn) {
    if (c->diag->has_error) return;
    if ((c->opt > SGCC_O0) && mo_function(c, fn)) return;
    sgcc_scan_t sc;
    sgcc_scan_locals(fn, &sc);
    c->fn_seq++;
    new_label_name(c, c->epi_name);
    c->loop_depth = 0;
    fn->sym_addr = c->img.len;
    sym_define(c, fn->name, fn->sym_addr);
    c->cur_ret_ty = fn->ty ? fn->ty->ret_ty : NULL;

    int off = 0;
    for (sgcc_obj_t *l = fn->locals; l; l = l->next) {
        int al = (l->ty && l->ty->align > 0) ? l->ty->align : 1;
        if (al > 8) al = 8;
        int sz = alloc_type_size(c, l->ty, 0);
        if (sz <= 0) return;
        off = (int)align_up_u32((uint32_t)off, (uint32_t)al);
        off += sz;
        l->offset = off;
    }
    uint32_t frame = align_up_u32((uint32_t)off, 4);
    if (frame > 0x100000u) {
        m68k_err(c->diag, 0, "68000: function '%s' frame is too large", fn->name);
        return;
    }
    fn->stack_size = (int)frame;

    emit_enter_frame(c, frame);
    // asm が D3〜D7・A2〜A4 を使っても、呼んだ側（-Os はここに変数を置く）の値を守る
    if (sc.has_asm) {
        w16(c, 0x48E7u); // MOVEM.L D3-D7/A2-A4,-(SP)
        w16(c, 0x1F38u);
    }

    sgcc_obj_t *plist[16];
    int np = 0;
    for (sgcc_obj_t *p = fn->params; p; p = p->next) {
        if (np >= 16) {
            m68k_err(c->diag, 0,
                     "68000: function '%s' has too many parameters (max 16)",
                     fn->name);
            return;
        }
        plist[np++] = p;
    }
    for (int i = 0; i < np; i++) {
        sgcc_obj_t *po = plist[np - 1 - i];
        int sz = param_size(c, po->ty, 0);
        if (sz <= 0) return;
        int slot = 8 + i * 4;
        emit_local_addr_a0(c, po->offset);
        if (sz == 1) {
            e_move_d16an_dn(c, 1, R_A5, slot + 3, R_D0);
            e_move_dn_ind_an(c, 1, R_D0, R_A0);
        } else if (sz == 2) {
            e_move_d16an_dn(c, 2, R_A5, slot + 2, R_D0);
            e_move_dn_ind_an(c, 2, R_D0, R_A0);
        } else {
            e_move_d16an_dn(c, 4, R_A5, slot, R_D0);
            e_move_dn_ind_an(c, 4, R_D0, R_A0);
        }
    }

    c->cur_va_off = (uint32_t)(8 + np * 4);
    if (c->cur_ret_ty && c->cur_ret_ty->kind != TY_VOID && !ty_is_mem(c->cur_ret_ty))
        e_moveq(c, R_D0, 0);
    gen_stmt(c, fn->body);
    if (c->diag->has_error) return;

    define_label(c, c->epi_name);
    if (sc.has_asm) {
        if (frame <= 32000u) {
            e_lea_d16an_an(c, R_A5, -(int)(frame + 32u), R_A7);
        }
        w16(c, 0x4CDFu); // MOVEM.L (SP)+,D3-D7/A2-A4
        w16(c, 0x1CF8u);
    }
    emit_leave_frame(c);
}

// ---- ランタイムの補助ルーチンと組み込み関数 ----
// どれも D0・D1・D2・A0・A1 だけを壊す（-Os はほかに変数を置く）
static void emit_helper_mul32(t68_ctx_t *c) {
    // 入力 D0 * D1、出力 D0（下位 32 ビット）
    static const uint16_t k[] = {
        0x2401, 0x4842, // MOVE.L D1,D2 / SWAP D2
        0xC4C0,         // MULU D0,D2      右の上 x 左の下
        0x2240,         // MOVEA.L D0,A1
        0x4840, 0xC0C1, // SWAP D0 / MULU D1,D0   左の上 x 右の下
        0xD440,         // ADD.W D0,D2
        0x4842, 0x4242, // SWAP D2 / CLR.W D2
        0x2009, 0xC0C1, // MOVE.L A1,D0 / MULU D1,D0   下 x 下
        0xD082, 0x4E75  // ADD.L D2,D0 / RTS
    };
    sym_define(c, "__m68k_mul32", c->img.len);
    mo_words(c, k, (int)(sizeof(k) / sizeof(k[0])));
}

static void emit_helper_udiv32(t68_ctx_t *c) {
    // 入力 D0 = 被除数、D1 = 除数、出力 D0 = 商、D1 = 余り（符号なし）
    static const uint16_t k[] = {
        0x2401, 0x5382,         // MOVE.L D1,D2 / SUBQ.L #1,D2（0 の割り算も下の道へ）
        0x0C82, 0x0000, 0xFFFF, // CMPI.L #$FFFF,D2
        0x6420,                 // BCC 大きい除数
        0x2F03,                 // MOVE.L D3,-(SP)
        0x2400, 0x4242, 0x4842, // D2 = D0 の上の 16 ビット
        0x84C1,                 // DIVU D1,D2
        0x2602, 0x3600, 0x86C1, // D3 = 余り:D0 の下 / DIVU D1,D3
        0x4842, 0x3403,         // D2 = 商
        0x2002, 0x4243, 0x4843, // D3 = 余り
        0x2203, 0x261F, 0x4E75, // MOVE.L D3,D1 / MOVE.L (SP)+,D3 / RTS
        // 大きい除数: 商は 16 ビットに収まる
        0x2F03, 0x760F,         // MOVE.L D3,-(SP) / MOVEQ #15,D3
        0x2400, 0x4242, 0x4842, // D2 = D0 の上
        0x4840, 0x4240,         // D0 = D0 の下 << 16
        0xD080, 0xD582,         // 輪: ADD.L D0,D0 / ADDX.L D2,D2
        0xB481, 0x6504,         // CMP.L D1,D2 / BCS 次
        0x9481, 0x5280,         // SUB.L D1,D2 / ADDQ.L #1,D0
        0x51CB, 0xFFF2,         // 次: DBRA D3,輪
        0x2202, 0x261F, 0x4E75  // MOVE.L D2,D1 / MOVE.L (SP)+,D3 / RTS
    };
    sym_define(c, "__m68k_udiv32", c->img.len);
    mo_words(c, k, (int)(sizeof(k) / sizeof(k[0])));
}

static void emit_helper_sdiv32(t68_ctx_t *c) {
    // 入力 D0 = 被除数、D1 = 除数（符号付き）、出力 D0 = 商、D1 = 余り。udiv32 のすぐ後ろに置く
    static const uint16_t k[] = {
        0x4A80, 0x6A16,         // TST.L D0 / BPL 左が正
        0x4480,                 // NEG.L D0
        0x4A81, 0x6A08,         // TST.L D1 / BPL 右が正
        0x4481, 0x6118,         // 両方負: NEG.L D1 / BSR
        0x4481, 0x4E75,         // NEG.L D1 / RTS
        0x6112,                 // 左だけ負: BSR
        0x4481, 0x4480, 0x4E75, // NEG.L D1 / NEG.L D0 / RTS
        0x4A81, 0x6A08,         // 左が正: TST.L D1 / BPL 両方正
        0x4481, 0x6104,         // 右だけ負: NEG.L D1 / BSR
        0x4480, 0x4E75          // NEG.L D0 / RTS
    };
    sym_define(c, "__m68k_sdiv32", c->img.len);
    mo_words(c, k, (int)(sizeof(k) / sizeof(k[0])));
    sym_t *u = sym_find(c, "__m68k_udiv32");
    w16(c, 0x6000u); // BRA.W __m68k_udiv32
    w16(c, (uint16_t)(u->addr - c->img.len));
}

static void emit_helper_memcpy_regs(t68_ctx_t *c) {
    sym_define(c, "__m68k_memcpy_regs", c->img.len);
    // 入力 A0=先, A1=元, D0=バイト数、出力 D0=先頭の番地
    e_move_an_dn(c, R_D2, R_A0);
    char l_loop[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_done);
    e_tst_l_dn(c, R_D0);
    e_jcc(c, CC_EQ, l_done);
    define_label(c, l_loop);
    e_move_an_postinc_dn(c, 1, R_A1, R_D1);
    e_move_dn_an_postinc(c, 1, R_D1, R_A0);
    e_subq_l_dn(c, 1, R_D0);
    e_jcc(c, CC_NE, l_loop);
    define_label(c, l_done);
    e_move_dn_dn(c, R_D0, R_D2);
    e_rts(c);
}

static void emit_builtin_stubs(t68_ctx_t *c) {
    sym_define(c, "__m68k_ret_zero", c->img.len);
    e_moveq(c, R_D0, 0);
    e_rts(c);
    sym_define(c, "__m68k_ret_err", c->img.len);
    e_moveq(c, R_D0, -1);
    e_rts(c);
    sym_define(c, "__m68k_noop", c->img.len);
    e_rts(c);
}

static void emit_sys_putchar(t68_ctx_t *c) {
    // D1 の下位バイトを 1 文字出す（D0/D1/A0..A2 は呼び手で必要なら退避済み）
    if (c->fmt == M68K_FMT_FLAT) {
        e_moveq(c, R_D0, 1);
        e_trap15(c);
        return;
    }
    e_andi_l_imm_dn(c, R_D1, 0xFFu);
    if (c->fmt == M68K_FMT_HUMAN) {
        e_move_dn_ea(c, 2, R_D1, 4, R_A7); // MOVE.W D1,-(SP)
        w16(c, 0xFF02u);                   // DOS _PUTCHAR
        e_addq_l_an(c, 2, R_A7);
    } else if (c->fmt == M68K_FMT_CPM) {
        e_moveq(c, R_D0, 2);               // BDOS 2: console output
        w16(c, 0x4E42u);                   // TRAP #2
    } else {                               // OS-9: I$Write で stdout へ 1 バイト
        w16(c, 0x2F08u);                   // MOVE.L A0,-(SP)（A0 は呼び手が使う）
        e_move_dn_negsp(c, R_D1);          // 文字を long で積む（下位バイトは sp+3）
        e_lea_d16an_an(c, R_A7, 3, R_A0);  // バッファ = その 1 バイト
        e_moveq(c, R_D0, 1);               // パス 1 = stdout
        e_moveq(c, R_D1, 1);               // 長さ 1
        w16(c, 0x4E40u);                   // TRAP #0
        w16(c, 0x008Au);                   // I$Write
        e_addq_l_an(c, 4, R_A7);
        w16(c, 0x205Fu);                   // MOVE.L (SP)+,A0
    }
}
static void emit_sys_exit(t68_ctx_t *c) {
    // D1 = 終了状態
    if (c->fmt == M68K_FMT_FLAT) {
        e_moveq(c, R_D0, 0);
        e_trap15(c);
    } else if (c->fmt == M68K_FMT_HUMAN) {
        e_move_dn_ea(c, 2, R_D1, 4, R_A7);
        w16(c, 0xFF4Cu); // DOS _EXIT2
        e_addq_l_an(c, 2, R_A7);
    } else if (c->fmt == M68K_FMT_CPM) {
        e_moveq(c, R_D0, 0); // BDOS 0: system reset
        w16(c, 0x4E42u);
    } else {
        w16(c, 0x4E40u); // TRAP #0
        w16(c, 0x0006u); // F$Exit
    }
}

static void emit_builtin_putchar(t68_ctx_t *c) {
    if (user_defines_func(c, "putchar")) return;
    sym_define(c, "putchar", c->img.len);
    emit_enter_frame(c, 0);
    e_move_d16an_dn(c, 4, R_A5, 8, R_D1);
    emit_sys_putchar(c);
    e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
    emit_leave_frame(c);
}

static void emit_builtin_puts(t68_ctx_t *c) {
    if (user_defines_func(c, "puts")) return;
    sym_define(c, "puts", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    char l_loop[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_move_an_postinc_dn(c, 1, R_A0, R_D1);
    e_tst_b_dn(c, R_D1);
    e_jcc(c, CC_EQ, l_done);
    emit_sys_putchar(c);
    e_jmp(c, l_loop);
    define_label(c, l_done);
    e_moveq(c, R_D1, 13);
    emit_sys_putchar(c);
    e_moveq(c, R_D1, 10);
    emit_sys_putchar(c);
    e_moveq(c, R_D0, 0);
    emit_leave_frame(c);
}

static void emit_builtin_putint(t68_ctx_t *c) {
    if (user_defines_func(c, "putint")) return;
    sym_define(c, "putint", c->img.len);
    emit_enter_frame(c, 32);
    w16(c, 0x2B4Au); w16(c, 0xFFF8u); // MOVE.L A2,-8(A5)（-Os は A2 に変数を置く）
    e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
    e_move_dn_d16an(c, 4, R_D0, R_A5, -4);
    e_tst_l_dn(c, R_D0);
    char l_pos[48], l_nz[48], l_digits[48], l_out[48], l_done[48];
    new_label_name(c, l_pos);
    new_label_name(c, l_nz);
    new_label_name(c, l_digits);
    new_label_name(c, l_out);
    new_label_name(c, l_done);
    e_jcc(c, CC_GE, l_pos);
    e_moveq(c, R_D1, '-');
    emit_sys_putchar(c);
    e_move_d16an_dn(c, 4, R_A5, -4, R_D0);
    e_neg_l_dn(c, R_D0);
    e_move_dn_d16an(c, 4, R_D0, R_A5, -4);
    define_label(c, l_pos);
    e_tst_l_dn(c, R_D0);
    e_jcc(c, CC_NE, l_nz);
    e_moveq(c, R_D1, '0');
    emit_sys_putchar(c);
    e_jmp(c, l_done);
    define_label(c, l_nz);
    e_lea_d16an_an(c, R_A5, -32, R_A0);
    e_lea_d16an_an(c, R_A5, -32, R_A1);
    define_label(c, l_digits);
    e_move_d16an_dn(c, 4, R_A5, -4, R_D0);
    e_moveq(c, R_D1, 10);
    e_jsr(c, "__m68k_udiv32");
    e_move_dn_d16an(c, 4, R_D0, R_A5, -4);
    e_addi_l_imm_dn(c, R_D1, '0');
    e_move_dn_an_postinc(c, 1, R_D1, R_A0);
    e_tst_l_dn(c, R_D0);
    e_jcc(c, CC_NE, l_digits);
    e_move_an_dn(c, R_D0, R_A0);
    e_move_dn_an(c, R_A2, R_D0);
    define_label(c, l_out);
    e_cmpa_l_an_an(c, R_A2, R_A1);
    e_jcc(c, CC_EQ, l_done);
    e_lea_d16an_an(c, R_A2, -1, R_A2);
    e_move_ind_an_dn(c, 1, R_A2, R_D1);
    emit_sys_putchar(c);
    e_jmp(c, l_out);
    define_label(c, l_done);
    e_movea_d16an_an(c, R_A5, -8, R_A2);
    e_moveq(c, R_D0, 0);
    emit_leave_frame(c);
}

static void emit_builtin_strlen(t68_ctx_t *c) {
    if (user_defines_func(c, "strlen")) return;
    sym_define(c, "strlen", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_moveq(c, R_D0, 0);
    char l_loop[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_move_ind_an_dn(c, 1, R_A0, R_D1);
    e_tst_b_dn(c, R_D1);
    e_jcc(c, CC_EQ, l_done);
    e_addq_l_dn(c, 1, R_D0);
    e_addq_l_an(c, 1, R_A0);
    e_jmp(c, l_loop);
    define_label(c, l_done);
    emit_leave_frame(c);
}

static void emit_builtin_strcmp(t68_ctx_t *c) {
    if (user_defines_func(c, "strcmp")) return;
    sym_define(c, "strcmp", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_movea_d16an_an(c, R_A5, 12, R_A1);
    char l_loop[48], l_diff[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_diff);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_move_an_postinc_dn(c, 1, R_A0, R_D0);
    e_move_an_postinc_dn(c, 1, R_A1, R_D1);
    e_cmp_b_dn_dn(c, R_D0, R_D1);
    e_jcc(c, CC_NE, l_diff);
    e_tst_b_dn(c, R_D0);
    e_jcc(c, CC_EQ, l_done);
    e_jmp(c, l_loop);
    define_label(c, l_diff);
    e_andi_l_imm_dn(c, R_D0, 0xFFu);
    e_andi_l_imm_dn(c, R_D1, 0xFFu);
    e_sub_l_dn_dn(c, R_D0, R_D1);
    emit_leave_frame(c);
    define_label(c, l_done);
    e_moveq(c, R_D0, 0);
    emit_leave_frame(c);
}

static void emit_builtin_memcmp(t68_ctx_t *c) {
    if (user_defines_func(c, "memcmp")) return;
    sym_define(c, "memcmp", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_movea_d16an_an(c, R_A5, 12, R_A1);
    e_move_d16an_dn(c, 4, R_A5, 16, R_D2);
    char l_loop[48], l_diff[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_diff);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_tst_l_dn(c, R_D2);
    e_jcc(c, CC_EQ, l_done);
    e_move_an_postinc_dn(c, 1, R_A0, R_D0);
    e_move_an_postinc_dn(c, 1, R_A1, R_D1);
    e_cmp_b_dn_dn(c, R_D0, R_D1);
    e_jcc(c, CC_NE, l_diff);
    e_subq_l_dn(c, 1, R_D2);
    e_jmp(c, l_loop);
    define_label(c, l_diff);
    e_andi_l_imm_dn(c, R_D0, 0xFFu);
    e_andi_l_imm_dn(c, R_D1, 0xFFu);
    e_sub_l_dn_dn(c, R_D0, R_D1);
    emit_leave_frame(c);
    define_label(c, l_done);
    e_moveq(c, R_D0, 0);
    emit_leave_frame(c);
}

static void emit_builtin_strcpy(t68_ctx_t *c) {
    if (user_defines_func(c, "strcpy")) return;
    sym_define(c, "strcpy", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_movea_d16an_an(c, R_A5, 12, R_A1);
    char l_loop[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_move_an_postinc_dn(c, 1, R_A1, R_D0);
    e_move_dn_an_postinc(c, 1, R_D0, R_A0);
    e_tst_b_dn(c, R_D0);
    e_jcc(c, CC_EQ, l_done);
    e_jmp(c, l_loop);
    define_label(c, l_done);
    e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
    emit_leave_frame(c);
}

static void emit_builtin_strncpy(t68_ctx_t *c) {
    if (user_defines_func(c, "strncpy")) return;
    sym_define(c, "strncpy", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_movea_d16an_an(c, R_A5, 12, R_A1);
    e_move_d16an_dn(c, 4, R_A5, 16, R_D2);
    char l_loop[48], l_pad[48], l_padloop[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_pad);
    new_label_name(c, l_padloop);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_tst_l_dn(c, R_D2);
    e_jcc(c, CC_EQ, l_done);
    e_move_an_postinc_dn(c, 1, R_A1, R_D0);
    e_move_dn_an_postinc(c, 1, R_D0, R_A0);
    e_subq_l_dn(c, 1, R_D2);
    e_tst_b_dn(c, R_D0);
    e_jcc(c, CC_NE, l_loop);
    define_label(c, l_pad);
    e_tst_l_dn(c, R_D2);
    e_jcc(c, CC_EQ, l_done);
    e_moveq(c, R_D0, 0);
    define_label(c, l_padloop);
    e_tst_l_dn(c, R_D2);
    e_jcc(c, CC_EQ, l_done);
    e_move_dn_an_postinc(c, 1, R_D0, R_A0);
    e_subq_l_dn(c, 1, R_D2);
    e_jmp(c, l_padloop);
    define_label(c, l_done);
    e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
    emit_leave_frame(c);
    (void)l_pad;
}

static void emit_builtin_memcpy(t68_ctx_t *c) {
    if (user_defines_func(c, "memcpy")) return;
    sym_define(c, "memcpy", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_movea_d16an_an(c, R_A5, 12, R_A1);
    e_move_d16an_dn(c, 4, R_A5, 16, R_D0);
    e_jsr(c, "__m68k_memcpy_regs");
    emit_leave_frame(c);
}

static void emit_builtin_memset(t68_ctx_t *c) {
    if (user_defines_func(c, "memset")) return;
    sym_define(c, "memset", c->img.len);
    emit_enter_frame(c, 0);
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_move_d16an_dn(c, 4, R_A5, 12, R_D0);
    e_move_d16an_dn(c, 4, R_A5, 16, R_D2);
    char l_loop[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_tst_l_dn(c, R_D2);
    e_jcc(c, CC_EQ, l_done);
    e_move_dn_an_postinc(c, 1, R_D0, R_A0);
    e_subq_l_dn(c, 1, R_D2);
    e_jmp(c, l_loop);
    define_label(c, l_done);
    e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
    emit_leave_frame(c);
}

static void emit_builtin_exit(t68_ctx_t *c, const char *name, bool use_arg) {
    if (user_defines_func(c, name)) return;
    sym_define(c, name, c->img.len);
    emit_enter_frame(c, 0);
    if (use_arg) e_move_d16an_dn(c, 4, R_A5, 8, R_D1);
    else e_moveq(c, R_D1, 1);
    emit_sys_exit(c);
    emit_leave_frame(c);
}

static void emit_gfx_builtins(t68_ctx_t *c) {
    static const struct {
        const char *name;
        uint8_t op;
    } T[] = {
        {"gfx_open", 1u},    {"gfx_clear", 2u},     {"gfx_pixel", 3u},
        {"gfx_line", 4u},    {"gfx_fill_rect", 5u}, {"gfx_palette", 6u},
        {"gfx_present", 7u}, {"gfx_key", 10u},
    };
    for (unsigned i = 0; i < (sizeof T / sizeof T[0]); i++) {
        if (user_defines_func(c, T[i].name)) continue;
        sym_define(c, T[i].name, c->img.len);
        emit_enter_frame(c, 0);
        e_lea_d16an_an(c, R_A5, 8, R_A0);
        e_move_imm_l(c, R_D0, 0x6700u | T[i].op);
        e_trap15(c);
        emit_leave_frame(c);
    }
    if (!user_defines_func(c, "gfx_ms")) {
        sym_define(c, "gfx_ms", c->img.len);
        emit_enter_frame(c, 0);
        e_lea_d16an_an(c, R_A5, 8, R_A0);
        e_move_imm_l(c, R_D0, 0x6708u);
        e_trap15(c);
        e_move_dn_dn(c, R_D1, R_D0); // 下位 16 ビットを D1 に
        e_lea_d16an_an(c, R_A5, 8, R_A0);
        e_move_imm_l(c, R_D0, 0x6709u);
        e_trap15(c);
        w16(c, 0x4840u);             // SWAP D0（上位 16 ビットを上へ）
        e_move_reg_dn(c, 2, 0, R_D1, R_D0); // MOVE.W D1,D0
        emit_leave_frame(c);
    }
    if (!user_defines_func(c, "gfx_checksum")) {
        sym_define(c, "gfx_checksum", c->img.len);
        emit_enter_frame(c, 0);
        e_lea_d16an_an(c, R_A5, 8, R_A0);
        e_move_imm_l(c, R_D0, 0x670Bu);
        e_trap15(c);
        e_move_dn_dn(c, R_D1, R_D0);
        e_lea_d16an_an(c, R_A5, 8, R_A0);
        e_move_imm_l(c, R_D0, 0x670Cu);
        e_trap15(c);
        w16(c, 0x4840u);
        e_move_reg_dn(c, 2, 0, R_D1, R_D0);
        emit_leave_frame(c);
    }
}

// ---- libc の下回り（2026-12-19）----
// 引数は A5+8 から 4 バイトずつ。誤りは D0 に負の値。
//   int __sgcc_f_open(const char *path, int create)   番号
//   int __sgcc_f_read(int h, void *buf, unsigned n)   読んだ数（0 = 終わり）
//   int __sgcc_f_write(int h, const void *buf, unsigned n)
//   int __sgcc_f_close(int h) / __sgcc_f_remove(const char *path)
//   int __sgcc_f_rename(const char *from, const char *to)（OS-9 には無い）
//   void *__sgcc_f_mem(unsigned n)                    まとまったメモリ（Human68k・OS-9）
//   int __sgcc_bdos(int func, void *arg)              CP/M-68K
static void sys_begin(t68_ctx_t *c, const char *name) {
    sym_define(c, name, c->img.len);
    emit_enter_frame(c, 0);
}
static void sys_push_l(t68_ctx_t *c, int disp) {
    w16(c, 0x2F2Du); // MOVE.L disp(A5),-(SP)
    w16(c, (uint16_t)disp);
}
static void sys_push_w(t68_ctx_t *c, int disp) {
    w16(c, 0x3F2Du); // MOVE.W disp(A5),-(SP)
    w16(c, (uint16_t)disp);
}
static void sys_flat(t68_ctx_t *c, const char *name, uint32_t op) {
    sys_begin(c, name);
    e_lea_d16an_an(c, R_A5, 8, R_A0);
    e_move_imm_l(c, R_D0, (0x6800u | op));
    e_trap15(c);
    emit_leave_frame(c);
}
// DOS コールを出して戻る。積んだ引数は emit_leave_frame（UNLK）が片づける
static void sys_human_end(t68_ctx_t *c, uint16_t op) {
    w16(c, op);
    emit_leave_frame(c);
}
static void emit_sys_human(t68_ctx_t *c) {
    char l_create[48];
    new_label_name(c, l_create);
    sys_begin(c, "__sgcc_f_open");
    e_move_d16an_dn(c, 4, R_A5, 12, R_D0);
    e_tst_l_dn(c, R_D0);
    e_jcc(c, CC_NE, l_create);
    w16(c, 0x3F3Cu); w16(c, 0x0000u); // MOVE.W #0,-(SP)（読むだけ）
    sys_push_l(c, 8);
    sys_human_end(c, 0xFF3Du); // _OPEN
    define_label(c, l_create);
    w16(c, 0x3F3Cu); w16(c, 0x0020u); // MOVE.W #$20,-(SP)（ふつうのファイル）
    sys_push_l(c, 8);
    sys_human_end(c, 0xFF3Cu); // _CREATE
    static const struct { const char *name; uint16_t op; } RW[2] = {
        {"__sgcc_f_read", 0xFF3Fu}, {"__sgcc_f_write", 0xFF40u}};
    for (int i = 0; i < 2; i++) {
        sys_begin(c, RW[i].name);
        sys_push_l(c, 16);
        sys_push_l(c, 12);
        sys_push_w(c, 10);
        sys_human_end(c, RW[i].op);
    }
    sys_begin(c, "__sgcc_f_close");
    sys_push_w(c, 10);
    sys_human_end(c, 0xFF3Eu); // _CLOSE
    sys_begin(c, "__sgcc_f_remove");
    sys_push_l(c, 8);
    sys_human_end(c, 0xFF41u); // _DELETE
    sys_begin(c, "__sgcc_f_rename");
    sys_push_l(c, 12);
    sys_push_l(c, 8);
    sys_human_end(c, 0xFF86u); // _RENAME（Human68k v3 の番号。v2 は FF56）
    sys_begin(c, "__sgcc_f_mem");
    sys_push_l(c, 8);
    sys_human_end(c, 0xFF48u); // _MALLOC
}
// TRAP #0 + 番号。キャリーが立ったら D0=-1、読みの終わり（211）だけは 0
static void sys_os9_end(t68_ctx_t *c, uint16_t code, bool ret_count) {
    char l_err[48], l_neg[48];
    new_label_name(c, l_err);
    new_label_name(c, l_neg);
    w16(c, 0x4E40u); // TRAP #0
    w16(c, code);
    e_jcc(c, CC_CS, l_err);
    if (ret_count) e_move_dn_dn(c, R_D0, R_D1);
    else e_andi_l_imm_dn(c, R_D0, 0xFFFFu);
    emit_leave_frame(c);
    define_label(c, l_err);
    w16(c, 0x0C41u); w16(c, 211u); // CMPI.W #211,D1
    e_jcc(c, CC_NE, l_neg);
    e_moveq(c, R_D0, 0);
    emit_leave_frame(c);
    define_label(c, l_neg);
    e_moveq(c, R_D0, -1);
    emit_leave_frame(c);
}
static void emit_sys_os9(t68_ctx_t *c) {
    char l_create[48], l_err[48];
    new_label_name(c, l_create);
    new_label_name(c, l_err);
    sys_begin(c, "__sgcc_f_open");
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_move_d16an_dn(c, 4, R_A5, 12, R_D0);
    e_tst_l_dn(c, R_D0);
    e_jcc(c, CC_NE, l_create);
    e_moveq(c, R_D0, 1); // 読む
    sys_os9_end(c, 0x0084u, false); // I$Open
    define_label(c, l_create);
    e_moveq(c, R_D0, 2); // 書く
    e_moveq(c, R_D1, 3); // 持ち主が読み書きできる
    sys_os9_end(c, 0x0083u, false); // I$Create
    static const struct { const char *name; uint16_t code; } RW[2] = {
        {"__sgcc_f_read", 0x0089u}, {"__sgcc_f_write", 0x008Au}};
    for (int i = 0; i < 2; i++) {
        sys_begin(c, RW[i].name);
        e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
        e_movea_d16an_an(c, R_A5, 12, R_A0);
        e_move_d16an_dn(c, 4, R_A5, 16, R_D1);
        sys_os9_end(c, RW[i].code, true);
    }
    sys_begin(c, "__sgcc_f_close");
    e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
    sys_os9_end(c, 0x008Fu, false); // I$Close
    sys_begin(c, "__sgcc_f_remove");
    e_movea_d16an_an(c, R_A5, 8, R_A0);
    e_moveq(c, R_D0, 2);
    sys_os9_end(c, 0x0087u, false); // I$Delete
    sys_begin(c, "__sgcc_f_mem");
    w16(c, 0x2F0Au); // MOVE.L A2,-(SP)
    e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
    w16(c, 0x4E40u);
    w16(c, 0x0028u); // F$SRqMem（D0 = 大きさ、A2 = 番地）
    e_jcc(c, CC_CS, l_err);
    e_move_an_dn(c, R_D0, R_A2);
    w16(c, 0x245Fu); // MOVEA.L (SP)+,A2
    emit_leave_frame(c);
    define_label(c, l_err);
    w16(c, 0x245Fu); // MOVEA.L (SP)+,A2
    e_moveq(c, R_D0, 0);
    emit_leave_frame(c);
}
static void emit_sys_builtins(t68_ctx_t *c) {
    if (c->fmt == M68K_FMT_HUMAN) {
        emit_sys_human(c);
    } else if (c->fmt == M68K_FMT_CPM) {
        sys_begin(c, "__sgcc_bdos");
        e_move_d16an_dn(c, 4, R_A5, 8, R_D0);
        e_move_d16an_dn(c, 4, R_A5, 12, R_D1);
        w16(c, 0x4E42u); // TRAP #2
        e_andi_l_imm_dn(c, R_D0, 0xFFu);
        emit_leave_frame(c);
    } else if (c->fmt == M68K_FMT_FLAT) {
        static const char *const N[6] = {"__sgcc_f_open", "__sgcc_f_read", "__sgcc_f_write",
                                         "__sgcc_f_close", "__sgcc_f_remove",
                                         "__sgcc_f_rename"};
        for (uint32_t i = 0; i < 6u; i++) sys_flat(c, N[i], (i + 1u));
    } else {
        emit_sys_os9(c);
    }
}

static void emit_setjmp_helpers(t68_ctx_t *c) {
    // setjmp(jmp_buf env): A7・A5・戻り番地・D2〜D7・A2・A3・A6 を env に控える。
    // jmp_buf は unsigned int[12] = 48 バイト。オフセットは 4 バイトずつ。
    sym_define(c, "setjmp", c->img.len);
    e_movea_d16an_an(c, R_A7, 4, R_A0); // A0 = env
    e_move_an_dn(c, R_D0, R_A7);
    e_move_dn_d16an(c, 4, R_D0, R_A0, 0);
    e_move_an_dn(c, R_D0, R_A5);
    e_move_dn_d16an(c, 4, R_D0, R_A0, 4);
    e_move_d16an_dn(c, 4, R_A7, 0, R_D0); // 呼び出し元への戻り番地
    e_move_dn_d16an(c, 4, R_D0, R_A0, 8);
    e_move_dn_d16an(c, 4, R_D2, R_A0, 12);
    e_move_dn_d16an(c, 4, R_D3, R_A0, 16);
    e_move_dn_d16an(c, 4, R_D4, R_A0, 20);
    e_move_dn_d16an(c, 4, R_D5, R_A0, 24);
    e_move_dn_d16an(c, 4, R_D6, R_A0, 28);
    e_move_dn_d16an(c, 4, R_D7, R_A0, 32);
    e_move_an_dn(c, R_D0, R_A2);
    e_move_dn_d16an(c, 4, R_D0, R_A0, 36);
    e_move_an_dn(c, R_D0, R_A3);
    e_move_dn_d16an(c, 4, R_D0, R_A0, 40);
    e_move_an_dn(c, R_D0, R_A6);
    e_move_dn_d16an(c, 4, R_D0, R_A0, 44);
    e_moveq(c, R_D0, 0);
    e_rts(c);

    // longjmp(jmp_buf env, int val): 控えた A7 の所へ戻り番地を書き戻し、
    // レジスタを戻して RTS する。val が 0 なら 1 を返す。
    sym_define(c, "longjmp", c->img.len);
    e_move_d16an_dn(c, 4, R_A7, 8, R_D1); // D1 = val
    e_tst_l_dn(c, R_D1);
    char nz[48];
    new_label_name(c, nz);
    e_jcc(c, CC_NE, nz);
    e_moveq(c, R_D1, 1);
    define_label(c, nz);
    e_movea_d16an_an(c, R_A7, 4, R_A0); // A0 = env
    e_movea_d16an_an(c, R_A0, 0, R_A1); // A1 = 控えた A7
    e_move_d16an_dn(c, 4, R_A0, 8, R_D0); // D0 = 戻り番地
    e_move_dn_ind_an(c, 4, R_D0, R_A1);    // (A1) に戻り番地を書き戻す
    e_movea_d16an_an(c, R_A0, 4, R_A5);
    e_movea_d16an_an(c, R_A0, 36, R_A2);
    e_movea_d16an_an(c, R_A0, 40, R_A3);
    e_movea_d16an_an(c, R_A0, 44, R_A6);
    e_move_d16an_dn(c, 4, R_A0, 12, R_D2);
    e_move_d16an_dn(c, 4, R_A0, 16, R_D3);
    e_move_d16an_dn(c, 4, R_A0, 20, R_D4);
    e_move_d16an_dn(c, 4, R_A0, 24, R_D5);
    e_move_d16an_dn(c, 4, R_A0, 28, R_D6);
    e_move_d16an_dn(c, 4, R_A0, 32, R_D7);
    e_move_an_dn(c, R_D0, R_A1);
    e_move_dn_an(c, R_A7, R_D0);
    e_move_dn_dn(c, R_D0, R_D1);
    e_rts(c);
}

// 呼ばずに番地だけ取った組み込み（関数ポインタの初期値や代入）にも印を付ける
static void mark_addr_taken(t68_ctx_t *c) {
    for (int i = 0; i < c->n_fixes; i++) {
        if ((c->fixes[i].sym != NULL) && !user_defines_func(c, c->fixes[i].sym)) {
            mark_builtin(c, c->fixes[i].sym);
        }
    }
    for (const sgcc_obj_t *g = c->unit->globals; g != NULL; g = g->next) {
        for (const sgcc_greloc_t *r = g->init_relocs; r != NULL; r = r->next) {
            if ((r->sym_name != NULL) && !user_defines_func(c, r->sym_name)) {
                mark_builtin(c, r->sym_name);
            }
        }
    }
}

static void emit_runtime_helpers(t68_ctx_t *c) {
    mark_addr_taken(c);
    if (c->need_memcpy_func) c->need_copy_helper = true;
    if (c->need_putint) c->need_udiv = true;
    if (c->need_sdiv) c->need_udiv = true;
    define_label(c, "__trap15");
    e_rte(c);
    emit_setjmp_helpers(c);
    if (c->need_mul) emit_helper_mul32(c);
    if (c->need_udiv) emit_helper_udiv32(c);
    if (c->need_sdiv) emit_helper_sdiv32(c);
    if (c->need_copy_helper) emit_helper_memcpy_regs(c);
    if (c->need_putchar) emit_builtin_putchar(c);
    if (c->need_puts) emit_builtin_puts(c);
    if (c->need_putint) emit_builtin_putint(c);
    if (c->need_strlen) emit_builtin_strlen(c);
    if (c->need_strcmp) emit_builtin_strcmp(c);
    if (c->need_strcpy) emit_builtin_strcpy(c);
    if (c->need_strncpy) emit_builtin_strncpy(c);
    if (c->need_memcpy_func) emit_builtin_memcpy(c);
    if (c->need_memset) emit_builtin_memset(c);
    if (c->need_memcmp) emit_builtin_memcmp(c);
    if (c->need_gfx) emit_gfx_builtins(c);
    if (c->need_sys) emit_sys_builtins(c);
    if (c->need_exit) emit_builtin_exit(c, "exit", true);
    if (c->need_underscore_exit) emit_builtin_exit(c, "_exit", true);
    if (c->need_abort) emit_builtin_exit(c, "abort", false);
    emit_builtin_stubs(c);
}

// ---- 起動コード・データ配置・出力 ----
static void emit_startup(t68_ctx_t *c, int main_np, bool args_wrapper) {
    sym_define(c, "__start", c->img.len);
    // .bss を 0 で埋める（__bss_start .. __bss_end を 1 バイトずつ）
    emit_sym_addr_an(c, R_A0, "__bss_start", 0);
    emit_sym_addr_an(c, R_A1, "__bss_end", 0);
    char l_loop[48], l_done[48];
    new_label_name(c, l_loop);
    new_label_name(c, l_done);
    define_label(c, l_loop);
    e_cmpa_l_an_an(c, R_A0, R_A1);
    e_jcc(c, CC_EQ, l_done);
    e_clr_b_postinc_an(c, R_A0);
    e_jmp(c, l_loop);
    define_label(c, l_done);
    if (args_wrapper) {
        // 入口の A5 は環境のコマンド行を指す（OS-9/フラットはローダー、ほかは comrun が置く）
        w16(c, 0x2F0Du); // MOVE.L A5,-(SP)
        e_jsr(c, "__sgcc_start_main");
        e_lea_d16an_an(c, R_A7, 4, R_A7);
    } else {
        // main の引数ぶんだけ 0 を積む（argc/argv は 0）
        if (main_np > 0) {
            e_moveq(c, R_D0, 0);
            for (int i = 0; i < main_np; i++) e_move_dn_negsp(c, R_D0);
        }
        e_jsr(c, "main");
        if (main_np > 0) e_lea_d16an_an(c, R_A7, main_np * 4, R_A7);
    }
    e_move_dn_dn(c, R_D1, R_D0);
    emit_sys_exit(c);
    if (c->fmt == M68K_FMT_FLAT) e_stop(c);
    else e_rts(c);
}

static const char *alias_for_undefined(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "malloc") == 0 || strcmp(name, "calloc") == 0 ||
        strcmp(name, "realloc") == 0 || strcmp(name, "__sgx_ms") == 0 ||
        strcmp(name, "__sgcc_get_fpscr") == 0)
        return "__m68k_ret_zero";
    if (strcmp(name, "free") == 0 || strcmp(name, "__sgcc_set_fpscr") == 0)
        return "__m68k_noop";
    if (strcmp(name, "__sgx_read_file") == 0 ||
        strcmp(name, "__sgx_write_file") == 0 ||
        strcmp(name, "remove") == 0 || strcmp(name, "rename") == 0)
        return "__m68k_ret_err";
    return NULL;
}

static bool resolve_all_fixups(t68_ctx_t *c) {
    for (int i = 0; i < c->n_fixes; i++) {
        fix_t *f = &c->fixes[i];
        sym_t *s = sym_find(c, f->sym);
        if ((!s || !s->defined) && f->sym) {
            const char *alias = alias_for_undefined(f->sym);
            if (alias) s = sym_find(c, alias);
        }
        if (!s || !s->defined) {
            m68k_err(c->diag, 0, "68000: undefined reference to '%s'",
                     f->sym ? f->sym : "");
            return false;
        }
        int64_t a = (int64_t)s->addr + (int64_t)f->addend;
        if (a < 0 || a > 0xFFFFFFFFLL) {
            m68k_err(c->diag, 0,
                     "68000: address of '%s' is out of 32-bit range (%lld)",
                     f->sym, (long long)a);
            return false;
        }
        if (f->kind == M68K_FIX_PCREL16) {
            if ((uint64_t)f->off + 2u > c->img.len) {
                m68k_err(c->diag, 0, "68000: internal fixup out of range");
                return false;
            }
            int64_t disp = a - (int64_t)f->off;
            if (disp < -32768 || disp > 32767) {
                if (c->near > 0) { // 絶対番地の形で作り直す
                    c->too_far = true;
                    return false;
                }
                m68k_err(c->diag, 0, "68000: PC-relative target out of range (%s)",
                         f->sym ? f->sym : "");
                return false;
            }
            c->img.data[f->off] = (uint8_t)((uint32_t)disp >> 8);
            c->img.data[f->off + 1] = (uint8_t)disp;
            continue;
        }
        if ((uint64_t)f->off + 4u > c->img.len) {
            m68k_err(c->diag, 0, "68000: internal fixup out of range");
            return false;
        }
        if (f->kind != M68K_FIX_ABS32) {
            m68k_err(c->diag, 0, "68000: internal fixup kind error");
            return false;
        }
        uint32_t v = (uint32_t)a;
        c->img.data[f->off] = (uint8_t)(v >> 24);
        c->img.data[f->off + 1] = (uint8_t)(v >> 16);
        c->img.data[f->off + 2] = (uint8_t)(v >> 8);
        c->img.data[f->off + 3] = (uint8_t)v;
    }
    return true;
}

static bool lookup_linked_addr(t68_ctx_t *c, const char *name,
                               uint32_t bss_lo, uint32_t bss_hi,
                               uint32_t *out) {
    uint32_t sv = 0;
    if (sgcc_link_symbol(c->link_script, name, &sv)) {
        *out = sv;
        return true;
    }
    if (strcmp(name, "__bss_start") == 0) { *out = bss_lo; return true; }
    if (strcmp(name, "__bss_end") == 0) { *out = bss_hi; return true; }
    sym_t *s = sym_find(c, name);
    if (!s || !s->defined) return false;
    if (s->chunk >= 0 && s->chunk < c->n_chunks)
        *out = c->chunks[s->chunk].vma + s->chunk_off;
    else
        *out = s->addr;
    return true;
}

static bool emit_linked_68000(t68_ctx_t *c, const char *out_path) {
    if (!sgcc_link_layout(c->link_script, c->chunks, c->n_chunks, c->diag))
        return false;
    uint32_t max_end = M68K_HEADER_SIZE;
    uint32_t bss_lo = 0xFFFFFFFFu, bss_hi = 0;
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        if (ch->vma < M68K_HEADER_SIZE) {
            m68k_err(c->diag, 0,
                     "68000: section '%s' at 0x%X overlaps the fixed vector table (0x0000..0x00FF)",
                     ch->owner ? ch->owner : ch->name, (unsigned)ch->vma);
            return false;
        }
        uint64_t end = (uint64_t)ch->vma + ch->size;
        if (end > 0x1000000u) {
            m68k_err(c->diag, 0,
                     "68000: section '%s' overflows the 24-bit address space",
                     ch->owner ? ch->owner : ch->name);
            return false;
        }
        if (ch->is_bss) {
            if (ch->size > 0) {
                if (ch->vma < bss_lo) bss_lo = ch->vma;
                if ((uint32_t)end > bss_hi) bss_hi = (uint32_t)end;
            }
        } else {
            if (ch->noload) {
                m68k_err(c->diag, 0,
                         "68000: code/data section '%s' cannot be NOLOAD",
                         ch->owner ? ch->owner : ch->name);
                return false;
            }
            if (ch->lma != ch->vma) {
                m68k_err(c->diag, 0,
                         "68000: image requires VMA == LMA for section '%s' (0x%X != 0x%X)",
                         ch->owner ? ch->owner : ch->name,
                         (unsigned)ch->vma, (unsigned)ch->lma);
                return false;
            }
            if ((uint32_t)end > max_end) max_end = (uint32_t)end;
        }
    }
    if (bss_lo == 0xFFFFFFFFu) { bss_lo = 0; bss_hi = 0; }
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed || ch->is_bss || ch->size == 0) continue;
        uint64_t end = (uint64_t)ch->vma + ch->size;
        if (ch->vma < bss_hi && end > bss_lo) {
            m68k_err(c->diag, 0,
                     "68000: .bss range overlaps loaded section '%s'",
                     ch->owner ? ch->owner : ch->name);
            return false;
        }
    }
    uint8_t *buf = (uint8_t *)calloc(1, max_end > 0 ? max_end : 1);
    if (!buf) {
        m68k_err(c->diag, 0, "68000: out of memory");
        return false;
    }
    if (c->img.len < M68K_HEADER_SIZE) {
        m68k_err(c->diag, 0, "68000: internal image has no vector table");
        free(buf);
        return false;
    }
    memcpy(buf, c->img.data, M68K_HEADER_SIZE);
    int nouts = 0;
    const sgcc_link_output_t *outs = sgcc_link_outputs(c->link_script, &nouts);
    for (int i = 0; i < nouts; i++) {
        if (outs[i].fill == 0 || outs[i].noload || outs[i].size == 0) continue;
        if (outs[i].vma >= max_end) continue;
        uint64_t oend = (uint64_t)outs[i].vma + outs[i].size;
        if (oend > max_end) oend = max_end;
        memset(buf + outs[i].vma, outs[i].fill, (size_t)(oend - outs[i].vma));
    }
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed || ch->is_bss || ch->size == 0) continue;
        uint32_t old = c->chunk_old[i];
        if ((uint64_t)old + ch->size > c->img.len) {
            m68k_err(c->diag, 0, "68000: internal chunk range error");
            free(buf);
            return false;
        }
        if ((uint64_t)ch->vma + ch->size > max_end) {
            m68k_err(c->diag, 0, "68000: internal chunk placement error");
            free(buf);
            return false;
        }
        memcpy(buf + ch->vma, c->img.data + old, ch->size);
    }
    for (int i = 0; i < c->n_fixes; i++) {
        fix_t *f = &c->fixes[i];
        uint32_t addr = 0;
        bool found = lookup_linked_addr(c, f->sym, bss_lo, bss_hi, &addr);
        if (!found && f->sym) {
            const char *alias = alias_for_undefined(f->sym);
            if (alias)
                found = lookup_linked_addr(c, alias, bss_lo, bss_hi, &addr);
        }
        if (!found) {
            m68k_err(c->diag, 0, "68000: undefined reference to '%s'",
                     f->sym ? f->sym : "");
            free(buf);
            return false;
        }
        int64_t a = (int64_t)addr + (int64_t)f->addend;
        if (a < 0 || a > 0xFFFFFFFFLL) {
            m68k_err(c->diag, 0,
                     "68000: address of '%s' is out of 32-bit range (%lld)",
                     f->sym, (long long)a);
            free(buf);
            return false;
        }
        uint32_t loc = (f->chunk >= 0 && f->chunk < c->n_chunks)
            ? c->chunks[f->chunk].vma + f->chunk_off : f->chunk_off;
        if ((uint64_t)loc + 4u > max_end) {
            m68k_err(c->diag, 0, "68000: internal fixup out of range");
            free(buf);
            return false;
        }
        uint32_t v = (uint32_t)a;
        buf[loc] = (uint8_t)(v >> 24);
        buf[loc + 1] = (uint8_t)(v >> 16);
        buf[loc + 2] = (uint8_t)(v >> 8);
        buf[loc + 3] = (uint8_t)v;
    }
    const char *entry = sgcc_link_entry(c->link_script);
    if (entry && *entry) {
        uint32_t ea = 0;
        if (!lookup_linked_addr(c, entry, bss_lo, bss_hi, &ea)) {
            m68k_err(c->diag, 0, "68000: ENTRY symbol '%s' is not defined", entry);
            free(buf);
            return false;
        }
        buf[4] = (uint8_t)(ea >> 24);
        buf[5] = (uint8_t)(ea >> 16);
        buf[6] = (uint8_t)(ea >> 8);
        buf[7] = (uint8_t)ea;
    }
    FILE *fp = fopen(out_path, "wb");
    bool ok = true;
    if (!fp) {
        m68k_err(c->diag, 0, "68000: cannot open '%s' for writing", out_path);
        ok = false;
    } else {
        if (max_end > 0 && fwrite(buf, 1, max_end, fp) != max_end) ok = false;
        fclose(fp);
    }
    free(buf);
    return ok;
}

static uint32_t align2_u32(uint32_t v) { return (v + 1u) & ~1u; }
static void be16_at(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void be32_at(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
static void bb8(buf_t *b, uint8_t v) {
    buf_reserve(b, 1);
    if (b->len < b->cap) b->data[b->len++] = v;
}
static void bb16(buf_t *b, uint16_t v) {
    bb8(b, (uint8_t)(v >> 8));
    bb8(b, (uint8_t)v);
}
static void bb32(buf_t *b, uint32_t v) {
    bb8(b, (uint8_t)(v >> 24));
    bb8(b, (uint8_t)(v >> 16));
    bb8(b, (uint8_t)(v >> 8));
    bb8(b, (uint8_t)v);
}
static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
static uint32_t m68k_os9_crc(const uint8_t *p, uint32_t n) {
    uint32_t crc = 0x00FFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        crc ^= (uint32_t)p[i] << 16;
        for (int b = 0; b < 8; b++) {
            if (crc & 0x00800000u)
                crc = ((crc << 1) ^ 0x00800063u) & 0x00FFFFFFu;
            else
                crc = (crc << 1) & 0x00FFFFFFu;
        }
    }
    return crc;
}

// 再配置する 32 ビット番地（fix の位置）を昇順・重複なしで集める
static bool collect_fix_offsets(t68_ctx_t *c, uint32_t **out, int *out_n,
                                uint32_t limit) {
    uint32_t *a = (uint32_t *)calloc((size_t)(c->n_fixes > 0 ? c->n_fixes : 1),
                                     sizeof(uint32_t));
    if (!a) {
        m68k_err(c->diag, 0, "68000: out of memory");
        return false;
    }
    int n = 0;
    for (int i = 0; i < c->n_fixes; i++) {
        fix_t *f = &c->fixes[i];
        if (f->kind == M68K_FIX_PCREL16) continue; // 置き場所によらない
        if (f->kind != M68K_FIX_ABS32) {
            m68k_err(c->diag, 0, "68000: internal relocation kind error");
            free(a);
            return false;
        }
        if (f->off + 4u > limit) {
            m68k_err(c->diag, 0, "68000: relocation offset is out of range");
            free(a);
            return false;
        }
        if (f->off & 1u) {
            m68k_err(c->diag, 0,
                     "68000: relocation at odd offset 0x%X is not supported",
                     (unsigned)f->off);
            free(a);
            return false;
        }
        a[n++] = f->off;
    }
    qsort(a, (size_t)n, sizeof(uint32_t), cmp_u32);
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m == 0 || a[m - 1] != a[i]) a[m++] = a[i];
    }
    *out = a;
    *out_n = m;
    return true;
}

static bool write_file(const char *path, const uint8_t *data, uint32_t n,
                       sgcc_diag_t *diag) {
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        m68k_err(diag, 0, "68000: cannot open '%s' for writing", path);
        return false;
    }
    bool ok = (n == 0 || fwrite(data, 1, n, fp) == n);
    fclose(fp);
    return ok;
}

static uint8_t *padded_image(const t68_ctx_t *c, uint32_t len) {
    uint8_t *t = (uint8_t *)calloc(1, len > 0 ? len : 1);
    if (!t) return NULL;
    if (c->img.len > 0 && c->img.len <= len)
        memcpy(t, c->img.data, c->img.len);
    return t;
}

// Human68k .X（0x4855、再配置表は 16 ビットの差分語。偶数=長語、奇数=語、1 は 32 ビット差分）
static bool emit_human68k(t68_ctx_t *c, const char *out_path) {
    uint32_t text_len = c->bss_start_old;
    if (c->img.len > text_len) {
        m68k_err(c->diag, 0, "68000: internal Human68k text size error");
        return false;
    }
    uint32_t bss_len = c->bss_end_old > c->bss_start_old
                          ? c->bss_end_old - c->bss_start_old : 0u;
    uint32_t *offs = NULL;
    int noffs = 0;
    if (!collect_fix_offsets(c, &offs, &noffs, text_len)) return false;
    buf_t rel = {0};
    uint32_t prev = 0;
    for (int i = 0; i < noffs; i++) {
        uint32_t d = offs[i] - prev;
        if (d <= 0xFFFEu) {
            bb16(&rel, (uint16_t)d);
        } else {
            bb16(&rel, 1u);
            bb32(&rel, d);
        }
        prev = offs[i];
    }
    free(offs);
    sym_t *entry = sym_find(c, "__start");
    if (!entry || !entry->defined) {
        m68k_err(c->diag, 0, "68000: __start is not defined");
        free(rel.data);
        return false;
    }
    uint8_t *text = padded_image(c, text_len);
    if (!text) {
        m68k_err(c->diag, 0, "68000: out of memory");
        free(rel.data);
        return false;
    }
    uint8_t hdr[0x40];
    memset(hdr, 0, sizeof hdr);
    be16_at(hdr + 0, 0x4855u);
    hdr[3] = 0; // loadMode normal
    be32_at(hdr + 4, 0); // base address (relocatable)
    be32_at(hdr + 8, entry->addr);
    be32_at(hdr + 0x0C, text_len);
    be32_at(hdr + 0x10, 0);
    be32_at(hdr + 0x14, bss_len);
    be32_at(hdr + 0x18, rel.len);
    uint32_t total = 0x40u + text_len + rel.len;
    uint8_t *out = (uint8_t *)calloc(1, total > 0 ? total : 1);
    bool ok = out != NULL;
    if (ok) {
        memcpy(out, hdr, 0x40);
        memcpy(out + 0x40, text, text_len);
        if (rel.len) memcpy(out + 0x40 + text_len, rel.data, rel.len);
        ok = write_file(out_path, out, total, c->diag);
    } else {
        m68k_err(c->diag, 0, "68000: out of memory");
    }
    free(out);
    free(text);
    free(rel.data);
    return ok;
}

// CP/M-68K .68K（601A、テキストにコード＋初期化データ、BSS は別、再配置表は 16 ビット語）
static bool emit_cpm68k(t68_ctx_t *c, const char *out_path) {
    uint32_t text_len = c->bss_start_old;
    if (c->img.len > text_len || (text_len & 1u)) {
        m68k_err(c->diag, 0, "68000: internal CP/M-68K text size error");
        return false;
    }
    uint32_t bss_len = c->bss_end_old > c->bss_start_old
                          ? c->bss_end_old - c->bss_start_old : 0u;
    uint32_t *offs = NULL;
    int noffs = 0;
    if (!collect_fix_offsets(c, &offs, &noffs, text_len)) return false;
    uint32_t nwords = text_len / 2u;
    uint16_t *rtab = (uint16_t *)calloc(nwords > 0 ? nwords : 1,
                                        sizeof(uint16_t));
    if (!rtab) {
        m68k_err(c->diag, 0, "68000: out of memory");
        free(offs);
        return false;
    }
    for (int i = 0; i < noffs; i++) {
        uint32_t idx = offs[i] / 2u;
        if (idx + 1u >= nwords || (idx > 0 && rtab[idx - 1] == 5u)) {
            m68k_err(c->diag, 0,
                     "68000: CP/M-68K relocation overlaps at 0x%X",
                     (unsigned)offs[i]);
            free(offs);
            free(rtab);
            return false;
        }
        rtab[idx] = 5u;      // 4 バイトの長語をまとめて再配置
        rtab[idx + 1u] = 2u; // テキスト（BSS も同じ下駄）
    }
    free(offs);
    uint8_t *text = padded_image(c, text_len);
    if (!text) {
        m68k_err(c->diag, 0, "68000: out of memory");
        free(rtab);
        return false;
    }
    uint8_t hdr[28];
    memset(hdr, 0, sizeof hdr);
    be16_at(hdr + 0, 0x601Au);
    be32_at(hdr + 2, text_len);
    be32_at(hdr + 6, 0);
    be32_at(hdr + 10, bss_len);
    be32_at(hdr + 14, 0);
    be32_at(hdr + 18, 0);
    be32_at(hdr + 22, 0); // linked at 0（ローダーが実際の番地との差を足す）
    be16_at(hdr + 26, noffs > 0 ? 0u : 0xFFFFu);
    uint32_t total = 28u + text_len +
                     ((noffs > 0) ? (nwords * 2u) : 0u);
    uint8_t *out = (uint8_t *)calloc(1, total > 0 ? total : 1);
    bool ok = out != NULL;
    if (ok) {
        memcpy(out, hdr, 28);
        memcpy(out + 28, text, text_len);
        if (noffs > 0) {
            uint8_t *rp = out + 28 + text_len;
            for (uint32_t i = 0; i < nwords; i++) be16_at(rp + i * 2u, rtab[i]);
        }
        ok = write_file(out_path, out, total, c->diag);
    } else {
        m68k_err(c->diag, 0, "68000: out of memory");
    }
    free(out);
    free(text);
    free(rtab);
    return ok;
}

// OS-9/68K のプログラムモジュール（4AFC、TRAP #0、位置独立）
static bool emit_os9_module(t68_ctx_t *c, const char *out_path) {
    // モジュール名（出力ファイルのベース名から拡張子を除く）
    char mname[64];
    const char *base = (c->opts && c->opts->app_name) ? c->opts->app_name : "PROG";
    unsigned mn = 0u;
    while (base[mn] && base[mn] != '.' && mn < sizeof mname - 1u) {
        char ch = base[mn];
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        mname[mn++] = ch;
    }
    if (mn == 0u) {
        mname[0] = 'P'; mname[1] = 'R'; mname[2] = 'O'; mname[3] = 'G';
        mn = 4u;
    }
    mname[mn] = 0;
    uint32_t code_file_off = 0x48u + (uint32_t)mn + 1u;
    code_file_off = align2_u32(code_file_off);
    uint32_t data_total = align_up_u32(c->bss_end_old, 4);
    if (data_total > 0x10000u) {
        m68k_err(c->diag, 0, "68000: OS-9 data area is over 64 KB");
        return false;
    }
    // コードの分岐・A6 参照・データ内ポインタを解決する
    uint32_t *ref_code = (uint32_t *)calloc((size_t)(c->n_fixes > 0 ? c->n_fixes : 1),
                                            sizeof(uint32_t));
    uint32_t *ref_data = (uint32_t *)calloc((size_t)(c->n_fixes > 0 ? c->n_fixes : 1),
                                            sizeof(uint32_t));
    if (!ref_code || !ref_data) {
        m68k_err(c->diag, 0, "68000: out of memory");
        free(ref_code); free(ref_data);
        return false;
    }
    int nref_code = 0, nref_data = 0;
    bool ok = true;
    for (int i = 0; i < c->n_fixes && ok; i++) {
        fix_t *f = &c->fixes[i];
        sym_t *sy = sym_find(c, f->sym);
        if ((!sy || !sy->defined) && f->sym) {
            const char *al = alias_for_undefined(f->sym);
            if (al) sy = sym_find(c, al);
        }
        if (!sy || !sy->defined) {
            m68k_err(c->diag, 0, "68000: undefined reference to '%s'",
                     f->sym ? f->sym : "");
            ok = false;
            break;
        }
        bool target_code = sym_is_code(c, f->sym);
        if (f->kind == M68K_FIX_PCREL16) {
            if (!target_code) {
                m68k_err(c->diag, 0, "68000: PC-relative reference to data '%s'",
                         f->sym ? f->sym : "");
                ok = false;
                break;
            }
            int64_t disp = (int64_t)sy->addr + f->addend - (int64_t)f->off;
            if (disp < -32768 || disp > 32767) {
                m68k_err(c->diag, 0,
                         "68000: OS-9 PC-relative branch out of range (%s)",
                         f->sym ? f->sym : "");
                ok = false;
                break;
            }
            be16_at(c->img.data + f->off, (uint32_t)(int32_t)disp);
        } else if (f->kind == M68K_FIX_A6D16) {
            if (target_code) {
                m68k_err(c->diag, 0, "68000: A6-relative reference to code '%s'",
                         f->sym ? f->sym : "");
                ok = false;
                break;
            }
            int64_t off = (int64_t)sy->addr + f->addend;
            int64_t disp = off - 0x8000;
            if (disp < -32768 || disp > 32767) {
                m68k_err(c->diag, 0,
                         "68000: OS-9 data reference out of range (%s)",
                         f->sym ? f->sym : "");
                ok = false;
                break;
            }
            be16_at(c->img.data + f->off, (uint32_t)(int32_t)disp);
        } else if (f->kind == M68K_FIX_DATA_ABS32) {
            if (f->off + 4u > c->data.len) {
                m68k_err(c->diag, 0, "68000: OS-9 data fixup out of range");
                ok = false;
                break;
            }
            int64_t val = target_code
                              ? (int64_t)code_file_off + (int64_t)sy->addr + f->addend
                              : (int64_t)sy->addr + f->addend;
            if (val < 0) {
                m68k_err(c->diag, 0, "68000: OS-9 pointer value is negative");
                ok = false;
                break;
            }
            be32_at(c->data.data + f->off, (uint32_t)val);
            if (target_code) ref_code[nref_code++] = f->off;
            else ref_data[nref_data++] = f->off;
        } else if (f->kind == M68K_FIX_ABS32) {
            m68k_err(c->diag, 0,
                     "68000: absolute fixup is not available in OS-9 PIC mode");
            ok = false;
            break;
        } else {
            m68k_err(c->diag, 0, "68000: unknown OS-9 fixup kind");
            ok = false;
            break;
        }
    }
    if (ok) {
        for (int i = 0; i < nref_code; i++)
            if (ref_code[i] > 0xFFFFu) { ok = false; break; }
        for (int i = 0; i < nref_data; i++)
            if (ref_data[i] > 0xFFFFu) { ok = false; break; }
        if (!ok) m68k_err(c->diag, 0, "68000: OS-9 pointer reference out of range");
    }
    if (!ok) {
        free(ref_code); free(ref_data);
        return false;
    }
    qsort(ref_code, (size_t)nref_code, sizeof(uint32_t), cmp_u32);
    qsort(ref_data, (size_t)nref_data, sizeof(uint32_t), cmp_u32);
    // 重複を除く
    int nrc = 0, nrd = 0;
    for (int i = 0; i < nref_code; i++)
        if (nrc == 0 || ref_code[nrc - 1] != ref_code[i]) ref_code[nrc++] = ref_code[i];
    for (int i = 0; i < nref_data; i++)
        if (nrd == 0 || ref_data[nrd - 1] != ref_data[i]) ref_data[nrd++] = ref_data[i];

    sym_t *entry = sym_find(c, "__start");
    if (!entry || !entry->defined) {
        m68k_err(c->diag, 0, "68000: __start is not defined");
        free(ref_code); free(ref_data);
        return false;
    }
    buf_t mod = {0};
    for (unsigned i = 0; i < 0x48u; i++) bb8(&mod, 0);
    for (unsigned i = 0; i <= mn; i++) bb8(&mod, (uint8_t)mname[i]);
    while (mod.len < code_file_off) bb8(&mod, 0);
    for (uint32_t i = 0; i < c->img.len; i++) bb8(&mod, c->img.data[i]);
    while (mod.len & 1u) bb8(&mod, 0);
    uint32_t midata = 0;
    if (c->data.len > 0) {
        midata = mod.len;
        bb32(&mod, 0); // data offset
        bb32(&mod, c->data.len);
        for (uint32_t i = 0; i < c->data.len; i++) bb8(&mod, c->data.data[i]);
        while (mod.len & 1u) bb8(&mod, 0);
    }
    uint32_t midref = 0;
    if (nrc > 0 || nrd > 0) {
        midref = mod.len;
        // table 0: code pointers, table 1: data pointers
        for (int tab = 0; tab < 2; tab++) {
            const uint32_t *arr = tab == 0 ? ref_code : ref_data;
            int n = tab == 0 ? nrc : nrd;
            if (n > 0) {
                bb16(&mod, 0); // high 16 bits of data offset
                bb16(&mod, (uint16_t)n);
                for (int i = 0; i < n; i++) bb16(&mod, (uint16_t)(arr[i] & 0xFFFFu));
            }
            bb16(&mod, 0);
            bb16(&mod, 0);
        }
    }
    for (int i = 0; i < 4; i++) bb8(&mod, 0);
    uint32_t msize = mod.len;
    uint8_t *m = mod.data;
    be16_at(m + 0, 0x4AFCu);
    be16_at(m + 2, 1u);
    be32_at(m + 4, msize);
    be32_at(m + 8, 0);
    be32_at(m + 12, 0x48u);
    be16_at(m + 0x10, 0x0555u);
    m[0x12] = 1; m[0x13] = 1; m[0x14] = 0x80; m[0x15] = 1;
    be32_at(m + 0x30, code_file_off + entry->addr);
    be32_at(m + 0x34, 0);
    be32_at(m + 0x38, data_total);
    be32_at(m + 0x3C, 0x1000u);
    be32_at(m + 0x40, midata);
    be32_at(m + 0x44, midref);
    uint16_t px = 0;
    for (uint32_t i = 0; i < 0x30u; i += 2u) px ^= (uint16_t)((m[i] << 8) | m[i+1]);
    be16_at(m + 0x2E, (uint16_t)(~px));
    uint32_t crc = m68k_os9_crc(m, msize - 3u);
    uint32_t comp = (~crc) & 0x00FFFFFFu;
    m[msize - 3u] = (uint8_t)(comp >> 16);
    m[msize - 2u] = (uint8_t)(comp >> 8);
    m[msize - 1u] = (uint8_t)comp;
    ok = write_file(out_path, m, msize, c->diag);
    free(mod.data);
    free(ref_code);
    free(ref_data);
    return ok;
}

static void free_ctx(t68_ctx_t *c) {
    for (int i = 0; i < c->n_syms; i++) free(c->syms[i].name);
    free(c->syms);
    for (int i = 0; i < c->n_fixes; i++) free(c->fixes[i].sym);
    free(c->fixes);
    free(c->sw);
    free(c->ol);
    free(c->oj);
    free(c->ok);
    free(c->img.data);
    free(c->data.data);
    free(c->chunks);
    free(c->chunk_old);
    sgcc_link_free(c->link_script);
}

typedef struct {
    const sgcc_unit_t *unit;
    const char **names;
    int n, cap;
    bool has_asm;
} m68k_reach_t;
static sgcc_obj_t *m68k_find_defined_func(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u->globals; g; g = g->next)
        if (g->is_func && g->is_defined && strcmp(g->name, name) == 0) return g;
    return NULL;
}
static bool m68k_reach_has(const m68k_reach_t *r, const char *name) {
    for (int i = 0; i < r->n; i++) if (strcmp(r->names[i], name) == 0) return true;
    return false;
}
static void m68k_reach_mark(m68k_reach_t *r, const char *name) {
    if (!name || !*name || m68k_reach_has(r, name)) return;
    const sgcc_obj_t *const fn = m68k_find_defined_func(r->unit, name);
    if (fn == NULL) return;
    if (r->n >= r->cap) {
        int nc = r->cap ? r->cap * 2 : 64;
        const char **na = (const char **)realloc(r->names, (size_t)nc * sizeof(char *));
        if (!na) return;
        r->names = na; r->cap = nc;
    }
    r->names[r->n++] = fn->name; // 節の名前は先に返されるので、関数の側の名前を持つ
}
static void m68k_reach_walk(m68k_reach_t *r, const sgcc_node_t *n) {
    if (!n) return;
    if (n->kind == ND_ASM) r->has_asm = true;
    if (n->kind == ND_CALL && n->func_name) m68k_reach_mark(r, n->func_name);
    if (n->kind == ND_VAR && n->var && n->var->is_func) m68k_reach_mark(r, n->var->name);
    m68k_reach_walk(r, n->lhs);
    m68k_reach_walk(r, n->rhs);
    m68k_reach_walk(r, n->cond);
    m68k_reach_walk(r, n->then_br);
    m68k_reach_walk(r, n->else_br);
    m68k_reach_walk(r, n->init);
    m68k_reach_walk(r, n->inc);
    for (const sgcc_node_t *x = n->body; x; x = x->next) m68k_reach_walk(r, x);
    for (const sgcc_node_t *x = n->args; x; x = x->next) m68k_reach_walk(r, x);
}
static void m68k_build_reach(const sgcc_unit_t *u, m68k_reach_t *r, bool all_globals) {
    memset(r, 0, sizeof *r);
    r->unit = u;
    if (u->reach_roots) {
        for (int i = 0; i < u->n_reach_roots; i++) m68k_reach_mark(r, u->reach_roots[i]);
    } else {
        m68k_reach_mark(r, u->args_wrapper ? "__sgcc_start_main" : "main");
        for (sgcc_obj_t *g = u->globals; g; g = g->next) {
            if (g->is_func && g->is_defined && !g->is_static &&
                (all_globals || strncmp(g->name, "__sgcc_", 7) != 0))
                m68k_reach_mark(r, g->name);
        }
    }
    for (sgcc_obj_t *g = u->globals; g; g = g->next) {
        if (!g->is_func) {
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next)
                m68k_reach_mark(r, gr->sym_name);
        }
    }
    for (int i = 0; i < r->n; i++) {
        const sgcc_obj_t *fn = m68k_find_defined_func(u, r->names[i]);
        if (fn) m68k_reach_walk(r, fn->body);
    }
    if (r->has_asm) {
        for (sgcc_obj_t *g = u->globals; g; g = g->next)
            if (g->is_func && g->is_defined) m68k_reach_mark(r, g->name);
        for (int i = 0; i < r->n; i++) {
            const sgcc_obj_t *fn = m68k_find_defined_func(u, r->names[i]);
            if (fn) m68k_reach_walk(r, fn->body);
        }
    }
}


static bool t68_is_builtin_sym(const char *n) {
    static const char *const names[] = {
        "putchar", "puts", "putint", "strlen", "strcmp", "strcpy",
        "strncpy", "memcpy", "memset", "memcmp", "exit", "abort", NULL
    };
    for (int i = 0; names[i]; i++) if (strcmp(n, names[i]) == 0) return true;
    return strncmp(n, "gfx_", 4) == 0;
}
static bool t68_is_internal_sym(const char *n) {
    if (n[0] == '.') return true;
    if (strncmp(n, "__m68k_", 7) == 0) return true;
    if (is_sys_name(n)) return true;
    if (strncmp(n, "__sgcc_vm", 9) == 0) return true;
    if (strcmp(n, "__stack_top") == 0) return true;
    return false;
}
static const char *t68_alias_sym(const sgcc_unit_t *u, const char *s) {
    if (!s) return s;
    const char *const lc = sgcc_libc_ref(u, s); // malloc・ファイルはリンクで足す
    if (lc != NULL) return lc;
    if (strcmp(s, "__sgx_ms") == 0 || strcmp(s, "__sgcc_get_fpscr") == 0)
        return "__m68k_ret_zero";
    if (strcmp(s, "__sgcc_set_fpscr") == 0)
        return "__m68k_noop";
    return s;
}
static sgcc_obj_t *t68_find_global(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u ? u->globals : NULL; g; g = g->next)
        if (g->name && strcmp(g->name, name) == 0) return g;
    return NULL;
}
static bool emit_object_68000(t68_ctx_t *c, uint8_t **out_data, uint32_t *out_len) {
    if (!out_data || !out_len) return false;
    *out_data = NULL; *out_len = 0;
    int nch = c->n_chunks;
    int *csec = (int *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(int));
    uint32_t *coff = (uint32_t *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(uint32_t));
    if (!csec || !coff) {
        m68k_err(c->diag, 0, "68000: out of memory");
        free(csec); free(coff); return false;
    }
    sgcc_elf_module_t *m = sgcc_elf_module_new(
        SGCC_ELF_MACHINE_68000, (uint32_t)c->fmt & SGCC_ELF_68K_FMT_MASK,
        true, c->diag);
    if (!m) { free(csec); free(coff); return false; }
    bool ok = true;
    for (int i = 0; i < nch && ok; i++) {
        const char *nm = c->chunks[i].name ? c->chunks[i].name : ".text";
        bool is_bss = c->chunks[i].is_bss || strncmp(nm, ".bss", 4) == 0;
        int sec = sgcc_elf_module_add_section(m, nm, c->chunks[i].align, is_bss, c->diag);
        if (sec < 0) { ok = false; break; }
        uint32_t sz = c->chunks[i].size, old = c->chunk_old[i];
        const uint8_t *src = NULL;
        if (!is_bss) {
            if ((uint64_t)old + sz > c->img.len) {
                m68k_err(c->diag, 0, "68000: internal chunk range error");
                ok = false; break;
            }
            src = c->img.data + old;
        }
        uint32_t off = sgcc_elf_module_reserve(m, sec, sz, c->chunks[i].align, src, c->diag);
        if (c->diag->has_error) { ok = false; break; }
        csec[i] = sec; coff[i] = off;
    }
    for (int i = 0; i < c->n_syms && ok; i++) {
        sym_t *s = &c->syms[i];
        if (!s->defined || !s->name || !*s->name) continue;
        int sec = -1; uint32_t val = 0;
        if (s->chunk >= 0 && s->chunk < nch) {
            sec = csec[s->chunk]; val = coff[s->chunk] + s->chunk_off;
        }
        // __bss_start/__bss_end のような未リンクの絶対値はオブジェクトに入れない
        // （参照があれば未定義シンボルとしてリンカが解決する）
        if (sec < 0) continue;
        int bind, type; uint32_t sz = 0;
        const char *nm = s->name;
        sgcc_obj_t *g = t68_find_global(c->unit, nm);
        if (nm[0] == '.') {
            bind = SGCC_ELFB_LOCAL; type = SGCC_ELFT_NOTYPE;
        } else if (g && g->is_func && g->is_defined) {
            bind = g->is_static ? SGCC_ELFB_LOCAL : SGCC_ELFB_GLOBAL;
            type = SGCC_ELFT_FUNC;
        } else if (g && !g->is_func && !g->is_extern) {
            bind = g->is_static ? SGCC_ELFB_LOCAL : SGCC_ELFB_GLOBAL;
            type = SGCC_ELFT_OBJECT; sz = g->ty && g->ty->size > 0 ? (uint32_t)g->ty->size : 0u;
        } else if (t68_is_internal_sym(nm)) {
            bind = SGCC_ELFB_LOCAL; type = SGCC_ELFT_NOTYPE;
        } else if (t68_is_builtin_sym(nm)) {
            bind = SGCC_ELFB_WEAK; type = SGCC_ELFT_FUNC;
        } else {
            bind = SGCC_ELFB_LOCAL; type = SGCC_ELFT_NOTYPE;
        }
        if (!sgcc_elf_module_add_symbol(m, nm, sec, val, sz, bind, type, c->diag)) { ok = false; break; }
    }
    for (int i = 0; i < c->n_fixes && ok; i++) {
        fix_t *f = &c->fixes[i];
        int ch = f->chunk; uint32_t choff = f->chunk_off;
        if (ch < 0 || ch >= nch) {
            ch = -1;
            for (int k = 0; k < nch; k++) {
                uint32_t st = c->chunk_old[k], en = st + c->chunks[k].size;
                if (f->off >= st && f->off < en) { ch = k; choff = f->off - st; break; }
            }
        }
        if (ch < 0) {
            m68k_err(c->diag, 0, "68000: fixup at 0x%X is not in any section", (unsigned)f->off);
            ok = false; break;
        }
        uint32_t type;
        switch (f->kind) {
        case M68K_FIX_ABS32: case M68K_FIX_DATA_ABS32: type = 1; break; // R_68K_32
        case M68K_FIX_PCREL16: type = 5; break; // R_68K_PC16
        case M68K_FIX_A6D16: type = SGCC_ELF_R68K_A6D16; break;
        default: type = 1; break;
        }
        const char *sym = t68_alias_sym(c->unit, f->sym);
        if (!sgcc_elf_module_add_reloc(m, csec[ch], coff[ch] + choff, type, sym,
                                       f->addend, c->diag)) { ok = false; break; }
    }
    uint8_t *buf = NULL; uint32_t blen = 0;
    if (ok) ok = sgcc_elf_module_write(m, &buf, &blen, c->diag);
    sgcc_elf_module_free(m); free(csec); free(coff);
    if (!ok) { free(buf); return false; }
    *out_data = buf; *out_len = blen;
    return true;
}

static bool t68_emit_near(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                          const char *out_path, uint8_t **out_data,
                          uint32_t *out_len, sgcc_diag_t *diag, int near,
                          bool *too_far) {
    if (!parse_cpu_opts(opts, diag)) return false;
    t68_ctx_t c;
    memset(&c, 0, sizeof c);
    c.unit = unit;
    c.diag = diag;
    c.opts = opts;
    c.cur_chunk = -1;
    c.object_mode = (opts && opts->emit_object) ? true : false;
    c.fmt = m68k_format_of(opts);
    c.pic = (c.fmt == M68K_FMT_OS9);
    c.opt = ((opts != NULL) ? opts->opt_level : SGCC_O0);
    if (!(c.object_mode || c.pic || ((opts != NULL) && (opts->linker_script != NULL)))) {
        c.near = near;
    }
    if (!c.object_mode && c.fmt != M68K_FMT_FLAT && opts && opts->linker_script) {
        m68k_err(diag, 0, "68000: linker script (-T) is only available for flat images");
        return false;
    }
    if (!c.object_mode && opts && opts->linker_script) {
        c.link_mode = true;
        c.link_script = sgcc_link_parse_file(opts->linker_script, diag);
        if (!c.link_script) {
            free_ctx(&c);
            return false;
        }
    }

    if (c.fmt == M68K_FMT_FLAT && !c.object_mode) {
        for (uint32_t i = 0; i < M68K_HEADER_SIZE; i++) b8(&c.img, 0);
        sym_define(&c, "__stack_top", M68K_STACK_TOP);
        // ベクタ表: 0=初期 SSP、4=初期 PC、0xBC=TRAP #15 の処理
        fix_add(&c, 0, "__stack_top", 0);
        fix_add(&c, 4, "__start", 0);
        fix_add(&c, M68K_TRAP15_VECTOR, "__trap15", 0);
    }

    sgcc_obj_t *main_fn = NULL;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && strcmp(g->name, "main") == 0) {
            main_fn = g;
            break;
        }
    }
    if (!main_fn && !c.object_mode) {
        m68k_err(diag, 0, "68000: main() is not defined");
        free_ctx(&c);
        return false;
    }
    int main_np = 0;
    for (sgcc_obj_t *p = main_fn ? main_fn->params : NULL; p; p = p->next) main_np++;
    if (main_np > 16) {
        m68k_err(diag, 0, "68000: main has too many parameters");
        free_ctx(&c);
        return false;
    }

    if (!c.object_mode || main_fn) {
        uint32_t startup_old = c.img.len;
        int ch = chunk_begin(&c, c.object_mode ? ".text.startup" : ".text",
                             "startup", 2, startup_old, false);
        emit_startup(&c, main_np, unit->args_wrapper);
        chunk_finish(&c, ch, c.img.len - startup_old);
    }

    m68k_reach_t reach;
    m68k_build_reach(unit, &reach, c.object_mode);
    for (sgcc_obj_t *g = unit->globals; g && !diag->has_error; g = g->next) {
        if (!g->is_func || !g->is_defined) continue;
        if (!m68k_reach_has(&reach, g->name)) continue;
        uint32_t old = c.img.len;
        int fch = chunk_begin(&c, (g->section && *g->section) ? g->section : ".text",
                              g->name, 2, old, false);
        emit_function(&c, g);
        chunk_finish(&c, fch, c.img.len - old);
        sgcc_fn_emitted(unit, g);
    }
    free(reach.names);
    if (!diag->has_error) {
        uint32_t old = c.img.len;
        int rch = chunk_begin(&c, ".text", "runtime", 2, old, false);
        emit_runtime_helpers(&c);
        chunk_finish(&c, rch, c.img.len - old);
    }
    if (diag->has_error) {
        free_ctx(&c);
        return false;
    }

    if (c.fmt == M68K_FMT_OS9 && !c.object_mode) {
        // OS-9: 初期化データと BSS を「データ領域」のオフセットとして並べる（コードとは別）
        c.cur_chunk = -1;
        for (sgcc_obj_t *g = unit->globals; g && !diag->has_error; g = g->next) {
            if (g->is_func || g->is_extern || !g->has_init) continue;
            int sz = alloc_type_size(&c, g->ty, 0);
            if (sz <= 0) break;
            uint32_t al = (g->ty->align > 0) ? (uint32_t)g->ty->align : 1u;
            uint32_t old = align_up_u32(c.data.len, al);
            while (c.data.len < old) bb8(&c.data, 0);
            g->sym_addr = old;
            sym_define(&c, g->name, old);
            int n = (g->init_len > 0) ? g->init_len : 0;
            if (n > sz) n = sz;
            for (int i = 0; i < n; i++)
                bb8(&c.data, (g->init_data && g->init_data[i]) ? g->init_data[i] : 0);
            for (int i = n; i < sz; i++) bb8(&c.data, 0);
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
                if (gr->offset < 0 || gr->offset + 4 > sz) {
                    m68k_err(diag, 0, "68000: bad data relocation offset");
                    break;
                }
                fix_add_kind(&c, old + (uint32_t)gr->offset, M68K_FIX_DATA_ABS32,
                             gr->sym_name, (int32_t)gr->addend);
                if (c.n_fixes > 0) {
                    fix_t *f = &c.fixes[c.n_fixes - 1];
                    f->chunk = -1;
                    f->chunk_off = old + (uint32_t)gr->offset;
                }
            }
        }
        if (diag->has_error) {
            free_ctx(&c);
            return false;
        }
        uint32_t bss_base = align_up_u32(c.data.len, 4);
        while (c.data.len < bss_base) bb8(&c.data, 0);
        uint32_t bss_off = bss_base;
        for (sgcc_obj_t *g = unit->globals; g && !diag->has_error; g = g->next) {
            if (g->is_func || g->is_extern || g->has_init) continue;
            int sz = alloc_type_size(&c, g->ty, 0);
            if (sz <= 0) break;
            uint32_t al = (g->ty->align > 0) ? (uint32_t)g->ty->align : 1u;
            if (al > 8) al = 8;
            bss_off = align_up_u32(bss_off, al);
            g->sym_addr = bss_off;
            sym_define(&c, g->name, bss_off);
            bss_off += (uint32_t)sz;
        }
        if (diag->has_error) {
            free_ctx(&c);
            return false;
        }
        // C99 <errno.h> の errno（32bit int）と signal ハンドラ表
        bss_off = align_up_u32(bss_off, 2);
        sym_define(&c, "errno", bss_off);
        bss_off += 4;
        bss_off = align_up_u32(bss_off, 2);
        sym_define(&c, "_sgcc_sig_tbl", bss_off);
        bss_off += 64;
        c.bss_start_old = bss_base;
        c.bss_end_old = bss_off;
        sym_define(&c, "__bss_start", c.bss_start_old);
        sym_define(&c, "__bss_end", c.bss_end_old);
    } else {
        // 初期値ありのグローバル・文字列リテラル（ビッグエンディアンの生データ）
        for (sgcc_obj_t *g = unit->globals; g && !diag->has_error; g = g->next) {
            if (g->is_func || g->is_extern || !g->has_init) continue;
            int sz = alloc_type_size(&c, g->ty, 0);
            if (sz <= 0) break;
            uint32_t al = (g->ty->align > 0) ? (uint32_t)g->ty->align : 1u;
            uint32_t old = align_up_u32(c.img.len, al);
            while (c.img.len < old) b8(&c.img, 0);
            int gch = chunk_begin(&c, obj_section_name(g), g->name, al, old, false);
            g->sym_addr = old;
            sym_define(&c, g->name, old);
            int n = (g->init_len > 0) ? g->init_len : 0;
            if (n > sz) n = sz;
            for (int i = 0; i < n; i++)
                b8(&c.img, (g->init_data && g->init_data[i]) ? g->init_data[i] : 0);
            for (int i = n; i < sz; i++) b8(&c.img, 0);
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
                if (gr->offset < 0 || gr->offset + 4 > sz) {
                    m68k_err(diag, 0, "68000: bad data relocation offset");
                    break;
                }
                fix_add(&c, old + (uint32_t)gr->offset, gr->sym_name, (int32_t)gr->addend);
            }
            chunk_finish(&c, gch, c.img.len - old);
        }
        if (diag->has_error) {
            free_ctx(&c);
            return false;
        }
        // 初期値なしのグローバル（.bss。ファイルには入れず起動コードが 0 で埋める）
        uint32_t bss_base = align_up_u32(c.img.len, 4);
        uint32_t bss_off = 0;
        for (sgcc_obj_t *g = unit->globals; g && !diag->has_error; g = g->next) {
            if (g->is_func || g->is_extern || g->has_init) continue;
            int sz = alloc_type_size(&c, g->ty, 0);
            if (sz <= 0) break;
            uint32_t al = (g->ty->align > 0) ? (uint32_t)g->ty->align : 1u;
            if (al > 8) al = 8;
            bss_off = align_up_u32(bss_off, al);
            uint32_t addr = bss_base + bss_off;
            int bch = chunk_begin(&c, obj_section_name(g), g->name, al, addr, true);
            g->sym_addr = addr;
            sym_define(&c, g->name, addr);
            chunk_finish(&c, bch, (uint32_t)sz);
            bss_off += (uint32_t)sz;
        }
        if (diag->has_error) {
            free_ctx(&c);
            return false;
        }
        // C99 <errno.h> の errno（32bit int）と signal ハンドラ表
        bss_off = align_up_u32(bss_off, 2);
        {
            uint32_t eaddr = bss_base + bss_off;
            int ech = chunk_begin(&c, ".bss", "errno", 2, eaddr, true);
            sym_define(&c, "errno", eaddr);
            chunk_finish(&c, ech, 4);
            bss_off += 4u;
            bss_off = align_up_u32(bss_off, 2);
            uint32_t saddr = bss_base + bss_off;
            int sch = chunk_begin(&c, ".bss", "_sgcc_sig_tbl", 2, saddr, true);
            sym_define(&c, "_sgcc_sig_tbl", saddr);
            chunk_finish(&c, sch, 64);
            bss_off += 64u;
        }
        c.bss_start_old = bss_base;
        c.bss_end_old = bss_base + bss_off;
        c.cur_chunk = -1;
        sym_define(&c, "__bss_start", c.bss_start_old);
        sym_define(&c, "__bss_end", c.bss_end_old);
    }
    if (diag->has_error) {
        free_ctx(&c);
        return false;
    }

    if (c.object_mode) {
        bool ok = emit_object_68000(&c, out_data, out_len);
        free_ctx(&c);
        return ok;
    }
    if (c.link_mode) {
        bool ok = emit_linked_68000(&c, out_path);
        free_ctx(&c);
        return ok;
    }
    if (c.fmt == M68K_FMT_OS9) {
        bool ok = emit_os9_module(&c, out_path);
        free_ctx(&c);
        return ok;
    }
    if (!resolve_all_fixups(&c)) {
        *too_far = c.too_far;
        free_ctx(&c);
        return false;
    }
    if (c.fmt == M68K_FMT_HUMAN) {
        bool ok = emit_human68k(&c, out_path);
        free_ctx(&c);
        return ok;
    }
    if (c.fmt == M68K_FMT_CPM) {
        bool ok = emit_cpm68k(&c, out_path);
        free_ctx(&c);
        return ok;
    }
    if (c.img.len > M68K_STACK_TOP || c.bss_end_old > M68K_STACK_TOP) {
        m68k_err(diag, 0,
                 "68000: image overlaps the initial stack at 0x%X",
                 (unsigned)M68K_STACK_TOP);
        free_ctx(&c);
        return false;
    }
    bool ok = write_file(out_path, c.img.data, c.img.len, diag);
    free_ctx(&c);
    return ok;
}

// 近い番地の短い形で作ってみて、届かなければ長い形で作り直す
static bool t68_emit_impl(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                          const char *out_path, uint8_t **out_data,
                          uint32_t *out_len, sgcc_diag_t *diag) {
    const bool o0 = ((opts == NULL) || (opts->opt_level == SGCC_O0));
    for (int near = (o0 ? 0 : 2); ; near--) {
        bool too_far = false;
        const bool ok = t68_emit_near(unit, opts, out_path, out_data, out_len, diag, near,
                                      &too_far);
        if (ok || (!too_far) || (near == 0)) return ok;
    }
}

static bool t68_emit_file(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                          const char *out_path, sgcc_diag_t *diag) {
    return t68_emit_impl(unit, opts, out_path, NULL, NULL, diag);
}
static bool t68_build_object(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                             uint8_t **out, uint32_t *out_len, sgcc_diag_t *diag) {
    return t68_emit_impl(unit, opts, NULL, out, out_len, diag);
}

static const char *const k_68000_predefs[] = {
    "__SGCC_68000__=1",
    "__m68k__=1",
    "__M68000__=1",
    "__MC68000__=1",
    "__mc68000__=1",
    "__BIG_ENDIAN__=1",
    "__SIZEOF_SHORT__=2",
    "__SIZEOF_INT__=4",
    "__SIZEOF_LONG__=4",
    "__SIZEOF_POINTER__=4",
    "__CHAR_UNSIGNED__=1",
    NULL
};

const sgcc_target_t g_sgcc_target_68000 = {
    .name = "68000",
    .desc = "Motorola 68000 (flat image at 0x0000, big-endian)",
    .ptr_size = 4,
    .ptr_align = 2,
    .long_size = 4,
    .long_align = 2,
    .int_size = 4,
    .int_align = 2,
    .double_align = 2,
    .is_little_endian = false,
    .char_is_unsigned = true,
    .out_ext = ".bin",
    .predef_macros = k_68000_predefs,
    .emit_file = t68_emit_file,
    .emit_asm = NULL,
    .build_object = t68_build_object,
};

static const char *const k_68000_os9_predefs[] = {
    "__SGCC_68000__=1", "__m68k__=1", "__M68000__=1", "__MC68000__=1",
    "__mc68000__=1", "__BIG_ENDIAN__=1", "__SIZEOF_SHORT__=2",
    "__SIZEOF_INT__=4", "__SIZEOF_LONG__=4", "__SIZEOF_POINTER__=4",
    "__CHAR_UNSIGNED__=1", "__SGCC_68000_OS9__=1", NULL
};
static const char *const k_68000_human_predefs[] = {
    "__SGCC_68000__=1", "__m68k__=1", "__M68000__=1", "__MC68000__=1",
    "__mc68000__=1", "__BIG_ENDIAN__=1", "__SIZEOF_SHORT__=2",
    "__SIZEOF_INT__=4", "__SIZEOF_LONG__=4", "__SIZEOF_POINTER__=4",
    "__CHAR_UNSIGNED__=1", "__SGCC_68000_HUMAN__=1", NULL
};
static const char *const k_68000_cpm_predefs[] = {
    "__SGCC_68000__=1", "__m68k__=1", "__M68000__=1", "__MC68000__=1",
    "__mc68000__=1", "__BIG_ENDIAN__=1", "__SIZEOF_SHORT__=2",
    "__SIZEOF_INT__=4", "__SIZEOF_LONG__=4", "__SIZEOF_POINTER__=4",
    "__CHAR_UNSIGNED__=1", "__SGCC_68000_CPM__=1", NULL
};

const sgcc_target_t g_sgcc_target_68000_os9 = {
    .name = "68000-os9",
    .desc = "Motorola 68000 OS-9/68K program module (4AFC, PIC)",
    .ptr_size = 4, .ptr_align = 2, .long_size = 4, .long_align = 2,
    .int_size = 4, .int_align = 2, .double_align = 2,
    .is_little_endian = false, .char_is_unsigned = true,
    .out_ext = ".os9", .predef_macros = k_68000_os9_predefs,
    .emit_file = t68_emit_file, .emit_asm = NULL,
    .build_object = t68_build_object,
};
const sgcc_target_t g_sgcc_target_68000_human = {
    .name = "68000-human",
    .desc = "Motorola 68000 Human68k .X executable",
    .ptr_size = 4, .ptr_align = 2, .long_size = 4, .long_align = 2,
    .int_size = 4, .int_align = 2, .double_align = 2,
    .is_little_endian = false, .char_is_unsigned = true,
    .out_ext = ".x", .predef_macros = k_68000_human_predefs,
    .emit_file = t68_emit_file, .emit_asm = NULL,
    .build_object = t68_build_object,
};
const sgcc_target_t g_sgcc_target_68000_cpm = {
    .name = "68000-cpm",
    .desc = "Motorola 68000 CP/M-68K .68K executable",
    .ptr_size = 4, .ptr_align = 2, .long_size = 4, .long_align = 2,
    .int_size = 4, .int_align = 2, .double_align = 2,
    .is_little_endian = false, .char_is_unsigned = true,
    .out_ext = ".68k", .predef_macros = k_68000_cpm_predefs,
    .emit_file = t68_emit_file, .emit_asm = NULL,
    .build_object = t68_build_object,
};
