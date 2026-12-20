// target_z80.c — Zilog Z80（CP/M-80 .COM）バックエンド
// 2026-12-15 (MIT License)
//
//   sgcc --target=z80 --cpu=z80 file.c -o file.com
//
// CP/M-80 の .COM（0x0100 から始まるフラットなバイナリ）を直接出力する。
// int は 16 ビット、long は 32 ビット、ポインタは 16 ビット。
// 式の値は 0x0103 からの決まった作業場所（ZP_RES など）に置き、関数の局所変数と
// 引数はソフトウェアスタック（ZP_SP / ZP_FP）に置く。式の途中の値は
// ハードウェアスタック（PUSH AF / POP AF）に短く退避する。
#include "sgcc.h"
#include "sgcc_link.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
static void b8(buf_t *b, uint8_t v) {
    buf_reserve(b, 1);
    if (b->len < b->cap) b->data[b->len++] = v;
}

typedef enum { CPU_Z80 = 0, CPU_Z80_ALT = 1 } tz80_cpu_t;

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

static bool parse_cpu_opts(const sgcc_opts_t *opts, tz80_cpu_t *cpu,
                           sgcc_diag_t *diag) {
    *cpu = CPU_Z80;
    const char *s = (opts && opts->cpu_name) ? opts->cpu_name : NULL;
    if (!s || !*s || eq_ci(s, "z80") || eq_ci(s, "cpm80") ||
        eq_ci(s, "cpm-80"))
        return true;
    if (eq_ci(s, "z180") || eq_ci(s, "hd64180")) {
        sgcc_error(diag, NULL, 0,
                   "Z80: Z180 is not supported yet (future work)");
        return false;
    }
    sgcc_error(diag, NULL, 0,
               "Z80: unknown CPU '%s' (use z80)", s);
    return false;
}

static void tz80_err(sgcc_diag_t *diag, int line, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void tz80_err(sgcc_diag_t *diag, int line, const char *fmt, ...) {
    char msg[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    sgcc_error(diag, NULL, line, "%s", msg);
}

// ---- 作業場所（0x0103 から 32 バイト。CP/M-80 では固定番地）----
// 0..1   SP  : ソフトウェアスタックの先頭（最後に積んだバイトの番地）
// 2..3   FP  : いまの関数のフレームの先頭
// 4..5   PTR : 間接アクセスの一時ポインタ
// 6..9   RES : 式の結果（リトルエンディアン、1/2/4 バイト）
// 10..13 OP  : 二項演算の左辺・比較の左辺
// 14..17 TMP : 演算・コピーの一時（TMP0..1 と TMP2..3 の 2 本のポインタにも使う）
// 18..21 TMP2: 追加の一時
// 22..25 SC  : switch の制御式の保存
// 26..31 SPARE: 予備
#define ZP_USAGE 40
#define ZP_ARGS 32
#define ZP_SP 0
#define ZP_FP 2
#define ZP_PTR 4
#define ZP_RES 6
#define ZP_OP 10
#define ZP_TMP 14
#define ZP_TMP2 18
#define ZP_SC 22
#define ZP_CMP 26
#define Z80_WORK_BASE 0x0103u
#define Z80_ZP_ADDR(z) ((uint16_t)(Z80_WORK_BASE + (z)))

// ---- シンボル・fixup ----
typedef struct {
    char *name;
    uint32_t addr;
    bool defined;
    int chunk;          // スクリプト配置時の断片番号（-1 = 固定番地）
    uint32_t chunk_off;
} sym_t;

typedef enum {
    FIX_ABS16 = 0, // 2 バイトの絶対番地（高いバイトを再配置）
    FIX_ABS_LO = 1, // 1 バイトの即値・下位バイト
    FIX_ABS_HI = 2, // 1 バイトの即値・上位バイト（再配置）
    FIX_BR8 = 3     // 相対分岐の 1 バイト
} fix_kind_t;

typedef struct {
    fix_kind_t kind : 8;
    int8_t line;
    int16_t chunk;          // スクリプト配置時の断片番号（-1 = 固定番地）
    uint32_t off;
    char *sym; // c->names の中
    int32_t addend;
    uint32_t chunk_off;
} fix_t;
#define FIX_BLK 256 // 伸ばすときに写さないよう、塊で足していく

typedef struct {
    char name[48];
    const sgcc_node_t *node; // switch の case/default
} sw_label_t;

typedef struct { // -O1 / -Os の飛び越し
    uint32_t at;   // 命令の場所
    uint32_t to;   // 飛び先
    int label;
    uint8_t kind;  // 0 = 無条件、1 = 条件つき、2 = 表の中の番地、3 = 消した
    uint8_t now;   // いまの長さ
    uint8_t cc;
    bool ret;      // 飛び先が RET
} zo_j_t;
typedef struct {
    const char *name;
    const void *node;
    int label;
} zo_key_t;
typedef struct { // 関数ごと
    char frame[16];   // 置き場の記号
    char label[16];   // 引数をレジスタで受ける入り口
    const char *fast; // 呼ぶときの名前
    int args;         // 引数のバイト数
    int fp, va;       // 置き場の中の、スタックの番地と可変長の引数の番地
    int extra;        // スタックに取る大きさ
} zo_name_t;

typedef struct {
    const sgcc_unit_t *unit;
    sgcc_diag_t *diag;
    const sgcc_opts_t *opts;
    tz80_cpu_t cpu;

    buf_t img;
    sym_t *syms;
    int n_syms, cap_syms;
    fix_t **fix_blk;
    int n_fixes, n_fix_blk;
    sgcc_intern_t names; // fixup の記号の名前

    // リンカースクリプト（-T）のときの断片管理
    bool link_mode;
    bool object_mode; // ELF オブジェクト出力（-c）
    sgcc_link_script_t *link_script;
    sgcc_link_chunk_t *chunks;
    uint32_t *chunk_old;
    int n_chunks, cap_chunks;
    int cur_chunk;

    int label_seq;
    int fn_seq;
    sgcc_obj_t *cur_fn;
    const sgcc_type_t *cur_ret_ty;
    uint32_t cur_va_off;
    char epi_name[48];

    // break/continue の飛び先（switch は break だけ持ち、continue は外側のループ）
    int loop_depth;
    bool frame_switch[64];
    char break_name[64][48];
    char cont_name[64][48];

    sw_label_t *sw;
    int n_sw, cap_sw;

    // ランタイムの関数を出すか
    bool need_mul16, need_mul32, need_div16, need_div32;
    bool need_shl16, need_shr16, need_sar16;
    bool need_shl32, need_shr32, need_sar32;
    bool need_memcpy;
    bool need_call_ind;
    bool need_cmp;
    bool need_putchar, need_puts, need_putint, need_exit, need_abort;
    bool need_strlen, need_strcmp, need_strcpy, need_strncpy;
    bool need_memcpy_func, need_memset, need_memcmp;
    bool need_gfx;
    bool need_bdos; // __sgcc_bdos（libc の CP/M 呼び出し。2026-12-18）
    sgcc_vm_t *vm;

    // ---- -O1 / -Os（sgcc_z80_opt.inc）----
    int opt;
    sgcc_plan_t *plan;  // NULL なら -O0
    zo_name_t *zname;
    uint32_t zneed[2];  // 要る補助ルーチン
    uint32_t *zol;      // 札の番地
    int n_zol, cap_zol;
    zo_j_t *zoj;        // 飛び越し
    int n_zoj, cap_zoj;
    zo_key_t *zok;      // goto・case の札
    int n_zok, cap_zok;
    uint32_t *zk;       // 32 ビットの定数
    int n_zk, cap_zk;
    int zbrk[64], zcont[64];
    const char *zfsym;  // いまの関数の置き場
    int zfp_off, zva_off;
    bool zbare;         // 出口は RET だけ
    uint32_t zdead_at;  // ここまで来ない（無条件に飛んだ直後）
    uint32_t zcall_at;  // CALL の直後
    uint32_t zaz_at;    // A の値で Z フラグが立っている所
    uint32_t zhl_at;    // HL の中身が分かっている所
    uint8_t zhl_k, zhl_size;
    int32_t zhl_v;
    const char *zhl_sym;
} tz80_ctx_t;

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

static int chunk_begin(tz80_ctx_t *c, const char *name, const char *owner,
                       uint32_t align, uint32_t old_start) {
    if (!c->link_mode && !c->object_mode) return -1;
    if (c->n_chunks >= c->cap_chunks) {
        int nc = c->cap_chunks ? c->cap_chunks * 2 : 32;
        sgcc_link_chunk_t *nch = (sgcc_link_chunk_t *)realloc(c->chunks, (size_t)nc * sizeof *nch);
        uint32_t *nold = (uint32_t *)realloc(c->chunk_old, (size_t)nc * sizeof *nold);
        if (!nch || !nold) {
            if (nch) c->chunks = nch;
            if (nold) c->chunk_old = nold;
            tz80_err(c->diag, 0, "Z80: out of memory");
            return -1;
        }
        c->chunks = nch; c->chunk_old = nold; c->cap_chunks = nc;
    }
    int idx = c->n_chunks++;
    memset(&c->chunks[idx], 0, sizeof c->chunks[idx]);
    c->chunks[idx].name = name;
    c->chunks[idx].owner = owner;
    c->chunks[idx].align = align < 1 ? 1 : align;
    c->chunk_old[idx] = old_start;
    c->cur_chunk = idx;
    return idx;
}
static void chunk_end(tz80_ctx_t *c, int idx) {
    if (idx >= 0 && idx < c->n_chunks) {
        c->chunks[idx].size = c->img.len - c->chunk_old[idx];
    }
    if (c->cur_chunk == idx) c->cur_chunk = -1;
}
static const char *obj_section_name(const sgcc_obj_t *g) {
    if (g->section && *g->section) return g->section;
    if (g->name && strncmp(g->name, ".Lstr_", 6) == 0) return ".rodata";
    if (g->has_init) return ".data";
    return ".bss";
}

static void sym_define(tz80_ctx_t *c, const char *name, uint32_t addr) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) {
            if (c->syms[i].defined) {
                tz80_err(c->diag, 0, "Z80: symbol '%s' is already defined", name);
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
            tz80_err(c->diag, 0, "Z80: out of memory");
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

static sym_t *sym_find(tz80_ctx_t *c, const char *name) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) return &c->syms[i];
    }
    return NULL;
}

static fix_t *fix_at(const tz80_ctx_t *c, int i) {
    return &c->fix_blk[i / FIX_BLK][i % FIX_BLK];
}

static void fix_add(tz80_ctx_t *c, fix_kind_t kind, uint32_t off,
                    const char *sym, int32_t addend) {
    if (c->n_fixes >= (c->n_fix_blk * FIX_BLK)) {
        fix_t **const nb = (fix_t **)realloc(c->fix_blk, ((size_t)c->n_fix_blk + 1u) * sizeof(*nb));
        if (nb != NULL) c->fix_blk = nb;
        fix_t *const blk = (nb != NULL) ? (fix_t *)malloc(FIX_BLK * sizeof(fix_t)) : NULL;
        if (blk == NULL) {
            tz80_err(c->diag, 0, "Z80: out of memory");
            return;
        }
        c->fix_blk[c->n_fix_blk++] = blk;
    }
    fix_t *f = fix_at(c, c->n_fixes++);
    f->kind = kind;
    f->off = off;
    f->sym = sgcc_intern(&c->names, sym);
    f->addend = addend;
    f->line = 0;
    f->chunk = (int16_t)c->cur_chunk;
    f->chunk_off = (c->cur_chunk >= 0 && c->cur_chunk < c->n_chunks)
        ? off - c->chunk_old[c->cur_chunk] : off;
}

static void emit_abs16(tz80_ctx_t *c, const char *sym, int32_t addend) {
    uint32_t off = c->img.len;
    b8(&c->img, 0);
    b8(&c->img, 0);
    fix_add(c, FIX_ABS16, off, sym, addend);
}
static void emit_instr16(tz80_ctx_t *c, uint8_t op, const char *sym,
                         int32_t addend) {
    b8(&c->img, op);
    emit_abs16(c, sym, addend);
}
static void emit_zp_addr(tz80_ctx_t *c, uint8_t zp) {
    uint16_t a = Z80_ZP_ADDR(zp);
    b8(&c->img, (uint8_t)(a & 0xFFu));
    b8(&c->img, (uint8_t)(a >> 8));
}

// 6502 系の条件コードを Z80 の JP cc に写す（共通コードからの移植のため）。
static uint8_t z80_jp_cc(uint8_t op) {
    switch (op) {
    case 0x10: return 0xF2; // BPL -> JP P
    case 0x30: return 0xFA; // BMI -> JP M
    case 0x50: return 0xE2; // BVC -> JP PO
    case 0x70: return 0xEA; // BVS -> JP PE
    case 0x90: return 0xD2; // BCC -> JP NC
    case 0xB0: return 0xDA; // BCS -> JP C
    case 0xD0: return 0xC2; // BNE -> JP NZ
    default: return 0xCA;   // BEQ -> JP Z
    }
}
static uint8_t z80_jp_neg(uint8_t op) {
    switch (op) {
    case 0x10: return 0xFA; // !P -> M
    case 0x30: return 0xF2; // !M -> P
    case 0x50: return 0xEA; // !PO -> PE
    case 0x70: return 0xE2; // !PE -> PO
    case 0x90: return 0xDA; // !NC -> C
    case 0xB0: return 0xD2; // !C -> NC
    case 0xD0: return 0xCA; // !NZ -> Z
    default: return 0xC2;   // !Z -> NZ
    }
}

static void emit_br8(tz80_ctx_t *c, uint8_t opcode, const char *sym,
                     int32_t addend) {
    b8(&c->img, z80_jp_cc(opcode));
    emit_abs16(c, sym, addend);
}
static void emit_jcc_far(tz80_ctx_t *c, uint8_t cond_op, const char *sym) {
    emit_br8(c, cond_op, sym, 0);
}
static void emit_jmp(tz80_ctx_t *c, const char *sym) {
    emit_instr16(c, 0xC3u, sym, 0);
}
static void emit_jsr(tz80_ctx_t *c, const char *sym) {
    emit_instr16(c, 0xCDu, sym, 0);
}
static void e_rts(tz80_ctx_t *c) { b8(&c->img, 0xC9u); }

// ---- Z80 の小道具 ----
enum {
    OP_BPL = 0x10, OP_BMI = 0x30, OP_BVC = 0x50, OP_BVS = 0x70,
    OP_BCC = 0x90, OP_BCS = 0xB0, OP_BNE = 0xD0, OP_BEQ = 0xF0
};

static void e_lda_imm(tz80_ctx_t *c, uint8_t v) { b8(&c->img, 0x3Eu); b8(&c->img, v); }
static void e_ldx_imm(tz80_ctx_t *c, uint8_t v) { b8(&c->img, 0x06u); b8(&c->img, v); }
static void e_ldy_imm(tz80_ctx_t *c, uint8_t v) { b8(&c->img, 0x0Eu); b8(&c->img, v); }
static void e_lda_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x3Au);
    emit_zp_addr(c, z);
}
static void e_ldx_zp(tz80_ctx_t *c, uint8_t z) {
    e_lda_zp(c, z);
    b8(&c->img, 0x47u); // LD B,A
}
static void e_sta_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x32u);
    emit_zp_addr(c, z);
}
static void e_ld_hl_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x2Au);
    emit_zp_addr(c, z);
}
static void e_st_hl_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x22u);
    emit_zp_addr(c, z);
}
static void e_ld_de_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0xEDu); b8(&c->img, 0x5Bu);
    emit_zp_addr(c, z);
}
static void e_stz_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u);
    emit_zp_addr(c, z);
    b8(&c->img, 0x36u); b8(&c->img, 0x00u); // LD (HL),0
}
static void e_lda_ind_y(tz80_ctx_t *c, uint8_t z) {
    // A = (zp + C)。C は 6502 の Y の代わり（移植した共通コード用）。
    e_ld_hl_zp(c, z);
    b8(&c->img, 0x54u); // LD D,H
    b8(&c->img, 0x5Du); // LD E,L
    b8(&c->img, 0x69u); // LD L,C
    b8(&c->img, 0x26u); b8(&c->img, 0x00u); // LD H,0
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0x7Eu); // LD A,(HL)
    b8(&c->img, 0xB7u); // OR A（LDA のあとに Z/N を立てる）
}
static void e_sta_ind_y(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0xF5u); // PUSH AF
    e_ld_hl_zp(c, z);
    b8(&c->img, 0x54u); // LD D,H
    b8(&c->img, 0x5Du); // LD E,L
    b8(&c->img, 0x69u); // LD L,C
    b8(&c->img, 0x26u); b8(&c->img, 0x00u); // LD H,0
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0xF1u); // POP AF
    b8(&c->img, 0x77u); // LD (HL),A
}
static void e_inc_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u);
    emit_zp_addr(c, z);
    b8(&c->img, 0x34u); // INC (HL)
}
static void e_dec_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u);
    emit_zp_addr(c, z);
    b8(&c->img, 0x35u); // DEC (HL)
}
static void e_ora_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0xB6u); // OR (HL)
}
static void e_and_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0xA6u); // AND (HL)
}
static void e_eor_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0xAEu); // XOR (HL)
}
static void e_adc_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0x8Eu); // ADC A,(HL)
}
static void e_sbc_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0x9Eu); // SBC A,(HL)
}
static void e_cpx_imm(tz80_ctx_t *c, uint8_t v) {
    b8(&c->img, 0x78u); // LD A,B
    b8(&c->img, 0xFEu); b8(&c->img, v); // CP n
}
static void e_asl_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0xCBu); b8(&c->img, 0x26u); // SLA (HL)
}
static void e_lsr_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0xCBu); b8(&c->img, 0x3Eu); // SRL (HL)
}
static void e_rol_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0xCBu); b8(&c->img, 0x16u); // RL (HL)
}
static void e_ror_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0x21u); emit_zp_addr(c, z);
    b8(&c->img, 0xCBu); b8(&c->img, 0x1Eu); // RR (HL)
}
static void e_pha(tz80_ctx_t *c) { b8(&c->img, 0xF5u); }
static void e_pla(tz80_ctx_t *c) { b8(&c->img, 0xF1u); }
static void e_dex(tz80_ctx_t *c) { b8(&c->img, 0x05u); } // DEC B
static void e_iny(tz80_ctx_t *c) { b8(&c->img, 0x0Cu); } // INC C
static void e_clc(tz80_ctx_t *c) { b8(&c->img, 0xB7u); } // OR A
static void e_test_a(tz80_ctx_t *c) { b8(&c->img, 0xB7u); } // OR A

static char *new_label_name(tz80_ctx_t *c, char buf[48]) {
    snprintf(buf, 48, ".__L%d", c->label_seq++);
    return buf;
}
static void define_label(tz80_ctx_t *c, const char *name) {
    sym_define(c, name, c->img.len);
}

// ---- 型の幅・値の大きさ ----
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
// 式の値のバイト数（集約型は番地として 2 バイト）
static int val_size(const sgcc_type_t *t) {
    if (!t) return 2;
    if (ty_is_agg(t)) return 2;
    if (t->size <= 1) return 1;
    if (t->size <= 2) return 2;
    if (t->size <= 4) return 4;
    return -1;
}
static bool ty_unsigned(const sgcc_type_t *t) {
    if (!t) return false;
    if (t->kind == TY_PTR || t->kind == TY_ARRAY || t->kind == TY_FUNC ||
        t->kind == TY_BOOL)
        return true;
    return t->is_unsigned;
}
static void unsupported_type(tz80_ctx_t *c, const sgcc_type_t *t, int line) {
    if (t && ty_is_fp(t))
        tz80_err(c->diag, line, "Z80: floating point is not supported");
    else if (t && ty_is_i64(t))
        tz80_err(c->diag, line, "Z80: long long is not implemented");
    else
        tz80_err(c->diag, line, "Z80: type size %d is not supported",
                  t ? t->size : 0);
}
static bool check_expr_type(tz80_ctx_t *c, const sgcc_type_t *t, int line) {
    if (!ty_is_agg(t) && val_size(t) < 0) {
        unsupported_type(c, t, line);
        return false;
    }
    return true;
}
static void gen_expr(tz80_ctx_t *c, const sgcc_node_t *n);
static void gen_stmt(tz80_ctx_t *c, const sgcc_node_t *n);
static void gen_addr(tz80_ctx_t *c, const sgcc_node_t *n);


// ---- ソフトウェアスタック（SP）とハードウェアスタックの退避 ----
static void emit_sp_sub(tz80_ctx_t *c, uint16_t n) {
    if (n == 0) return;
    e_ld_hl_zp(c, ZP_SP);
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(n & 0xFF));
    b8(&c->img, (uint8_t)(n >> 8)); // LD DE,n
    b8(&c->img, 0xB7u);             // OR A
    b8(&c->img, 0xEDu); b8(&c->img, 0x52u); // SBC HL,DE
    e_st_hl_zp(c, ZP_SP);
}
static void emit_sp_add(tz80_ctx_t *c, uint16_t n) {
    if (n == 0) return;
    e_ld_hl_zp(c, ZP_SP);
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(n & 0xFF));
    b8(&c->img, (uint8_t)(n >> 8)); // LD DE,n
    b8(&c->img, 0x19u);             // ADD HL,DE
    e_st_hl_zp(c, ZP_SP);
}
static void emit_hw_save_res(tz80_ctx_t *c, int size) {
    for (int i = 0; i < size; i++) {
        e_lda_zp(c, (uint8_t)(ZP_RES + i));
        e_pha(c);
    }
}
static void emit_hw_restore_to(tz80_ctx_t *c, uint8_t zp, int size) {
    for (int i = size - 1; i >= 0; i--) {
        e_pla(c);
        e_sta_zp(c, (uint8_t)(zp + i));
    }
}
static void emit_sp_push_res(tz80_ctx_t *c, int size) {
    emit_sp_sub(c, (uint16_t)size);
    e_ld_hl_zp(c, ZP_SP);
    for (int i = 0; i < size; i++) {
        e_lda_zp(c, (uint8_t)(ZP_RES + i));
        b8(&c->img, 0x77u); // LD (HL),A
        b8(&c->img, 0x23u); // INC HL
    }
}

// FP + off を ZP_RES に（16 ビット加算）
static void emit_fp_addr_to_res(tz80_ctx_t *c, uint16_t off) {
    e_ld_hl_zp(c, ZP_FP);
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(off & 0xFF));
    b8(&c->img, (uint8_t)(off >> 8));
    b8(&c->img, 0x19u); // ADD HL,DE
    e_st_hl_zp(c, ZP_RES);
}
static void emit_sym_addr_to_res(tz80_ctx_t *c, const char *sym, int32_t add) {
    b8(&c->img, 0x21u); // LD HL,sym
    emit_abs16(c, sym, add);
    e_st_hl_zp(c, ZP_RES);
}
static void emit_lda_fp_off(tz80_ctx_t *c, uint16_t off) {
    e_ld_hl_zp(c, ZP_FP);
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(off & 0xFF));
    b8(&c->img, (uint8_t)(off >> 8));
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0x7Eu); // LD A,(HL)
}
static void emit_sta_fp_off(tz80_ctx_t *c, uint16_t off) {
    b8(&c->img, 0xF5u); // PUSH AF
    e_ld_hl_zp(c, ZP_FP);
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(off & 0xFF));
    b8(&c->img, (uint8_t)(off >> 8));
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0xF1u); // POP AF
    b8(&c->img, 0x77u); // LD (HL),A
}
static void emit_copy_fp_bytes(tz80_ctx_t *c, uint16_t dst, uint16_t src,
                               int size) {
    for (int i = 0; i < size; i++) {
        emit_lda_fp_off(c, (uint16_t)(src + i));
        emit_sta_fp_off(c, (uint16_t)(dst + i));
    }
}
// RES の 16 ビット値に即値を足す
static void emit_add_res_imm16(tz80_ctx_t *c, uint16_t v) {
    if (v == 0) return;
    e_ld_hl_zp(c, ZP_RES);
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(v & 0xFF));
    b8(&c->img, (uint8_t)(v >> 8));
    b8(&c->img, 0x19u); // ADD HL,DE
    e_st_hl_zp(c, ZP_RES);
}

// RES の値をポインタ（ZP_PTR）が指す先から読む／へ書く
static void emit_ptr_copy_res_to(tz80_ctx_t *c, uint8_t ptrslot) {
    e_ld_hl_zp(c, ZP_RES);
    e_st_hl_zp(c, ptrslot);
}
static void emit_load_from_ptr_res(tz80_ctx_t *c, const sgcc_type_t *ty,
                                   int line) {
    if (ty_is_agg(ty)) return;
    int sz = val_size(ty);
    if (sz < 1) {
        unsupported_type(c, ty, line);
        return;
    }
    e_ld_de_zp(c, ZP_RES);
    b8(&c->img, 0x21u); emit_zp_addr(c, ZP_RES); // LD HL,RES
    for (int i = 0; i < sz; i++) {
        b8(&c->img, 0x1Au); // LD A,(DE)
        b8(&c->img, 0x77u); // LD (HL),A
        b8(&c->img, 0x13u); // INC DE
        b8(&c->img, 0x23u); // INC HL
    }
}
static void emit_store_to_ptr(tz80_ctx_t *c, const sgcc_type_t *ty, int line) {
    int sz = val_size(ty);
    if (sz < 1) {
        unsupported_type(c, ty, line);
        return;
    }
    e_ld_hl_zp(c, ZP_PTR);
    for (int i = 0; i < sz; i++) {
        e_lda_zp(c, (uint8_t)(ZP_RES + i));
        b8(&c->img, 0x77u); // LD (HL),A
        b8(&c->img, 0x23u); // INC HL
    }
}

// RES の size バイトを 0 にする／即値にする
static void emit_set_res_zero(tz80_ctx_t *c, int size) {
    b8(&c->img, 0x21u); emit_zp_addr(c, ZP_RES); // LD HL,RES
    for (int i = 0; i < size; i++) {
        b8(&c->img, 0x36u); b8(&c->img, 0x00u); // LD (HL),0
        b8(&c->img, 0x23u); // INC HL
    }
}
static void emit_set_res_imm(tz80_ctx_t *c, uint32_t v, int size) {
    for (int i = 0; i < size; i++) {
        uint8_t b = (uint8_t)((v >> (8 * i)) & 0xFFu);
        e_lda_imm(c, b);
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
}
static void emit_set_res_bool(tz80_ctx_t *c, bool v) {
    emit_set_res_zero(c, 2);
    if (v) {
        e_lda_imm(c, 1);
        e_sta_zp(c, ZP_RES);
    }
}
// size バイトの RES が 0 なら Z=1（A=0）にする。CV フラグは変えない
static void emit_test_zero(tz80_ctx_t *c, int size) {
    if (size <= 1) {
        e_lda_zp(c, ZP_RES);
        e_test_a(c);
        return;
    }
    b8(&c->img, 0x21u); emit_zp_addr(c, ZP_RES); // LD HL,RES
    b8(&c->img, 0x7Eu); // LD A,(HL)
    for (int i = 1; i < size; i++) {
        b8(&c->img, 0x23u); // INC HL
        b8(&c->img, 0xB6u); // OR (HL)
    }
}
// 直前のフラグで条件が成り立つなら RES の size バイトを 0/1 に
static void emit_bool_from_flags(tz80_ctx_t *c, uint8_t cond, int size) {
    char l_end[48];
    new_label_name(c, l_end);
    b8(&c->img, 0x21u); emit_zp_addr(c, ZP_RES); // LD HL,RES
    for (int i = 0; i < size; i++) {
        b8(&c->img, 0x36u); b8(&c->img, 0x00u); // LD (HL),0
        b8(&c->img, 0x23u); // INC HL
    }
    b8(&c->img, z80_jp_neg(cond));
    emit_abs16(c, l_end, 0);
    e_lda_imm(c, 1);
    e_sta_zp(c, ZP_RES);
    define_label(c, l_end);
}

// 符号拡張（RES の fs バイトを ts バイトへ）
static void emit_extend_res(tz80_ctx_t *c, int fs, int ts, bool is_unsigned) {
    uint8_t sbit = (uint8_t)(ZP_RES + fs - 1);
    if (is_unsigned) {
        for (int i = fs; i < ts; i++) e_stz_zp(c, (uint8_t)(ZP_RES + i));
        return;
    }
    // 符号ビットを 0x00/0xFF に
    e_lda_zp(c, sbit);
    b8(&c->img, 0x07u); // RLCA（bit7 -> C）
    b8(&c->img, 0x9Fu); // SBC A,A
    for (int i = fs; i < ts; i++) e_sta_zp(c, (uint8_t)(ZP_RES + i));
}

static void emit_convert(tz80_ctx_t *c, const sgcc_type_t *from,
                         const sgcc_type_t *to, int line) {
    (void)c; (void)line;
    if (!from || !to) return;
    if (ty_is_agg(from) || ty_is_agg(to)) return;
    int fs = val_size(from), ts = val_size(to);
    if (fs < 1 || ts < 1) {
        unsupported_type(c, fs < 1 ? from : to, line);
        return;
    }
    if (to->kind == TY_BOOL) {
        emit_test_zero(c, fs);
        emit_bool_from_flags(c, OP_BNE, 1);
        return;
    }
    if (ts <= fs) return; // 切り詰めは下位バイトをそのまま使う
    emit_extend_res(c, fs, ts, ty_unsigned(from));
}

// ---- 比較・二項演算 ----
static const sgcc_type_t k_ty_int16 =
    { .kind = TY_INT, .size = 2, .align = 2 };
static const sgcc_type_t k_ty_int16_u =
    { .kind = TY_INT, .size = 2, .align = 2, .is_unsigned = true };
static const sgcc_type_t k_ty_long32 =
    { .kind = TY_LONG, .size = 4, .align = 2 };
static const sgcc_type_t k_ty_long32_u =
    { .kind = TY_LONG, .size = 4, .align = 2, .is_unsigned = true };

static const sgcc_type_t *common_op_type(const sgcc_type_t *a,
                                         const sgcc_type_t *b, bool *is_u) {
    bool ua = ty_unsigned(a), ub = ty_unsigned(b);
    int sa = val_size(a), sb = val_size(b);
    if (sa < 2) { sa = 2; ua = false; }
    if (sb < 2) { sb = 2; ub = false; }
    if (sa >= 4 || sb >= 4) {
        bool u = (sa > sb) ? ua : (sb > sa) ? ub : (ua || ub);
        *is_u = u;
        return u ? &k_ty_long32_u : &k_ty_long32;
    }
    bool u = ua || ub;
    *is_u = u;
    return u ? &k_ty_int16_u : &k_ty_int16;
}

// OP(左辺) と RES(右辺) を ow バイトの符号（is_u）で比べ、RES に 0/1（2 バイト）を作る
static void emit_compare_result(tz80_ctx_t *c, sgcc_node_kind_t kind,
                                int ow, bool is_u) {
    int k = (kind == ND_EQ) ? 0 : (kind == ND_NE) ? 1 :
            (kind == ND_LT) ? 2 : 3;
    c->need_cmp = true;
    b8(&c->img, 0x21u); emit_zp_addr(c, ZP_OP);  // LD HL,OP
    b8(&c->img, 0x11u); emit_zp_addr(c, ZP_RES); // LD DE,RES
    b8(&c->img, 0x06u); b8(&c->img, (uint8_t)ow); // LD B,ow
    b8(&c->img, 0x0Eu); b8(&c->img, (uint8_t)k);  // LD C,kind
    b8(&c->img, 0x3Eu); b8(&c->img, is_u ? 0u : 1u); // LD A,signed
    emit_jsr(c, "__z80_cmp");
}

static void emit_shift_bytes(tz80_ctx_t *c, int w, int kind, bool is_u,
                             int count) {
    // kind: 0=SHL, 1=SHR, 2=SAR
    for (int i = 0; i < count; i++) {
        if (kind == 0) {
            e_asl_zp(c, ZP_RES);
            for (int j = 1; j < w; j++) e_rol_zp(c, (uint8_t)(ZP_RES + j));
        } else if (kind == 1) {
            e_lsr_zp(c, (uint8_t)(ZP_RES + w - 1));
            for (int j = w - 2; j >= 0; j--) e_ror_zp(c, (uint8_t)(ZP_RES + j));
        } else {
            // 算術右シフト: いちばん上の符号ビットを C へ移してから ROR
            e_lda_zp(c, (uint8_t)(ZP_RES + w - 1));
            b8(&c->img, 0x07); // RLCA（bit7 -> C）
            e_ror_zp(c, (uint8_t)(ZP_RES + w - 1));
            for (int j = w - 2; j >= 0; j--) e_ror_zp(c, (uint8_t)(ZP_RES + j));
        }
    }
    (void)is_u;
}

static void emit_shift_operation(tz80_ctx_t *c, const sgcc_node_t *n) {
    const sgcc_type_t *lty = n->lhs->ty;
    const sgcc_type_t *rty = n->rhs->ty;
    if (ty_is_fp(lty) || ty_is_fp(rty) || ty_is_fp(n->ty)) {
        tz80_err(c->diag, n->line, "Z80: floating point is not supported");
        return;
    }
    if (ty_is_i64(lty) || ty_is_i64(rty) || ty_is_i64(n->ty)) {
        tz80_err(c->diag, n->line, "Z80: long long is not implemented");
        return;
    }
    int w = val_size(n->ty);
    if (w != 2 && w != 4) {
        unsupported_type(c, n->ty, n->line);
        return;
    }
    bool is_u = ty_unsigned(n->ty);
    int kind = (n->kind == ND_SHL) ? 0 : (is_u ? 1 : 2);
    gen_expr(c, n->lhs);
    emit_convert(c, lty, n->ty, n->line);
    emit_hw_save_res(c, w);
    gen_expr(c, n->rhs);
    emit_convert(c, rty, &k_ty_int16, n->line);
    // 回数（下位 8 ビット）を OP0 へ
    e_lda_zp(c, ZP_RES);
    e_sta_zp(c, ZP_OP);
    emit_hw_restore_to(c, ZP_RES, w);
    if (n->rhs->kind == ND_NUM) {
        int cnt = (int)(n->rhs->ival & 0xFF);
        if (cnt <= 8) {
            emit_shift_bytes(c, w, kind, is_u, cnt);
            return;
        }
        // 大きい定数はランタイムのループに任せる（回数は OP0 に入っている）
    }
    const char *hn = (w == 2)
        ? (kind == 0 ? "__tz80_shl16" : kind == 1 ? "__tz80_lsr16" : "__tz80_asr16")
        : (kind == 0 ? "__tz80_shl32" : kind == 1 ? "__tz80_lsr32" : "__tz80_asr32");
    if (w == 2) {
        if (kind == 0) c->need_shl16 = true;
        else if (kind == 1) c->need_shr16 = true;
        else c->need_sar16 = true;
    } else {
        if (kind == 0) c->need_shl32 = true;
        else if (kind == 1) c->need_shr32 = true;
        else c->need_sar32 = true;
    }
    emit_jsr(c, hn);
}

static const sgcc_type_t *call_func_type(const sgcc_node_t *n) {
    const sgcc_type_t *t = NULL;
    if (n->var && n->var->ty) t = n->var->ty;
    else if (n->lhs && n->lhs->ty) t = n->lhs->ty;
    if (t && t->kind == TY_PTR) t = t->base;
    return (t && t->kind == TY_FUNC) ? t : NULL;
}

static bool user_defines_func(const tz80_ctx_t *c, const char *name) {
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
static void mark_builtin(tz80_ctx_t *c, const char *name) {
    if (strcmp(name, "putchar") == 0) c->need_putchar = true;
    else if (strcmp(name, "puts") == 0) c->need_puts = true;
    else if (strcmp(name, "putint") == 0) c->need_putint = true;
    else if (strcmp(name, "exit") == 0 || strcmp(name, "_exit") == 0) c->need_exit = true;
    else if (strcmp(name, "abort") == 0) c->need_abort = true;
    else if (strcmp(name, "strlen") == 0) c->need_strlen = true;
    else if (strcmp(name, "strcmp") == 0) c->need_strcmp = true;
    else if (strcmp(name, "strcpy") == 0) c->need_strcpy = true;
    else if (strcmp(name, "strncpy") == 0) c->need_strncpy = true;
    else if (strcmp(name, "memcpy") == 0) c->need_memcpy_func = true;
    else if (strcmp(name, "memset") == 0) c->need_memset = true;
    else if (strcmp(name, "memcmp") == 0) c->need_memcmp = true;
    else if (is_gfx_name(name)) c->need_gfx = true;
    else if (strcmp(name, "__sgcc_bdos") == 0) c->need_bdos = true;
}
static bool is_builtin_name(const char *name) {
    return strcmp(name, "putchar") == 0 || strcmp(name, "puts") == 0 ||
           strcmp(name, "putint") == 0 || strcmp(name, "exit") == 0 ||
           strcmp(name, "_exit") == 0 || strcmp(name, "abort") == 0 ||
           strcmp(name, "strlen") == 0 || strcmp(name, "strcmp") == 0 ||
           strcmp(name, "strcpy") == 0 || strcmp(name, "strncpy") == 0 ||
           strcmp(name, "memcpy") == 0 || strcmp(name, "memset") == 0 ||
           strcmp(name, "memcmp") == 0 || is_gfx_name(name) ||
           strcmp(name, "__sgcc_bdos") == 0;
}

static void gen_call(tz80_ctx_t *c, const sgcc_node_t *n) {
    bool indirect = (n->func_name == NULL);
    if (!indirect && strcmp(n->func_name, "__sgcc_va_start") == 0) {
        emit_fp_addr_to_res(c, (uint16_t)c->cur_va_off);
        return;
    }
    /* 64 ビット整数の補助関数は固定の ZP_ARGS で引数を渡す（呼び出しの大きさを抑える） */
    if (!indirect && n->func_name && strncmp(n->func_name, "__sgcc_ll_", 10) == 0 &&
        !c->object_mode && (c->plan == NULL) && !(c->vm && c->vm->ndescs > 0)) {
        /* 引数を先に全部評価してハードウェアスタックへ退避する。途中の引数の評価が
         * 別の __sgcc_ll_* 呼び出しを含んでも ZP_ARGS を壊さないようにする。 */
        int total = 0;
        for (const sgcc_node_t *a = n->args; a; a = a->next) {
            gen_expr(c, (sgcc_node_t *)a);
            int sz = val_size(a->ty);
            if (sz < 1) sz = 2;
            for (int k = 0; k < sz; k++) {
                e_lda_zp(c, (uint8_t)(ZP_RES + k));
                e_pha(c);
            }
            total += sz;
        }
        int pos = total;
        while (pos > 0) {
            pos--;
            e_pla(c);
            e_sta_zp(c, (uint8_t)(ZP_ARGS + pos));
        }
        emit_jsr(c, n->func_name);
        return;
    }
    const sgcc_type_t *fty = call_func_type(n);
    const sgcc_node_t *argv[16];
    const sgcc_type_t *aty[16];
    int argc = 0;
    for (const sgcc_node_t *a = n->args; a; a = a->next) {
        if (argc >= 16) {
            tz80_err(c->diag, n->line, "Z80: too many arguments");
            return;
        }
        argv[argc++] = a;
    }
    for (int i = 0; i < argc; i++) {
        const sgcc_type_t *t = argv[i]->ty;
        if (fty && fty->has_proto && i < fty->n_params && fty->param_tys && fty->param_tys[i]) {
            t = fty->param_tys[i];
        } else if (t && t->kind == TY_ARRAY) {
            t = &k_ty_int16;
        } else if (t && t->size < 2 && !ty_is_agg(t)) {
            t = &k_ty_int16;
        }
        if (!t) t = &k_ty_int16;
        if (!ty_is_mem(t) && val_size(t) < 1) {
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
        emit_hw_save_res(c, 2);
    }
    uint32_t total = 0;
    for (int i = argc - 1; i >= 0; i--) {
        int asz = ty_is_mem(aty[i]) ? 2 : val_size(aty[i]);
        gen_expr(c, argv[i]);
        if (!ty_is_mem(aty[i]))
            emit_convert(c, argv[i]->ty, aty[i], argv[i]->line);
        emit_sp_push_res(c, asz);
        total += (uint32_t)asz;
    }
    if (ret_mem) {
        if (!n->ret_var) {
            tz80_err(c->diag, n->line, "Z80: missing hidden return storage");
            return;
        }
        emit_fp_addr_to_res(c, (uint16_t)n->ret_var->offset);
        emit_sp_push_res(c, 2);
        total += 2;
    }
    if (indirect) {
        emit_hw_restore_to(c, ZP_RES, 2);
        c->need_call_ind = true;
        emit_jsr(c, "__tz80_call_indirect");
    } else if (n->func_name) {
        if (!user_defines_func(c, n->func_name) && is_builtin_name(n->func_name))
            mark_builtin(c, n->func_name);
        emit_jsr(c, n->func_name);
    }
    if (total) emit_sp_add(c, (uint16_t)total);
    if (ret_mem) {
        if (n->ret_var) emit_fp_addr_to_res(c, (uint16_t)n->ret_var->offset);
        return;
    }
}

// ---- 左辺の番地（16 ビットを ZP_RES に）----
static void gen_addr(tz80_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (n->kind == ND_VAR && n->var) {
        if (n->var->is_local) {
            emit_fp_addr_to_res(c, (uint16_t)n->var->offset);
        } else {
            emit_sym_addr_to_res(c, n->var->name, 0);
        }
        return;
    }
    if (n->kind == ND_DEREF) {
        gen_expr(c, n->lhs);
        return;
    }
    if (n->kind == ND_MEMBER && n->member) {
        gen_addr(c, n->lhs);
        if (n->member->offset > 0)
            emit_add_res_imm16(c, (uint16_t)n->member->offset);
        return;
    }
    if (n->kind == ND_CPART) {
        gen_expr(c, n->lhs);
        if (n->ival != 0) {
            int sz = (n->lhs && n->lhs->ty && n->lhs->ty->base) ? n->lhs->ty->base->size : 8;
            emit_add_res_imm16(c, (uint16_t)sz);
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
    tz80_err(c->diag, n->line, "Z80: not an lvalue");
}

static void gen_expr(tz80_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (!check_expr_type(c, n->ty, n->line)) return;
    switch (n->kind) {
    case ND_NUM: {
        int sz = val_size(n->ty);
        if (sz < 1) { unsupported_type(c, n->ty, n->line); return; }
        emit_set_res_imm(c, (uint32_t)n->ival, sz);
        return;
    }
    case ND_VAR:
    case ND_DEREF:
    case ND_MEMBER:
    case ND_CPART:
        gen_addr(c, n);
        if (!ty_is_agg(n->ty)) emit_load_from_ptr_res(c, n->ty, n->line);
        return;
    case ND_STR:
        gen_addr(c, n);
        return;
    case ND_ADDR:
        gen_addr(c, n->lhs);
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
        return;
    case ND_CAST:
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty, n->line);
        return;
    case ND_NEG: {
        if (n->ty && ty_is_mem(n->ty)) {
            tz80_err(c->diag, n->line, "Z80: unlowered memory-type negation");
            return;
        }
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty, n->line);
        int w = val_size(n->ty);
        if (w < 1) { unsupported_type(c, n->ty, n->line); return; }
        e_clc(c);
        for (int i = 0; i < w; i++) {
            e_lda_imm(c, 0);
            e_sbc_zp(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        return;
    }
    case ND_BITNOT: {
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty, n->line);
        int w = val_size(n->ty);
        if (w < 1) { unsupported_type(c, n->ty, n->line); return; }
        for (int i = 0; i < w; i++) {
            e_lda_zp(c, (uint8_t)(ZP_RES + i));
            b8(&c->img, 0x2Fu); // CPL
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        return;
    }
    case ND_LOGNOT: {
        gen_expr(c, n->lhs);
        if (ty_is_agg(n->lhs->ty)) {
            // 大きくはないが、番地が 0 かどうか
        }
        int fs = val_size(n->lhs->ty);
        if (fs < 1) { unsupported_type(c, n->lhs->ty, n->line); return; }
        emit_test_zero(c, fs);
        int rs = val_size(n->ty);
        emit_bool_from_flags(c, OP_BEQ, rs == 4 ? 2 : rs);
        if (rs == 4) {
            // 4 バイトの結果なら上位も 0 に
            e_stz_zp(c, ZP_RES + 2);
            e_stz_zp(c, ZP_RES + 3);
        }
        return;
    }
    case ND_COMMA:
        gen_expr(c, n->lhs);
        gen_expr(c, n->rhs);
        return;
    case ND_COND: {
        char l_else[48], l_end[48];
        new_label_name(c, l_else);
        new_label_name(c, l_end);
        gen_expr(c, n->cond);
        int cs = val_size(n->cond->ty);
        if (cs < 1) cs = 2;
        emit_test_zero(c, cs);
        emit_jcc_far(c, OP_BEQ, l_else);
        gen_expr(c, n->then_br);
        emit_convert(c, n->then_br->ty, n->ty, n->line);
        emit_jmp(c, l_end);
        define_label(c, l_else);
        gen_expr(c, n->else_br);
        emit_convert(c, n->else_br->ty, n->ty, n->line);
        define_label(c, l_end);
        return;
    }
    case ND_LOGAND:
    case ND_LOGOR: {
        bool is_and = (n->kind == ND_LOGAND);
        char l_second[48], l_true[48], l_false[48], l_end[48];
        new_label_name(c, l_second); // true/continue label for OR, false for AND
        new_label_name(c, l_true);
        new_label_name(c, l_false);
        new_label_name(c, l_end);
        gen_expr(c, n->lhs);
        int ls = val_size(n->lhs->ty);
        if (ls < 1) ls = 2;
        emit_test_zero(c, ls);
        if (is_and) emit_jcc_far(c, OP_BEQ, l_false);
        else emit_jcc_far(c, OP_BNE, l_true);
        (void)l_second;
        gen_expr(c, n->rhs);
        int rs = val_size(n->rhs->ty);
        if (rs < 1) rs = 2;
        emit_test_zero(c, rs);
        if (is_and) emit_jcc_far(c, OP_BEQ, l_false);
        else emit_jcc_far(c, OP_BNE, l_true);
        if (is_and) {
            emit_set_res_bool(c, true);
            emit_jmp(c, l_end);
            define_label(c, l_false);
            emit_set_res_bool(c, false);
            define_label(c, l_end);
        } else {
            emit_set_res_bool(c, false);
            emit_jmp(c, l_end);
            define_label(c, l_true);
            emit_set_res_bool(c, true);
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
            emit_hw_save_res(c, 2); // 右辺の番地
            gen_addr(c, n->lhs);
            emit_ptr_copy_res_to(c, ZP_PTR); // 左辺の番地
            emit_hw_restore_to(c, ZP_RES, 2); // 右辺の番地
            if (sz > 0) {
                // OP[0..1] にバイト数
                e_lda_imm(c, (uint8_t)(sz & 0xFF));
                e_sta_zp(c, ZP_OP);
                e_lda_imm(c, (uint8_t)((sz >> 8) & 0xFF));
                e_sta_zp(c, ZP_OP + 1);
                c->need_memcpy = true;
                emit_jsr(c, "__tz80_memcpy");
                // 結果は左辺の番地（ZP_PTR は元のまま）
                e_lda_zp(c, ZP_PTR);
                e_sta_zp(c, ZP_RES);
                e_lda_zp(c, ZP_PTR + 1);
                e_sta_zp(c, ZP_RES + 1);
            }
            return;
        }
        int sz = val_size(n->lhs->ty);
        if (sz < 1) { unsupported_type(c, n->lhs->ty, n->line); return; }
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, n->lhs->ty, n->line);
        emit_hw_save_res(c, sz);
        gen_addr(c, n->lhs);
        emit_ptr_copy_res_to(c, ZP_PTR);
        emit_hw_restore_to(c, ZP_RES, sz);
        emit_store_to_ptr(c, n->lhs->ty, n->line);
        return;
    }
    case ND_CALL:
        gen_call(c, n);
        return;
    default:
        break;
    }

    // 二項演算・比較
    bool cmp = (n->kind == ND_EQ || n->kind == ND_NE ||
                n->kind == ND_LT || n->kind == ND_LE);
    if (n->kind == ND_SHL || n->kind == ND_SHR) {
        emit_shift_operation(c, n);
        return;
    }
    if (cmp) {
        bool is_u = false;
        const sgcc_type_t *ct = common_op_type(n->lhs->ty, n->rhs->ty, &is_u);
        int ow = val_size(ct);
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, ct, n->line);
        emit_hw_save_res(c, ow);
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, ct, n->line);
        emit_hw_restore_to(c, ZP_OP, ow);
        emit_compare_result(c, n->kind, ow, is_u);
        return;
    }
    // 算術・ビット演算
    const sgcc_type_t *opty = n->ty;
    if (!opty || ty_is_mem(opty)) {
        unsupported_type(c, opty, n->line);
        return;
    }
    int w = val_size(opty);
    if (w != 1 && w != 2 && w != 4) {
        unsupported_type(c, opty, n->line);
        return;
    }
    if (w == 1) {
        // 普通は int に昇格するが、念のため 2 バイトで処理
        w = 2;
        opty = &k_ty_int16;
    }
    gen_expr(c, n->lhs);
    emit_convert(c, n->lhs->ty, opty, n->line);
    emit_hw_save_res(c, w);
    gen_expr(c, n->rhs);
    emit_convert(c, n->rhs->ty, opty, n->line);
    emit_hw_restore_to(c, ZP_OP, w);
    switch (n->kind) {
    case ND_ADD:
        e_clc(c);
        for (int i = 0; i < w; i++) {
            e_lda_zp(c, (uint8_t)(ZP_RES + i));
            e_adc_zp(c, (uint8_t)(ZP_OP + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        break;
    case ND_SUB:
        e_clc(c);
        for (int i = 0; i < w; i++) {
            e_lda_zp(c, (uint8_t)(ZP_OP + i));
            e_sbc_zp(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        break;
    case ND_BITAND:
        for (int i = 0; i < w; i++) {
            e_lda_zp(c, (uint8_t)(ZP_OP + i));
            e_and_zp(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        break;
    case ND_BITOR:
        for (int i = 0; i < w; i++) {
            e_lda_zp(c, (uint8_t)(ZP_OP + i));
            e_ora_zp(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        break;
    case ND_BITXOR:
        for (int i = 0; i < w; i++) {
            e_lda_zp(c, (uint8_t)(ZP_OP + i));
            e_eor_zp(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_RES + i));
        }
        break;
    case ND_MUL:
        if (w == 2) { c->need_mul16 = true; emit_jsr(c, "__tz80_mul16"); }
        else { c->need_mul32 = true; emit_jsr(c, "__tz80_mul32"); }
        break;
    case ND_DIV:
    case ND_MOD: {
        bool is_u = ty_unsigned(opty);
        const char *hn;
        if (w == 2) {
            if (is_u) { c->need_div16 = true; hn = "__tz80_udiv16"; }
            else { c->need_div16 = true; hn = "__tz80_sdiv16"; }
        } else {
            if (is_u) { c->need_div32 = true; hn = "__tz80_udiv32"; }
            else { c->need_div32 = true; hn = "__tz80_sdiv32"; }
        }
        emit_jsr(c, hn);
        if (n->kind == ND_MOD) {
            for (int i = 0; i < w; i++) {
                e_lda_zp(c, (uint8_t)(ZP_TMP + i));
                e_sta_zp(c, (uint8_t)(ZP_RES + i));
            }
        }
        break;
    }
    default:
        tz80_err(c->diag, n->line, "Z80: unsupported expression node %d",
                  (int)n->kind);
        break;
    }
}

// ---- ランタイムの補助ルーチン（Z80 の基本命令）----
static void emit_negate_zp(tz80_ctx_t *c, uint8_t zp, int w) {
    e_clc(c);
    for (int i = 0; i < w; i++) {
        e_lda_imm(c, 0);
        e_sbc_zp(c, (uint8_t)(zp + i));
        e_sta_zp(c, (uint8_t)(zp + i));
    }
}

static void emit_helper_mul(tz80_ctx_t *c, int w) {
    const char *name = (w == 2) ? "__tz80_mul16" : "__tz80_mul32";
    sym_define(c, name, c->img.len);
    // OP = 乗数、RES = 被乗数、TMP に下位 w バイトの積
    for (int i = 0; i < w; i++) e_stz_zp(c, (uint8_t)(ZP_TMP + i));
    e_ldx_imm(c, (uint8_t)(8 * w));
    char loop[48], skip[48];
    new_label_name(c, loop);
    new_label_name(c, skip);
    define_label(c, loop);
    // OP を右へ 1（キャリーに最下位ビット）
    e_lsr_zp(c, (uint8_t)(ZP_OP + w - 1));
    for (int i = w - 2; i >= 0; i--) e_ror_zp(c, (uint8_t)(ZP_OP + i));
    emit_br8(c, OP_BCC, skip, 0);
    e_clc(c);
    for (int i = 0; i < w; i++) {
        e_lda_zp(c, (uint8_t)(ZP_TMP + i));
        e_adc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_TMP + i));
    }
    define_label(c, skip);
    // 被乗数を左へ 1
    e_asl_zp(c, ZP_RES);
    for (int i = 1; i < w; i++) e_rol_zp(c, (uint8_t)(ZP_RES + i));
    e_dex(c);
    emit_br8(c, OP_BNE, loop, 0);
    for (int i = 0; i < w; i++) {
        e_lda_zp(c, (uint8_t)(ZP_TMP + i));
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    e_rts(c);
}

static void emit_helper_udiv(tz80_ctx_t *c, int w) {
    const char *name = (w == 2) ? "__tz80_udiv16" : "__tz80_udiv32";
    sym_define(c, name, c->img.len);
    // OP = 被除数（のち商）、RES = 除数、TMP = 余り
    for (int i = 0; i < w; i++) e_stz_zp(c, (uint8_t)(ZP_TMP + i));
    e_ldx_imm(c, (uint8_t)(8 * w));
    char loop[48], restore[48], next[48];
    new_label_name(c, loop);
    new_label_name(c, restore);
    new_label_name(c, next);
    define_label(c, loop);
    // 被除数を左へ 1（最上位ビットがキャリーへ）
    e_asl_zp(c, ZP_OP);
    for (int i = 1; i < w; i++) e_rol_zp(c, (uint8_t)(ZP_OP + i));
    // 余りを左へ 1（キャリーを最下位へ）
    for (int i = 0; i < w; i++) e_rol_zp(c, (uint8_t)(ZP_TMP + i));
    // 余り - 除数
    e_clc(c);
    for (int i = 0; i < w; i++) {
        e_lda_zp(c, (uint8_t)(ZP_TMP + i));
        e_sbc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_TMP + i));
    }
    emit_br8(c, OP_BCS, restore, 0); // Z80 の C=1 は借り
    // 引けた: 商のビット 0 を立てる
    e_lda_zp(c, ZP_OP);
    b8(&c->img, 0xF6u); b8(&c->img, 0x01u); // OR 1
    e_sta_zp(c, ZP_OP);
    emit_jmp(c, next);
    define_label(c, restore);
    e_clc(c);
    for (int i = 0; i < w; i++) {
        e_lda_zp(c, (uint8_t)(ZP_TMP + i));
        e_adc_zp(c, (uint8_t)(ZP_RES + i));
        e_sta_zp(c, (uint8_t)(ZP_TMP + i));
    }
    define_label(c, next);
    e_dex(c);
    emit_br8(c, OP_BNE, loop, 0);
    for (int i = 0; i < w; i++) {
        e_lda_zp(c, (uint8_t)(ZP_OP + i));
        e_sta_zp(c, (uint8_t)(ZP_RES + i));
    }
    e_rts(c);
}

static void emit_helper_sdiv(tz80_ctx_t *c, int w) {
    const char *name = (w == 2) ? "__tz80_sdiv16" : "__tz80_sdiv32";
    const char *uname = (w == 2) ? "__tz80_udiv16" : "__tz80_udiv32";
    sym_define(c, name, c->img.len);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_TMP2 + 0));
    e_sta_zp(c, (uint8_t)(ZP_TMP2 + 1));
    char l1[48], l2[48], l3[48], l4[48];
    new_label_name(c, l1);
    new_label_name(c, l2);
    new_label_name(c, l3);
    new_label_name(c, l4);
    // 被除数の符号
    e_lda_zp(c, (uint8_t)(ZP_OP + w - 1));
    e_test_a(c);
    emit_br8(c, OP_BPL, l1, 0);
    e_lda_imm(c, 1);
    e_sta_zp(c, (uint8_t)(ZP_TMP2 + 0));
    emit_negate_zp(c, ZP_OP, w);
    define_label(c, l1);
    // 除数の符号
    e_lda_zp(c, (uint8_t)(ZP_RES + w - 1));
    e_test_a(c);
    emit_br8(c, OP_BPL, l2, 0);
    e_lda_imm(c, 1);
    e_sta_zp(c, (uint8_t)(ZP_TMP2 + 1));
    emit_negate_zp(c, ZP_RES, w);
    define_label(c, l2);
    emit_jsr(c, uname);
    // 商の符号
    e_lda_zp(c, (uint8_t)(ZP_TMP2 + 0));
    e_eor_zp(c, (uint8_t)(ZP_TMP2 + 1));
    emit_br8(c, OP_BEQ, l3, 0);
    emit_negate_zp(c, ZP_RES, w);
    define_label(c, l3);
    // 余りの符号は被除数と同じ
    e_lda_zp(c, (uint8_t)(ZP_TMP2 + 0));
    e_test_a(c);
    emit_br8(c, OP_BEQ, l4, 0);
    emit_negate_zp(c, ZP_TMP, w);
    define_label(c, l4);
    e_rts(c);
}

static void emit_helper_shift(tz80_ctx_t *c, int w, int kind) {
    // kind: 0=SHL, 1=LSR, 2=ASR
    const char *name;
    if (w == 2)
        name = (kind == 0) ? "__tz80_shl16" : (kind == 1) ? "__tz80_lsr16" : "__tz80_asr16";
    else
        name = (kind == 0) ? "__tz80_shl32" : (kind == 1) ? "__tz80_lsr32" : "__tz80_asr32";
    sym_define(c, name, c->img.len);
    char loop[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    e_ldx_zp(c, ZP_OP); // 回数（下位バイト）
    e_cpx_imm(c, 0);
    emit_br8(c, OP_BEQ, done, 0);
    define_label(c, loop);
    if (kind == 0) {
        e_asl_zp(c, ZP_RES);
        for (int j = 1; j < w; j++) e_rol_zp(c, (uint8_t)(ZP_RES + j));
    } else if (kind == 1) {
        e_lsr_zp(c, (uint8_t)(ZP_RES + w - 1));
        for (int j = w - 2; j >= 0; j--) e_ror_zp(c, (uint8_t)(ZP_RES + j));
    } else {
        e_lda_zp(c, (uint8_t)(ZP_RES + w - 1));
        b8(&c->img, 0x07u); // RLCA（符号ビットを C へ）
        e_ror_zp(c, (uint8_t)(ZP_RES + w - 1));
        for (int j = w - 2; j >= 0; j--) e_ror_zp(c, (uint8_t)(ZP_RES + j));
    }
    e_dex(c);
    emit_br8(c, OP_BNE, loop, 0);
    define_label(c, done);
    e_rts(c);
}

static void emit_helper_memcpy(tz80_ctx_t *c) {
    sym_define(c, "__tz80_memcpy", c->img.len);
    // 入力: RES = コピー元、PTR = コピー先、OP = バイト数（16 ビット）
    // TMP0..1 = 元のカーソル、TMP2..3 = 先のカーソル
    e_lda_zp(c, ZP_RES);
    e_sta_zp(c, ZP_TMP);
    e_lda_zp(c, ZP_RES + 1);
    e_sta_zp(c, ZP_TMP + 1);
    e_lda_zp(c, ZP_PTR);
    e_sta_zp(c, (uint8_t)(ZP_TMP + 2));
    e_lda_zp(c, ZP_PTR + 1);
    e_sta_zp(c, (uint8_t)(ZP_TMP + 3));
    char loop[48], done[48], s1[48], s2[48], s3[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    new_label_name(c, s1);
    new_label_name(c, s2);
    new_label_name(c, s3);
    define_label(c, loop);
    e_lda_zp(c, ZP_OP);
    e_ora_zp(c, ZP_OP + 1);
    emit_br8(c, OP_BEQ, done, 0);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_ind_y(c, (uint8_t)(ZP_TMP + 2));
    e_inc_zp(c, ZP_TMP);
    emit_br8(c, OP_BNE, s1, 0);
    e_inc_zp(c, ZP_TMP + 1);
    define_label(c, s1);
    e_inc_zp(c, (uint8_t)(ZP_TMP + 2));
    emit_br8(c, OP_BNE, s2, 0);
    e_inc_zp(c, (uint8_t)(ZP_TMP + 3));
    define_label(c, s2);
    e_lda_zp(c, ZP_OP);
    e_test_a(c);
    emit_br8(c, OP_BNE, s3, 0);
    e_dec_zp(c, ZP_OP + 1);
    define_label(c, s3);
    e_dec_zp(c, ZP_OP);
    emit_jmp(c, loop);
    define_label(c, done);
    e_rts(c);
}

static void emit_helper_cmp(tz80_ctx_t *c) {
    sym_define(c, "__z80_cmp", c->img.len);
    char l_unsigned[48], l_loop[48], l_equal[48], l_greater[48];
    char l_result[48], l_eq[48], l_ne[48], l_lt[48], l_le[48];
    char l_set0[48], l_set1[48];
    new_label_name(c, l_unsigned);
    new_label_name(c, l_loop);
    new_label_name(c, l_equal);
    new_label_name(c, l_greater);
    new_label_name(c, l_result);
    new_label_name(c, l_eq);
    new_label_name(c, l_ne);
    new_label_name(c, l_lt);
    new_label_name(c, l_le);
    new_label_name(c, l_set0);
    new_label_name(c, l_set1);

    // 引数: A=符号付きか, B=バイト数, C=種類, HL=左, DE=右
    e_sta_zp(c, ZP_CMP + 2);
    b8(&c->img, 0x78u); // LD A,B
    e_sta_zp(c, ZP_CMP + 0);
    b8(&c->img, 0x79u); // LD A,C
    e_sta_zp(c, ZP_CMP + 1);
    e_st_hl_zp(c, ZP_TMP);
    b8(&c->img, 0xD5u); // PUSH DE
    b8(&c->img, 0xE1u); // POP HL
    e_st_hl_zp(c, ZP_TMP2);

    // 符号付きなら、まず最上位バイトの符号を比べる
    e_lda_zp(c, ZP_CMP + 2);
    e_test_a(c);
    emit_br8(c, OP_BEQ, l_unsigned, 0);
    e_ld_hl_zp(c, ZP_TMP);
    e_lda_zp(c, ZP_CMP + 0);
    b8(&c->img, 0x3Du); // DEC A
    b8(&c->img, 0x5Fu); // LD E,A
    b8(&c->img, 0x16u); b8(&c->img, 0x00u); // LD D,0
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0x7Eu); // LD A,(HL)
    b8(&c->img, 0xE6u); b8(&c->img, 0x80u); // AND 0x80
    e_sta_zp(c, ZP_CMP + 4); // 左の符号
    e_ld_hl_zp(c, ZP_TMP2);
    e_lda_zp(c, ZP_CMP + 0);
    b8(&c->img, 0x3Du); // DEC A
    b8(&c->img, 0x5Fu); // LD E,A
    b8(&c->img, 0x16u); b8(&c->img, 0x00u); // LD D,0
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0x7Eu); // LD A,(HL)
    b8(&c->img, 0xE6u); b8(&c->img, 0x80u); // AND 0x80
    b8(&c->img, 0x47u); // LD B,A
    e_lda_zp(c, ZP_CMP + 4);
    b8(&c->img, 0xB8u); // CP B
    emit_br8(c, OP_BEQ, l_unsigned, 0); // 符号が同じ -> 符号なし比較
    e_test_a(c);
    emit_br8(c, OP_BEQ, l_greater, 0); // 左が正、右が負
    e_lda_imm(c, 0xFFu); e_sta_zp(c, ZP_CMP + 3); // 左が負
    emit_jmp(c, l_result);
    define_label(c, l_greater);
    e_lda_imm(c, 1u); e_sta_zp(c, ZP_CMP + 3);
    emit_jmp(c, l_result);

    define_label(c, l_unsigned);
    // HL = 左 + サイズ - 1、DE = 右 + サイズ - 1
    e_ld_hl_zp(c, ZP_TMP);
    e_lda_zp(c, ZP_CMP + 0);
    b8(&c->img, 0x3Du); // DEC A
    b8(&c->img, 0x5Fu); // LD E,A
    b8(&c->img, 0x16u); b8(&c->img, 0x00u); // LD D,0
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0xE5u); // PUSH HL
    e_ld_hl_zp(c, ZP_TMP2);
    b8(&c->img, 0x19u); // ADD HL,DE
    b8(&c->img, 0x54u); b8(&c->img, 0x5Du); // LD D,H; LD E,L
    b8(&c->img, 0xE1u); // POP HL
    e_lda_zp(c, ZP_CMP + 0);
    b8(&c->img, 0x47u); // LD B,A（ループ回数）

    define_label(c, l_loop);
    b8(&c->img, 0x7Eu); // LD A,(HL) 左
    b8(&c->img, 0x4Fu); // LD C,A
    b8(&c->img, 0x1Au); // LD A,(DE) 右
    b8(&c->img, 0xB9u); // CP C
    emit_br8(c, OP_BCS, l_greater, 0); // 右 < 左
    emit_br8(c, OP_BEQ, l_equal, 0);
    e_lda_imm(c, 0xFFu); e_sta_zp(c, ZP_CMP + 3); // 右 > 左
    emit_jmp(c, l_result);
    define_label(c, l_equal);
    b8(&c->img, 0x2Bu); // DEC HL
    b8(&c->img, 0x1Bu); // DEC DE
    b8(&c->img, 0x05u); // DEC B
    emit_br8(c, OP_BNE, l_loop, 0);
    e_lda_imm(c, 0u); e_sta_zp(c, ZP_CMP + 3); // 全部同じ

    define_label(c, l_result);
    e_lda_zp(c, ZP_CMP + 1); // 種類
    e_test_a(c);
    emit_br8(c, OP_BEQ, l_eq, 0);
    b8(&c->img, 0xFEu); b8(&c->img, 1u);
    emit_br8(c, OP_BEQ, l_ne, 0);
    b8(&c->img, 0xFEu); b8(&c->img, 2u);
    emit_br8(c, OP_BEQ, l_lt, 0);

    define_label(c, l_le);
    e_lda_zp(c, ZP_CMP + 3);
    b8(&c->img, 0xFEu); b8(&c->img, 0xFFu);
    emit_br8(c, OP_BEQ, l_set1, 0);
    e_test_a(c);
    emit_br8(c, OP_BEQ, l_set1, 0);
    emit_jmp(c, l_set0);

    define_label(c, l_eq);
    e_lda_zp(c, ZP_CMP + 3);
    e_test_a(c);
    emit_br8(c, OP_BNE, l_set0, 0);
    emit_jmp(c, l_set1);

    define_label(c, l_ne);
    e_lda_zp(c, ZP_CMP + 3);
    e_test_a(c);
    emit_br8(c, OP_BEQ, l_set0, 0);
    emit_jmp(c, l_set1);

    define_label(c, l_lt);
    e_lda_zp(c, ZP_CMP + 3);
    b8(&c->img, 0xFEu); b8(&c->img, 0xFFu);
    emit_br8(c, OP_BEQ, l_set1, 0);
    emit_jmp(c, l_set0);

    define_label(c, l_set0);
    e_lda_imm(c, 0u); e_sta_zp(c, ZP_RES); e_sta_zp(c, ZP_RES + 1);
    e_rts(c);
    define_label(c, l_set1);
    e_lda_imm(c, 1u); e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0u); e_sta_zp(c, ZP_RES + 1);
    e_rts(c);
}

static void emit_helper_call_indirect(tz80_ctx_t *c) {
    sym_define(c, "__tz80_call_indirect", c->img.len);
    // 呼び先（実行時の 16 ビット番地）は RES に入っている
    char l_ret[48];
    new_label_name(c, l_ret);
    e_ld_hl_zp(c, ZP_RES);          // LD HL,(RES)
    b8(&c->img, 0x11u); emit_abs16(c, l_ret, 0); // LD DE,ret
    b8(&c->img, 0xD5u);             // PUSH DE
    b8(&c->img, 0xE9u);             // JP (HL)
    define_label(c, l_ret);
    e_rts(c);
}

static void emit_bdos_call_a(tz80_ctx_t *c, uint8_t func) {
    b8(&c->img, 0x5Fu); // LD E,A（CP/M の BDOS は E に文字/引数）
    b8(&c->img, 0x0Eu); b8(&c->img, func); // LD C,func
    b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u); // CALL 5
}

static void emit_builtin_putchar(tz80_ctx_t *c) {
    if (user_defines_func(c, "putchar")) return;
    sym_define(c, "putchar", c->img.len);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_SP); // 引数 0 の下位バイト
    emit_bdos_call_a(c, 2);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_RES + 1);
    e_rts(c);
}

static void emit_builtin_puts(tz80_ctx_t *c) {
    if (user_defines_func(c, "puts")) return;
    sym_define(c, "puts", c->img.len);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, ZP_PTR);
    e_iny(c);
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, ZP_PTR + 1);
    char loop[48], done[48], skip[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    new_label_name(c, skip);
    define_label(c, loop);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    emit_br8(c, OP_BEQ, done, 0);
    emit_bdos_call_a(c, 2);
    e_inc_zp(c, ZP_PTR);
    emit_br8(c, OP_BNE, skip, 0);
    e_inc_zp(c, ZP_PTR + 1);
    define_label(c, skip);
    emit_jmp(c, loop);
    define_label(c, done);
    e_lda_imm(c, 13);
    emit_bdos_call_a(c, 2);
    e_lda_imm(c, 10);
    emit_bdos_call_a(c, 2);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_RES);
    e_sta_zp(c, ZP_RES + 1);
    e_rts(c);
}

static void emit_builtin_putint(tz80_ctx_t *c) {
    if (user_defines_func(c, "putint")) return;
    sym_define(c, "putint", c->img.len);
    char l_pos[48], l_zero[48], l_digits[48], l_pop[48], l_ret[48];
    new_label_name(c, l_pos);
    new_label_name(c, l_zero);
    new_label_name(c, l_digits);
    new_label_name(c, l_pop);
    new_label_name(c, l_ret);
    // 引数（符号付き 16 ビット）を OP へ
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, ZP_OP);
    e_iny(c);
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, ZP_OP + 1);
    e_lda_imm(c, 0);
    e_sta_zp(c, (uint8_t)(ZP_TMP2 + 0)); // 桁数
    // 負なら '-' を出して絶対値に
    e_lda_zp(c, ZP_OP + 1);
    e_test_a(c);
    emit_br8(c, OP_BPL, l_pos, 0);
    e_lda_imm(c, '-');
    emit_bdos_call_a(c, 2);
    emit_negate_zp(c, ZP_OP, 2);
    define_label(c, l_pos);
    // 0 なら '0'
    e_lda_zp(c, ZP_OP);
    e_ora_zp(c, ZP_OP + 1);
    emit_br8(c, OP_BNE, l_zero, 0);
    e_lda_imm(c, '0');
    emit_bdos_call_a(c, 2);
    emit_jmp(c, l_ret);
    define_label(c, l_zero);
    // 10 で割って余りをハードウェアスタックへ
    define_label(c, l_digits);
    e_lda_imm(c, 10);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_RES + 1);
    emit_jsr(c, "__tz80_udiv16");
    e_lda_zp(c, ZP_TMP);
    b8(&c->img, 0xC6u); b8(&c->img, '0'); // ADD A,'0'
    e_pha(c);
    e_inc_zp(c, (uint8_t)(ZP_TMP2 + 0));
    e_lda_zp(c, ZP_RES);
    e_sta_zp(c, ZP_OP);
    e_lda_zp(c, ZP_RES + 1);
    e_sta_zp(c, ZP_OP + 1);
    e_lda_zp(c, ZP_OP);
    e_ora_zp(c, ZP_OP + 1);
    emit_br8(c, OP_BNE, l_digits, 0);
    // 桁を出す
    define_label(c, l_pop);
    e_pla(c);
    emit_bdos_call_a(c, 2);
    e_dec_zp(c, (uint8_t)(ZP_TMP2 + 0));
    emit_br8(c, OP_BNE, l_pop, 0);
    define_label(c, l_ret);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_RES);
    e_sta_zp(c, ZP_RES + 1);
    e_rts(c);
}

static void emit_load_sp_ptr(tz80_ctx_t *c, uint8_t off, uint8_t zpslot) {
    e_ldy_imm(c, off);
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, zpslot);
    e_ldy_imm(c, (uint8_t)(off + 1));
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, (uint8_t)(zpslot + 1));
}
static void emit_load_sp_word(tz80_ctx_t *c, uint8_t off, uint8_t zpslot) {
    emit_load_sp_ptr(c, off, zpslot);
}
static void emit_inc_ptr(tz80_ctx_t *c, uint8_t zpslot) {
    e_ld_hl_zp(c, zpslot);
    b8(&c->img, 0x23u); // INC HL
    e_st_hl_zp(c, zpslot);
}
static void emit_dec_word(tz80_ctx_t *c, uint8_t zpslot) {
    e_ld_hl_zp(c, zpslot);
    b8(&c->img, 0x2Bu); // DEC HL
    e_st_hl_zp(c, zpslot);
}
static void emit_ptr_arg_to_res(tz80_ctx_t *c, uint8_t off) {
    e_ldy_imm(c, off);
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, ZP_RES);
    e_ldy_imm(c, (uint8_t)(off + 1));
    e_lda_ind_y(c, ZP_SP);
    e_sta_zp(c, ZP_RES + 1);
}

static void emit_builtin_strlen(tz80_ctx_t *c) {
    if (user_defines_func(c, "strlen")) return;
    sym_define(c, "strlen", c->img.len);
    emit_load_sp_ptr(c, 0, ZP_PTR);
    emit_set_res_zero(c, 2);
    char loop[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    define_label(c, loop);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    emit_br8(c, OP_BEQ, done, 0);
    e_ld_hl_zp(c, ZP_RES);
    b8(&c->img, 0x23u); // INC HL
    e_st_hl_zp(c, ZP_RES);
    emit_inc_ptr(c, ZP_PTR);
    emit_jmp(c, loop);
    define_label(c, done);
    e_rts(c);
}

static void emit_builtin_strcmp(tz80_ctx_t *c) {
    if (user_defines_func(c, "strcmp")) return;
    sym_define(c, "strcmp", c->img.len);
    emit_load_sp_ptr(c, 0, ZP_PTR);
    emit_load_sp_ptr(c, 2, ZP_TMP);
    char loop[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    define_label(c, loop);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_OP);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_OP + 1);
    e_sta_zp(c, ZP_RES + 1);
    e_clc(c);
    e_lda_zp(c, ZP_OP);
    e_sbc_zp(c, ZP_RES);
    e_sta_zp(c, ZP_RES);
    e_lda_zp(c, ZP_OP + 1);
    e_sbc_zp(c, ZP_RES + 1);
    e_sta_zp(c, ZP_RES + 1);
    e_lda_zp(c, ZP_RES);
    e_ora_zp(c, ZP_RES + 1);
    emit_br8(c, OP_BNE, done, 0);
    // 等しい。a が 0 なら終わり
    e_lda_zp(c, ZP_OP);
    e_test_a(c);
    emit_br8(c, OP_BEQ, done, 0);
    emit_inc_ptr(c, ZP_PTR);
    emit_inc_ptr(c, ZP_TMP);
    emit_jmp(c, loop);
    define_label(c, done);
    e_rts(c);
}

static void emit_builtin_memcmp(tz80_ctx_t *c) {
    if (user_defines_func(c, "memcmp")) return;
    sym_define(c, "memcmp", c->img.len);
    emit_load_sp_ptr(c, 0, ZP_PTR);
    emit_load_sp_ptr(c, 2, ZP_TMP);
    emit_load_sp_word(c, 4, ZP_TMP2);
    emit_set_res_zero(c, 2);
    char loop[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    define_label(c, loop);
    e_lda_zp(c, ZP_TMP2);
    e_ora_zp(c, ZP_TMP2 + 1);
    emit_br8(c, OP_BEQ, done, 0);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_OP);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_zp(c, ZP_RES);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_OP + 1);
    e_sta_zp(c, ZP_RES + 1);
    e_clc(c);
    e_lda_zp(c, ZP_OP);
    e_sbc_zp(c, ZP_RES);
    e_sta_zp(c, ZP_RES);
    e_lda_zp(c, ZP_OP + 1);
    e_sbc_zp(c, ZP_RES + 1);
    e_sta_zp(c, ZP_RES + 1);
    e_lda_zp(c, ZP_RES);
    e_ora_zp(c, ZP_RES + 1);
    emit_br8(c, OP_BNE, done, 0);
    emit_inc_ptr(c, ZP_PTR);
    emit_inc_ptr(c, ZP_TMP);
    emit_dec_word(c, ZP_TMP2);
    emit_jmp(c, loop);
    define_label(c, done);
    e_rts(c);
}

static void emit_builtin_strcpy(tz80_ctx_t *c) {
    if (user_defines_func(c, "strcpy")) return;
    sym_define(c, "strcpy", c->img.len);
    emit_load_sp_ptr(c, 0, ZP_PTR);
    emit_load_sp_ptr(c, 2, ZP_TMP);
    char loop[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    define_label(c, loop);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_ind_y(c, ZP_PTR);
    emit_br8(c, OP_BEQ, done, 0);
    emit_inc_ptr(c, ZP_PTR);
    emit_inc_ptr(c, ZP_TMP);
    emit_jmp(c, loop);
    define_label(c, done);
    emit_ptr_arg_to_res(c, 0);
    e_rts(c);
}

static void emit_builtin_strncpy(tz80_ctx_t *c) {
    if (user_defines_func(c, "strncpy")) return;
    sym_define(c, "strncpy", c->img.len);
    emit_load_sp_ptr(c, 0, ZP_PTR);
    emit_load_sp_ptr(c, 2, ZP_TMP);
    emit_load_sp_word(c, 4, ZP_OP);
    char loop[48], pad[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, pad);
    new_label_name(c, done);
    define_label(c, loop);
    e_lda_zp(c, ZP_OP);
    e_ora_zp(c, ZP_OP + 1);
    emit_br8(c, OP_BEQ, done, 0);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_ind_y(c, ZP_PTR);
    e_sta_zp(c, ZP_SC); // 写した文字を覚えておく（フラグは次の命令で変わる）
    emit_inc_ptr(c, ZP_PTR);
    emit_inc_ptr(c, ZP_TMP);
    emit_dec_word(c, ZP_OP);
    e_lda_zp(c, ZP_SC);
    e_test_a(c);
    emit_br8(c, OP_BNE, loop, 0); // 文字が 0 でなければ次の文字へ
    // 0 なら残りを 0 で埋める
    define_label(c, pad);
    e_lda_zp(c, ZP_OP);
    e_ora_zp(c, ZP_OP + 1);
    emit_br8(c, OP_BEQ, done, 0);
    e_lda_imm(c, 0);
    e_sta_ind_y(c, ZP_PTR);
    emit_inc_ptr(c, ZP_PTR);
    emit_dec_word(c, ZP_OP);
    emit_jmp(c, pad);
    define_label(c, done);
    emit_ptr_arg_to_res(c, 0);
    e_rts(c);
}

static void emit_builtin_memcpy_func(tz80_ctx_t *c) {
    if (user_defines_func(c, "memcpy")) return;
    sym_define(c, "memcpy", c->img.len);
    emit_load_sp_ptr(c, 0, ZP_PTR);
    emit_load_sp_ptr(c, 2, ZP_TMP);
    emit_load_sp_word(c, 4, ZP_OP);
    char loop[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    define_label(c, loop);
    e_lda_zp(c, ZP_OP);
    e_ora_zp(c, ZP_OP + 1);
    emit_br8(c, OP_BEQ, done, 0);
    e_ldy_imm(c, 0);
    e_lda_ind_y(c, ZP_TMP);
    e_sta_ind_y(c, ZP_PTR);
    emit_inc_ptr(c, ZP_PTR);
    emit_inc_ptr(c, ZP_TMP);
    emit_dec_word(c, ZP_OP);
    emit_jmp(c, loop);
    define_label(c, done);
    emit_ptr_arg_to_res(c, 0);
    e_rts(c);
}

static void emit_builtin_memset(tz80_ctx_t *c) {
    if (user_defines_func(c, "memset")) return;
    sym_define(c, "memset", c->img.len);
    emit_load_sp_ptr(c, 0, ZP_PTR);
    e_ldy_imm(c, 2);
    e_lda_ind_y(c, ZP_SP); // c の下位バイト
    e_sta_zp(c, ZP_TMP2);
    emit_load_sp_word(c, 4, ZP_OP);
    char loop[48], done[48];
    new_label_name(c, loop);
    new_label_name(c, done);
    define_label(c, loop);
    e_lda_zp(c, ZP_OP);
    e_ora_zp(c, ZP_OP + 1);
    emit_br8(c, OP_BEQ, done, 0);
    e_ldy_imm(c, 0);
    e_lda_zp(c, ZP_TMP2);
    e_sta_ind_y(c, ZP_PTR);
    emit_inc_ptr(c, ZP_PTR);
    emit_dec_word(c, ZP_OP);
    emit_jmp(c, loop);
    define_label(c, done);
    emit_ptr_arg_to_res(c, 0);
    e_rts(c);
}

static void emit_builtin_stubs(tz80_ctx_t *c) {
    sym_define(c, "__tz80_ret_zero", c->img.len);
    emit_set_res_zero(c, 2);
    e_rts(c);
    sym_define(c, "__tz80_ret_err", c->img.len);
    e_lda_imm(c, 0xFF);
    e_sta_zp(c, ZP_RES);
    e_sta_zp(c, ZP_RES + 1);
    e_rts(c);
    sym_define(c, "__tz80_noop", c->img.len);
    e_rts(c);
}

static void emit_builtin_exit(tz80_ctx_t *c, const char *name) {
    if (user_defines_func(c, name)) return;
    sym_define(c, name, c->img.len);
    b8(&c->img, 0x0Eu); b8(&c->img, 0x00u); // LD C,0
    b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u); // CALL 5
    e_rts(c);
}

// int __sgcc_bdos(int func, void *arg): CP/M の BDOS を 1 回呼ぶ（C=func、DE=arg、CALL 5）。
// 戻り値は A を 0 拡張したもの。libc（sgcc_libc_rt.inc）のファイル入出力と malloc の
// 下回り。2026-12-18（E-1）
static void emit_bdos_builtin(tz80_ctx_t *c) {
    if (user_defines_func(c, "__sgcc_bdos")) return;
    sym_define(c, "__sgcc_bdos", c->img.len);
    e_ld_hl_zp(c, ZP_SP);           // HL = 引数並び（func、arg の順に 2 バイトずつ）
    b8(&c->img, 0x4Eu);             // LD C,(HL)
    b8(&c->img, 0x23u);             // INC HL
    b8(&c->img, 0x23u);             // INC HL
    b8(&c->img, 0x5Eu);             // LD E,(HL)
    b8(&c->img, 0x23u);             // INC HL
    b8(&c->img, 0x56u);             // LD D,(HL)
    b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u); // CALL 5
    b8(&c->img, 0x6Fu);             // LD L,A
    b8(&c->img, 0x26u); b8(&c->img, 0x00u); // LD H,0
    e_st_hl_zp(c, ZP_RES);
    e_rts(c);
}

static void emit_gfx_builtins(tz80_ctx_t *c) {
    static const struct {
        const char *name;
        uint8_t op;
        bool ret;
    } T[] = {
        {"gfx_open", 1u, true},   {"gfx_clear", 2u, false},
        {"gfx_pixel", 3u, false}, {"gfx_line", 4u, false},
        {"gfx_fill_rect", 5u, false}, {"gfx_palette", 6u, false},
        {"gfx_present", 7u, false}, {"gfx_key", 10u, true},
    };
    for (unsigned i = 0; i < (sizeof T / sizeof T[0]); i++) {
        if (user_defines_func(c, T[i].name)) continue;
        sym_define(c, T[i].name, c->img.len);
        e_ld_hl_zp(c, ZP_SP);           // HL = ソフトウェアスタックの引数並び
        b8(&c->img, 0xEBu);             // EX DE,HL
        b8(&c->img, 0x0Eu);
        b8(&c->img, (uint8_t)(0x60u + T[i].op));
        b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u); // CALL 5
        if (T[i].ret) e_st_hl_zp(c, ZP_RES);
        e_rts(c);
    }
    if (!user_defines_func(c, "gfx_ms")) {
        sym_define(c, "gfx_ms", c->img.len);
        e_ld_hl_zp(c, ZP_SP);
        b8(&c->img, 0xEBu);
        b8(&c->img, 0x0Eu); b8(&c->img, 0x68u);
        b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u);
        e_st_hl_zp(c, ZP_RES);
        e_ld_hl_zp(c, ZP_SP);
        b8(&c->img, 0xEBu);
        b8(&c->img, 0x0Eu); b8(&c->img, 0x69u);
        b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u);
        e_st_hl_zp(c, (uint8_t)(ZP_RES + 2));
        e_rts(c);
    }
    if (!user_defines_func(c, "gfx_checksum")) {
        sym_define(c, "gfx_checksum", c->img.len);
        e_ld_hl_zp(c, ZP_SP);
        b8(&c->img, 0xEBu);
        b8(&c->img, 0x0Eu); b8(&c->img, 0x6Bu);
        b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u);
        e_st_hl_zp(c, ZP_RES);
        e_ld_hl_zp(c, ZP_SP);
        b8(&c->img, 0xEBu);
        b8(&c->img, 0x0Eu); b8(&c->img, 0x6Cu);
        b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u);
        e_st_hl_zp(c, (uint8_t)(ZP_RES + 2));
        e_rts(c);
    }
}

#include "target_z80_vm.inc"

static void emit_z80_st_de_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0xEDu); b8(&c->img, 0x53u);
    emit_zp_addr(c, z);
}
static void emit_z80_st_sp_zp(tz80_ctx_t *c, uint8_t z) {
    b8(&c->img, 0xEDu); b8(&c->img, 0x73u);
    emit_zp_addr(c, z);
}
static void emit_setjmp_helpers(tz80_ctx_t *c) {
    // setjmp(jmp_buf env): ソフトウェア SP/FP、ハードウェア SP、戻り番地を env に控える。
    // オフセット 0:SP, 2:FP, 4:ハードSP, 6:戻り番地（Z80 は CALL が次の命令を積む）。
    sym_define(c, "setjmp", c->img.len);
    e_ld_hl_zp(c, ZP_SP);
    b8(&c->img, 0x5E); // LD E,(HL)（env の下位）
    b8(&c->img, 0x23); // INC HL
    b8(&c->img, 0x56); // LD D,(HL)（env の上位）
    b8(&c->img, 0xEB); // EX DE,HL -> HL = env
    e_lda_zp(c, ZP_SP);
    b8(&c->img, 0x77); b8(&c->img, 0x23);
    e_lda_zp(c, ZP_SP + 1);
    b8(&c->img, 0x77); b8(&c->img, 0x23);
    e_lda_zp(c, ZP_FP);
    b8(&c->img, 0x77); b8(&c->img, 0x23);
    e_lda_zp(c, ZP_FP + 1);
    b8(&c->img, 0x77); b8(&c->img, 0x23);
    emit_z80_st_sp_zp(c, ZP_TMP);
    e_lda_zp(c, ZP_TMP);
    b8(&c->img, 0x77); b8(&c->img, 0x23);
    e_lda_zp(c, ZP_TMP + 1);
    b8(&c->img, 0x77); b8(&c->img, 0x23);
    e_ld_de_zp(c, ZP_TMP);
    b8(&c->img, 0x1A); // LD A,(DE)（戻り番地の下位）
    b8(&c->img, 0x77); b8(&c->img, 0x23);
    b8(&c->img, 0x13); // INC DE
    b8(&c->img, 0x1A);
    b8(&c->img, 0x77);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_RES);
    e_sta_zp(c, ZP_RES + 1);
    e_sta_zp(c, ZP_RES + 2);
    e_sta_zp(c, ZP_RES + 3);
    e_rts(c);

    // longjmp(jmp_buf env, int val): 控えからソフトウェア SP/FP とハードウェア戻り番地を戻し、
    // val を ZP_RES に入れて setjmp の戻り先へ RET する（0 は 1 にする）。
    sym_define(c, "longjmp", c->img.len);
    e_ld_hl_zp(c, ZP_SP);
    b8(&c->img, 0x5E); // E = env low
    b8(&c->img, 0x23);
    b8(&c->img, 0x56); // D = env high
    b8(&c->img, 0x23);
    b8(&c->img, 0x7E); // A = val low
    e_sta_zp(c, ZP_OP);
    b8(&c->img, 0x23);
    b8(&c->img, 0x7E); // A = val high
    e_sta_zp(c, ZP_OP + 1);
    b8(&c->img, 0xEB); // EX DE,HL -> HL = env
    char nz[48];
    new_label_name(c, nz);
    e_lda_zp(c, ZP_OP);
    b8(&c->img, 0xB7); // OR A
    emit_br8(c, OP_BNE, nz, 0);
    e_lda_zp(c, ZP_OP + 1);
    b8(&c->img, 0xB7);
    emit_br8(c, OP_BNE, nz, 0);
    e_lda_imm(c, 1);
    e_sta_zp(c, ZP_OP);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_OP + 1);
    define_label(c, nz);
    // env[0..1] -> ZP_SP
    b8(&c->img, 0x5E); b8(&c->img, 0x23); b8(&c->img, 0x56); b8(&c->img, 0x23);
    emit_z80_st_de_zp(c, ZP_SP);
    // env[2..3] -> ZP_FP
    b8(&c->img, 0x5E); b8(&c->img, 0x23); b8(&c->img, 0x56); b8(&c->img, 0x23);
    emit_z80_st_de_zp(c, ZP_FP);
    // env[4..5] -> ZP_TMP（ハードウェア SP）
    b8(&c->img, 0x5E); b8(&c->img, 0x23); b8(&c->img, 0x56); b8(&c->img, 0x23);
    emit_z80_st_de_zp(c, ZP_TMP);
    // env[6..7] -> DE（戻り番地）
    b8(&c->img, 0x5E); b8(&c->img, 0x23); b8(&c->img, 0x56);
    e_ld_hl_zp(c, ZP_TMP);
    b8(&c->img, 0x73); // LD (HL),E（戻り番地の下位）
    b8(&c->img, 0x23);
    b8(&c->img, 0x72); // LD (HL),D（上位）
    b8(&c->img, 0x2B); // DEC HL -> HL = SP
    e_lda_zp(c, ZP_OP);
    e_sta_zp(c, ZP_RES);
    e_lda_zp(c, ZP_OP + 1);
    e_sta_zp(c, ZP_RES + 1);
    e_lda_imm(c, 0);
    e_sta_zp(c, ZP_RES + 2);
    e_sta_zp(c, ZP_RES + 3);
    b8(&c->img, 0xF9); // LD SP,HL
    e_rts(c);
}

// 呼ばずに番地だけ取った組み込み（関数ポインタの初期値や代入）にも印を付ける
static void mark_addr_taken(tz80_ctx_t *c) {
    for (int i = 0; i < c->n_fixes; i++) {
        if ((fix_at(c, i)->sym != NULL) && !user_defines_func(c, fix_at(c, i)->sym)) {
            mark_builtin(c, fix_at(c, i)->sym);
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

static void emit_runtime_helpers(tz80_ctx_t *c) {
    mark_addr_taken(c);
    emit_setjmp_helpers(c);
    if (c->vm && c->vm->ndescs > 0) emit_vm_runtime_helpers(c);
    if (c->need_cmp) emit_helper_cmp(c);
    if (c->need_call_ind) emit_helper_call_indirect(c);
    if (c->need_memcpy) emit_helper_memcpy(c);
    if (c->need_mul16) emit_helper_mul(c, 2);
    if (c->need_mul32) emit_helper_mul(c, 4);
    if (c->need_div16 || c->need_putint) {
        emit_helper_udiv(c, 2);
        if (c->need_div16) emit_helper_sdiv(c, 2);
    }
    if (c->need_div32) {
        emit_helper_udiv(c, 4);
        emit_helper_sdiv(c, 4);
    }
    if (c->need_shl16) emit_helper_shift(c, 2, 0);
    if (c->need_shr16) emit_helper_shift(c, 2, 1);
    if (c->need_sar16) emit_helper_shift(c, 2, 2);
    if (c->need_shl32) emit_helper_shift(c, 4, 0);
    if (c->need_shr32) emit_helper_shift(c, 4, 1);
    if (c->need_sar32) emit_helper_shift(c, 4, 2);
    if (c->need_putchar) emit_builtin_putchar(c);
    if (c->need_puts) emit_builtin_puts(c);
    if (c->need_putint) {
        c->need_div16 = true; // 上で udiv16 を出すため（順序に注意）
        emit_builtin_putint(c);
    }
    if (c->need_strlen) emit_builtin_strlen(c);
    if (c->need_strcmp) emit_builtin_strcmp(c);
    if (c->need_strcpy) emit_builtin_strcpy(c);
    if (c->need_strncpy) emit_builtin_strncpy(c);
    if (c->need_memcpy_func) emit_builtin_memcpy_func(c);
    if (c->need_memset) emit_builtin_memset(c);
    if (c->need_memcmp) emit_builtin_memcmp(c);
    if (c->need_gfx) emit_gfx_builtins(c);
    if (c->need_bdos) emit_bdos_builtin(c);
    if (c->need_exit) emit_builtin_exit(c, "exit");
    if (c->need_abort) emit_builtin_exit(c, "abort");
    emit_builtin_stubs(c);
}

// ---- 文 ----
static void fn_label_name(const tz80_ctx_t *c, const char *name, char *out,
                          size_t cap) {
    snprintf(out, cap, ".__F%d_%s", c->fn_seq, name ? name : "");
}

static void sw_add(tz80_ctx_t *c, const sgcc_node_t *node, const char *name) {
    if (c->n_sw >= c->cap_sw) {
        int nc = c->cap_sw ? c->cap_sw * 2 : 32;
        sw_label_t *na = (sw_label_t *)realloc(c->sw, (size_t)nc * sizeof(sw_label_t));
        if (!na) {
            tz80_err(c->diag, 0, "Z80: out of memory");
            return;
        }
        c->sw = na;
        c->cap_sw = nc;
    }
    sw_label_t *sl = &c->sw[c->n_sw++];
    snprintf(sl->name, sizeof sl->name, "%s", name);
    sl->node = node;
}

static const char *sw_find(tz80_ctx_t *c, const sgcc_node_t *node) {
    for (int i = c->n_sw - 1; i >= 0; i--) {
        if (c->sw[i].node == node) return c->sw[i].name;
    }
    return NULL;
}

static void loop_push(tz80_ctx_t *c, bool is_switch, const char *brk,
                      const char *cont) {
    if (c->loop_depth >= 64) {
        tz80_err(c->diag, 0, "Z80: too deeply nested loops");
        return;
    }
    int d = c->loop_depth++;
    c->frame_switch[d] = is_switch;
    snprintf(c->break_name[d], sizeof c->break_name[d], "%s", brk ? brk : "");
    snprintf(c->cont_name[d], sizeof c->cont_name[d], "%s", cont ? cont : "");
}
static void loop_pop(tz80_ctx_t *c) {
    if (c->loop_depth > 0) c->loop_depth--;
}

#include "sgcc_inline_z80.inc"

static void gen_stmt(tz80_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    switch (n->kind) {
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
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
        emit_jmp(c, c->epi_name);
        return;
    case ND_BREAK:
        if (c->loop_depth <= 0) {
            tz80_err(c->diag, n->line, "Z80: break outside loop");
            return;
        }
        emit_jmp(c, c->break_name[c->loop_depth - 1]);
        return;
    case ND_CONTINUE: {
        int d = c->loop_depth - 1;
        while (d >= 0 && c->frame_switch[d]) d--;
        if (d < 0) {
            tz80_err(c->diag, n->line, "Z80: continue outside loop");
            return;
        }
        emit_jmp(c, c->cont_name[d]);
        return;
    }
    case ND_ASM:
        emit_inline_asm_z80(c, n->asm_text, n->line);
        return;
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
            emit_jmp(c, lb);
        }
        return;
    }
    case ND_IF: {
        char l_else[48], l_end[48];
        new_label_name(c, l_else);
        new_label_name(c, l_end);
        gen_expr(c, n->cond);
        int cs = val_size(n->cond->ty);
        if (cs < 1) cs = 2;
        emit_test_zero(c, cs);
        emit_jcc_far(c, OP_BEQ, l_else);
        gen_stmt(c, n->then_br);
        if (n->else_br) {
            emit_jmp(c, l_end);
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
        int cs = val_size(n->cond->ty);
        if (cs < 1) cs = 2;
        emit_test_zero(c, cs);
        emit_jcc_far(c, OP_BEQ, l_end);
        loop_push(c, false, l_end, l_top);
        gen_stmt(c, n->then_br);
        loop_pop(c);
        emit_jmp(c, l_top);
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
        int cs = val_size(n->cond->ty);
        if (cs < 1) cs = 2;
        emit_test_zero(c, cs);
        emit_jcc_far(c, OP_BNE, l_top);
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
            int cs = val_size(n->cond->ty);
            if (cs < 1) cs = 2;
            emit_test_zero(c, cs);
            emit_jcc_far(c, OP_BEQ, l_end);
        }
        loop_push(c, false, l_end, l_inc);
        gen_stmt(c, n->then_br);
        loop_pop(c);
        define_label(c, l_inc);
        if (n->inc) gen_expr(c, n->inc);
        emit_jmp(c, l_cond);
        define_label(c, l_end);
        return;
    }
    case ND_SWITCH: {
        const sgcc_type_t *cty = n->cond->ty;
        bool is_u = false;
        const sgcc_type_t *ct = common_op_type(cty, cty, &is_u);
        int ow = val_size(ct);
        if (ow != 2 && ow != 4) {
            unsupported_type(c, ct, n->line);
            return;
        }
        gen_expr(c, n->cond);
        emit_convert(c, cty, ct, n->line);
        for (int i = 0; i < ow; i++) {
            e_lda_zp(c, (uint8_t)(ZP_RES + i));
            e_sta_zp(c, (uint8_t)(ZP_SC + i));
        }
        char l_end[48];
        new_label_name(c, l_end);
        // 各 case の飛び先ラベルを作る
        int sw_base = c->n_sw;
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
        // 比較の並び
        for (const sgcc_node_t *cs = n->case_next; cs; cs = cs->case_next) {
            for (int i = 0; i < ow; i++) {
                e_lda_zp(c, (uint8_t)(ZP_SC + i));
                e_sta_zp(c, (uint8_t)(ZP_OP + i));
            }
            emit_set_res_imm(c, (uint32_t)cs->ival, ow);
            emit_compare_result(c, ND_EQ, ow, is_u);
            emit_test_zero(c, 2);
            const char *lbl = sw_find(c, cs);
            if (lbl) emit_jcc_far(c, OP_BNE, lbl);
        }
        emit_jmp(c, l_def);
        loop_push(c, true, l_end, NULL);
        gen_stmt(c, n->then_br);
        loop_pop(c);
        define_label(c, l_end);
        (void)sw_base;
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
        tz80_err(c->diag, n->line, "Z80: unsupported statement node %d",
                  (int)n->kind);
        return;
    }
}

// ---- 関数の生成 ----
static int alloc_type_size(tz80_ctx_t *c, const sgcc_type_t *t, int line) {
    (void)c; (void)line;
    if (!t) return 1;
    if (ty_is_agg(t)) {
        if (t->kind == TY_FUNC) return 2;
        if (t->kind == TY_ARRAY) return t->size > 0 ? t->size : 2;
        return t->size > 0 ? t->size : 1;
    }
    int s = val_size(t);
    if (s < 1) {
        unsupported_type(c, t, line);
        return 0;
    }
    return s;
}

static int param_size(tz80_ctx_t *c, const sgcc_type_t *t, int line) {
    if (t && (t->kind == TY_ARRAY || t->kind == TY_FUNC)) return 2;
    if (t && (t->kind == TY_STRUCT || t->kind == TY_UNION)) {
        tz80_err(c->diag, line, "Z80: struct/union arguments are not supported");
        return 0;
    }
    return alloc_type_size(c, t, line);
}

static void emit_function(tz80_ctx_t *c, sgcc_obj_t *fn) {
    if (c->diag->has_error) return;
    c->fn_seq++;
    new_label_name(c, c->epi_name);
    c->cur_fn = fn;
    c->loop_depth = 0;
    fn->sym_addr = c->img.len;
    sym_define(c, fn->name, fn->sym_addr);
    c->cur_ret_ty = fn->ty ? fn->ty->ret_ty : NULL;

    int local_size = 0;
    for (sgcc_obj_t *l = fn->locals; l; l = l->next) {
        int al = (l->ty && l->ty->align > 0) ? l->ty->align : 1;
        if (al > 2) al = 2;
        local_size = (local_size + al - 1) & ~(al - 1);
        int sz = alloc_type_size(c, l->ty, 0);
        if (sz <= 0) return;
        l->offset = local_size;
        local_size += sz;
    }
    if (local_size > 65000) {
        tz80_err(c->diag, 0, "Z80: function '%s' frame is too large", fn->name);
        return;
    }
    fn->stack_size = local_size;

    // プロローグ: 古い FP をソフトウェアスタックに退避し、局所領域を確保
    emit_sp_sub(c, 2);
    e_ldy_imm(c, 0);
    e_lda_zp(c, ZP_FP);
    e_sta_ind_y(c, ZP_SP);
    e_iny(c);
    e_lda_zp(c, ZP_FP + 1);
    e_sta_ind_y(c, ZP_SP);
    emit_sp_sub(c, (uint16_t)local_size);
    e_lda_zp(c, ZP_SP);
    e_sta_zp(c, ZP_FP);
    e_lda_zp(c, ZP_SP + 1);
    e_sta_zp(c, ZP_FP + 1);

    // 引数を呼び出し元のスタックから局所変数の場所へ写す
    sgcc_obj_t *plist[16];
    int np = 0;
    for (sgcc_obj_t *p = fn->params; p; p = p->next) {
        if (np >= 16) {
            tz80_err(c->diag, 0,
                      "Z80: function '%s' has too many parameters (max 16)",
                      fn->name);
            return;
        }
        plist[np++] = p;
    }
    const bool fast_args = ((c->plan == NULL) && (strncmp(fn->name, "__sgcc_ll_", 10) == 0));
    int arg_off = 0;
    for (int i = 0; i < np; i++) {
        const sgcc_obj_t *po = plist[np - 1 - i]; // 宣言順の i 番目
        int psz = param_size(c, po->ty, 0);
        if (psz <= 0) return;
        if (fast_args) {
            for (int k = 0; k < psz; k++) {
                e_lda_zp(c, (uint8_t)(ZP_ARGS + arg_off + k));
                emit_sta_fp_off(c, (uint16_t)(po->offset + k));
            }
        } else {
            uint16_t src = (uint16_t)(local_size + 2 + arg_off);
            emit_copy_fp_bytes(c, (uint16_t)po->offset, src, psz);
        }
        arg_off += psz;
    }
    c->cur_va_off = (uint32_t)(local_size + 2 + arg_off);

    if (c->cur_ret_ty && c->cur_ret_ty->kind != TY_VOID &&
        c->cur_ret_ty->kind != TY_STRUCT && c->cur_ret_ty->kind != TY_UNION &&
        !ty_is_mem(c->cur_ret_ty)) {
        int rs = val_size(c->cur_ret_ty);
        if (rs > 0) emit_set_res_zero(c, rs);
    }
    gen_stmt(c, fn->body);
    if (c->diag->has_error) return;

    // エピローグ
    define_label(c, c->epi_name);
    // 古い FP を [FP + local_size] から取り出す
    emit_lda_fp_off(c, (uint16_t)local_size);
    e_sta_zp(c, ZP_TMP);
    emit_lda_fp_off(c, (uint16_t)(local_size + 1));
    e_sta_zp(c, ZP_TMP + 1);
    // SP = FP + local_size + 2
    uint16_t ret_off = (uint16_t)(local_size + 2);
    e_ld_hl_zp(c, ZP_FP);
    b8(&c->img, 0x11u); b8(&c->img, (uint8_t)(ret_off & 0xFF));
    b8(&c->img, (uint8_t)(ret_off >> 8));
    b8(&c->img, 0x19u); // ADD HL,DE
    e_st_hl_zp(c, ZP_SP);
    // FP を元へ
    e_ld_hl_zp(c, ZP_TMP);
    e_st_hl_zp(c, ZP_FP);
    e_rts(c);
}

#include "sgcc_z80_opt.inc"

// ---- 使われていない static 関数を出さない（ヘッダの実装を小さく保つ）----
typedef struct {
    const sgcc_unit_t *unit;
    const char **names;
    int n, cap;
    bool has_asm;
} reach_t;

static sgcc_obj_t *find_defined_func(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && strcmp(g->name, name) == 0)
            return g;
    }
    return NULL;
}
static bool reach_has(const reach_t *r, const char *name) {
    for (int i = 0; i < r->n; i++)
        if (strcmp(r->names[i], name) == 0) return true;
    return false;
}
static void reach_mark(reach_t *r, const char *name) {
    if (!name || !*name || reach_has(r, name)) return;
    const sgcc_obj_t *const fn = find_defined_func(r->unit, name);
    if (fn == NULL) return;
    if (r->n >= r->cap) {
        int nc = r->cap ? r->cap * 2 : 64;
        const char **na = (const char **)realloc(r->names, (size_t)nc * sizeof(char *));
        if (!na) return;
        r->names = na;
        r->cap = nc;
    }
    r->names[r->n++] = fn->name; // 節の名前は先に返されるので、関数の側の名前を持つ
}
static void reach_walk(reach_t *r, const sgcc_node_t *n) {
    if (!n) return;
    if (n->kind == ND_ASM) r->has_asm = true;
    if (n->kind == ND_CALL && n->func_name) reach_mark(r, n->func_name);
    if (n->kind == ND_VAR && n->var && n->var->is_func)
        reach_mark(r, n->var->name);
    reach_walk(r, n->lhs);
    reach_walk(r, n->rhs);
    reach_walk(r, n->cond);
    reach_walk(r, n->then_br);
    reach_walk(r, n->else_br);
    reach_walk(r, n->init);
    reach_walk(r, n->inc);
    for (const sgcc_node_t *s = n->body; s; s = s->next) reach_walk(r, s);
    for (const sgcc_node_t *a = n->args; a; a = a->next) reach_walk(r, a);
}
static void build_reach(const sgcc_unit_t *u, reach_t *r, bool all_globals) {
    memset(r, 0, sizeof *r);
    r->unit = u;
    if (u->reach_roots) {
        for (int i = 0; i < u->n_reach_roots; i++) reach_mark(r, u->reach_roots[i]);
    } else {
        reach_mark(r, u->args_wrapper ? "__sgcc_start_main" : "main");
        for (sgcc_obj_t *g = u->globals; g; g = g->next) {
            if (g->is_func && g->is_defined && !g->is_static &&
                (all_globals || strncmp(g->name, "__sgcc_", 7) != 0))
                reach_mark(r, g->name);
        }
    }
    for (sgcc_obj_t *g = u->globals; g; g = g->next) {
        if (!g->is_func) {
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next)
                reach_mark(r, gr->sym_name);
        }
    }
    for (int i = 0; i < r->n; i++) {
        const sgcc_obj_t *fn = find_defined_func(u, r->names[i]);
        if (fn) reach_walk(r, fn->body);
    }
    if (r->has_asm) {
        for (sgcc_obj_t *g = u->globals; g; g = g->next)
            if (g->is_func && g->is_defined) reach_mark(r, g->name);
        for (int i = 0; i < r->n; i++) {
            const sgcc_obj_t *fn = find_defined_func(u, r->names[i]);
            if (fn) reach_walk(r, fn->body);
        }
    }
}

// ---- 起動コード・データ配置・出力 ----
static void emit_startup(tz80_ctx_t *c, int main_arg_total, const char *callee) {
    sym_define(c, "__start", c->img.len);
    // ハードウェアスタックとソフトウェアスタックを分けて置く。
    b8(&c->img, 0x31u); emit_abs16(c, "__hw_stack_top", 0); // LD SP,...
    b8(&c->img, 0x21u); emit_abs16(c, "__stack_top", 0);    // LD HL,...
    e_st_hl_zp(c, ZP_SP);
    e_st_hl_zp(c, ZP_FP);
    if (main_arg_total > 0) {
        emit_sp_sub(c, (uint16_t)main_arg_total);
        e_ld_hl_zp(c, ZP_SP);
        for (int i = 0; i < main_arg_total; i++) {
            b8(&c->img, 0x36u); b8(&c->img, 0x00u); // LD (HL),0
            b8(&c->img, 0x23u); // INC HL
        }
    }
    emit_jsr(c, callee);
    if (main_arg_total > 0) emit_sp_add(c, (uint16_t)main_arg_total);
    // CP/M の BDOS 0 番で終了する
    b8(&c->img, 0x0Eu); b8(&c->img, 0x00u); // LD C,0
    b8(&c->img, 0xCDu); b8(&c->img, 0x05u); b8(&c->img, 0x00u); // CALL 5
    e_rts(c);
}

static bool resolve_all_fixups(tz80_ctx_t *c) {
    for (int i = 0; i < c->n_fixes; i++) {
        fix_t *f = fix_at(c, i);
        sym_t *s = sym_find(c, f->sym);
        if ((!s || !s->defined) && f->sym) {
            const char *alias = NULL;
            if (strcmp(f->sym, "malloc") == 0 || strcmp(f->sym, "calloc") == 0 ||
                strcmp(f->sym, "realloc") == 0 || strcmp(f->sym, "__sgx_ms") == 0 ||
                strcmp(f->sym, "__sgcc_get_fpscr") == 0)
                alias = "__tz80_ret_zero";
            else if (strcmp(f->sym, "free") == 0 || strcmp(f->sym, "__sgcc_set_fpscr") == 0)
                alias = "__tz80_noop";
            else if (strcmp(f->sym, "__sgx_read_file") == 0 ||
                     strcmp(f->sym, "__sgx_write_file") == 0 ||
                     strcmp(f->sym, "remove") == 0 || strcmp(f->sym, "rename") == 0)
                alias = "__tz80_ret_err";
            if (alias) s = sym_find(c, alias);
        }
        if (!s || !s->defined) {
            tz80_err(c->diag, f->line, "Z80: undefined reference to '%s'",
                      f->sym ? f->sym : "");
            return false;
        }
        int64_t a = (int64_t)s->addr + (int64_t)f->addend;
        if (f->kind == FIX_BR8) {
            int64_t diff = a - (int64_t)(f->off + 1);
            if (diff < -128 || diff > 127) {
                tz80_err(c->diag, f->line,
                          "Z80: relative branch to '%s' is out of range (%lld bytes)",
                          f->sym, (long long)diff);
                return false;
            }
            if (f->off >= c->img.len) {
                tz80_err(c->diag, f->line, "Z80: internal fixup out of range");
                return false;
            }
            c->img.data[f->off] = (uint8_t)(diff & 0xFF);
            continue;
        }
        if (a < 0 || a > 0xFFFF) {
            tz80_err(c->diag, f->line,
                      "Z80: address of '%s' is out of 16-bit range (%lld)",
                      f->sym, (long long)a);
            return false;
        }
        uint32_t addr = (uint32_t)a & 0xFFFFu;
        if (f->kind == FIX_ABS16) {
            if (f->off + 1 >= c->img.len) {
                tz80_err(c->diag, f->line, "Z80: internal fixup out of range");
                return false;
            }
            c->img.data[f->off] = (uint8_t)(addr & 0xFF);
            c->img.data[f->off + 1] = (uint8_t)(addr >> 8);
        } else if (f->kind == FIX_ABS_LO) {
            if (f->off >= c->img.len) return false;
            c->img.data[f->off] = (uint8_t)(addr & 0xFF);
        } else if (f->kind == FIX_ABS_HI) {
            if (f->off >= c->img.len) return false;
            c->img.data[f->off] = (uint8_t)(addr >> 8);
        }
    }
    return true;
}

// sites を増分の 4 ビット列にして（0xE で 14 ずつ、0xF で終端）、
// 上位ニブル・下位ニブルの順に 1 バイトへ詰めて img の末尾に足す
static bool z80_lookup_addr(tz80_ctx_t *c, const char *name, uint32_t *out) {
    uint32_t sv = 0;
    if (sgcc_link_symbol(c->link_script, name, &sv)) {
        *out = sv;
        return true;
    }
    sym_t *s = sym_find(c, name);
    if (!s || !s->defined) return false;
    if (s->chunk >= 0 && s->chunk < c->n_chunks)
        *out = c->chunks[s->chunk].vma + s->chunk_off;
    else
        *out = s->addr;
    return true;
}

static bool emit_linked_z80(tz80_ctx_t *c, const char *out_path) {
    if (!sgcc_link_layout(c->link_script, c->chunks, c->n_chunks, c->diag))
        return false;
    const uint32_t fixed_end = 0x0100u + 3u + (uint32_t)ZP_USAGE;
    const uint32_t max_end_limit = 0xFE00u; // ファイルは 0x100..0xFDFF（0xFD00 バイト）
    uint32_t max_end = fixed_end;
    const sgcc_link_output_t *outs = sgcc_link_outputs(c->link_script, NULL);
    int nouts = 0;
    (void)sgcc_link_outputs(c->link_script, &nouts);
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        if (ch->vma < fixed_end) {
            tz80_err(c->diag, 0,
                     "Z80: section '%s' at 0x%04X overlaps the CP/M header/work area (0x0100..0x%04X)",
                     ch->owner ? ch->owner : ch->name, (unsigned)ch->vma,
                     (unsigned)(fixed_end - 1u));
            return false;
        }
        uint64_t end = (uint64_t)ch->vma + ch->size;
        if (end > 0x10000u) {
            tz80_err(c->diag, 0, "Z80: section '%s' overflows the 16-bit address space",
                     ch->owner ? ch->owner : ch->name);
            return false;
        }
        if (end > max_end) max_end = (uint32_t)end;
    }
    if (max_end > max_end_limit) {
        tz80_err(c->diag, 0, "Z80: .COM image is too large (%lu bytes)",
                 (unsigned long)(max_end - 0x0100u));
        return false;
    }
    uint32_t file_len = max_end - 0x0100u;
    uint8_t *buf = (uint8_t *)calloc(1, file_len > 0 ? file_len : 1);
    if (!buf) { tz80_err(c->diag, 0, "Z80: out of memory"); return false; }
    // 固定の頭（JP __start + 32 バイト仕事場）と、各出力セクションの FILL
    memcpy(buf, c->img.data + 0x0100u, fixed_end - 0x0100u);
    for (int i = 0; i < nouts; i++) {
        if (outs[i].fill == 0 || outs[i].size == 0) continue;
        uint64_t end = (uint64_t)outs[i].vma + outs[i].size;
        if (outs[i].vma < 0x0100u || end > max_end) continue;
        memset(buf + (outs[i].vma - 0x0100u), outs[i].fill, outs[i].size);
    }
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        uint32_t old = c->chunk_old[i];
        if ((uint64_t)old + ch->size > c->img.len) {
            tz80_err(c->diag, 0, "Z80: internal chunk range error");
            free(buf); return false;
        }
        memcpy(buf + (ch->vma - 0x0100u), c->img.data + old, ch->size);
    }
    for (int i = 0; i < c->n_fixes; i++) {
        fix_t *f = fix_at(c, i);
        uint32_t addr = 0;
        bool found = z80_lookup_addr(c, f->sym, &addr);
        if (!found && f->sym) {
            const char *alias = NULL;
            if (strcmp(f->sym, "malloc") == 0 || strcmp(f->sym, "calloc") == 0 ||
                strcmp(f->sym, "realloc") == 0 || strcmp(f->sym, "__sgx_ms") == 0 ||
                strcmp(f->sym, "__sgcc_get_fpscr") == 0)
                alias = "__tz80_ret_zero";
            else if (strcmp(f->sym, "free") == 0 || strcmp(f->sym, "__sgcc_set_fpscr") == 0)
                alias = "__tz80_noop";
            else if (strcmp(f->sym, "__sgx_read_file") == 0 ||
                     strcmp(f->sym, "__sgx_write_file") == 0 ||
                     strcmp(f->sym, "remove") == 0 || strcmp(f->sym, "rename") == 0)
                alias = "__tz80_ret_err";
            if (alias) found = z80_lookup_addr(c, alias, &addr);
        }
        if (!found) {
            tz80_err(c->diag, f->line, "Z80: undefined reference to '%s'",
                     f->sym ? f->sym : "");
            free(buf); return false;
        }
        int64_t a = (int64_t)addr + (int64_t)f->addend;
        uint32_t loc = (f->chunk >= 0 && f->chunk < c->n_chunks)
            ? c->chunks[f->chunk].vma + f->chunk_off : f->chunk_off;
        if (f->kind == FIX_BR8) {
            int64_t diff = a - (int64_t)(loc + 1u);
            if (diff < -128 || diff > 127) {
                tz80_err(c->diag, f->line,
                         "Z80: relative branch to '%s' is out of range (%lld bytes)",
                         f->sym, (long long)diff);
                free(buf); return false;
            }
            if (loc < 0x0100u || loc >= max_end) {
                tz80_err(c->diag, f->line, "Z80: internal fixup out of range");
                free(buf); return false;
            }
            buf[loc - 0x0100u] = (uint8_t)(diff & 0xFF);
            continue;
        }
        if (a < 0 || a > 0xFFFF) {
            tz80_err(c->diag, f->line,
                     "Z80: address of '%s' is out of 16-bit range (%lld)",
                     f->sym, (long long)a);
            free(buf); return false;
        }
        uint32_t v = (uint32_t)a & 0xFFFFu;
        if (loc < 0x0100u || loc >= max_end) {
            tz80_err(c->diag, f->line, "Z80: internal fixup out of range");
            free(buf); return false;
        }
        if (f->kind == FIX_ABS16) {
            if (loc + 1u >= max_end) {
                tz80_err(c->diag, f->line, "Z80: internal fixup out of range");
                free(buf); return false;
            }
            buf[loc - 0x0100u] = (uint8_t)(v & 0xFFu);
            buf[loc - 0x0100u + 1u] = (uint8_t)(v >> 8);
        } else if (f->kind == FIX_ABS_LO) {
            buf[loc - 0x0100u] = (uint8_t)(v & 0xFFu);
        } else if (f->kind == FIX_ABS_HI) {
            buf[loc - 0x0100u] = (uint8_t)(v >> 8);
        }
    }
    FILE *fp = fopen(out_path, "wb");
    bool ok = true;
    if (!fp) {
        tz80_err(c->diag, 0, "Z80: cannot open '%s' for writing", out_path);
        ok = false;
    } else {
        if (file_len > 0 && fwrite(buf, 1, file_len, fp) != file_len) ok = false;
        fclose(fp);
    }
    free(buf);
    return ok;
}

static void free_z80_ctx(tz80_ctx_t *c) {
    if (c->vm) { sgcc_vm_free(c->vm); c->vm = NULL; }
    zo_free(c);
    for (int i = 0; i < c->n_syms; i++) free(c->syms[i].name);
    free(c->syms);
    for (int i = 0; i < c->n_fix_blk; i++) free(c->fix_blk[i]);
    free(c->fix_blk);
    sgcc_intern_free(&c->names);
    free(c->sw);
    free(c->img.data);
    free(c->chunks);
    free(c->chunk_old);
    sgcc_link_free(c->link_script);
}


static bool tz80_is_builtin_sym(const char *n) {
    static const char *const names[] = {
        "putchar", "puts", "putint", "strlen", "strcmp", "strcpy",
        "strncpy", "memcpy", "memset", "memcmp", "exit", "abort", NULL
    };
    for (int i = 0; names[i]; i++) if (strcmp(n, names[i]) == 0) return true;
    return strncmp(n, "gfx_", 4) == 0;
}
static bool tz80_is_internal_sym(const char *n) {
    if (n[0] == '.') return true;
    if (strncmp(n, "__tz80_", 7) == 0) return true;
    if (strncmp(n, "__z80_", 6) == 0) return true;
    if (strncmp(n, "__sgcc_vm", 9) == 0) return true;
    if (strcmp(n, "__stack_top") == 0 || strcmp(n, "__hw_stack_top") == 0) return true;
    if (strcmp(n, "__bdos") == 0) return true;
    return false;
}
static const char *tz80_alias_sym(const sgcc_unit_t *u, const char *s) {
    if (!s) return s;
    const char *const lc = sgcc_libc_ref(u, s); // malloc・ファイルはリンクで足す
    if (lc != NULL) return lc;
    if (strcmp(s, "__sgx_ms") == 0 || strcmp(s, "__sgcc_get_fpscr") == 0)
        return "__tz80_ret_zero";
    if (strcmp(s, "__sgcc_set_fpscr") == 0)
        return "__tz80_noop";
    return s;
}
static sgcc_obj_t *tz80_find_global(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u ? u->globals : NULL; g; g = g->next)
        if (g->name && strcmp(g->name, name) == 0) return g;
    return NULL;
}
static bool emit_object_z80(tz80_ctx_t *c, uint8_t **out_data, uint32_t *out_len) {
    if (!out_data || !out_len) return false;
    *out_data = NULL; *out_len = 0;
    int nch = c->n_chunks;
    int *csec = (int *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(int));
    uint32_t *coff = (uint32_t *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(uint32_t));
    if (!csec || !coff) {
        tz80_err(c->diag, 0, "Z80: out of memory");
        free(csec); free(coff); return false;
    }
    sgcc_elf_module_t *m = sgcc_elf_module_new(SGCC_ELF_MACHINE_Z80, 0, false, c->diag);
    if (!m) { free(csec); free(coff); return false; }
    bool ok = true;
    for (int i = 0; i < nch && ok; i++) {
        const char *nm = c->chunks[i].name ? c->chunks[i].name : ".text";
        bool is_bss = strncmp(nm, ".bss", 4) == 0;
        int sec = sgcc_elf_module_add_section(m, nm, c->chunks[i].align, is_bss, c->diag);
        if (sec < 0) { ok = false; break; }
        uint32_t sz = c->chunks[i].size, old = c->chunk_old[i];
        if ((uint64_t)old + sz > c->img.len) {
            tz80_err(c->diag, 0, "Z80: internal chunk range error"); ok = false; break;
        }
        const uint8_t *src = is_bss ? NULL : c->img.data + old;
        uint32_t off = sgcc_elf_module_reserve(m, sec, sz, c->chunks[i].align, src, c->diag);
        if (c->diag->has_error) { ok = false; break; }
        csec[i] = sec; coff[i] = off;
    }
    for (int i = 0; i < c->n_syms && ok; i++) {
        sym_t *s = &c->syms[i];
        if (!s->defined || !s->name || !*s->name) continue;
        int sec = -1;
        uint32_t val = s->addr;
        if (s->chunk >= 0 && s->chunk < nch) {
            sec = csec[s->chunk]; val = coff[s->chunk] + s->chunk_off;
        }
        int bind, type; uint32_t sz = 0;
        const char *nm = s->name;
        sgcc_obj_t *g = tz80_find_global(c->unit, nm);
        if (sec < 0 || nm[0] == '.') {
            bind = SGCC_ELFB_LOCAL; type = SGCC_ELFT_NOTYPE;
            if (g && !g->is_func && g->ty) {
                type = SGCC_ELFT_OBJECT; sz = g->ty->size > 0 ? (uint32_t)g->ty->size : 0u;
            }
        } else if (g && g->is_func && g->is_defined) {
            bind = g->is_static ? SGCC_ELFB_LOCAL : SGCC_ELFB_GLOBAL;
            type = SGCC_ELFT_FUNC;
        } else if (g && !g->is_func && !g->is_extern) {
            bind = g->is_static ? SGCC_ELFB_LOCAL : SGCC_ELFB_GLOBAL;
            type = SGCC_ELFT_OBJECT; sz = g->ty && g->ty->size > 0 ? (uint32_t)g->ty->size : 0u;
        } else if (tz80_is_internal_sym(nm)) {
            bind = SGCC_ELFB_LOCAL; type = SGCC_ELFT_NOTYPE;
        } else if (tz80_is_builtin_sym(nm)) {
            bind = SGCC_ELFB_WEAK; type = SGCC_ELFT_FUNC;
        } else {
            bind = SGCC_ELFB_LOCAL; type = SGCC_ELFT_NOTYPE;
        }
        if (sec < 0) val = s->addr;
        if (!sgcc_elf_module_add_symbol(m, nm, sec, val, sz, bind, type, c->diag)) { ok = false; break; }
    }
    for (int i = 0; i < c->n_fixes && ok; i++) {
        fix_t *f = fix_at(c, i);
        int ch = f->chunk; uint32_t choff = f->chunk_off;
        if (ch < 0 || ch >= nch) {
            ch = -1;
            for (int k = 0; k < nch; k++) {
                uint32_t st = c->chunk_old[k], en = st + c->chunks[k].size;
                if (f->off >= st && f->off < en) { ch = k; choff = f->off - st; break; }
            }
        }
        if (ch < 0) {
            // 固定の CP/M-80 先頭（0x0100 の JP と作業場）はオブジェクトに出さない
            if (f->off < (uint32_t)(0x100 + 3 + ZP_USAGE)) continue;
            tz80_err(c->diag, 0, "Z80: fixup at 0x%X is not in any section", (unsigned)f->off);
            ok = false; break;
        }
        uint32_t type;
        switch (f->kind) {
        case FIX_ABS16: type = SGCC_ELF_R_Z80_16; break;
        case FIX_ABS_LO: type = SGCC_ELF_R_Z80_8; break;
        case FIX_ABS_HI: type = SGCC_ELF_R_Z80_ABS_HI; break;
        case FIX_BR8: type = SGCC_ELF_R_Z80_BR8; break;
        default: tz80_err(c->diag, 0, "Z80: unsupported fixup kind in object"); ok = false; break;
        }
        if (!ok) break;
        const char *sym = tz80_alias_sym(c->unit, f->sym);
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

static bool tz80_emit_impl(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                           const char *out_path, uint8_t **out_data,
                           uint32_t *out_len, sgcc_diag_t *diag) {
    tz80_cpu_t cpu;
    if (!parse_cpu_opts(opts, &cpu, diag)) return false;
    tz80_ctx_t c;
    memset(&c, 0, sizeof c);
    c.unit = unit;
    c.diag = diag;
    c.opts = opts;
    c.cpu = cpu;
    c.cur_chunk = -1;
    c.object_mode = (opts && opts->emit_object) ? true : false;
    if (!c.object_mode && opts && opts->linker_script) {
        c.link_mode = true;
        c.link_script = sgcc_link_parse_file(opts->linker_script, diag);
        if (!c.link_script) {
            free_z80_ctx(&c);
            return false;
        }
    }

    // アドレス = ファイル先頭からのオフセットにするため、0x0000..0x00FF を
    // ダミーで置く。実際にファイルへ書くのは 0x0100 から。
    for (int i = 0; i < 0x100; i++) b8(&c.img, 0);
    sym_define(&c, "__bdos", 5); // CP/M の BDOS 入口

    // 0x0100: JP __start、0x0103..0x0122: 32 バイトの作業場
    b8(&c.img, 0xC3u);
    emit_abs16(&c, "__start", 0);
    for (int i = 0; i < ZP_USAGE; i++) b8(&c.img, 0);

    // main を探す
    sgcc_obj_t *main_fn = NULL;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && strcmp(g->name, "main") == 0) {
            main_fn = g;
            break;
        }
    }
    if (!main_fn && !c.object_mode) {
        tz80_err(diag, 0, "Z80: main() is not defined");
        free_z80_ctx(&c);
        return false;
    }
    int main_arg_total = 0;
    for (sgcc_obj_t *p = main_fn ? main_fn->params : NULL; p; p = p->next) {
        int sz = param_size(&c, p->ty, 0);
        if (sz <= 0) {
            free_z80_ctx(&c);
            return false;
        }
        main_arg_total += sz;
        if (main_arg_total > 255) {
            tz80_err(diag, 0, "Z80: too many bytes of arguments to main");
            free_z80_ctx(&c);
            return false;
        }
    }
    const char *entry_sym = "main";
    if (unit->args_wrapper) {
        main_arg_total = 0; // __sgcc_start_main が main(argc, argv) を呼ぶ
        entry_sym = "__sgcc_start_main";
    }

    reach_t reach;
    build_reach(unit, &reach, c.object_mode);
    c.opt = ((opts != NULL) ? opts->opt_level : SGCC_O0);
    if (c.opt == SGCC_O0) {
        c.vm = sgcc_vm_build((sgcc_unit_t *)unit, reach.names, reach.n, diag);
    } else {
        (void)zo_begin(&c, reach.names, reach.n, entry_sym);
    }
    if (diag->has_error) { free(reach.names); free_z80_ctx(&c); return false; }
    if (c.vm && c.vm->ndescs > 0) {
        int dch = chunk_begin(&c, ".rodata", "__sgcc_vm_descs", 1, c.img.len);
        for (int i = 0; i < c.vm->ndescs; i++) {
            const sgcc_vm_desc_t *vd = &c.vm->descs[i];
            sym_define(&c, vd->sym, c.img.len);
            char body[300];
            snprintf(body, sizeof body, "__sgcc_vmfn_%s", vd->name);
            emit_abs16(&c, body, 0);
            b8(&c.img, (uint8_t)vd->nparams);
            for (int k = 0; k < vd->nparams && k < 16; k++)
                b8(&c.img, vd->param_sizes[k]);
        }
        chunk_end(&c, dch);
    }
    if (c.object_mode) {
        if (main_fn) {
            int ch = chunk_begin(&c, ".text.startup", "startup", 1, c.img.len);
            emit_startup(&c, main_arg_total, entry_sym);
            chunk_end(&c, ch);
        }
    } else {
        int ch = chunk_begin(&c, ".text", "startup", 1, c.img.len);
        emit_startup(&c, main_arg_total, entry_sym);
        chunk_end(&c, ch);
    }

    // 関数（定義されていて、main から届くもの。static は使われているものだけ）
    for (sgcc_obj_t *g = unit->globals; g && !diag->has_error; g = g->next) {
        if (!g->is_func || !g->is_defined) continue;
        if (!reach_has(&reach, g->name)) continue;
        int fch = chunk_begin(&c, (g->section && *g->section) ? g->section : ".text",
                              g->name, 1, c.img.len);
        const sgcc_vm_desc_t *vd = NULL;
        int vfi = -1;
        if (g->is_soft_rt && c.vm) {
            for (int i = 0; i < c.vm->ndescs; i++) {
                if (strcmp(c.vm->descs[i].name, g->name) == 0) {
                    vd = &c.vm->descs[i];
                    vfi = i;
                    break;
                }
            }
            if (!vd) {
                tz80_err(diag, 0, "Z80: soft runtime function '%s' was not compiled to VM",
                         g->name);
                break;
            }
        }
        const sgcc_sfn_t *pf = ((c.plan != NULL) ? sgcc_plan_find(c.plan, g->name) : NULL);
        if (vd) emit_vm_native_function(&c, g, vd, vfi);
        else if ((pf != NULL) && (!pf->old)) zo_function(&c, (int)(pf - c.plan->f));
        else emit_function(&c, g);
        chunk_end(&c, fch);
        sgcc_fn_emitted(unit, g);
    }
    free(reach.names);
    if (!diag->has_error) {
        int rch = chunk_begin(&c, ".text", "runtime", 1, c.img.len);
        emit_runtime_helpers(&c);
        if (c.plan != NULL) zo_emit_rt(&c);
        chunk_end(&c, rch);
    }
    if (diag->has_error) {
        free_z80_ctx(&c);
        return false;
    }

    // グローバル変数・文字列リテラル（初期値なしも 0 でファイルに含める）
    for (sgcc_obj_t *g = unit->globals; g && !diag->has_error; g = g->next) {
        if (g->is_func || g->is_extern) continue;
        int sz;
        if (ty_is_agg(g->ty) && g->ty->kind != TY_ARRAY && g->ty->kind != TY_FUNC) {
            sz = g->ty->size > 0 ? g->ty->size : 1;
        } else if (g->ty->kind == TY_ARRAY) {
            sz = g->ty->size > 0 ? g->ty->size : 1;
        } else {
            sz = alloc_type_size(&c, g->ty, 0);
        }
        if (sz <= 0) break;
        int al = (g->ty->align > 0) ? g->ty->align : 1;
        if (al > 2) al = 2;
        while (al > 1 && (c.img.len % (uint32_t)al) != 0) b8(&c.img, 0);
        int gch = chunk_begin(&c, obj_section_name(g), g->name, (uint32_t)al, c.img.len);
        g->sym_addr = c.img.len;
        sym_define(&c, g->name, g->sym_addr);
        int n = (g->has_init && g->init_len > 0) ? g->init_len : 0;
        if (n > sz) n = sz;
        for (int i = 0; i < n; i++)
            b8(&c.img, (g->init_data && g->init_data[i]) ? g->init_data[i] : 0);
        for (int i = n; i < sz; i++) b8(&c.img, 0);
        for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
            if (gr->offset < 0 || gr->offset + 2 > sz) {
                tz80_err(diag, 0, "Z80: bad data relocation offset");
                break;
            }
            uint32_t off = g->sym_addr + (uint32_t)gr->offset;
            fix_add(&c, FIX_ABS16, off, gr->sym_name, (int32_t)gr->addend);
        }
        chunk_end(&c, gch);
    }
    if (diag->has_error) {
        free_z80_ctx(&c);
        return false;
    }
    // C99 <errno.h> の errno（16bit int）と signal ハンドラ表
    {
        int ech = chunk_begin(&c, ".bss", "errno", 1, c.img.len);
        sym_define(&c, "errno", c.img.len);
        b8(&c.img, 0);
        b8(&c.img, 0);
        chunk_end(&c, ech);
        int sch = chunk_begin(&c, ".bss", "_sgcc_sig_tbl", 1, c.img.len);
        sym_define(&c, "_sgcc_sig_tbl", c.img.len);
        for (int si = 0; si < 32; si++) b8(&c.img, 0);
        chunk_end(&c, sch);
    }

    if (c.plan != NULL) zo_emit_bss(&c);
    if (c.vm && c.vm->ndescs > 0) {
        if (c.vm->bss_size > 0) {
            int vbch = chunk_begin(&c, ".bss", "__sgcc_vm_bss", 1, c.img.len);
            sym_define(&c, "__sgcc_vm_bss", c.img.len);
            for (uint32_t i = 0; i < c.vm->bss_size; i++) b8(&c.img, 0);
            chunk_end(&c, vbch);
        }
        int vsch = chunk_begin(&c, ".bss", "__sgcc_vm_stack", 1, c.img.len);
        sym_define(&c, "__sgcc_vm_stack", c.img.len);
        for (uint32_t i = 0; i < 512u; i++) b8(&c.img, 0);
        chunk_end(&c, vsch);
    }

    const uint32_t data_end = c.img.len;
    // ソフトウェアスタック（下向き。この末尾が __stack_top）
    if (!c.object_mode || main_fn) {
        const uint32_t sw_stack_size = 1024;
        int swch = chunk_begin(&c, ".bss", "__stack_top", 1, c.img.len);
        for (uint32_t i = 0; i < sw_stack_size; i++) b8(&c.img, 0);
        sym_define(&c, "__stack_top", c.img.len);
        chunk_end(&c, swch);
        // ハードウェアスタック（CALL/PUSH 用。別領域）
        const uint32_t hw_stack_size = 512;
        int hwch = chunk_begin(&c, ".bss", "__hw_stack_top", 1, c.img.len);
        for (uint32_t i = 0; i < hw_stack_size; i++) b8(&c.img, 0);
        sym_define(&c, "__hw_stack_top", c.img.len);
        // malloc のヒープの始まり。オブジェクトのときはリンクが全体の終わりを渡す
        if (!c.object_mode) sym_define(&c, "__bss_end", c.img.len);
        chunk_end(&c, hwch);
    }

    if (c.object_mode) {
        bool ok = emit_object_z80(&c, out_data, out_len);
        free_z80_ctx(&c);
        return ok;
    }

    if (c.link_mode) {
        bool ok = emit_linked_z80(&c, out_path);
        free_z80_ctx(&c);
        return ok;
    }
    if (!resolve_all_fixups(&c)) {
        free_z80_ctx(&c);
        return false;
    }
    if (c.img.len > 0xFE00u) {
        tz80_err(diag, 0, "Z80: .COM image is too large (%lu bytes)",
                  (unsigned long)(c.img.len - 0x100u));
        free_z80_ctx(&c);
        return false;
    }

    // -O1 / -Os は、末尾のスタック（0 でなくてよい）をファイルに入れない
    const uint32_t file_len = (((c.plan != NULL) ? data_end : c.img.len) - 0x100u);
    FILE *fp = fopen(out_path, "wb");
    bool ok = true;
    if (!fp) {
        tz80_err(diag, 0, "Z80: cannot open '%s' for writing", out_path);
        ok = false;
    } else {
        if (file_len > 0 &&
            fwrite(c.img.data + 0x100, 1, file_len, fp) != file_len)
            ok = false;
        fclose(fp);
    }
    free_z80_ctx(&c);
    return ok;
}

static bool tz80_emit_file(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                           const char *out_path, sgcc_diag_t *diag) {
    return tz80_emit_impl(unit, opts, out_path, NULL, NULL, diag);
}
static bool tz80_build_object(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                              uint8_t **out, uint32_t *out_len, sgcc_diag_t *diag) {
    return tz80_emit_impl(unit, opts, NULL, out, out_len, diag);
}

static const char *const k_z80_predefs[] = {
    "__SGCC_Z80__=1",
    "__Z80__=1",
    "__CPM80__=1",
    "__SGCC_CPM80__=1",
    "__SIZEOF_INT__=2",
    "__SIZEOF_LONG__=4",
    "__SIZEOF_POINTER__=2",
    "__CHAR_UNSIGNED__=1",
    NULL
};

const sgcc_target_t g_sgcc_target_z80 = {
    .name = "z80",
    .desc = "Zilog Z80 (CP/M-80 .COM)",
    .ptr_size = 2,
    .ptr_align = 2,
    .long_size = 4,
    .long_align = 2,
    .int_size = 2,
    .int_align = 2,
    .double_align = 2,
    .is_little_endian = true,
    .char_is_unsigned = true,
    .out_ext = ".com",
    .predef_macros = k_z80_predefs,
    .emit_file = tz80_emit_file,
    .emit_asm = NULL,
    .build_object = tz80_build_object,
};
