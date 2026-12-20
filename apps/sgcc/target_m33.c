// target_m33.c — ARM Cortex-M33 (ARMv8-M Mainline Thumb-2) バックエンド & .sgx 直出力
// 2026-12-14 (MIT License)
//   sgx_header_t (84B) + スタートアップ/最小ランタイム + .text (Thumb-2) + .rodata/.data + 再配置表
#include "sgcc.h"
#include "sgcc_link.h"
#include <sgx_api.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

// ---- 動的バイトバッファ ----
// 分岐とリテラルの読み出しの控え（-O1 / -Os。関数の終わりで短い形に直す）
enum { M33_IT_BW, M33_IT_BCC, M33_IT_CZ, M33_IT_TAB, M33_IT_LIT, M33_IT_ISL };
#define M33_NO_TGT 0xFFFFFFFFu
typedef struct {
    uint32_t off;  // 命令の位置
    uint32_t tgt;  // 飛び先（LIT は区切りの番号）
    uint32_t npos; // 縮めたあとの位置
    uint32_t lit;  // LIT: 語の位置
    int32_t idx;   // LIT: 語の番号、TAB: 表の始まり、ISL: 区切りの番号
    uint8_t kind;
    uint8_t reg;   // 条件、またはレジスタ
    uint16_t sz;
} m33_item_t;

typedef struct {
    uint8_t *data;
    uint32_t len, cap;
    m33_item_t *items;
    uint32_t n_items, cap_items;
    bool rec; // 分岐を埋めずに控える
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

static void m33_item_add(buf_t *b, uint32_t off, uint32_t tgt, int kind, int reg, int idx) {
    if (b->n_items >= b->cap_items) {
        const uint32_t nc = ((b->cap_items != 0) ? (b->cap_items * 2u) : 64u);
        m33_item_t *n = (m33_item_t *)realloc(b->items, nc * sizeof(*n));
        if (n == NULL) return;
        b->items = n;
        b->cap_items = nc;
    }
    m33_item_t *i = &b->items[b->n_items++];
    memset(i, 0, sizeof(*i));
    i->off = off;
    i->tgt = tgt;
    i->kind = (uint8_t)kind;
    i->reg = (uint8_t)reg;
    i->idx = idx;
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

static void align4(buf_t *b) {
    while (b->len & 3u) emit16(b, 0xBF00u); // NOP
}

static void align4_zero(buf_t *b) {
    buf_reserve(b, 4);
    while (b->len & 3u) b->data[b->len++] = 0;
}

// 倍精度の表の関数（24〜55 番）の数（2026-12-15）
#define N_MATH_STUBS 33

// ---- Thumb-2 エンコーダヘルパ ----
enum {
    COND_EQ = 0x0, COND_NE = 0x1, COND_CS = 0x2, COND_CC = 0x3,
    COND_MI = 0x4, COND_HI = 0x8, COND_LS = 0x9, COND_GE = 0xA,
    COND_LT = 0xB, COND_GT = 0xC, COND_LE = 0xD, COND_AL = 0xE
};

static uint32_t f32_bits(double v) { return sgcc_f64_to_f32_bits(v); }

// FPv5-SP 単精度 FPU ヘルパ (softfp: r0/r1 <-> s0/s1)
static void emit_i2f_r0(buf_t *b, bool is_unsigned) {
    emit32_inst(b, 0xEE00u, 0x0A10u); // VMOV s0, r0
    emit32_inst(b, 0xEEB8u, is_unsigned ? 0x0A40u : 0x0AC0u); // VCVT.F32.{U32,S32} s0, s0
    emit32_inst(b, 0xEE10u, 0x0A10u); // VMOV r0, s0
}

static void emit_f2i_r0(buf_t *b, bool is_unsigned) {
    emit32_inst(b, 0xEE00u, 0x0A10u); // VMOV s0, r0
    emit32_inst(b, is_unsigned ? 0xEEBCu : 0xEEBDu, 0x0AC0u); // VCVT.{U32,S32}.F32 s0, s0
    emit32_inst(b, 0xEE10u, 0x0A10u); // VMOV r0, s0
}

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

static void t_sub_reg_imm(buf_t *b, int rd, int rn, uint32_t imm) {
    if (imm == 0) {
        if (rd != rn) emit16(b, (uint16_t)(0x4600u | ((rd & 8) << 4) | (rn << 3) | (rd & 7)));
        return;
    }
    if (imm < 4096u) {
        t_subw(b, rd, rn, imm);
    } else {
        // r12 経由
        t_mov_imm32(b, 12, imm);
        // SUB.W Rd, Rn, R12 : 0xEBA0|Rn, (Rd<<8)|12
        emit32_inst(b, (uint16_t)(0xEBA0u | (uint16_t)rn), (uint16_t)(((uint16_t)rd << 8) | 12u));
    }
}

static void t_add_reg_imm(buf_t *b, int rd, int rn, uint32_t imm) {
    if (imm == 0) {
        if (rd != rn) emit16(b, (uint16_t)(0x4600u | ((rd & 8) << 4) | (rn << 3) | (rd & 7)));
        return;
    }
    if (imm < 4096u) {
        t_addw(b, rd, rn, imm);
    } else {
        t_mov_imm32(b, 12, imm);
        emit32_inst(b, (uint16_t)(0xEB00u | (uint16_t)rn), (uint16_t)(((uint16_t)rd << 8) | 12u));
    }
}

static void patch_bw(buf_t *b, uint32_t inst_off, uint32_t target_off, bool is_bl) {
    if (b->rec) {
        m33_item_add(b, inst_off, target_off, M33_IT_BW, 0, 0);
        return;
    }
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
    if (b->rec) {
        m33_item_add(b, inst_off, target_off, M33_IT_BCC, cond, 0);
        return;
    }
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

// ---- 再配置・パッチ管理 ----
typedef struct {
    uint32_t inst_off;
    char *sym_name;
    int32_t addend; // 絶対値・分岐の加算値、または branch==4 の旧アドレス
    int rt;         // LDR_LIT 用
    uint8_t branch; // 0=32-bit 絶対, 1=BL, 2=B.W, 3=Bcc.W, 4=この像の旧絶対アドレス
    uint8_t cond;   // branch==3 の条件
} sym_fixup_t;

typedef struct {
    uint32_t *offs;
    uint32_t n, cap;
} u32_vec_t;

static void u32_push(u32_vec_t *v, uint32_t x) {
    if (v->n >= v->cap) {
        uint32_t nc = v->cap ? v->cap * 2u : 64u;
        uint32_t *no = (uint32_t *)realloc(v->offs, nc * sizeof(uint32_t));
        if (!no) return;
        v->offs = no;
        v->cap = nc;
    }
    v->offs[v->n++] = x;
}

typedef struct {
    uint32_t inst_off;
    int rt;
    char *sym_name;
} lit_req_t;

typedef struct {
    const char *name;
    uint32_t addr;
} fn_label_t;

typedef struct {
    const char *name;
    uint32_t inst_off;
} fn_goto_t;

typedef struct {
    const sgcc_node_t *node;
    uint32_t j_off;
    bool is_default;
    bool is_tab; // j_off は表の項の番号
} sw_case_patch_t;

// 関数の後ろのプールに置く語
typedef struct {
    const char *name; // シンボル（NULL なら値そのもの）
    int32_t v;        // 値、またはシンボルに足す数
} m33_olit_t;

#define DF_N_THUNK 23 // 倍精度の表の 0〜22 番（四則・比較・変換）
#define M33_MAX_CASES 1024 // 入れ子の switch を合わせた case の数
#define M33_MAX_LABELS 256
#define M33_MAX_LOOPS 64

typedef struct {
    const sgcc_unit_t *unit;
    sgcc_diag_t *diag;
    buf_t img;
    u32_vec_t relocs;

    sym_fixup_t *call_fixups;
    int n_call_fixups, cap_call_fixups;

    // 関数内リテラルプール要求
    lit_req_t *lits;
    int n_lits, cap_lits;

    // 関数エピローグへの return ジャンプ
    u32_vec_t ret_jumps;

    // ループ/switch break・ループ continue スタック
    u32_vec_t break_jumps[M33_MAX_LOOPS];
    u32_vec_t cont_jumps[M33_MAX_LOOPS];
    bool is_switch_frame[M33_MAX_LOOPS];
    int loop_depth;

    // 関数内ラベル & goto
    fn_label_t labels[M33_MAX_LABELS];
    int n_labels;
    fn_goto_t gotos[M33_MAX_LABELS];
    int n_gotos;

    // switch case パッチ
    sw_case_patch_t sw_patches[M33_MAX_CASES + 16]; // 後ろの 16 は default の分
    int n_sw_patches;

    // 組み込みシンボルアドレス
    uint32_t addr_sgx_api_var;
    uint32_t addr_stdin_var;
    uint32_t addr_stdout_var;
    uint32_t addr_stderr_var;
    uint32_t addr_errno_var;
    uint32_t addr_sig_tbl;
    uint32_t addr_rt_puts;
    uint32_t addr_rt_putint;
    uint32_t addr_rt_putchar;
    uint32_t addr_rt_printf;
    uint32_t addr_rt_fprintf;
    uint32_t addr_rt_sprintf;
    uint32_t addr_rt_snprintf;
    uint32_t addr_rt_vsnprintf;
    uint32_t addr_rt_malloc;
    uint32_t addr_rt_calloc;
    uint32_t addr_rt_realloc;
    uint32_t addr_rt_free;
    uint32_t addr_rt_exit;
    uint32_t addr_rt_abort;
    uint32_t addr_rt_strlen;
    uint32_t addr_rt_strcmp;
    uint32_t addr_rt_strcpy;
    uint32_t addr_rt_strncpy;
    uint32_t addr_rt_memcpy;
    uint32_t addr_rt_memset;
    uint32_t addr_rt_memcmp;
    uint32_t addr_rt_fabs;
    uint32_t addr_rt_sqrt;
    uint32_t addr_rt_setjmp;
    uint32_t addr_rt_longjmp;
    uint32_t addr_rt_expect;
    uint32_t addr_rt_read_file;
    uint32_t addr_rt_write_file;
    uint32_t addr_rt_remove;
    uint32_t addr_rt_rename;
    uint32_t addr_rt_ms;
    uint32_t addr_rt_get_fpscr;
    uint32_t addr_rt_set_fpscr;
    uint32_t addr_rt_api;
    uint32_t addr_dtab_var;   // 倍精度の表（api->double_funcs が返す）
    uint32_t addr_rt_f2d;     // float -> double（表に無いので自前）
    uint32_t addr_rt_dfabs;   // fabs(double)
    uint32_t addr_rt_dmath[N_MATH_STUBS]; // 表の 23〜55 番へ飛ぶスタブ（k_math_stubs の順）
    uint32_t addr_rt_shl64;   // 64 ビットのシフト・除算（2026-12-15、long long）
    uint32_t addr_rt_lsr64;
    uint32_t addr_rt_asr64;
    uint32_t addr_rt_udiv64;
    uint32_t addr_rt_sdiv64;
    uint32_t cur_va_off;      // 可変長引数の先頭（r7 からのオフセット、__sgcc_va_start 用）

    const sgcc_type_t *cur_ret_ty;
    // 最適化つきの生成（sgcc_m33_opt.inc）
    int opt;              // -O の段
    bool rt_pool;         // 組み込みの関数を詰めて出している
    bool fo;              // いまの関数を最適化つきで組み立てている
    int fframe;           // フレームの大きさ（r7 はフレームの底）
    int tmax;             // 作業に使うレジスタの上限（r0〜r3）
    uint32_t used_regs, save_mask;
    bool has_fp, sp_moves, is_var;
    uint32_t cz_at;       // 直前の CMP rN, #0 のすぐ後ろ
    m33_olit_t *olits;
    int n_olits, cap_olits;
    u32_vec_t points, pool, pool_at;
    uint32_t df_used;     // 使った倍精度の表の番号
    uint32_t addr_rt_df[DF_N_THUNK];

    sgcc_obj_t *cur_sret;     // 構造体・共用体・複素数を返す関数の隠し戻り先引数

    // リンカースクリプト（-T）のときの断片
    bool link_mode;
    bool object_mode; // ELF オブジェクト出力（-c）
    sgcc_link_script_t *link_script;
    sgcc_link_chunk_t *chunks;
    uint32_t *chunk_old;
    int n_chunks, cap_chunks;
    uint32_t entry_off_old;
} m33_ctx_t;

static const char *m33_obj_section_name(const sgcc_obj_t *g) {
    if (g->section && *g->section) return g->section;
    if (g->name && strncmp(g->name, ".Lstr_", 6) == 0) return ".rodata";
    if (g->has_init) return ".data";
    return ".bss";
}
static int m33_chunk_add(m33_ctx_t *c, const char *name, const char *owner,
                         uint32_t align, uint32_t size, uint32_t old_start,
                         bool is_bss) {
    if (!c->link_mode && !c->object_mode) return -1;
    if (c->n_chunks >= c->cap_chunks) {
        int nc = c->cap_chunks ? c->cap_chunks * 2 : 32;
        sgcc_link_chunk_t *nch = (sgcc_link_chunk_t *)realloc(c->chunks, (size_t)nc * sizeof *nch);
        uint32_t *nold = (uint32_t *)realloc(c->chunk_old, (size_t)nc * sizeof *nold);
        if (!nch || !nold) {
            if (nch) c->chunks = nch;
            if (nold) c->chunk_old = nold;
            sgcc_error(c->diag, NULL, 0, "out of memory");
            return -1;
        }
        c->chunks = nch; c->chunk_old = nold; c->cap_chunks = nc;
    }
    int idx = c->n_chunks++;
    memset(&c->chunks[idx], 0, sizeof c->chunks[idx]);
    c->chunks[idx].name = name;
    c->chunks[idx].owner = owner;
    c->chunks[idx].align = align < 1 ? 1 : align;
    c->chunks[idx].size = size;
    c->chunks[idx].is_bss = is_bss;
    c->chunk_old[idx] = old_start;
    return idx;
}

static void add_abs_fixup(m33_ctx_t *c, uint32_t off, const char *name, int32_t addend) {
    if (c->n_call_fixups >= c->cap_call_fixups) {
        int nc = c->cap_call_fixups ? c->cap_call_fixups * 2 : 64;
        sym_fixup_t *nf = (sym_fixup_t *)realloc(c->call_fixups, (size_t)nc * sizeof(sym_fixup_t));
        if (!nf) return;
        c->call_fixups = nf;
        c->cap_call_fixups = nc;
    }
    size_t l = strlen(name);
    char *cp = (char *)malloc(l + 1);
    if (cp) memcpy(cp, name, l + 1);
    c->call_fixups[c->n_call_fixups].inst_off = off;
    c->call_fixups[c->n_call_fixups].sym_name = cp;
    c->call_fixups[c->n_call_fixups].addend = addend;
    c->call_fixups[c->n_call_fixups].rt = 0;
    c->call_fixups[c->n_call_fixups].branch = 0;
    c->call_fixups[c->n_call_fixups].cond = 0;
    c->n_call_fixups++;
    u32_push(&c->relocs, off);
}

static void add_call_fixup(m33_ctx_t *c, uint32_t inst_off, const char *name) {
    if (c->n_call_fixups >= c->cap_call_fixups) {
        int nc = c->cap_call_fixups ? c->cap_call_fixups * 2 : 64;
        sym_fixup_t *nf = (sym_fixup_t *)realloc(c->call_fixups, (size_t)nc * sizeof(sym_fixup_t));
        if (!nf) return;
        c->call_fixups = nf;
        c->cap_call_fixups = nc;
    }
    size_t l = strlen(name);
    char *cp = (char *)malloc(l + 1);
    if (cp) memcpy(cp, name, l + 1);
    c->call_fixups[c->n_call_fixups].inst_off = inst_off;
    c->call_fixups[c->n_call_fixups].sym_name = cp;
    c->call_fixups[c->n_call_fixups].addend = 0;
    c->call_fixups[c->n_call_fixups].rt = 0;
    c->call_fixups[c->n_call_fixups].branch = 1;
    c->call_fixups[c->n_call_fixups].cond = 0;
    c->n_call_fixups++;
}

static sym_fixup_t *add_fixup_slot(m33_ctx_t *c) {
    if (c->n_call_fixups >= c->cap_call_fixups) {
        int nc = c->cap_call_fixups ? c->cap_call_fixups * 2 : 64;
        sym_fixup_t *nf = (sym_fixup_t *)realloc(c->call_fixups, (size_t)nc * sizeof(sym_fixup_t));
        if (!nf) return NULL;
        c->call_fixups = nf;
        c->cap_call_fixups = nc;
    }
    sym_fixup_t *f = &c->call_fixups[c->n_call_fixups++];
    memset(f, 0, sizeof *f);
    return f;
}

// 外部シンボルへの分岐（branch: 1=BL, 2=B.W, 3=Bcc.W）。addend は目標に足す。
static void add_branch_fixup(m33_ctx_t *c, uint32_t inst_off, const char *name,
                             int32_t addend, int branch, int cond) {
    if (!name || !*name) return;
    sym_fixup_t *f = add_fixup_slot(c);
    if (!f) return;
    size_t l = strlen(name);
    char *cp = (char *)malloc(l + 1);
    if (cp) memcpy(cp, name, l + 1);
    f->inst_off = inst_off;
    f->sym_name = cp;
    f->addend = addend;
    f->branch = (uint8_t)branch;
    f->cond = (uint8_t)cond;
}

// インラインアセンブラ内のラベルなど、この像の旧オフセットを指す絶対値の語。
// branch==4 として旧アドレスを addend に持ち、リンク時にも写し先へ直せる。
static void add_local_abs_fixup(m33_ctx_t *c, uint32_t word_off, uint32_t old_addr) {
    sym_fixup_t *f = add_fixup_slot(c);
    if (!f) return;
    f->inst_off = word_off;
    f->sym_name = NULL;
    f->addend = (int32_t)old_addr;
    f->branch = 4;
    u32_push(&c->relocs, word_off);
}

// シンボルの絶対アドレスを rt に読み込む。関数末尾のリテラルプールは大きな関数で
// LDR.W [pc, #imm12] の届く範囲（±4KB）を超えるので、その場にリテラルを置いて短い
// 分岐で飛ばす（2026-12-15。math_tbl で形式文字列のポインタが壊れたため）
//   align4
//   LDR.W rt, [pc, #4]   ; = すぐ後ろの .word
//   B.W   直後          ; リテラルを飛ばす
//   .word  シンボル（再配置）
static char *dup_name(const char *s) {
    const size_t n = (strlen(s) + 1u);
    char *p = (char *)malloc(n);
    if (p != NULL) memcpy(p, s, n);
    return p;
}

static void o_load_lit(m33_ctx_t *c, int rd, const char *name, int32_t v);
static void o_addi(m33_ctx_t *c, int rd, int rn, int32_t k);
static void o_set(m33_ctx_t *c, int rd, int cond);
static bool o_fits(const sgcc_type_t *from, const sgcc_type_t *to);
static bool o_is_32(const sgcc_type_t *t);

static void emit_load_sym_addr(m33_ctx_t *c, int rt, const char *sym_name) {
    if (c->fo) {
        o_load_lit(c, rt, sym_name, 0);
        return;
    }
    if (c->rt_pool) { // 組み込みの関数は短いので、すぐ後ろのプールで届く
        if (c->n_lits >= c->cap_lits) {
            const int nc = ((c->cap_lits != 0) ? (c->cap_lits * 2) : 16);
            lit_req_t *nl = (lit_req_t *)realloc(c->lits, (size_t)nc * sizeof(*nl));
            if (nl == NULL) return;
            c->lits = nl;
            c->cap_lits = nc;
        }
        c->lits[c->n_lits].inst_off = c->img.len;
        c->lits[c->n_lits].rt = rt;
        c->lits[c->n_lits].sym_name = dup_name(sym_name);
        c->n_lits++;
        emit32_inst(&c->img, 0xF8DFu, 0u);
        return;
    }
    align4(&c->img);
    emit32_inst(&c->img, 0xF8DFu, (uint16_t)((uint16_t)(rt << 12) | 4u));
    uint32_t b_off = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W after（あとで埋める）
    uint32_t lit_off = c->img.len;
    emit32_le(&c->img, 0u);
    add_abs_fixup(c, lit_off, sym_name, 0);
    patch_bw(&c->img, b_off, c->img.len, false);
}

// リテラルプールを現在位置へ掃き出し、絶対アドレス用 fixup (is_call=false) を登録
static void flush_literal_pool(m33_ctx_t *c) {
    if (c->n_lits == 0) return;
    align4(&c->img);
    for (int i = 0; i < c->n_lits; i++) {
        uint32_t lit_off = c->img.len;
        emit32_le(&c->img, 0);
        patch_ldr_pc(&c->img, c->lits[i].inst_off, lit_off, c->lits[i].rt);
        // 絶対アドレス解決用に call_fixups 配列を共用（is_call=false）
        if (c->n_call_fixups >= c->cap_call_fixups) {
            int nc = c->cap_call_fixups ? c->cap_call_fixups * 2 : 64;
            sym_fixup_t *nf = (sym_fixup_t *)realloc(c->call_fixups, (size_t)nc * sizeof(sym_fixup_t));
            if (!nf) return;
            c->call_fixups = nf;
            c->cap_call_fixups = nc;
        }
        sym_fixup_t *lf = add_fixup_slot(c);
        if (!lf) return;
        lf->inst_off = lit_off;
        lf->sym_name = c->lits[i].sym_name; // 所有権移譲
        lf->addend = 0;
        lf->branch = 0;
        u32_push(&c->relocs, lit_off);
    }
    c->n_lits = 0;
}

// ---- コード生成本体 ----
static void gen_expr(m33_ctx_t *c, const sgcc_node_t *n);
static void gen_stmt(m33_ctx_t *c, const sgcc_node_t *n);

// ---- 倍精度 double（2026-12-14）----
// double の値は r0（下位）: r1（上位）の 2 本で運ぶ（AAPCS の softfp と同じ）。演算はファームの
// double_funcs の表（RP2350 DCP を使う pico_double の版、並びは sdk/sgx/include/sgx_dfuncs.inc）を呼ぶ。
// 表の関数は AAPCS に従い r0〜r3・r12・lr を壊す。式の途中の値はスタックに置いてあるので困らない。
enum {
    DF_DADD = 0, DF_DDIV = 1, DF_DMUL = 2, DF_DRSUB = 3, DF_DSUB = 4,
    DF_DCMPEQ = 8, DF_DCMPLT = 9, DF_DCMPLE = 10,
    DF_I2D = 14, DF_L2D = 15, DF_UI2D = 16, DF_UL2D = 17,
    DF_D2IZ = 18, DF_D2LZ = 19, DF_D2UIZ = 20, DF_D2ULZ = 21, DF_D2F = 22,
    DF_SQRT = 23, DF_COS = 24, DF_SIN = 25, DF_TAN = 26, DF_ATAN2 = 27,
    DF_EXP = 28, DF_LOG = 29, DF_LDEXP = 30, DF_COPYSIGN = 31, DF_TRUNC = 32,
    DF_FLOOR = 33, DF_CEIL = 34, DF_ROUND = 35, DF_ASIN = 36, DF_ACOS = 37,
    DF_ATAN = 38, DF_SINH = 39, DF_COSH = 40, DF_TANH = 41, DF_ASINH = 42,
    DF_ACOSH = 43, DF_ATANH = 44, DF_EXP2 = 45, DF_LOG2 = 46, DF_LOG10 = 47,
    DF_POW = 48, DF_HYPOT = 49, DF_CBRT = 50, DF_FMOD = 51, DF_REMAINDER = 52,
    DF_EXPM1 = 53, DF_LOG1P = 54, DF_FMA = 55,
    DF_NEED = 56 // これより表が短いファームでは使わない（ABI 1.1 以降は全部ある）
};

// 倍精度の表の関数へ飛ぶスタブの並び（番号は sgx_dfuncs.inc と同じ）
static const struct {
    const char *name;
    int idx;
} k_math_stubs[N_MATH_STUBS] = {
    {"sqrt", DF_SQRT}, {"cos", DF_COS}, {"sin", DF_SIN}, {"tan", DF_TAN},
    {"atan2", DF_ATAN2}, {"exp", DF_EXP}, {"log", DF_LOG}, {"ldexp", DF_LDEXP},
    {"copysign", DF_COPYSIGN}, {"trunc", DF_TRUNC}, {"floor", DF_FLOOR},
    {"ceil", DF_CEIL}, {"round", DF_ROUND}, {"asin", DF_ASIN},
    {"acos", DF_ACOS}, {"atan", DF_ATAN}, {"sinh", DF_SINH},
    {"cosh", DF_COSH}, {"tanh", DF_TANH}, {"asinh", DF_ASINH},
    {"acosh", DF_ACOSH}, {"atanh", DF_ATANH}, {"exp2", DF_EXP2},
    {"log2", DF_LOG2}, {"log10", DF_LOG10}, {"pow", DF_POW},
    {"hypot", DF_HYPOT}, {"cbrt", DF_CBRT}, {"fmod", DF_FMOD},
    {"remainder", DF_REMAINDER}, {"expm1", DF_EXPM1}, {"log1p", DF_LOG1P},
    {"fma", DF_FMA}};

static const sgcc_type_t k_ty_double = {.kind = TY_DOUBLE, .size = 8, .align = 8};
static const sgcc_type_t k_ty_int = {.kind = TY_INT, .size = 4, .align = 4};
static const sgcc_type_t k_ty_i64 = {.kind = TY_LLONG, .size = 8, .align = 8, .is_unsigned = false};
static const sgcc_type_t k_ty_u64 = {.kind = TY_LLONG, .size = 8, .align = 8, .is_unsigned = true};

// 64 ビット整数（long long）のランタイム（2026-12-15）。arm-none-eabi-as で組んで
// バイト列にした（位置に依らない。分岐はみな後ろ向き・近距离）。入力は r0:r1（と r2:r3）、
// 出力は r0:r1（と r2:r3）。sdiv64 の中の BL udiv64 だけは置いたときに直す。
static const uint16_t k_shl64_code[] = {
    0x2A00u, 0xD014u, 0x2A20u, 0xD209u, 0x2320u, 0x1A9Bu, 0xFA30u, 0xF303u,
    0xFA11u, 0xF102u, 0x4319u, 0xFA10u, 0xF002u, 0xE008u, 0x2A40u, 0xD204u,
    0x3A20u, 0xFA10u, 0xF102u, 0x2000u, 0xE001u, 0x2000u, 0x2100u, 0x4770u};
static const uint16_t k_lsr64_code[] = {
    0x2A00u, 0xD014u, 0x2A20u, 0xD209u, 0x2320u, 0x1A9Bu, 0xFA11u, 0xF303u,
    0xFA30u, 0xF002u, 0x4318u, 0xFA31u, 0xF102u, 0xE008u, 0x2A40u, 0xD204u,
    0x3A20u, 0xFA31u, 0xF002u, 0x2100u, 0xE001u, 0x2000u, 0x2100u, 0x4770u};
static const uint16_t k_asr64_code[] = {
    0x2A00u, 0xD014u, 0x2A20u, 0xD209u, 0x2320u, 0x1A9Bu, 0xFA11u, 0xF303u,
    0xFA30u, 0xF002u, 0x4318u, 0xFA51u, 0xF102u, 0xE008u, 0x2A40u, 0xD204u,
    0x3A20u, 0xFA51u, 0xF002u, 0x17C9u, 0xE001u, 0x17C8u, 0x4601u, 0x4770u};
static const uint16_t k_udiv64_code[] = {
    0xB4F0u, 0x2400u, 0x2500u, 0x2600u, 0x2700u, 0xF04Fu, 0x0C40u, 0x1924u,
    0x416Du, 0x1800u, 0x4149u, 0x4176u, 0x417Fu, 0x429Fu, 0xD802u, 0xD304u,
    0x4296u, 0xD302u, 0x1AB6u, 0x419Fu, 0x3401u, 0xF1BCu, 0x0C01u, 0xD1EEu,
    0x4620u, 0x4629u, 0x4632u, 0x463Bu, 0xBCF0u, 0x4770u};
static const uint16_t k_sdiv64_code[] = {
    0xB570u, 0x0FCCu, 0x0FDDu, 0x2C00u, 0xD006u, 0xEA6Fu, 0x0000u, 0xEA6Fu,
    0x0101u, 0x3001u, 0x2600u, 0x4171u, 0x2D00u, 0xD006u, 0xEA6Fu, 0x0202u,
    0xEA6Fu, 0x0303u, 0x3201u, 0x2600u, 0x4173u, 0xF000u, 0xD000u, 0x4626u,
    0x406Eu, 0xD006u, 0x2500u, 0xEA6Fu, 0x0000u, 0xEA6Fu, 0x0101u, 0x3001u,
    0x4169u, 0x2C00u, 0xD006u, 0x2500u, 0xEA6Fu, 0x0202u, 0xEA6Fu, 0x0303u,
    0x3201u, 0x416Bu, 0xE8BDu, 0x4070u, 0x4770u};

static void emit_u16_code(m33_ctx_t *c, const uint16_t *code, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) emit16(&c->img, code[i]);
}

static bool ty_is_dbl(const sgcc_type_t *t) { return t && t->kind == TY_DOUBLE; }
static bool ty_is_i64(const sgcc_type_t *t) { return t && t->kind == TY_LLONG; }
static bool ty_two_words(const sgcc_type_t *t) { return ty_is_dbl(t) || ty_is_i64(t); }

// 実行系の可変長関数（printf など）は、ランタイムが AAPCS の並びを読むのでそのまま渡す
static bool is_builtin_variadic(const char *name) {
    if (!name) return false;
    return strcmp(name, "printf") == 0 || strcmp(name, "fprintf") == 0 ||
           strcmp(name, "sprintf") == 0 || strcmp(name, "snprintf") == 0 ||
           strcmp(name, "vsnprintf") == 0;
}
static bool ty_is_f32(const sgcc_type_t *t) { return t && t->kind == TY_FLOAT; }
static bool ty_is_aggr(const sgcc_type_t *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_UNION || t->kind == TY_ARRAY ||
                 t->kind == TY_FUNC || t->kind == TY_VOID || t->kind == TY_COMPLEX);
}
// 値で返すメモリ型（構造体・共用体・複素数）。呼ぶ側が隠しの返し場を 1 語で渡す。
static bool ty_is_byval_ret(const sgcc_type_t *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_UNION || t->kind == TY_COMPLEX);
}

static char *m33_dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static sgcc_obj_t *m33_new_hidden_local(sgcc_type_t *ty, const char *name) {
    sgcc_obj_t *o = (sgcc_obj_t *)calloc(1, sizeof(*o));
    if (!o) return NULL;
    o->name = m33_dup_str(name);
    o->ty = ty;
    o->is_local = true;
    return o;
}

// 構造体・共用体・複素数を返す関数の先頭に、隠しの返し場ポインタ仮引数を足す。
static sgcc_obj_t *m33_add_sret_param(sgcc_unit_t *u, sgcc_obj_t *fn,
                                      sgcc_type_t *ret) {
    sgcc_obj_t *h = m33_new_hidden_local(sgcc_ty_ptr(u, ret), ".Lm33_sret");
    if (!h) return NULL;
    // fn->params は宣言の逆順（末尾が第 1 引数）。末尾に足すと第 1 引数になる。
    if (fn->params) {
        sgcc_obj_t *t = fn->params;
        while (t->next) t = t->next;
        t->next = h;
    } else {
        if (fn->locals) {
            sgcc_obj_t *t = fn->locals;
            while (t->next) t = t->next;
            t->next = h;
        } else {
            fn->locals = h;
        }
        fn->params = h;
    }
    return h;
}

// 構造体・共用体・複素数を返す呼び出しごとに、呼ぶ側のフレームに返し場の局所を作る。
static void m33_scan_call_rets(sgcc_obj_t *fn, sgcc_node_t *n) {
    if (!n) return;
    if (n->kind == ND_CALL && ty_is_byval_ret(n->ty) && !n->ret_var) {
        sgcc_obj_t *rv = m33_new_hidden_local(n->ty, ".Lm33_ret");
        if (rv) {
            rv->next = fn->locals;
            fn->locals = rv;
            n->ret_var = rv;
        }
    }
    m33_scan_call_rets(fn, n->lhs);
    m33_scan_call_rets(fn, n->rhs);
    m33_scan_call_rets(fn, n->cond);
    m33_scan_call_rets(fn, n->then_br);
    m33_scan_call_rets(fn, n->else_br);
    m33_scan_call_rets(fn, n->init);
    m33_scan_call_rets(fn, n->inc);
    for (sgcc_node_t *s = n->body; s; s = s->next)
        m33_scan_call_rets(fn, s);
    for (sgcc_node_t *a = n->args; a; a = a->next)
        m33_scan_call_rets(fn, a);
}

// 表の idx 番を呼ぶ: r12 = *(__sgcc_dtab) ; r12 = r12[idx] ; BLX r12
static void emit_dcall(m33_ctx_t *c, int idx) {
    if (c->fo && (idx < DF_N_THUNK)) { // 表を引く所を 1 つにまとめる
        char nm[24];
        snprintf(nm, sizeof(nm), "__sgcc_df%d", idx);
        c->df_used |= (1u << idx);
        const uint32_t bl = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u);
        add_call_fixup(c, bl, nm);
        return;
    }
    emit_load_sym_addr(c, 12, "__sgcc_dtab_var");
    emit32_inst(&c->img, 0xF8DCu, 0xC000u);                              // LDR.W r12, [r12, #0]
    emit32_inst(&c->img, 0xF8DCu, (uint16_t)(0xC000u | (uint16_t)(idx * 4))); // LDR.W r12, [r12, #idx*4]
    emit16(&c->img, 0x47E0u);                                            // BLX r12
}

static void emit_narrow(m33_ctx_t *c, const sgcc_type_t *to) {
    if (!to) return;
    if (to->size == 1) emit16(&c->img, to->is_unsigned ? 0xB2C0u : 0xB240u);      // UXTB / SXTB
    else if (to->size == 2) emit16(&c->img, to->is_unsigned ? 0xB280u : 0xB200u); // UXTH / SXTH
}

static void emit_cmp_set(m33_ctx_t *c, int cond);
static void emit_cmp_zero(m33_ctx_t *c, const sgcc_type_t *ty);

// r0（整数・float）/ r0:r1（double・long long）の値を from 型から to 型へ直す
static void emit_convert(m33_ctx_t *c, const sgcc_type_t *from, const sgcc_type_t *to) {
    if (!from || !to || ty_is_aggr(to) || ty_is_aggr(from)) return;
    if (c->fo && o_is_32(from) && o_is_32(to) && o_fits(from, to)) return;
    if (to->kind == TY_BOOL) {
        if (from->kind != TY_BOOL) {
            emit_cmp_zero(c, from);
            emit_cmp_set(c, COND_NE);
        }
        return;
    }
    bool fi = ty_is_i64(from), ti = ty_is_i64(to);
    if (fi) {
        if (ti) return;
        bool td2 = ty_is_dbl(to), tf2 = ty_is_f32(to);
        if (td2) { emit_dcall(c, from->is_unsigned ? DF_UL2D : DF_L2D); return; }
        if (tf2) {
            emit_dcall(c, from->is_unsigned ? DF_UL2D : DF_L2D);
            emit_dcall(c, DF_D2F);
            return;
        }
        // 32 ビット以下の整数へ: 下位 32 ビット（r0）
        emit_narrow(c, to);
        return;
    }
    if (ti) {
        if (ty_is_dbl(from)) {
            emit_dcall(c, to->is_unsigned ? DF_D2ULZ : DF_D2LZ);
            return;
        }
        if (ty_is_f32(from)) {
            uint32_t bl = c->img.len;
            emit32_inst(&c->img, 0xF000u, 0xD000u); // BL __sgcc_f2d
            add_call_fixup(c, bl, "__sgcc_f2d");
            emit_dcall(c, to->is_unsigned ? DF_D2ULZ : DF_D2LZ);
            return;
        }
        // 整数から: r0 を 64 ビットへ符号・ゼロ拡張
        if (from->is_unsigned) emit16(&c->img, 0x2100u);   // MOVS r1, #0
        else emit16(&c->img, 0x17C1u);                      // ASRS r1, r0, #31
        return;
    }
    bool fd = ty_is_dbl(from), ff = ty_is_f32(from);
    bool td = ty_is_dbl(to), tf = ty_is_f32(to);
    if (fd) {
        if (td) return;
        if (tf) { emit_dcall(c, DF_D2F); return; }
        emit_dcall(c, to->is_unsigned ? DF_D2UIZ : DF_D2IZ);
        emit_narrow(c, to);
        return;
    }
    if (td) {
        if (ff) {
            uint32_t bl = c->img.len;
            emit32_inst(&c->img, 0xF000u, 0xD000u); // BL __sgcc_f2d
            add_call_fixup(c, bl, "__sgcc_f2d");
            return;
        }
        emit_dcall(c, from->is_unsigned ? DF_UI2D : DF_I2D);
        return;
    }
    if (ff && tf) return;
    if (ff) { emit_f2i_r0(&c->img, to->is_unsigned); emit_narrow(c, to); return; }
    if (tf) { emit_i2f_r0(&c->img, from->is_unsigned); return; }
    emit_narrow(c, to);
}

// 64 ビットの符号反転（r0:r1 = -r0:r1、r6 を作業に使う）
static void emit_i64_negate(m33_ctx_t *c) {
    if (c->fo) {
        emit16(&c->img, 0x4240u);               // RSBS r0, r0, #0
        emit32_inst(&c->img, 0xEB61u, 0x0141u); // SBC.W r1, r1, r1, LSL #1
        return;
    }
    emit16(&c->img, 0x43C0u); // MVNS r0, r0
    emit16(&c->img, 0x43C9u); // MVNS r1, r1
    emit16(&c->img, 0x3001u); // ADDS r0, #1
    emit16(&c->img, 0x2600u); // MOVS r6, #0
    emit16(&c->img, 0x4171u); // ADCS r1, r6
}

// 呼び出す関数の型（直接の呼び出し・関数ポインタ）
static const sgcc_type_t *call_func_type(const sgcc_node_t *n) {
    const sgcc_type_t *t = NULL;
    if (n->var && n->var->ty) t = n->var->ty;
    else if (n->lhs && n->lhs->ty) t = n->lhs->ty;
    if (t && t->kind == TY_PTR) t = t->base;
    return (t && t->kind == TY_FUNC) ? t : NULL;
}

// AAPCS の引数の置き場: 戻り値は語の番号（0〜3 = r0〜r3、4 からはスタック）。ncrn / nsaa を進める
static int aapcs_slot(bool dbl, int *ncrn, int *nsaa) {
    if (dbl) {
        if (*ncrn < 4 && (*ncrn & 1)) (*ncrn)++;
        if (*ncrn + 2 <= 4) { int w = *ncrn; *ncrn += 2; return w; }
        *ncrn = 4;
        *nsaa = (*nsaa + 1) & ~1;
        int w = 4 + *nsaa;
        *nsaa += 2;
        return w;
    }
    if (*ncrn < 4) return (*ncrn)++;
    return 4 + (*nsaa)++;
}

static void gen_addr(m33_ctx_t *c, const sgcc_node_t *n) {
    if (n->kind == ND_VAR && n->var) {
        if (n->var->is_local) {
            if (n->var->reg != 0) {
                sgcc_error(c->diag, NULL, n->line, "internal error: address of a register");
            }
            if (c->fo) o_addi(c, 0, 7, (c->fframe - n->var->offset));
            else t_sub_reg_imm(&c->img, 0, 7, (uint32_t)n->var->offset);
        } else {
            emit_load_sym_addr(c, 0, n->var->name);
        }
        return;
    }
    if (n->kind == ND_DEREF) {
        gen_expr(c, n->lhs);
        return;
    }
    if (n->kind == ND_MEMBER && n->member) {
        gen_addr(c, n->lhs);
        if (n->member->offset > 0) {
            t_add_reg_imm(&c->img, 0, 0, (uint32_t)n->member->offset);
        }
        return;
    }
    if (n->kind == ND_CPART) {
        gen_expr(c, n->lhs);
        if (n->ival != 0) {
            int sz = (n->lhs && n->lhs->ty && n->lhs->ty->base) ? n->lhs->ty->base->size : 8;
            t_add_reg_imm(&c->img, 0, 0, (uint32_t)sz);
        }
        return;
    }
    if (n->kind == ND_COMMA) {
        gen_expr(c, n->lhs);
        gen_addr(c, n->rhs);
        return;
    }
    if ((n->kind == ND_CALL || n->kind == ND_COND || n->kind == ND_STMT_EXPR) &&
        n->ty && (n->ty->kind == TY_STRUCT || n->ty->kind == TY_UNION ||
                  n->ty->kind == TY_COMPLEX)) {
        gen_expr(c, n);
        return;
    }
    sgcc_error(c->diag, NULL, n->line, "not an lvalue");
}

static void emit_load_typed(m33_ctx_t *c, const sgcc_type_t *ty) {
    if (!ty || ty->kind == TY_ARRAY || ty->kind == TY_FUNC ||
        ty->kind == TY_STRUCT || ty->kind == TY_UNION || ty->kind == TY_COMPLEX) return;
    if (ty->size == 1) {
        emit16(&c->img, 0x7800u); // LDRB r0, [r0, #0]
        if (!ty->is_unsigned) emit16(&c->img, 0xB240u); // SXTB r0, r0
    } else if (ty->size == 2) {
        emit16(&c->img, 0x8800u); // LDRH r0, [r0, #0]
        if (!ty->is_unsigned) emit16(&c->img, 0xB200u); // SXTH r0, r0
    } else if (ty_two_words(ty)) {
        emit32_inst(&c->img, 0xE9D0u, 0x0100u); // LDRD r0, r1, [r0, #0]
    } else {
        emit16(&c->img, 0x6800u); // LDR r0, [r0, #0]
    }
}

static void o_copy(m33_ctx_t *c, int size);

static void emit_store_typed(m33_ctx_t *c, const sgcc_type_t *ty) {
    if (c->fo && ty_is_byval_ret(ty)) {
        o_copy(c, ty->size);
        return;
    }
    // r2 = dst addr, r0 = val（double は r0:r1）。struct / union は r0 = src addr
    if (ty && (ty->kind == TY_STRUCT || ty->kind == TY_UNION || ty->kind == TY_COMPLEX)) {
        // バイト単位 memcpy: r0=src, r2=dst, size=ty->size
        for (int i = 0; i < ty->size; i++) {
            if (i < 4096) {
                emit32_inst(&c->img, 0xF890u, (uint16_t)(0x3000u | (uint16_t)i)); // LDRB.W r3, [r0, #i]
                emit32_inst(&c->img, 0xF882u, (uint16_t)(0x3000u | (uint16_t)i)); // STRB.W r3, [r2, #i]
            } else {
                t_add_reg_imm(&c->img, 1, 0, (uint32_t)i);
                emit16(&c->img, 0x780Bu); // LDRB r3, [r1, #0]
                t_add_reg_imm(&c->img, 1, 2, (uint32_t)i);
                emit16(&c->img, 0x700Bu); // STRB r3, [r1, #0]
            }
        }
        return;
    }
    if (ty_two_words(ty)) {
        emit32_inst(&c->img, 0xE9C2u, 0x0100u); // STRD r0, r1, [r2, #0]
    } else if (!ty || ty->size >= 4) {
        emit16(&c->img, 0x6010u); // STR r0, [r2, #0]
    } else if (ty->size == 1) {
        emit16(&c->img, 0x7010u); // STRB r0, [r2, #0]
    } else if (ty->size == 2) {
        emit16(&c->img, 0x8010u); // STRH r0, [r2, #0]
    }
}

static void emit_cmp_set(m33_ctx_t *c, int cond) {
    if (c->fo) {
        o_set(c, 0, cond);
        return;
    }
    // 直前に CMP / VCMP+VMRS が発行済み。フラグを壊さない MOV.W r0, #0 を使う！
    emit32_inst(&c->img, 0xF04Fu, 0x0000u); // MOV.W r0, #0 (S=0, APSR不変)
    emit16(&c->img, (uint16_t)(0xD000u | ((uint16_t)(cond ^ 1) << 8) | 0x00u)); // B<!cond>.N +2
    emit16(&c->img, 0x2001u); // MOVS r0, #1
}

static void emit_cmp_zero(m33_ctx_t *c, const sgcc_type_t *ty) {
    if (c->fo && ty_is_i64(ty)) {
        emit16(&c->img, 0x4308u); // ORRS r0, r1
        return;
    }
    if (ty_is_i64(ty)) {
        emit16(&c->img, 0x4602u); // MOV r2, r0
        emit16(&c->img, 0x430Au); // ORRS r2, r1
        return;
    }
    if (ty_is_dbl(ty)) {
        // +0.0 / -0.0 だけが偽: (hi << 1) | lo == 0
        emit16(&c->img, 0x004Au); // LSLS r2, r1, #1
        emit16(&c->img, 0x4302u); // ORRS r2, r0
        return;
    }
    if (sgcc_ty_is_float(ty)) {
        emit32_inst(&c->img, 0xEE00u, 0x0A10u); // VMOV s0, r0
        emit32_inst(&c->img, 0xEEB5u, 0x0A40u); // VCMP.F32 s0, #0.0
        emit32_inst(&c->img, 0xEEF1u, 0xFA10u); // VMRS APSR_nzcv, FPSCR
    } else {
        emit16(&c->img, 0x2800u); // CMP r0, #0
    }
}

// r0:r1 と r2:r3 の 64 ビット整数を比べ、r0 に 0/1 を返す（ND_EQ/NE/LT/LE 用）
static void emit_i64_compare(m33_ctx_t *c, sgcc_node_kind_t k, bool is_u) {
    if ((k == ND_EQ) || (k == ND_NE)) {
        emit16(&c->img, 0x4050u); // EORS r0, r2
        emit16(&c->img, 0x4059u); // EORS r1, r3
        emit16(&c->img, 0x4308u); // ORRS r0, r1
        emit_cmp_set(c, (k == ND_EQ) ? COND_EQ : COND_NE);
        return;
    }
    int cond_hi = is_u ? COND_CC : COND_LT;
    // 下位の語は符号の有無にかかわらず符号なしで比べる（上位の語が等しいときだけ見るため）
    int cond_lo = (k == ND_LE) ? COND_LS : COND_CC;
    emit16(&c->img, 0x4299u); // CMP r1, r3
    uint32_t j_true1 = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    uint32_t j_false1 = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    emit16(&c->img, 0x4290u); // CMP r0, r2
    uint32_t j_true2 = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x8000u);
    uint32_t lbl_false = c->img.len;
    emit16(&c->img, 0x2000u); // MOVS r0, #0
    uint32_t j_end = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0x9000u);
    uint32_t lbl_true = c->img.len;
    emit16(&c->img, 0x2001u); // MOVS r0, #1
    uint32_t lbl_end = c->img.len;
    patch_bcond_w(&c->img, j_true1, lbl_true, cond_hi);
    patch_bcond_w(&c->img, j_false1, lbl_false, COND_NE);
    patch_bcond_w(&c->img, j_true2, lbl_true, cond_lo);
    patch_bw(&c->img, j_end, lbl_end, false);
}

static bool i64_op_unsigned(const sgcc_node_t *n) {
    const sgcc_type_t *lt = n->lhs ? n->lhs->ty : NULL;
    const sgcc_type_t *rt = n->rhs ? n->rhs->ty : NULL;
    if (n->ty && ty_is_i64(n->ty)) return n->ty->is_unsigned;
    bool lu = lt && lt->is_unsigned;
    bool ru = rt && rt->is_unsigned;
    int ls = lt ? lt->size : 4;
    int rs = rt ? rt->size : 4;
    if ((ls == 8) && (rs < 8)) return lu;
    if ((rs == 8) && (ls < 8)) return ru;
    return (lu || ru);
}

static int loop_enter(m33_ctx_t *c, const sgcc_node_t *n);
#include "sgcc_m33_opt.inc"

static void gen_expr(m33_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (c->fo && o_expr(c, n)) return;
    switch (n->kind) {
    case ND_NUM:
        if (ty_is_dbl(n->ty)) {
            uint64_t bits = 0;
            double dv = n->fval;
            memcpy(&bits, &dv, 8);
            t_mov_imm32(&c->img, 0, (uint32_t)bits);
            t_mov_imm32(&c->img, 1, (uint32_t)(bits >> 32));
        } else if (ty_is_i64(n->ty)) {
            uint64_t bits = (uint64_t)n->ival;
            t_mov_imm32(&c->img, 0, (uint32_t)bits);
            t_mov_imm32(&c->img, 1, (uint32_t)(bits >> 32));
        } else if (sgcc_ty_is_float(n->ty)) {
            t_mov_imm32(&c->img, 0, f32_bits(n->fval));
        } else {
            t_mov_imm32(&c->img, 0, (uint32_t)n->ival);
        }
        return;
    case ND_VAR:
        gen_addr(c, n);
        emit_load_typed(c, n->ty);
        return;
    case ND_ADDR:
        gen_addr(c, n->lhs);
        return;
    case ND_DEREF:
        gen_expr(c, n->lhs);
        emit_load_typed(c, n->ty);
        return;
    case ND_CPART:
        gen_addr(c, n);
        emit_load_typed(c, n->ty);
        return;
    case ND_MEMBER:
        gen_addr(c, n);
        if (n->member && n->member->bit_width > 0) {
            int w = n->member->bit_width;
            if (w > 32) {
                sgcc_error(c->diag, NULL, n->line, "bit-field wider than 32 bits is not supported yet");
                return;
            }
            emit16(&c->img, 0x6800u); // LDR r0, [r0, #0]
            int bo = n->member->bit_offset;
            if (bo > 0) emit16(&c->img, (uint16_t)(0x0800u | (bo << 6))); // LSRS r0, r0, #bo
            if (w < 32) {
                int sh = 32 - w;
                emit16(&c->img, (uint16_t)(sh << 6)); // LSLS r0, r0, #sh
                if (n->member->ty && n->member->ty->is_unsigned)
                    emit16(&c->img, (uint16_t)(0x0800u | (sh << 6))); // LSRS
                else
                    emit16(&c->img, (uint16_t)(0x1000u | (sh << 6))); // ASRS
            }
        } else {
            emit_load_typed(c, n->ty);
        }
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
        return;
    case ND_CAST: {
        gen_expr(c, n->lhs);
        if (n->ty && n->ty->kind == TY_BOOL) {
            emit_cmp_zero(c, n->lhs->ty);
            emit_cmp_set(c, COND_NE);
        } else {
            emit_convert(c, n->lhs->ty, n->ty);
        }
        return;
    }
    case ND_NEG:
        gen_expr(c, n->lhs);
        if (ty_is_i64(n->ty)) {
            emit_convert(c, n->lhs->ty, n->ty);
            emit_i64_negate(c);
        } else if (ty_is_dbl(n->ty)) {
            emit_convert(c, n->lhs->ty, n->ty);
            emit32_inst(&c->img, 0xF081u, 0x4100u); // EOR.W r1, r1, #0x80000000
        } else if (sgcc_ty_is_float(n->ty)) {
            emit32_inst(&c->img, 0xEE00u, 0x0A10u); // VMOV s0, r0
            emit32_inst(&c->img, 0xEEB1u, 0x0A40u); // VNEG.F32 s0, s0
            emit32_inst(&c->img, 0xEE10u, 0x0A10u); // VMOV r0, s0
        } else {
            emit16(&c->img, 0x4240u); // RSBS r0, r0, #0
        }
        return;
    case ND_BITNOT:
        gen_expr(c, n->lhs);
        emit16(&c->img, 0x43C0u); // MVNS r0, r0
        if (ty_is_i64(n->ty)) emit16(&c->img, 0x43C9u); // MVNS r1, r1
        return;
    case ND_LOGNOT:
        gen_expr(c, n->lhs);
        emit_cmp_zero(c, n->lhs->ty);
        emit_cmp_set(c, COND_EQ);
        return;
    case ND_ASSIGN: {
        // rhs を先に評価することで `x = setjmp(env)` 等で lhs アドレスがスタック上書きされるのを防ぎ、
        // 呼び出し時の 8-byte スタック整列も維持する
        gen_expr(c, n->rhs);
        if ((n->lhs->kind == ND_MEMBER) && (n->lhs->member != NULL) &&
            (n->lhs->member->bit_width > 0) && (n->lhs->member->ty->kind == TY_BOOL)) {
            // _Bool のビットフィールドは、式の型が int に上がっているのでここで 0 / 1 に
            emit_cmp_zero(c, n->rhs->ty);
            emit_cmp_set(c, COND_NE);
        } else {
            emit_convert(c, n->rhs->ty, n->lhs->ty);
        }
        emit16(&c->img, 0xB403u); // PUSH {r0, r1} (val。スタックは 8 バイト単位のまま)
        gen_addr(c, n->lhs);
        emit16(&c->img, 0x4602u); // MOV r2, r0 (dst addr)
        emit16(&c->img, 0xBC03u); // POP {r0, r1} (val)
        if (n->lhs->kind == ND_MEMBER && n->lhs->member && n->lhs->member->bit_width > 0) {
            const sgcc_member_t *m = n->lhs->member;
            int w = m->bit_width;
            int bo = m->bit_offset;
            if (w > 32 || w + bo > 32) {
                sgcc_error(c->diag, NULL, n->line, "bit-field wider than 32 bits is not supported yet");
                return;
            }
            uint32_t mask = (w >= 32) ? 0xFFFFFFFFu : ((1u << w) - 1u);
            if (w < 32) {
                int sh = 32 - w;
                emit16(&c->img, (uint16_t)(sh << 6)); // LSLS r0, r0, #sh
                emit16(&c->img, (uint16_t)(0x0800u | (sh << 6))); // LSRS r0, r0, #sh
            }
            if (bo > 0) emit16(&c->img, (uint16_t)(bo << 6)); // LSLS r0, r0, #bo
            emit16(&c->img, 0x6813u); // LDR r3, [r2, #0]
            uint32_t field = (uint32_t)(mask << bo);
            t_mov_imm32(&c->img, 1, ~field);
            emit16(&c->img, 0x400Bu); // ANDS r3, r1
            emit16(&c->img, 0x4318u); // ORRS r0, r3
            emit16(&c->img, 0x6010u); // STR r0, [r2, #0]
            // 代入式の値は、書き込んだビットフィールドの値（符号は宣言の型）
            emit16(&c->img, 0x6810u); // LDR r0, [r2, #0]
            if (bo > 0) emit16(&c->img, (uint16_t)(0x0800u | (bo << 6)));
            if (w < 32) {
                int sh = 32 - w;
                emit16(&c->img, (uint16_t)(sh << 6));
                if (m->ty && m->ty->is_unsigned)
                    emit16(&c->img, (uint16_t)(0x0800u | (sh << 6)));
                else
                    emit16(&c->img, (uint16_t)(0x1000u | (sh << 6)));
            }
            return;
        }
        emit_store_typed(c, n->lhs->ty);
        return;
    }
    case ND_COMMA:
        gen_expr(c, n->lhs);
        gen_expr(c, n->rhs);
        return;
    case ND_LOGAND: {
        gen_expr(c, n->lhs);
        emit_cmp_zero(c, n->lhs->ty);
        uint32_t j_false1 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W false
        gen_expr(c, n->rhs);
        emit_cmp_zero(c, n->rhs->ty);
        uint32_t j_false2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W false
        emit16(&c->img, 0x2001u); // MOVS r0, #1
        uint32_t j_end = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W end
        uint32_t lbl_false = c->img.len;
        emit16(&c->img, 0x2000u); // MOVS r0, #0
        uint32_t lbl_end = c->img.len;
        patch_bcond_w(&c->img, j_false1, lbl_false, COND_EQ);
        patch_bcond_w(&c->img, j_false2, lbl_false, COND_EQ);
        patch_bw(&c->img, j_end, lbl_end, false);
        return;
    }
    case ND_LOGOR: {
        gen_expr(c, n->lhs);
        emit_cmp_zero(c, n->lhs->ty);
        uint32_t j_true1 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W true
        gen_expr(c, n->rhs);
        emit_cmp_zero(c, n->rhs->ty);
        uint32_t j_true2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W true
        emit16(&c->img, 0x2000u); // MOVS r0, #0
        uint32_t j_end = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W end
        uint32_t lbl_true = c->img.len;
        emit16(&c->img, 0x2001u); // MOVS r0, #1
        uint32_t lbl_end = c->img.len;
        patch_bcond_w(&c->img, j_true1, lbl_true, COND_NE);
        patch_bcond_w(&c->img, j_true2, lbl_true, COND_NE);
        patch_bw(&c->img, j_end, lbl_end, false);
        return;
    }
    case ND_COND: {
        gen_expr(c, n->cond);
        emit_cmp_zero(c, n->cond->ty);
        uint32_t j_else = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W else
        gen_expr(c, n->then_br);
        if (n->ty && (sgcc_ty_is_float(n->ty) || ty_is_i64(n->ty)))
            emit_convert(c, n->then_br->ty, n->ty);
        uint32_t j_end = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W end
        uint32_t lbl_else = c->img.len;
        gen_expr(c, n->else_br);
        if (n->ty && (sgcc_ty_is_float(n->ty) || ty_is_i64(n->ty)))
            emit_convert(c, n->else_br->ty, n->ty);
        uint32_t lbl_end = c->img.len;
        patch_bcond_w(&c->img, j_else, lbl_else, COND_EQ);
        patch_bw(&c->img, j_end, lbl_end, false);
        return;
    }
    case ND_CALL: {
        bool indirect = (n->func_name == NULL);
        if (!indirect && strcmp(n->func_name, "__sgcc_va_start") == 0) {
            // 可変長の引数の先頭（呼び出し元のスタック）を返す。オフセットはプロローグで決めた
            t_add_reg_imm(&c->img, 0, 7, c->cur_va_off);
            return;
        }
        if (!indirect && strcmp(n->func_name, "__sgcc_alloca") == 0) {
            // C99 VLA: r0 のバイト数だけスタックを下げ、前の sp を返す（r7 は動かない）
            gen_expr(c, n->args);
            if (!n->args || !n->args->ty || n->args->ty->size > 4)
                return;
            emit16(&c->img, 0x3007u); // ADDS r0, #7
            emit16(&c->img, 0x08C0u); // LSRS r0, r0, #3
            emit16(&c->img, 0x00C0u); // LSLS r0, r0, #3（8 バイト境界に切り上げ）
            emit16(&c->img, 0x466Au); // MOV r2, sp
            emit16(&c->img, 0x1A12u); // SUBS r2, r2, r0
            emit16(&c->img, 0x4695u); // MOV sp, r2
            emit16(&c->img, 0x4610u); // MOV r0, r2（確保した領域の先頭）
            return;
        }
        if (indirect && (!c->fo)) {
            emit16(&c->img, 0xB430u); // PUSH {r4, r5} (8-byte align)
            gen_expr(c, n->lhs);
            emit16(&c->img, 0x4604u); // MOV r4, r0 (callee ptr)
        }
        // 引数の置き場を AAPCS（softfp）で決める: double は偶数番から 2 語（r0:r1 / r2:r3、
        // スタックは 8 バイト境界）。プロトタイプの仮引数の型へ直し、可変長の部分と
        // プロトタイプの無い呼び出しでは既定の実引数拡張（float -> double、狭い int -> int）をする。
        // 可変長関数も同じ並びにし、呼ばれた側が r0〜r3 を控えて va_start の並びを作る
        const sgcc_type_t *fty = call_func_type(n);
        (void)is_builtin_variadic;
        const bool ret_aggr = ty_is_byval_ret(n->ty);
        if (ret_aggr && !n->ret_var) {
            sgcc_error(c->diag, NULL, n->line, "missing hidden return storage");
            return;
        }
        const sgcc_node_t *argv[16];
        const sgcc_type_t *aty[16];
        int aw[16];
        int argc = 0;
        for (const sgcc_node_t *a = n->args; a && argc < 16; a = a->next) argv[argc++] = a;
        int ncrn = 0, nsaa = 0;
        int hid_aw = -1;
        if (ret_aggr)
            hid_aw = aapcs_slot(false, &ncrn, &nsaa); // 隠しの返し場は第 1 引数（r0）
        for (int i = 0; i < argc; i++) {
            const sgcc_type_t *t = argv[i]->ty;
            bool declared = (fty && i < fty->n_params && fty->param_tys[i]);
            if (declared) t = fty->param_tys[i];
            else if (ty_is_f32(t)) t = &k_ty_double;
            else if (t && sgcc_ty_is_int(t) && t->size < 4) t = &k_ty_int;
            aty[i] = t;
            aw[i] = aapcs_slot(ty_two_words(t), &ncrn, &nsaa);
        }
        int stack_words = (nsaa + 1) & ~1; // スタックは 8 バイト単位
        if (c->fo) {
            o_call(c, n, argv, aty, aw, argc, stack_words, ret_aggr);
            return;
        }
        t_sub_reg_imm(&c->img, 13, 13, (uint32_t)(4 + stack_words) * 4u); // r0〜r3 の分 + スタックの分
        if (ret_aggr) {
            t_sub_reg_imm(&c->img, 0, 7, (uint32_t)n->ret_var->offset); // r0 = 返し場
            emit32_inst(&c->img, 0xF8CDu,
                        (uint16_t)(0x0000u | (uint16_t)(hid_aw * 4))); // STR.W r0, [sp, #off]
        }
        for (int i = 0; i < argc; i++) {
            gen_expr(c, argv[i]);
            emit_convert(c, argv[i]->ty, aty[i]);
            uint16_t off = (uint16_t)(aw[i] * 4);
            emit32_inst(&c->img, 0xF8CDu, (uint16_t)(0x0000u | off)); // STR.W r0, [sp, #off]
            if (ty_two_words(aty[i]))
                emit32_inst(&c->img, 0xF8CDu, (uint16_t)(0x1000u | (uint16_t)(off + 4u))); // STR.W r1, [sp, #off+4]
        }
        emit16(&c->img, 0xBC0Fu); // POP {r0, r1, r2, r3}
        int stack_args = stack_words;
        bool pad = false;
        if (indirect) {
            emit16(&c->img, 0x47A0u); // BLX r4
        } else {
            uint32_t bl_off = c->img.len;
            emit32_inst(&c->img, 0xF000u, 0xD000u); // placeholder BL
            add_call_fixup(c, bl_off, n->func_name);
        }
        int drop = stack_args + (pad ? 1 : 0);
        if (drop > 0) emit16(&c->img, (uint16_t)(0xB000u | (uint16_t)drop)); // ADD sp, #drop*4
        if (indirect) emit16(&c->img, 0xBC30u); // POP {r4, r5}
        if (ret_aggr)
            t_sub_reg_imm(&c->img, 0, 7, (uint32_t)n->ret_var->offset); // 式の値は返し場の番地
        return;
    }
    default:
        break;
    }

    // 倍精度: どちらかが double の比較、または結果が double の四則演算
    {
        bool is_arith = (n->kind == ND_ADD || n->kind == ND_SUB || n->kind == ND_MUL || n->kind == ND_DIV);
        bool is_cmp = (n->kind == ND_EQ || n->kind == ND_NE || n->kind == ND_LT || n->kind == ND_LE);
        bool any_d = ty_is_dbl(n->lhs->ty) || ty_is_dbl(n->rhs->ty);
        if ((is_arith && ty_is_dbl(n->ty)) || (is_cmp && any_d)) {
            o_two2(c, n->lhs, n->rhs, &k_ty_double); // r0:r1 = lhs, r2:r3 = rhs
            switch (n->kind) {
            case ND_ADD: emit_dcall(c, DF_DADD); return;
            case ND_SUB: emit_dcall(c, DF_DSUB); return;
            case ND_MUL: emit_dcall(c, DF_DMUL); return;
            case ND_DIV: emit_dcall(c, DF_DDIV); return;
            case ND_EQ:  emit_dcall(c, DF_DCMPEQ); return;
            case ND_NE:
                emit_dcall(c, DF_DCMPEQ);
                emit32_inst(&c->img, 0xF080u, 0x0001u); // EOR.W r0, r0, #1（NaN でも「等しくない」は真）
                return;
            case ND_LT:  emit_dcall(c, DF_DCMPLT); return;
            case ND_LE:  emit_dcall(c, DF_DCMPLE); return;
            default: break;
            }
        }
    }

    // 64 ビット整数（long long、2026-12-15）: lhs を r0:r1、rhs を r2:r3 に置いて演算する
    {
        bool is_arith_i = (n->kind == ND_ADD || n->kind == ND_SUB || n->kind == ND_MUL ||
                           n->kind == ND_DIV || n->kind == ND_MOD || n->kind == ND_BITAND ||
                           n->kind == ND_BITOR || n->kind == ND_BITXOR);
        bool is_shift_i = (n->kind == ND_SHL || n->kind == ND_SHR);
        bool is_cmp_i = (n->kind == ND_EQ || n->kind == ND_NE ||
                         n->kind == ND_LT || n->kind == ND_LE);
        bool any_i = ty_is_i64(n->lhs->ty) || ty_is_i64(n->rhs->ty);
        bool res_i = ty_is_i64(n->ty);
        if ((is_arith_i && res_i) || (is_shift_i && res_i) || (is_cmp_i && any_i)) {
            bool is_u = i64_op_unsigned(n);
            const sgcc_type_t *cty = is_u ? &k_ty_u64 : &k_ty_i64;
            if (is_shift_i) {
                gen_expr(c, n->lhs);
                emit_convert(c, n->lhs->ty, cty);
                if (c->fo && o_light(n->rhs) && o_is_i(n->rhs->ty)) {
                    gi(c, n->rhs, 2, 3u);
                } else {
                    emit16(&c->img, 0xB403u); // PUSH {r0, r1}
                    gen_expr(c, n->rhs);
                    emit_convert(c, n->rhs->ty, &k_ty_int);
                    emit16(&c->img, 0x4602u); // MOV r2, r0 (shift count)
                    emit16(&c->img, 0xBC03u); // POP {r0, r1}
                }
                const char *hname = (n->kind == ND_SHL) ? "__sgcc_shl64"
                                  : (is_u ? "__sgcc_lsr64" : "__sgcc_asr64");
                uint32_t bl = c->img.len;
                emit32_inst(&c->img, 0xF000u, 0xD000u); // BL helper
                add_call_fixup(c, bl, hname);
                return;
            }
            o_two2(c, n->lhs, n->rhs, cty); // r0:r1 = lhs, r2:r3 = rhs
            switch (n->kind) {
            case ND_ADD:
                emit16(&c->img, 0x1880u); // ADDS r0, r0, r2
                emit16(&c->img, 0x4159u); // ADCS r1, r3
                return;
            case ND_SUB:
                emit16(&c->img, 0x1A80u); // SUBS r0, r0, r2
                emit16(&c->img, 0x4199u); // SBCS r1, r3
                return;
            case ND_MUL:
                if (c->fo) { // r4・r5 は変数が使う
                    emit16(&c->img, 0x4351u);               // MULS r1, r2, r1
                    emit32_inst(&c->img, 0xFB00u, 0x1103u); // MLA r1, r0, r3, r1
                    emit32_inst(&c->img, 0xFBA0u, 0x0302u); // UMULL r0, r3, r0, r2
                    emit16(&c->img, 0x18C9u);               // ADDS r1, r1, r3
                    return;
                }
                emit32_inst(&c->img, 0xFBA0u, 0x4502u); // UMULL r4, r5, r0, r2
                emit32_inst(&c->img, 0xFB00u, 0x5503u); // MLA r5, r0, r3, r5
                emit32_inst(&c->img, 0xFB01u, 0x5502u); // MLA r5, r1, r2, r5
                emit16(&c->img, 0x4620u); // MOV r0, r4
                emit16(&c->img, 0x4629u); // MOV r1, r5
                return;
            case ND_DIV:
            case ND_MOD: {
                uint32_t bl = c->img.len;
                emit32_inst(&c->img, 0xF000u, 0xD000u); // BL __sgcc_{u,s}div64
                add_call_fixup(c, bl, is_u ? "__sgcc_udiv64" : "__sgcc_sdiv64");
                if (n->kind == ND_MOD) {
                    emit16(&c->img, 0x4610u); // MOV r0, r2 (remainder low)
                    emit16(&c->img, 0x4619u); // MOV r1, r3 (remainder high)
                }
                return;
            }
            case ND_BITAND:
                emit16(&c->img, 0x4010u); // ANDS r0, r2
                emit16(&c->img, 0x4019u); // ANDS r1, r3
                return;
            case ND_BITOR:
                emit16(&c->img, 0x4310u); // ORRS r0, r2
                emit16(&c->img, 0x4319u); // ORRS r1, r3
                return;
            case ND_BITXOR:
                emit16(&c->img, 0x4050u); // EORS r0, r2
                emit16(&c->img, 0x4059u); // EORS r1, r3
                return;
            case ND_EQ:
            case ND_NE:
            case ND_LT:
            case ND_LE:
                emit_i64_compare(c, n->kind, is_u);
                return;
            default:
                break;
            }
        }
    }

    // 二項演算: lhs を評価→push、rhs を評価→r0、lhs を r1 に pop (r1 op r0 -> r0)
    // 積むのは 2 語ずつ（スタックをいつも 8 バイト境界に保つ。表の関数は AAPCS どおりを求める）
    gen_expr(c, n->lhs);
    emit16(&c->img, 0xB403u); // PUSH {r0, r1}
    gen_expr(c, n->rhs);
    emit16(&c->img, 0xBC06u); // POP {r1, r2}

    bool lf = n->lhs->ty && sgcc_ty_is_float(n->lhs->ty);
    bool rf = n->rhs->ty && sgcc_ty_is_float(n->rhs->ty);
    if (lf || rf) {
        emit32_inst(&c->img, 0xEE00u, 0x1A90u); // VMOV s1, r1
        if (!lf) {
            bool lu = n->lhs->ty && n->lhs->ty->is_unsigned;
            emit32_inst(&c->img, 0xEEF8u, lu ? 0x0A60u : 0x0AE0u); // VCVT.F32.{U32,S32} s1, s1
        }
        emit32_inst(&c->img, 0xEE00u, 0x0A10u); // VMOV s0, r0
        if (!rf) {
            bool ru = n->rhs->ty && n->rhs->ty->is_unsigned;
            emit32_inst(&c->img, 0xEEB8u, ru ? 0x0A40u : 0x0AC0u); // VCVT.F32.{U32,S32} s0, s0
        }
        switch (n->kind) {
        case ND_ADD: emit32_inst(&c->img, 0xEE30u, 0x0A80u); emit32_inst(&c->img, 0xEE10u, 0x0A10u); return;
        case ND_SUB: emit32_inst(&c->img, 0xEE30u, 0x0AC0u); emit32_inst(&c->img, 0xEE10u, 0x0A10u); return;
        case ND_MUL: emit32_inst(&c->img, 0xEE20u, 0x0A80u); emit32_inst(&c->img, 0xEE10u, 0x0A10u); return;
        case ND_DIV: emit32_inst(&c->img, 0xEE80u, 0x0A80u); emit32_inst(&c->img, 0xEE10u, 0x0A10u); return;
        case ND_EQ:
            emit32_inst(&c->img, 0xEEF4u, 0x0A40u); emit32_inst(&c->img, 0xEEF1u, 0xFA10u);
            emit_cmp_set(c, COND_EQ); return;
        case ND_NE:
            emit32_inst(&c->img, 0xEEF4u, 0x0A40u); emit32_inst(&c->img, 0xEEF1u, 0xFA10u);
            emit_cmp_set(c, COND_NE); return;
        case ND_LT:
            emit32_inst(&c->img, 0xEEF4u, 0x0A40u); emit32_inst(&c->img, 0xEEF1u, 0xFA10u);
            emit_cmp_set(c, COND_MI); return;
        case ND_LE:
            emit32_inst(&c->img, 0xEEF4u, 0x0A40u); emit32_inst(&c->img, 0xEEF1u, 0xFA10u);
            emit_cmp_set(c, COND_LS); return;
        default:
            sgcc_error(c->diag, NULL, n->line, "unsupported float op %d", (int)n->kind);
            return;
        }
    }

    // 符号の有無は通常の算術変換のあとの型で決める（C99 6.3.1.8）。比較は両方の項を見る
    // （int より狭い型は int に上がるので数えない。ポインタは符号なし）。除算・剰余は結果の型、
    // 右シフトは格上げした左の項の型（結果の型と同じ）
    bool is_u;
    if (n->kind == ND_EQ || n->kind == ND_NE || n->kind == ND_LT || n->kind == ND_LE) {
        const sgcc_type_t *lt = n->lhs->ty, *rt = n->rhs->ty;
        bool lu = lt && (sgcc_ty_is_ptr_like(lt) || (lt->is_unsigned && lt->size >= 4));
        bool ru = rt && (sgcc_ty_is_ptr_like(rt) || (rt->is_unsigned && rt->size >= 4));
        is_u = lu || ru;
    } else {
        is_u = n->ty && n->ty->is_unsigned;
    }
    switch (n->kind) {
    case ND_ADD: emit16(&c->img, 0x1808u); break; // ADDS r0, r1, r0
    case ND_SUB: emit16(&c->img, 0x1A08u); break; // SUBS r0, r1, r0
    case ND_MUL: emit16(&c->img, 0x4348u); break; // MULS r0, r1, r0
    case ND_DIV:
        if (is_u) emit32_inst(&c->img, 0xFBB1u, 0xF0F0u); // UDIV r0, r1, r0
        else      emit32_inst(&c->img, 0xFB91u, 0xF0F0u); // SDIV r0, r1, r0
        break;
    case ND_MOD:
        // r2 = r1 / r0; r0 = r1 - r2 * r0 (MLS r0, r2, r0, r1)
        if (is_u) emit32_inst(&c->img, 0xFBB1u, 0xF2F0u); // UDIV r2, r1, r0
        else      emit32_inst(&c->img, 0xFB91u, 0xF2F0u); // SDIV r2, r1, r0
        emit32_inst(&c->img, 0xFB02u, 0x1010u);           // MLS r0, r2, r0, r1
        break;
    case ND_BITAND: emit16(&c->img, 0x4008u); break; // ANDS r0, r1
    case ND_BITOR:  emit16(&c->img, 0x4308u); break; // ORRS r0, r1
    case ND_BITXOR: emit16(&c->img, 0x4048u); break; // EORS r0, r1
    case ND_SHL:
        emit16(&c->img, 0x4081u); // LSLS r1, r0
        emit16(&c->img, 0x4608u); // MOV r0, r1
        break;
    case ND_SHR:
        emit16(&c->img, is_u ? 0x40C1u : 0x4101u); // LSRS/ASRS r1, r0
        emit16(&c->img, 0x4608u);                  // MOV r0, r1
        break;
    case ND_EQ: emit16(&c->img, 0x4281u); emit_cmp_set(c, COND_EQ); break; // CMP r1, r0
    case ND_NE: emit16(&c->img, 0x4281u); emit_cmp_set(c, COND_NE); break;
    case ND_LT: emit16(&c->img, 0x4281u); emit_cmp_set(c, is_u ? COND_CC : COND_LT); break;
    case ND_LE: emit16(&c->img, 0x4281u); emit_cmp_set(c, is_u ? COND_LS : COND_LE); break;
    default:
        sgcc_error(c->diag, NULL, n->line, "unsupported expression node %d", (int)n->kind);
        break;
    }
}

#include "sgcc_inline_m33.inc"

// 輪・switch の入れ子に入る。深すぎれば -1
static int loop_enter(m33_ctx_t *c, const sgcc_node_t *n) {
    if (c->loop_depth >= M33_MAX_LOOPS) {
        sgcc_error(c->diag, NULL, n->line, "loops are nested too deeply");
        return -1;
    }
    return c->loop_depth++;
}

static void gen_stmt(m33_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (c->fo && o_stmt(c, n)) return;
    switch (n->kind) {
    case ND_ASM:
        emit_inline_asm_m33(c, n->asm_text, n->line);
        return;
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
        return;
    case ND_EXPR_STMT:
        gen_expr(c, n->lhs);
        return;
    case ND_RETURN:
        if (n->lhs) {
            gen_expr(c, n->lhs);
            if (c->cur_ret_ty && ty_is_byval_ret(c->cur_ret_ty)) {
                // r0 = 返す値の番地。隠しの返し場へ複写する（呼び出し元のフレームに置く）。
                if (!c->cur_sret) {
                    sgcc_error(c->diag, NULL, n->line, "missing hidden return parameter");
                    return;
                }
                emit16(&c->img, 0x4601u); // MOV r1, r0 (src)
                t_sub_reg_imm(&c->img, 0, 7, (uint32_t)c->cur_sret->offset);
                emit16(&c->img, 0x6800u); // LDR r0, [r0, #0] (dst)
                t_mov_imm32(&c->img, 2, (uint32_t)c->cur_ret_ty->size);
                uint32_t bl_off = c->img.len;
                emit32_inst(&c->img, 0xF000u, 0xD000u);
                add_call_fixup(c, bl_off, "memcpy");
            } else if (c->cur_ret_ty && c->cur_ret_ty->kind != TY_VOID) {
                emit_convert(c, n->lhs->ty, c->cur_ret_ty);
            }
        }
        u32_push(&c->ret_jumps, c->img.len);
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W epilogue
        return;
    case ND_BREAK:
        if (c->loop_depth <= 0) { sgcc_error(c->diag, NULL, n->line, "break outside loop"); return; }
        u32_push(&c->break_jumps[c->loop_depth - 1], c->img.len);
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        if (c->fo) o_point(c, true);
        return;
    case ND_CONTINUE: {
        int d = c->loop_depth - 1;
        while (d >= 0 && c->is_switch_frame[d]) d--;
        if (d < 0) { sgcc_error(c->diag, NULL, n->line, "continue outside loop"); return; }
        u32_push(&c->cont_jumps[d], c->img.len);
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        if (c->fo) o_point(c, true);
        return;
    }
    case ND_LABEL:
        if (c->n_labels < M33_MAX_LABELS && n->label_name) {
            c->labels[c->n_labels].name = n->label_name;
            c->labels[c->n_labels].addr = c->img.len;
            c->n_labels++;
        } else {
            sgcc_error(c->diag, NULL, n->line, "too many labels");
        }
        gen_stmt(c, n->lhs);
        return;
    case ND_GOTO:
        if (c->n_gotos < M33_MAX_LABELS && n->label_name) {
            c->gotos[c->n_gotos].name = n->label_name;
            c->gotos[c->n_gotos].inst_off = c->img.len;
            c->n_gotos++;
            emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W label
            if (c->fo) o_point(c, true);
        } else {
            sgcc_error(c->diag, NULL, n->line, "too many goto statements");
        }
        return;
    case ND_SWITCH: {
        gen_expr(c, n->cond);
        const bool sw64 = ty_is_i64(n->cond->ty);
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->break_jumps[d].n = 0;
        c->cont_jumps[d].n = 0;
        c->is_switch_frame[d] = true;
        int sw_base = c->n_sw_patches;

        for (const sgcc_node_t *cs = n->case_next; cs; cs = cs->case_next) {
            if (sw64) {
                // long long は両方の語を比べる
                t_mov_imm32(&c->img, 2, (uint32_t)cs->ival);
                t_mov_imm32(&c->img, 3, (uint32_t)((uint64_t)cs->ival >> 32));
                emit16(&c->img, 0x4290u); // CMP r0, r2
                emit16(&c->img, 0xBF08u); // IT EQ
                emit16(&c->img, 0x4299u); // CMPEQ r1, r3
            } else {
                t_mov_imm32(&c->img, 1, (uint32_t)cs->ival);
                emit16(&c->img, 0x4288u); // CMP r0, r1
            }
            if (c->n_sw_patches >= M33_MAX_CASES) {
                sgcc_error(c->diag, NULL, cs->line, "too many case labels");
                return;
            }
            c->sw_patches[c->n_sw_patches].node = cs;
            c->sw_patches[c->n_sw_patches].j_off = c->img.len;
            c->sw_patches[c->n_sw_patches].is_default = false;
            c->sw_patches[c->n_sw_patches].is_tab = false;
            c->n_sw_patches++;
            emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W case
        }
        uint32_t j_def = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W default or end
        if (n->default_case && c->n_sw_patches < (M33_MAX_CASES + 16)) {
            c->sw_patches[c->n_sw_patches].node = n->default_case;
            c->sw_patches[c->n_sw_patches].j_off = j_def;
            c->sw_patches[c->n_sw_patches].is_default = true;
            c->sw_patches[c->n_sw_patches].is_tab = false;
            c->n_sw_patches++;
        }

        gen_stmt(c, n->then_br);
        uint32_t lbl_end = c->img.len;
        if (!n->default_case) patch_bw(&c->img, j_def, lbl_end, false);
        for (uint32_t i = 0; i < c->break_jumps[d].n; i++)
            patch_bw(&c->img, c->break_jumps[d].offs[i], lbl_end, false);
        c->n_sw_patches = sw_base;
        c->is_switch_frame[d] = false;
        c->loop_depth--;
        return;
    }
    case ND_CASE:
    case ND_DEFAULT: {
        if (c->fo && (n->kind == ND_DEFAULT)) {
            ((sgcc_node_t *)n)->ival = (int64_t)c->img.len; // o_switch が読む
        }
        for (int i = 0; i < c->n_sw_patches; i++) {
            if (c->sw_patches[i].node == n) {
                if (c->sw_patches[i].is_tab)
                    c->img.items[c->sw_patches[i].j_off].tgt = c->img.len;
                else if (c->sw_patches[i].is_default)
                    patch_bw(&c->img, c->sw_patches[i].j_off, c->img.len, false);
                else
                    patch_bcond_w(&c->img, c->sw_patches[i].j_off, c->img.len, COND_EQ);
                break;
            }
        }
        gen_stmt(c, n->lhs);
        return;
    }
    case ND_IF: {
        gen_expr(c, n->cond);
        emit_cmp_zero(c, n->cond->ty);
        uint32_t j_else = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W else
        gen_stmt(c, n->then_br);
        if (n->else_br) {
            uint32_t j_end = c->img.len;
            emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W end
            uint32_t lbl_else = c->img.len;
            gen_stmt(c, n->else_br);
            uint32_t lbl_end = c->img.len;
            patch_bcond_w(&c->img, j_else, lbl_else, COND_EQ);
            patch_bw(&c->img, j_end, lbl_end, false);
        } else {
            uint32_t lbl_end = c->img.len;
            patch_bcond_w(&c->img, j_else, lbl_end, COND_EQ);
        }
        return;
    }
    case ND_WHILE: {
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->break_jumps[d].n = 0;
        c->cont_jumps[d].n = 0;
        uint32_t lbl_top = c->img.len;
        gen_expr(c, n->cond);
        emit_cmp_zero(c, n->cond->ty);
        uint32_t j_end = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W end
        gen_stmt(c, n->then_br);
        uint32_t b_top = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W top
        uint32_t lbl_end = c->img.len;
        patch_bcond_w(&c->img, j_end, lbl_end, COND_EQ);
        patch_bw(&c->img, b_top, lbl_top, false);
        for (uint32_t i = 0; i < c->break_jumps[d].n; i++)
            patch_bw(&c->img, c->break_jumps[d].offs[i], lbl_end, false);
        for (uint32_t i = 0; i < c->cont_jumps[d].n; i++)
            patch_bw(&c->img, c->cont_jumps[d].offs[i], lbl_top, false);
        c->loop_depth--;
        return;
    }
    case ND_DO: {
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->break_jumps[d].n = 0;
        c->cont_jumps[d].n = 0;
        uint32_t lbl_top = c->img.len;
        gen_stmt(c, n->then_br);
        uint32_t lbl_cond = c->img.len;
        gen_expr(c, n->cond);
        emit_cmp_zero(c, n->cond->ty);
        uint32_t j_top = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W top
        uint32_t lbl_end = c->img.len;
        patch_bcond_w(&c->img, j_top, lbl_top, COND_NE);
        for (uint32_t i = 0; i < c->break_jumps[d].n; i++)
            patch_bw(&c->img, c->break_jumps[d].offs[i], lbl_end, false);
        for (uint32_t i = 0; i < c->cont_jumps[d].n; i++)
            patch_bw(&c->img, c->cont_jumps[d].offs[i], lbl_cond, false);
        c->loop_depth--;
        return;
    }
    case ND_FOR: {
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->break_jumps[d].n = 0;
        c->cont_jumps[d].n = 0;
        if (n->init) gen_stmt(c, n->init);
        uint32_t lbl_cond = c->img.len;
        uint32_t j_end = 0;
        if (n->cond) {
            gen_expr(c, n->cond);
            emit_cmp_zero(c, n->cond->ty);
            j_end = c->img.len;
            emit32_inst(&c->img, 0xF000u, 0x8000u);
        }
        gen_stmt(c, n->then_br);
        uint32_t lbl_inc = c->img.len;
        if (n->inc) gen_expr(c, n->inc);
        uint32_t b_cond = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        uint32_t lbl_end = c->img.len;
        if (n->cond) patch_bcond_w(&c->img, j_end, lbl_end, COND_EQ);
        patch_bw(&c->img, b_cond, lbl_cond, false);
        for (uint32_t i = 0; i < c->break_jumps[d].n; i++)
            patch_bw(&c->img, c->break_jumps[d].offs[i], lbl_end, false);
        for (uint32_t i = 0; i < c->cont_jumps[d].n; i++)
            patch_bw(&c->img, c->cont_jumps[d].offs[i], lbl_inc, false);
        c->loop_depth--;
        return;
    }
    default:
        sgcc_error(c->diag, NULL, n->line, "unsupported statement node %d", (int)n->kind);
        return;
    }
}

// 実行時の関数シンボル（resolve_sym と同じ名前）
static const struct { const char *n; size_t off; } kR[] = {
    {"puts", offsetof(m33_ctx_t, addr_rt_puts)},
    {"putchar", offsetof(m33_ctx_t, addr_rt_putchar)},
    {"putint", offsetof(m33_ctx_t, addr_rt_putint)},
    {"printf", offsetof(m33_ctx_t, addr_rt_printf)},
    {"fprintf", offsetof(m33_ctx_t, addr_rt_fprintf)},
    {"sprintf", offsetof(m33_ctx_t, addr_rt_sprintf)},
    {"snprintf", offsetof(m33_ctx_t, addr_rt_snprintf)},
    {"vsnprintf", offsetof(m33_ctx_t, addr_rt_vsnprintf)},
    {"malloc", offsetof(m33_ctx_t, addr_rt_malloc)},
    {"calloc", offsetof(m33_ctx_t, addr_rt_calloc)},
    {"realloc", offsetof(m33_ctx_t, addr_rt_realloc)},
    {"free", offsetof(m33_ctx_t, addr_rt_free)},
    {"exit", offsetof(m33_ctx_t, addr_rt_exit)},
    {"abort", offsetof(m33_ctx_t, addr_rt_abort)},
    {"strlen", offsetof(m33_ctx_t, addr_rt_strlen)},
    {"strcmp", offsetof(m33_ctx_t, addr_rt_strcmp)},
    {"strcpy", offsetof(m33_ctx_t, addr_rt_strcpy)},
    {"strncpy", offsetof(m33_ctx_t, addr_rt_strncpy)},
    {"memcpy", offsetof(m33_ctx_t, addr_rt_memcpy)},
    {"memset", offsetof(m33_ctx_t, addr_rt_memset)},
    {"memcmp", offsetof(m33_ctx_t, addr_rt_memcmp)},
    {"fabs", offsetof(m33_ctx_t, addr_rt_dfabs)},
    {"fabsf", offsetof(m33_ctx_t, addr_rt_fabs)},
    {"sqrtf", offsetof(m33_ctx_t, addr_rt_sqrt)},
    {"__sgcc_f2d", offsetof(m33_ctx_t, addr_rt_f2d)},
    {"__sgcc_shl64", offsetof(m33_ctx_t, addr_rt_shl64)},
    {"__sgcc_lsr64", offsetof(m33_ctx_t, addr_rt_lsr64)},
    {"__sgcc_asr64", offsetof(m33_ctx_t, addr_rt_asr64)},
    {"__sgcc_udiv64", offsetof(m33_ctx_t, addr_rt_udiv64)},
    {"__sgcc_sdiv64", offsetof(m33_ctx_t, addr_rt_sdiv64)},
    {"setjmp", offsetof(m33_ctx_t, addr_rt_setjmp)},
    {"_setjmp", offsetof(m33_ctx_t, addr_rt_setjmp)},
    {"longjmp", offsetof(m33_ctx_t, addr_rt_longjmp)},
    {"_longjmp", offsetof(m33_ctx_t, addr_rt_longjmp)},
    {"__builtin_expect", offsetof(m33_ctx_t, addr_rt_expect)},
    {"__sgx_read_file", offsetof(m33_ctx_t, addr_rt_read_file)},
    {"__sgx_write_file", offsetof(m33_ctx_t, addr_rt_write_file)},
    {"__sgx_remove", offsetof(m33_ctx_t, addr_rt_remove)},
    {"remove", offsetof(m33_ctx_t, addr_rt_remove)},
    {"__sgx_rename", offsetof(m33_ctx_t, addr_rt_rename)},
    {"rename", offsetof(m33_ctx_t, addr_rt_rename)},
    {"__sgx_ms", offsetof(m33_ctx_t, addr_rt_ms)},
    {"__sgcc_get_fpscr", offsetof(m33_ctx_t, addr_rt_get_fpscr)},
    {"__sgcc_set_fpscr", offsetof(m33_ctx_t, addr_rt_set_fpscr)},
    {"__sgx_api", offsetof(m33_ctx_t, addr_rt_api)},
};
#define N_RT_SYMS ((int)(sizeof(kR) / sizeof(kR[0])))

static uint32_t *rt_field(m33_ctx_t *c, int i) {
    return (uint32_t *)((uint8_t *)c + kR[i].off);
}

// 組み込みの関数 name が要る（番地の欄に印を置く。出すときに本当の番地になる）
static void rt_mark(m33_ctx_t *c, const char *name) {
    for (const sgcc_obj_t *g = c->unit->globals; g != NULL; g = g->next) {
        if (g->is_defined && (g->name != NULL) && (strcmp(g->name, name) == 0)) return;
    }
    for (int i = 0; i < N_RT_SYMS; i++) {
        if (strcmp(kR[i].n, name) == 0) {
            *rt_field(c, i) = 0xFFFFFFFFu;
            return;
        }
    }
    for (int i = 0; i < N_MATH_STUBS; i++) {
        if (strcmp(k_math_stubs[i].name, name) == 0) c->addr_rt_dmath[i] = 0xFFFFFFFFu;
    }
}

static void rt_need(uint32_t user, uint32_t *callee) {
    if (user != 0) *callee = 0xFFFFFFFFu;
}

// -O0 は組み込みを全部、-O1 / -Os はコードと初期値から使われているものだけ
static void rt_select(m33_ctx_t *c) {
    if (c->opt == SGCC_O0) {
        for (int i = 0; i < N_RT_SYMS; i++) *rt_field(c, i) = 0xFFFFFFFFu;
        for (int i = 0; i < N_MATH_STUBS; i++) c->addr_rt_dmath[i] = 0xFFFFFFFFu;
        return;
    }
    for (int i = 0; i < c->n_call_fixups; i++) {
        if (c->call_fixups[i].sym_name != NULL) rt_mark(c, c->call_fixups[i].sym_name);
    }
    for (const sgcc_obj_t *g = c->unit->globals; g != NULL; g = g->next) {
        for (const sgcc_greloc_t *r = g->init_relocs; r != NULL; r = r->next) {
            rt_mark(c, r->sym_name);
        }
    }
    // 組み込みどうしの呼び出し
    rt_need(c->addr_rt_puts, &c->addr_rt_putchar);
    rt_need(c->addr_rt_calloc, &c->addr_rt_malloc);
    rt_need(c->addr_rt_calloc, &c->addr_rt_memset);
    rt_need(c->addr_rt_realloc, &c->addr_rt_malloc);
    rt_need(c->addr_rt_realloc, &c->addr_rt_memcpy);
    rt_need(c->addr_rt_realloc, &c->addr_rt_free);
    rt_need(c->addr_rt_abort, &c->addr_rt_exit);
    rt_need(c->addr_rt_sdiv64, &c->addr_rt_udiv64);
}

// ---- スタートアップ & 組み込み最小ランタイム (puts / putchar / putint / sgx_api) ----
static void emit_startup_and_runtime(m33_ctx_t *c, uint32_t *out_entry_off,
                                     bool with_startup) {
    if (with_startup) {
    align4(&c->img);
    // 1. _sgcc_start(r0=api, r1=argc, r2=argv):
    //    push {r4, lr}  (0xB510)
    //    ldr r3, [pc, #lit_api]  -> &__sgx_api_var
    //    str r0, [r3, #0]
    //    mov r0, r1  (argc)
    //    mov r1, r2  (argv)
    //    bl  main
    //    pop {r4, pc}   (0xBD10)
    *out_entry_off = c->img.len;
    emit16(&c->img, 0xB510u); // PUSH {r4, lr}
    emit_load_sym_addr(c, 3, "__sgx_api_var");
    emit16(&c->img, 0x6018u); // STR r0, [r3, #0]
    // 倍精度の表を受け取る（2026-12-14）: __sgcc_dtab = api->double_funcs(&count)、短い表なら 0
    emit16(&c->img, 0xB406u); // PUSH {r1, r2} (argc, argv)
    emit32_inst(&c->img, 0xF8D0u,
                (uint16_t)(0x3000u | (uint16_t)offsetof(sgx_api_t, double_funcs))); // LDR.W r3, [r0, #off]
    uint32_t j_nofn = c->img.len;
    emit16(&c->img, 0xB100u); // CBZ r3, skip（あとで埋める）
    emit16(&c->img, 0xB082u); // SUB sp, #8
    emit16(&c->img, 0x4668u); // MOV r0, sp (&count)
    emit16(&c->img, 0x4798u); // BLX r3
    emit16(&c->img, 0x9900u); // LDR r1, [sp, #0] (count)
    emit16(&c->img, 0xB002u); // ADD sp, #8
    emit16(&c->img, 0x2918u); // CMP r1, #DF_NEED (24)
    emit16(&c->img, 0xD200u); // BCS +0（足りていれば次の MOVS を飛ばす）
    emit16(&c->img, 0x2000u); // MOVS r0, #0
    emit_load_sym_addr(c, 3, "__sgcc_dtab_var");
    emit16(&c->img, 0x6018u); // STR r0, [r3, #0]
    uint32_t lbl_nofn = c->img.len;
    {
        // CBZ r3, lbl_nofn: imm = (target - (inst + 4)) / 2 を i:imm5 に
        uint32_t d = (lbl_nofn - (j_nofn + 4u)) / 2u;
        uint16_t hw = (uint16_t)(0xB100u | ((d & 0x20u) << 4) | ((d & 0x1Fu) << 3) | 3u);
        patch16(&c->img, j_nofn, hw);
    }
    emit16(&c->img, 0xBC06u); // POP {r1, r2}
    emit16(&c->img, 0x4608u); // MOV r0, r1
    emit16(&c->img, 0x4611u); // MOV r1, r2
    uint32_t bl_main = c->img.len;
    emit32_inst(&c->img, 0xF000u, 0xD000u);
    add_call_fixup(c, bl_main, "main");
    emit16(&c->img, 0xBD10u); // POP {r4, pc}
    flush_literal_pool(c);
    }

    // 2. __sgx_api(): return sgx_api_t*
    if (c->addr_rt_api != 0) {
        align4(&c->img);
        c->addr_rt_api = c->img.len;
        emit_load_sym_addr(c, 0, "__sgx_api_var");
        emit16(&c->img, 0x6800u); // LDR r0, [r0, #0]
        emit16(&c->img, 0x4770u); // BX lr
        flush_literal_pool(c);
    }

    // 3. putchar(int ch): term_write(&ch, 1)
    if (c->addr_rt_putchar != 0) {
        align4(&c->img);
        c->addr_rt_putchar = c->img.len;
        emit16(&c->img, 0xB510u); // PUSH {r4, lr}
        emit16(&c->img, 0xB403u); // PUSH {r0, r1} (sp[0] = ch, 8-byte aligned)
        emit_load_sym_addr(c, 3, "__sgx_api_var");
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0] (sgx)
        t_add_reg_imm(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, term_write));
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0] (term_write fn)
        emit16(&c->img, 0x4668u); // MOV r0, sp
        emit16(&c->img, 0x2101u); // MOVS r1, #1
        emit16(&c->img, 0x4798u); // BLX r3
        emit16(&c->img, 0xBC03u); // POP {r0, r1}
        emit16(&c->img, 0xBD10u); // POP {r4, pc}
        flush_literal_pool(c);
    }

    // 4. puts(const char *s): strlen して term_write(s, len) + putchar('\n')
    if (c->addr_rt_puts != 0) {
        align4(&c->img);
        c->addr_rt_puts = c->img.len;
        emit16(&c->img, 0xB530u); // PUSH {r4, r5, lr} -> wait, keep 8-byte: PUSH {r4, r5, r6, lr} = 0xB570
        c->img.len -= 2;
        emit16(&c->img, 0xB570u); // PUSH {r4, r5, r6, lr}
        emit16(&c->img, 0x4604u); // MOV r4, r0 (s)
        emit16(&c->img, 0x2500u); // MOVS r5, #0 (len)
        uint32_t lp = c->img.len;
        emit16(&c->img, 0x5D60u); // LDRB r0, [r4, r5]
        emit16(&c->img, 0x2800u); // CMP r0, #0
        uint32_t j_done = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x3501u); // ADDS r5, #1
        uint32_t b_lp = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W lp
        uint32_t lbl_done = c->img.len;
        patch_bcond_w(&c->img, j_done, lbl_done, COND_EQ);
        patch_bw(&c->img, b_lp, lp, false);
        // call term_write(r4, r5)
        emit_load_sym_addr(c, 3, "__sgx_api_var");
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0]
        t_add_reg_imm(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, term_write));
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0]
        emit16(&c->img, 0x4620u); // MOV r0, r4
        emit16(&c->img, 0x4629u); // MOV r1, r5
        emit16(&c->img, 0x4798u); // BLX r3
        // call putchar('\n')
        emit16(&c->img, 0x200Au); // MOVS r0, #10
        uint32_t bl_pc = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u);
        patch_bw(&c->img, bl_pc, c->addr_rt_putchar, true);
        emit16(&c->img, 0x2000u); // MOVS r0, #0
        emit16(&c->img, 0xBD70u); // POP {r4, r5, r6, pc}
        flush_literal_pool(c);
    }

    // 5. putint(int v): 10進数を表示 (term_write)
    if (c->addr_rt_putint != 0) {
        align4(&c->img);
        c->addr_rt_putint = c->img.len;
        emit16(&c->img, 0xB570u); // PUSH {r4, r5, r6, lr}
        emit16(&c->img, 0xB084u); // SUB sp, #16 (char buf[16])
        emit16(&c->img, 0x4604u); // MOV r4, r0 (v)
        emit16(&c->img, 0x2500u); // MOVS r5, #0 (neg flag)
        emit16(&c->img, 0x2C00u); // CMP r4, #0
        uint32_t j_pos = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BGE.W pos
        emit16(&c->img, 0x2501u); // MOVS r5, #1
        emit16(&c->img, 0x4264u); // RSBS r4, r4, #0 (r4 = -r4)
        uint32_t lbl_pos = c->img.len;
        patch_bcond_w(&c->img, j_pos, lbl_pos, COND_GE);
        // r6 = sp + 16 (end ptr)
        emit16(&c->img, 0x466Eu); // MOV r6, sp
        emit16(&c->img, 0x3610u); // ADDS r6, #16
        emit16(&c->img, 0x220Au); // MOVS r2, #10
        uint32_t lp_dig = c->img.len;
        // r0 = r4 / 10 (UDIV r0, r4, r2)
        emit32_inst(&c->img, 0xFBB4u, 0xF0F2u);
        // r1 = r4 - r0 * 10 (MLS r1, r0, r2, r4)
        emit32_inst(&c->img, 0xFB00u, 0x4112u);
        emit16(&c->img, 0x3130u); // ADDS r1, #'0'
        emit16(&c->img, 0x3E01u); // SUBS r6, #1
        emit16(&c->img, 0x7031u); // STRB r1, [r6, #0]
        emit16(&c->img, 0x4604u); // MOV r4, r0
        emit16(&c->img, 0x2C00u); // CMP r4, #0
        uint32_t j_more = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W lp_dig
        patch_bcond_w(&c->img, j_more, lp_dig, COND_NE);
        // if (r5) *--r6 = '-'
        emit16(&c->img, 0x2D00u); // CMP r5, #0
        uint32_t j_nosign = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W nosign
        emit16(&c->img, 0x3E01u); // SUBS r6, #1
        emit16(&c->img, 0x212Du); // MOVS r1, #'-'
        emit16(&c->img, 0x7031u); // STRB r1, [r6, #0]
        uint32_t lbl_nosign = c->img.len;
        patch_bcond_w(&c->img, j_nosign, lbl_nosign, COND_EQ);
        // len = (sp + 16) - r6
        emit16(&c->img, 0x4669u); // MOV r1, sp
        emit16(&c->img, 0x3110u); // ADDS r1, #16
        emit16(&c->img, 0x1B89u); // SUBS r1, r1, r6
        emit16(&c->img, 0x4630u); // MOV r0, r6
        emit_load_sym_addr(c, 3, "__sgx_api_var");
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0]
        t_add_reg_imm(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, term_write));
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0]
        emit16(&c->img, 0x4798u); // BLX r3
        emit16(&c->img, 0xB004u); // ADD sp, #16
        emit16(&c->img, 0x2000u); // MOVS r0, #0
        emit16(&c->img, 0xBD70u); // POP {r4, r5, r6, pc}
        flush_literal_pool(c);
    }

    // 6. printf(const char *fmt, ...): sgx->vsnprintf + sgx->term_write
    if (c->addr_rt_printf != 0) {
        align4(&c->img);
        c->addr_rt_printf = c->img.len;
        emit16(&c->img, 0xB40Eu); // PUSH {r1, r2, r3} (12B; sp == va_list)
        emit16(&c->img, 0x466Bu); // MOV r3, sp
        emit16(&c->img, 0xB570u); // PUSH {r4, r5, r6, lr} (16B)
        t_sub_reg_imm(&c->img, 13, 13, 260u); // 256B buf + 4B align pad (total 288B = 8*36)
        emit16(&c->img, 0x4604u); // MOV r4, r0 (fmt)
        emit16(&c->img, 0x461Du); // MOV r5, r3 (ap)
        emit_load_sym_addr(c, 6, "__sgx_api_var");
        emit16(&c->img, 0x6836u); // LDR r6, [r6, #0] (sgx)
        t_add_reg_imm(&c->img, 3, 6, (uint32_t)offsetof(sgx_api_t, vsnprintf));
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0] (vsnprintf fn)
        emit16(&c->img, 0x4668u); // MOV r0, sp (buf)
        t_mov_imm32(&c->img, 1, 256u); // r1 = 256
        emit16(&c->img, 0x4622u); // MOV r2, r4 (fmt)
        emit16(&c->img, 0x461Cu); // MOV r4, r3 (vsnprintf fn)
        emit16(&c->img, 0x462Bu); // MOV r3, r5 (ap)
        emit16(&c->img, 0x47A0u); // BLX r4
        emit16(&c->img, 0x2800u); // CMP r0, #0
        uint32_t j_pf_done = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BLE.W done
        emit16(&c->img, 0x28FFu); // CMP r0, #255
        uint32_t j_pf_wr = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BLE.W wr
        emit16(&c->img, 0x20FFu); // MOVS r0, #255
        uint32_t lbl_pf_wr = c->img.len;
        patch_bcond_w(&c->img, j_pf_wr, lbl_pf_wr, COND_LE);
        emit16(&c->img, 0x4605u); // MOV r5, r0 (save len)
        emit16(&c->img, 0x4601u); // MOV r1, r0
        emit16(&c->img, 0x4668u); // MOV r0, sp
        t_add_reg_imm(&c->img, 3, 6, (uint32_t)offsetof(sgx_api_t, term_write));
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0]
        emit16(&c->img, 0x4798u); // BLX r3
        emit16(&c->img, 0x4628u); // MOV r0, r5
        uint32_t lbl_pf_done = c->img.len;
        patch_bcond_w(&c->img, j_pf_done, lbl_pf_done, COND_LE);
        t_add_reg_imm(&c->img, 13, 13, 260u);
        emit16(&c->img, 0xBC72u); // POP {r1, r4, r5, r6} -> wait: stack has r4,r5,r6,lr! pop {r4,r5,r6} then pop {r1}!
        c->img.len -= 2;
        emit16(&c->img, 0xBC70u); // POP {r4, r5, r6}
        emit16(&c->img, 0xBC02u); // POP {r1} (lr)
        emit16(&c->img, 0xB003u); // ADD sp, #12
        emit16(&c->img, 0x4708u); // BX r1
        flush_literal_pool(c);
    }

    // 7. malloc(size_t n): 8B ヘッダ (先頭4Bにサイズ保存) 付きで sgx->psram_alloc(n+8, 8)
    if (c->addr_rt_malloc != 0) {
        align4(&c->img);
        c->addr_rt_malloc = c->img.len;
        emit16(&c->img, 0xB510u); // PUSH {r4, lr}
        emit16(&c->img, 0x4604u); // MOV r4, r0 (orig n)
        emit16(&c->img, 0x3008u); // ADDS r0, #8
        emit_load_sym_addr(c, 3, "__sgx_api_var");
        emit16(&c->img, 0x681Bu);
        t_add_reg_imm(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, psram_alloc));
        emit16(&c->img, 0x681Bu);
        emit16(&c->img, 0x2108u); // MOVS r1, #8
        emit16(&c->img, 0x4798u); // BLX r3
        emit16(&c->img, 0x2800u); // CMP r0, #0
        uint32_t j_ma_null = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x6004u); // STR r4, [r0, #0] (save size)
        emit16(&c->img, 0x3008u); // ADDS r0, #8 (return user ptr)
        uint32_t lbl_ma_done = c->img.len;
        patch_bcond_w(&c->img, j_ma_null, lbl_ma_done, COND_EQ);
        emit16(&c->img, 0xBD10u); // POP {r4, pc}
        flush_literal_pool(c);
    }

    // 8. free(void *p): if (p) sgx->psram_free((char *)p - 8)
    if (c->addr_rt_free != 0) {
        align4(&c->img);
        c->addr_rt_free = c->img.len;
        emit16(&c->img, 0xB510u);
        emit16(&c->img, 0x2800u); // CMP r0, #0
        uint32_t j_fr = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x3808u); // SUBS r0, #8
        emit_load_sym_addr(c, 3, "__sgx_api_var");
        emit16(&c->img, 0x681Bu);
        t_add_reg_imm(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, psram_free));
        emit16(&c->img, 0x681Bu);
        emit16(&c->img, 0x4798u);
        uint32_t lbl_fr = c->img.len;
        patch_bcond_w(&c->img, j_fr, lbl_fr, COND_EQ);
        emit16(&c->img, 0xBD10u);
        flush_literal_pool(c);
    }

    // 9. memset(void *dst, int c, size_t n)
    if (c->addr_rt_memset != 0) {
        align4(&c->img);
        c->addr_rt_memset = c->img.len;
        emit16(&c->img, 0x4603u); // MOV r3, r0 (ret)
        uint32_t lp_ms = c->img.len;
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_ms = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x7001u); // STRB r1, [r0, #0]
        emit16(&c->img, 0x3001u); // ADDS r0, #1
        emit16(&c->img, 0x3A01u); // SUBS r2, #1
        uint32_t b_ms = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        uint32_t lbl_ms = c->img.len;
        patch_bcond_w(&c->img, j_ms, lbl_ms, COND_EQ);
        patch_bw(&c->img, b_ms, lp_ms, false);
        emit16(&c->img, 0x4618u); // MOV r0, r3
        emit16(&c->img, 0x4770u); // BX lr
    }

    // 10. calloc(size_t nm, size_t sz)
    if (c->addr_rt_calloc != 0) {
        align4(&c->img);
        c->addr_rt_calloc = c->img.len;
        emit16(&c->img, 0xB510u); // PUSH {r4, lr}
        emit16(&c->img, 0x4348u); // MULS r0, r1
        emit16(&c->img, 0x4604u); // MOV r4, r0
        uint32_t bl_ma = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u);
        patch_bw(&c->img, bl_ma, c->addr_rt_malloc, true);
        emit16(&c->img, 0x2800u);
        uint32_t j_ca = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x2100u); // MOVS r1, #0
        emit16(&c->img, 0x4622u); // MOV r2, r4
        uint32_t bl_ms = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u);
        patch_bw(&c->img, bl_ms, c->addr_rt_memset, true);
        uint32_t lbl_ca = c->img.len;
        patch_bcond_w(&c->img, j_ca, lbl_ca, COND_EQ);
        emit16(&c->img, 0xBD10u);
    }

    // 11. exit(int code) / abort(void)
    if (c->addr_rt_exit != 0) {
        align4(&c->img);
        c->addr_rt_exit = c->img.len;
        emit_load_sym_addr(c, 3, "__sgx_api_var");
        emit16(&c->img, 0x681Bu);
        t_add_reg_imm(&c->img, 3, 3, (uint32_t)offsetof(sgx_api_t, exit));
        emit16(&c->img, 0x681Bu);
        emit16(&c->img, 0x4798u); // BLX r3
        emit16(&c->img, 0xE7FEu); // B .
        flush_literal_pool(c);
    }

    if (c->addr_rt_abort != 0) {
        align4(&c->img);
        c->addr_rt_abort = c->img.len;
        emit16(&c->img, 0x2086u); // MOVS r0, #134
        uint32_t b_ex = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        patch_bw(&c->img, b_ex, c->addr_rt_exit, false);
    }

    // 12. strlen(const char *s)
    if (c->addr_rt_strlen != 0) {
        align4(&c->img);
        c->addr_rt_strlen = c->img.len;
        emit16(&c->img, 0x2100u); // MOVS r1, #0
        uint32_t lp_sl = c->img.len;
        emit16(&c->img, 0x5C42u); // LDRB r2, [r0, r1]
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_sl = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u);
        emit16(&c->img, 0x3101u); // ADDS r1, #1
        uint32_t b_sl = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        uint32_t lbl_sl = c->img.len;
        patch_bcond_w(&c->img, j_sl, lbl_sl, COND_EQ);
        patch_bw(&c->img, b_sl, lp_sl, false);
        emit16(&c->img, 0x4608u); // MOV r0, r1
        emit16(&c->img, 0x4770u); // BX lr
    }

    // 13. strcmp(const char *a, const char *b)
    if (c->addr_rt_strcmp != 0) {
        align4(&c->img);
        c->addr_rt_strcmp = c->img.len;
        uint32_t lp_sc = c->img.len;
        emit16(&c->img, 0x7802u); // LDRB r2, [r0, #0]
        emit16(&c->img, 0x780Bu); // LDRB r3, [r1, #0]
        emit16(&c->img, 0x429Au); // CMP r2, r3
        uint32_t j_sc1 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W done
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_sc2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x3001u); // ADDS r0, #1
        emit16(&c->img, 0x3101u); // ADDS r1, #1
        uint32_t b_sc = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        uint32_t lbl_sc = c->img.len;
        patch_bcond_w(&c->img, j_sc1, lbl_sc, COND_NE);
        patch_bcond_w(&c->img, j_sc2, lbl_sc, COND_EQ);
        patch_bw(&c->img, b_sc, lp_sc, false);
        emit16(&c->img, 0x1AD0u); // SUBS r0, r2, r3
        emit16(&c->img, 0x4770u);
    }

    // 14. strcpy(char *dst, const char *src)
    if (c->addr_rt_strcpy != 0) {
        align4(&c->img);
        c->addr_rt_strcpy = c->img.len;
        emit16(&c->img, 0x4603u); // MOV r3, r0
        uint32_t lp_cp = c->img.len;
        emit16(&c->img, 0x780Au); // LDRB r2, [r1, #0]
        emit16(&c->img, 0x7002u); // STRB r2, [r0, #0]
        emit16(&c->img, 0x3001u); // ADDS r0, #1
        emit16(&c->img, 0x3101u); // ADDS r1, #1
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_cp = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W lp_cp
        patch_bcond_w(&c->img, j_cp, lp_cp, COND_NE);
        emit16(&c->img, 0x4618u); // MOV r0, r3
        emit16(&c->img, 0x4770u);
    }

    // 15. memcpy(void *dst, const void *src, size_t n)
    if (c->addr_rt_memcpy != 0) {
        align4(&c->img);
        c->addr_rt_memcpy = c->img.len;
        emit16(&c->img, 0xB510u); // PUSH {r4, lr}
        emit16(&c->img, 0x4604u); // MOV r4, r0
        uint32_t lp_mc = c->img.len;
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_mc = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u);
        emit16(&c->img, 0x780Bu); // LDRB r3, [r1, #0]
        emit16(&c->img, 0x7003u); // STRB r3, [r0, #0]
        emit16(&c->img, 0x3001u);
        emit16(&c->img, 0x3101u);
        emit16(&c->img, 0x3A01u);
        uint32_t b_mc = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        uint32_t lbl_mc = c->img.len;
        patch_bcond_w(&c->img, j_mc, lbl_mc, COND_EQ);
        patch_bw(&c->img, b_mc, lp_mc, false);
        emit16(&c->img, 0x4620u); // MOV r0, r4
        emit16(&c->img, 0xBD10u);
    }

    // 16. memcmp(const void *a, const void *b, size_t n)
    if (c->addr_rt_memcmp != 0) {
        align4(&c->img);
        c->addr_rt_memcmp = c->img.len;
        emit16(&c->img, 0xB510u);
        uint32_t lp_mm = c->img.len;
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_mm0 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W eq
        emit16(&c->img, 0x7803u); // LDRB r3, [r0, #0]
        emit16(&c->img, 0x780Cu); // LDRB r4, [r1, #0]
        emit16(&c->img, 0x42A3u); // CMP r3, r4
        uint32_t j_mm1 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W diff
        emit16(&c->img, 0x3001u);
        emit16(&c->img, 0x3101u);
        emit16(&c->img, 0x3A01u);
        uint32_t b_mm = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u);
        uint32_t lbl_mm0 = c->img.len;
        emit16(&c->img, 0x2000u); // MOVS r0, #0
        emit16(&c->img, 0xBD10u);
        uint32_t lbl_mm1 = c->img.len;
        emit16(&c->img, 0x1B18u); // SUBS r0, r3, r4
        emit16(&c->img, 0xBD10u);
        patch_bcond_w(&c->img, j_mm0, lbl_mm0, COND_EQ);
        patch_bcond_w(&c->img, j_mm1, lbl_mm1, COND_NE);
        patch_bw(&c->img, b_mm, lp_mm, false);
    }

    // 17. sprintf(char *dst, const char *fmt, ...): sgx->vsnprintf(dst, 65536, fmt, ap)
    if (c->addr_rt_sprintf != 0) {
        align4(&c->img);
        c->addr_rt_sprintf = c->img.len;
        emit16(&c->img, 0xB40Cu); // PUSH {r2, r3} (8B; sp == ap)
        emit16(&c->img, 0x466Bu); // MOV r3, sp (ap)
        emit16(&c->img, 0xB510u); // PUSH {r4, lr} (8B; total 16B = 8-byte aligned)
        emit16(&c->img, 0x460Cu); // MOV r4, r1 (fmt)
        emit_load_sym_addr(c, 2, "__sgx_api_var");
        emit16(&c->img, 0x6812u); // LDR r2, [r2, #0] (sgx)
        t_add_reg_imm(&c->img, 2, 2, (uint32_t)offsetof(sgx_api_t, vsnprintf));
        emit16(&c->img, 0x6812u); // LDR r2, [r2, #0] (vsnprintf fn)
        emit16(&c->img, 0x4694u); // MOV r12, r2
        t_mov_imm32(&c->img, 1, 65536u); // r1 = 65536
        emit16(&c->img, 0x4622u); // MOV r2, r4 (fmt)
        emit16(&c->img, 0x47E0u); // BLX r12
        emit16(&c->img, 0xBC10u); // POP {r4}
        emit16(&c->img, 0xBC02u); // POP {r1} (lr)
        emit16(&c->img, 0xB002u); // ADD sp, #8
        emit16(&c->img, 0x4708u); // BX r1
        flush_literal_pool(c);
    }

    // 18. strncpy(char *dst, const char *src, size_t n)
    if (c->addr_rt_strncpy != 0) {
        align4(&c->img);
        c->addr_rt_strncpy = c->img.len;
        emit16(&c->img, 0xB510u); // PUSH {r4, lr}
        emit16(&c->img, 0x4604u); // MOV r4, r0
        uint32_t lp_snc1 = c->img.len;
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_snc_done1 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x780Bu); // LDRB r3, [r1, #0]
        emit16(&c->img, 0x7003u); // STRB r3, [r0, #0]
        emit16(&c->img, 0x3001u); // ADDS r0, #1
        emit16(&c->img, 0x3101u); // ADDS r1, #1
        emit16(&c->img, 0x3A01u); // SUBS r2, #1
        emit16(&c->img, 0x2B00u); // CMP r3, #0
        uint32_t j_snc_lp1 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BNE.W lp_snc1
        uint32_t lp_snc2 = c->img.len;
        emit16(&c->img, 0x2A00u); // CMP r2, #0
        uint32_t j_snc_done2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        emit16(&c->img, 0x2300u); // MOVS r3, #0
        emit16(&c->img, 0x7003u); // STRB r3, [r0, #0]
        emit16(&c->img, 0x3001u); // ADDS r0, #1
        emit16(&c->img, 0x3A01u); // SUBS r2, #1
        uint32_t b_snc_lp2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W lp_snc2
        uint32_t lbl_snc_done = c->img.len;
        patch_bcond_w(&c->img, j_snc_done1, lbl_snc_done, COND_EQ);
        patch_bcond_w(&c->img, j_snc_lp1, lp_snc1, COND_NE);
        patch_bcond_w(&c->img, j_snc_done2, lbl_snc_done, COND_EQ);
        patch_bw(&c->img, b_snc_lp2, lp_snc2, false);
        emit16(&c->img, 0x4620u); // MOV r0, r4
        emit16(&c->img, 0xBD10u); // POP {r4, pc}
    }

    // 19. fabs(double x) / fabsf(float x)
    if (c->addr_rt_fabs != 0) {
        align4(&c->img);
        c->addr_rt_fabs = c->img.len;
        emit32_inst(&c->img, 0xEE00u, 0x0A10u); // VMOV s0, r0
        emit32_inst(&c->img, 0xEEB0u, 0x0AC0u); // VABS.F32 s0, s0
        emit32_inst(&c->img, 0xEE10u, 0x0A10u); // VMOV r0, s0
        emit16(&c->img, 0x4770u); // BX lr
    }

    // 19a. fabs(double x): 符号ビットを落とす（r0:r1）
    if (c->addr_rt_dfabs != 0) {
        align4(&c->img);
        c->addr_rt_dfabs = c->img.len;
        emit32_inst(&c->img, 0xF021u, 0x4100u); // BIC.W r1, r1, #0x80000000
        emit16(&c->img, 0x4770u); // BX lr
    }

    // 19b. 倍精度の表の関数（sqrt・sin・cos・exp・log・pow など 33 本）へ飛ぶ（DCP の版）
    //   引数は AAPCS のまま（r0:r1、2 引数なら r2:r3）なので、そのまま表の番地へ尾で飛ぶ
    for (int mi = 0; mi < N_MATH_STUBS; mi++) {
        if ((c->addr_rt_dmath[mi] == 0) || (c->opt != SGCC_O0)) continue; // 踏み台のほうで出す
        align4(&c->img);
        c->addr_rt_dmath[mi] = c->img.len;
        emit_load_sym_addr(c, 12, "__sgcc_dtab_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]
        emit32_inst(&c->img, 0xF8DCu,
                    (uint16_t)(0xC000u | (uint16_t)(k_math_stubs[mi].idx * 4)));
        emit16(&c->img, 0x4760u); // BX r12
        flush_literal_pool(c);
    }

    // 19d. 64 ビット整数（long long）のシフト・除算（2026-12-15）
    if (c->addr_rt_shl64 != 0) {
        align4(&c->img);
        c->addr_rt_shl64 = c->img.len;
        emit_u16_code(c, k_shl64_code, (uint32_t)(sizeof k_shl64_code / sizeof k_shl64_code[0]));
    }

    if (c->addr_rt_lsr64 != 0) {
        align4(&c->img);
        c->addr_rt_lsr64 = c->img.len;
        emit_u16_code(c, k_lsr64_code, (uint32_t)(sizeof k_lsr64_code / sizeof k_lsr64_code[0]));
    }

    if (c->addr_rt_asr64 != 0) {
        align4(&c->img);
        c->addr_rt_asr64 = c->img.len;
        emit_u16_code(c, k_asr64_code, (uint32_t)(sizeof k_asr64_code / sizeof k_asr64_code[0]));
    }

    if (c->addr_rt_udiv64 != 0) {
        align4(&c->img);
        c->addr_rt_udiv64 = c->img.len;
        emit_u16_code(c, k_udiv64_code, (uint32_t)(sizeof k_udiv64_code / sizeof k_udiv64_code[0]));
    }

    if (c->addr_rt_sdiv64 != 0) {
        align4(&c->img);
        c->addr_rt_sdiv64 = c->img.len;
        emit_u16_code(c, k_sdiv64_code, (uint32_t)(sizeof k_sdiv64_code / sizeof k_sdiv64_code[0]));
        patch_bw(&c->img, c->addr_rt_sdiv64 + 42u, c->addr_rt_udiv64, true); // BL __sgcc_udiv64
    }

    // 19c. __sgcc_f2d: float（r0）-> double（r0:r1）。表に __aeabi_f2d が無いので自前
    //   符号 r3、指数 r2、仮数 r1。非正規化数は FPU で 2^64 倍して正規化してから直す
    if (c->addr_rt_f2d != 0) {
        align4(&c->img);
        c->addr_rt_f2d = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x4300u); // AND.W r3, r0, #0x80000000
        emit32_inst(&c->img, 0xF3C0u, 0x52C7u); // UBFX r2, r0, #23, #8
        emit32_inst(&c->img, 0xF3C0u, 0x0116u); // UBFX r1, r0, #0, #23
        emit16(&c->img, 0x2AFFu);               // CMP r2, #255
        uint32_t j_f2d_inf = c->img.len;
        emit16(&c->img, 0xD000u);               // BEQ infnan（あとで埋める）
        emit16(&c->img, 0x2A00u);               // CMP r2, #0
        uint32_t j_f2d_zd = c->img.len;
        emit16(&c->img, 0xD000u);               // BEQ zero_or_denorm
        t_addw(&c->img, 2, 2, 896u);            // ADDW r2, r2, #(1023 - 127)
        uint32_t lbl_f2d_compose = c->img.len;
        emit32_inst(&c->img, 0xEA43u, 0x5302u); // ORR.W r3, r3, r2, LSL #20
        emit32_inst(&c->img, 0xEA43u, 0x03D1u); // ORR.W r3, r3, r1, LSR #3
        emit16(&c->img, 0x0748u);               // LSLS r0, r1, #29
        emit16(&c->img, 0x4619u);               // MOV r1, r3
        emit16(&c->img, 0x4770u);               // BX lr
        uint32_t lbl_f2d_inf = c->img.len;
        t_movw(&c->img, 2, 2047u);              // MOVW r2, #0x7FF
        uint32_t b_f2d_c1 = c->img.len;
        emit16(&c->img, 0xE000u);               // B compose
        uint32_t lbl_f2d_zd = c->img.len;
        emit16(&c->img, 0x2900u);               // CMP r1, #0
        uint32_t j_f2d_den = c->img.len;
        emit16(&c->img, 0xD000u);               // BNE denorm
        emit16(&c->img, 0x2000u);               // MOVS r0, #0
        emit16(&c->img, 0x4619u);               // MOV r1, r3 (±0.0)
        emit16(&c->img, 0x4770u);               // BX lr
        uint32_t lbl_f2d_den = c->img.len;
        emit32_inst(&c->img, 0xEE00u, 0x0A10u); // VMOV s0, r0
        t_mov_imm32(&c->img, 2, 0x5F800000u);   // 2^64（float）
        emit32_inst(&c->img, 0xEE00u, 0x2A90u); // VMOV s1, r2
        emit32_inst(&c->img, 0xEE20u, 0x0A80u); // VMUL.F32 s0, s1, s0
        emit32_inst(&c->img, 0xEE10u, 0x0A10u); // VMOV r0, s0
        emit32_inst(&c->img, 0xF3C0u, 0x52C7u); // UBFX r2, r0, #23, #8
        emit32_inst(&c->img, 0xF3C0u, 0x0116u); // UBFX r1, r0, #0, #23
        t_addw(&c->img, 2, 2, 832u);            // ADDW r2, r2, #(1023 - 127 - 64)
        uint32_t b_f2d_c2 = c->img.len;
        emit16(&c->img, 0xE000u);               // B compose
        {
            // 16 ビットの条件分岐 / 無条件分岐を埋める
            uint32_t fx[5][3] = {
                {j_f2d_inf, lbl_f2d_inf, 0x0u /* EQ */}, {j_f2d_zd, lbl_f2d_zd, 0x0u},
                {j_f2d_den, lbl_f2d_den, 0x1u /* NE */}, {b_f2d_c1, lbl_f2d_compose, 0xFFu},
                {b_f2d_c2, lbl_f2d_compose, 0xFFu}};
            for (int k = 0; k < 5; k++) {
                int32_t d = ((int32_t)fx[k][1] - (int32_t)(fx[k][0] + 4u)) / 2;
                uint16_t hw = (fx[k][2] == 0xFFu)
                                  ? (uint16_t)(0xE000u | ((uint32_t)d & 0x7FFu))
                                  : (uint16_t)(0xD000u | (fx[k][2] << 8) | ((uint32_t)d & 0xFFu));
                patch16(&c->img, fx[k][0], hw);
            }
        }
    }

    // 20. __builtin_expect(long exp, long c) -> return exp
    if (c->addr_rt_expect != 0) {
        align4(&c->img);
        c->addr_rt_expect = c->img.len;
        emit16(&c->img, 0x4770u); // BX lr
    }

    // 21. fprintf(FILE *fp, const char *fmt, ...): sgx->vsnprintf + sgx->term_write
    if (c->addr_rt_fprintf != 0) {
        align4(&c->img);
        c->addr_rt_fprintf = c->img.len;
        emit16(&c->img, 0xB40Cu); // PUSH {r2, r3} (8B; sp == ap)
        emit16(&c->img, 0x466Bu); // MOV r3, sp
        emit16(&c->img, 0xB570u); // PUSH {r4, r5, r6, lr} (16B)
        t_sub_reg_imm(&c->img, 13, 13, 256u); // 256B buf (total 280B = 8*35)
        emit16(&c->img, 0x460Cu); // MOV r4, r1 (fmt)
        emit16(&c->img, 0x461Du); // MOV r5, r3 (ap)
        emit_load_sym_addr(c, 6, "__sgx_api_var");
        emit16(&c->img, 0x6836u); // LDR r6, [r6, #0] (sgx)
        t_add_reg_imm(&c->img, 3, 6, (uint32_t)offsetof(sgx_api_t, vsnprintf));
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0]
        emit16(&c->img, 0x4668u); // MOV r0, sp (buf)
        t_mov_imm32(&c->img, 1, 256u);
        emit16(&c->img, 0x4622u); // MOV r2, r4 (fmt)
        emit16(&c->img, 0x461Cu); // MOV r4, r3 (vsnprintf fn)
        emit16(&c->img, 0x462Bu); // MOV r3, r5 (ap)
        emit16(&c->img, 0x47A0u); // BLX r4
        emit16(&c->img, 0x2800u); // CMP r0, #0
        uint32_t j_fp_done = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BLE.W done
        emit16(&c->img, 0x28FFu); // CMP r0, #255
        uint32_t j_fp_wr = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BLE.W wr
        emit16(&c->img, 0x20FFu); // MOVS r0, #255
        uint32_t lbl_fp_wr = c->img.len;
        patch_bcond_w(&c->img, j_fp_wr, lbl_fp_wr, COND_LE);
        emit16(&c->img, 0x4605u); // MOV r5, r0
        emit16(&c->img, 0x4601u); // MOV r1, r0
        emit16(&c->img, 0x4668u); // MOV r0, sp
        t_add_reg_imm(&c->img, 3, 6, (uint32_t)offsetof(sgx_api_t, term_write));
        emit16(&c->img, 0x681Bu); // LDR r3, [r3, #0]
        emit16(&c->img, 0x4798u); // BLX r3
        emit16(&c->img, 0x4628u); // MOV r0, r5
        uint32_t lbl_fp_done = c->img.len;
        patch_bcond_w(&c->img, j_fp_done, lbl_fp_done, COND_LE);
        t_add_reg_imm(&c->img, 13, 13, 256u);
        emit16(&c->img, 0xBC70u); // POP {r4, r5, r6}
        emit16(&c->img, 0xBC02u); // POP {r1} (lr)
        emit16(&c->img, 0xB002u); // ADD sp, #8
        emit16(&c->img, 0x4708u); // BX r1
        flush_literal_pool(c);
    }

    // 22. __sgx_read_file(path, dst, max, got) -> sgx->read_file(r0, r1, r2, r3)
    if (c->addr_rt_read_file != 0) {
        align4(&c->img);
        c->addr_rt_read_file = c->img.len;
        emit16(&c->img, 0xB510u); // PUSH {r4, lr}
        emit_load_sym_addr(c, 12, "__sgx_api_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]
        t_add_reg_imm(&c->img, 12, 12, (uint32_t)offsetof(sgx_api_t, read_file));
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]
        emit16(&c->img, 0x47E0u); // BLX r12
        emit16(&c->img, 0xBD10u); // POP {r4, pc}
        flush_literal_pool(c);
    }

    // 23. __sgx_write_file(path, src, len) -> sgx->write_file(r0, r1, r2)
    if (c->addr_rt_write_file != 0) {
        align4(&c->img);
        c->addr_rt_write_file = c->img.len;
        emit16(&c->img, 0xB510u); // PUSH {r4, lr}
        emit_load_sym_addr(c, 12, "__sgx_api_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]
        t_add_reg_imm(&c->img, 12, 12, (uint32_t)offsetof(sgx_api_t, write_file));
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]
        emit16(&c->img, 0x47E0u); // BLX r12
        emit16(&c->img, 0xBD10u); // POP {r4, pc}
        flush_literal_pool(c);
    }

    // 24. snprintf(char *dst, size_t n, const char *fmt, ...): sgx->vsnprintf(dst, n, fmt, ap)
    // vsnprintf(char *dst, size_t n, const char *fmt, va_list ap): sgx->vsnprintf へそのまま渡す
    if (c->addr_rt_vsnprintf != 0) {
        align4(&c->img);
        c->addr_rt_vsnprintf = c->img.len;
        emit_load_sym_addr(c, 12, "__sgx_api_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]（sgx）
        emit32_inst(&c->img, 0xF8DCu,
                    (uint16_t)(0xC000u | offsetof(sgx_api_t, vsnprintf))); // LDR.W r12, [r12, #off]（fn）
        emit16(&c->img, 0x4760u); // BX r12
        flush_literal_pool(c);
    }

    if (c->addr_rt_snprintf != 0) {
        align4(&c->img);
        c->addr_rt_snprintf = c->img.len;
        emit16(&c->img, 0xB408u); // PUSH {r3} (4B; sp == ap)
        emit16(&c->img, 0x466Bu); // MOV r3, sp (ap)
        emit16(&c->img, 0xB530u); // PUSH {r4, r5, lr} (12B; total 16B = 8B aligned)
        emit_load_sym_addr(c, 12, "__sgx_api_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]
        t_add_reg_imm(&c->img, 12, 12, (uint32_t)offsetof(sgx_api_t, vsnprintf));
        emit32_inst(&c->img, 0xF8DCu, 0xC000u); // LDR.W r12, [r12, #0]
        emit16(&c->img, 0x47E0u); // BLX r12
        emit16(&c->img, 0xBC30u); // POP {r4, r5}
        emit16(&c->img, 0xBC02u); // POP {r1} (lr)
        emit16(&c->img, 0xB001u); // ADD sp, #4
        emit16(&c->img, 0x4708u); // BX r1
        flush_literal_pool(c);
    }

    // 25. realloc(void *p, size_t n)
    if (c->addr_rt_realloc != 0) {
        align4(&c->img);
        c->addr_rt_realloc = c->img.len;
        emit16(&c->img, 0xB570u); // PUSH {r4, r5, r6, lr}
        emit16(&c->img, 0x4604u); // MOV r4, r0 (old p)
        emit16(&c->img, 0x460Du); // MOV r5, r1 (new n)
        emit16(&c->img, 0x2C00u); // CMP r4, #0
        uint32_t j_ra_null = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W just_malloc
        emit16(&c->img, 0x2D00u); // CMP r5, #0
        uint32_t j_ra_zero = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W just_free
        emit16(&c->img, 0x4628u); // MOV r0, r5
        uint32_t bl_ra_m1 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u); // BL malloc
        patch_bw(&c->img, bl_ra_m1, c->addr_rt_malloc, true);
        emit16(&c->img, 0x4606u); // MOV r6, r0 (new ptr)
        emit16(&c->img, 0x2E00u); // CMP r6, #0
        uint32_t j_ra_oom = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BEQ.W done
        // old_sz = *(uint32_t *)(r4 - 8)
        emit16(&c->img, 0x4622u); // MOV r2, r4
        emit16(&c->img, 0x3A08u); // SUBS r2, #8
        emit16(&c->img, 0x6812u); // LDR r2, [r2, #0]
        emit16(&c->img, 0x42AAu); // CMP r2, r5
        uint32_t j_ra_min = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x8000u); // BLS.W copy
        emit16(&c->img, 0x462Au); // MOV r2, r5
        uint32_t lbl_ra_copy = c->img.len;
        patch_bcond_w(&c->img, j_ra_min, lbl_ra_copy, COND_LS);
        emit16(&c->img, 0x4630u); // MOV r0, r6 (dst)
        emit16(&c->img, 0x4621u); // MOV r1, r4 (src)
        uint32_t bl_ra_mc = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u); // BL memcpy
        patch_bw(&c->img, bl_ra_mc, c->addr_rt_memcpy, true);
        emit16(&c->img, 0x4620u); // MOV r0, r4
        uint32_t bl_ra_fr = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u); // BL free
        patch_bw(&c->img, bl_ra_fr, c->addr_rt_free, true);
        emit16(&c->img, 0x4630u); // MOV r0, r6
        uint32_t b_ra_done = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W done
        uint32_t lbl_ra_null = c->img.len;
        emit16(&c->img, 0x4628u); // MOV r0, r5
        uint32_t bl_ra_m2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u); // BL malloc
        patch_bw(&c->img, bl_ra_m2, c->addr_rt_malloc, true);
        uint32_t b_ra_done2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0x9000u); // B.W done
        uint32_t lbl_ra_zero = c->img.len;
        emit16(&c->img, 0x4620u); // MOV r0, r4
        uint32_t bl_ra_fr2 = c->img.len;
        emit32_inst(&c->img, 0xF000u, 0xD000u); // BL free
        patch_bw(&c->img, bl_ra_fr2, c->addr_rt_free, true);
        emit16(&c->img, 0x2000u); // MOVS r0, #0
        uint32_t lbl_ra_done = c->img.len;
        patch_bcond_w(&c->img, j_ra_null, lbl_ra_null, COND_EQ);
        patch_bcond_w(&c->img, j_ra_zero, lbl_ra_zero, COND_EQ);
        patch_bcond_w(&c->img, j_ra_oom, lbl_ra_done, COND_EQ);
        patch_bw(&c->img, b_ra_done, lbl_ra_done, false);
        patch_bw(&c->img, b_ra_done2, lbl_ra_done, false);
        emit16(&c->img, 0xBD70u); // POP {r4, r5, r6, pc}
    }

    // 26. sqrt(double x) / sqrtf(float x): Cortex-M33 FPv5-SP VSQRT.F32
    if (c->addr_rt_sqrt != 0) {
        align4(&c->img);
        c->addr_rt_sqrt = c->img.len;
        emit32_inst(&c->img, 0xEE00u, 0x0A10u); // VMOV s0, r0
        emit32_inst(&c->img, 0xEEB1u, 0x0AC0u); // VSQRT.F32 s0, s0
        emit32_inst(&c->img, 0xEE10u, 0x0A10u); // VMOV r0, s0
        emit16(&c->img, 0x4770u); // BX lr
    }

    // 27. setjmp(jmp_buf env): save r4-r11, sp, lr; return 0
    if (c->addr_rt_setjmp != 0) {
        align4(&c->img);
        c->addr_rt_setjmp = c->img.len;
        emit32_inst(&c->img, 0xE8A0u, 0x0FF0u); // STMIA.W r0!, {r4-r11}
        emit16(&c->img, 0x466Au); // MOV r2, sp
        emit16(&c->img, 0x4673u); // MOV r3, lr
        emit16(&c->img, 0xC00Cu); // STMIA r0!, {r2, r3}
        emit16(&c->img, 0x2000u); // MOVS r0, #0
        emit16(&c->img, 0x4770u); // BX lr
    }

    // 28. longjmp(jmp_buf env, int val): restore r4-r11, sp, lr; return (val ? val : 1)
    if (c->addr_rt_longjmp != 0) {
        align4(&c->img);
        c->addr_rt_longjmp = c->img.len;
        emit32_inst(&c->img, 0xE8B0u, 0x0FF0u); // LDMIA.W r0!, {r4-r11}
        emit16(&c->img, 0xC80Cu); // LDMIA r0!, {r2, r3}
        emit16(&c->img, 0x4695u); // MOV sp, r2
        emit16(&c->img, 0x4608u); // MOV r0, r1
        emit16(&c->img, 0x2800u); // CMP r0, #0
        emit16(&c->img, 0xD100u); // BNE.N +2
        emit16(&c->img, 0x2001u); // MOVS r0, #1
        emit16(&c->img, 0x4718u); // BX r3
    }

    // 29. __sgx_remove(path) -> sgx->remove(r0)
    if (c->addr_rt_remove != 0) {
        align4(&c->img);
        c->addr_rt_remove = c->img.len;
        emit16(&c->img, 0xB510u);
        emit_load_sym_addr(c, 12, "__sgx_api_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u);
        t_add_reg_imm(&c->img, 12, 12, (uint32_t)offsetof(sgx_api_t, remove));
        emit32_inst(&c->img, 0xF8DCu, 0xC000u);
        emit16(&c->img, 0x47E0u);
        emit16(&c->img, 0xBD10u);
        flush_literal_pool(c);
    }

    // 30. __sgx_rename(from, to) -> sgx->rename(r0, r1)
    if (c->addr_rt_rename != 0) {
        align4(&c->img);
        c->addr_rt_rename = c->img.len;
        emit16(&c->img, 0xB510u);
        emit_load_sym_addr(c, 12, "__sgx_api_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u);
        t_add_reg_imm(&c->img, 12, 12, (uint32_t)offsetof(sgx_api_t, rename));
        emit32_inst(&c->img, 0xF8DCu, 0xC000u);
        emit16(&c->img, 0x47E0u);
        emit16(&c->img, 0xBD10u);
        flush_literal_pool(c);
    }

    // 31. __sgx_ms(void) -> sgx->ms()
    if (c->addr_rt_ms != 0) {
        align4(&c->img);
        c->addr_rt_ms = c->img.len;
        emit16(&c->img, 0xB510u);
        emit_load_sym_addr(c, 12, "__sgx_api_var");
        emit32_inst(&c->img, 0xF8DCu, 0xC000u);
        t_add_reg_imm(&c->img, 12, 12, (uint32_t)offsetof(sgx_api_t, ms));
        emit32_inst(&c->img, 0xF8DCu, 0xC000u);
        emit16(&c->img, 0x47E0u);
        emit16(&c->img, 0xBD10u);
        flush_literal_pool(c);
    }

    // 32. __sgcc_get_fpscr(void) / __sgcc_set_fpscr(unsigned int v): Cortex-M33 FPv5-SP FPSCR
    if (c->addr_rt_get_fpscr != 0) {
        align4(&c->img);
        c->addr_rt_get_fpscr = c->img.len;
        emit32_inst(&c->img, 0xEEF1u, 0x0A10u); // VMRS r0, FPSCR
        emit16(&c->img, 0x4770u); // BX lr
    }

    if (c->addr_rt_set_fpscr != 0) {
        align4(&c->img);
        c->addr_rt_set_fpscr = c->img.len;
        emit32_inst(&c->img, 0xEEE1u, 0x0A10u); // VMSR FPSCR, r0
        emit16(&c->img, 0x4770u); // BX lr
    }
}

static uint32_t resolve_sym(const m33_ctx_t *c, const char *name, bool *found, bool *is_func) {
    *found = true;
    *is_func = false;
    if (!name) { *found = false; return 0; }
    // 利用者が定義した関数（標準ヘッダの static 実装を含む）を組み込みより優先する
    for (const sgcc_obj_t *g = c->unit->globals; g; g = g->next) {
        if (g->is_defined && g->name && strcmp(g->name, name) == 0) {
            *is_func = g->is_func;
            return g->sym_addr;
        }
    }
    if (strcmp(name, "__sgx_api_var") == 0) return c->addr_sgx_api_var;
    if (strcmp(name, "stdin") == 0)         return c->addr_stdin_var;
    if (strcmp(name, "stdout") == 0)        return c->addr_stdout_var;
    if (strcmp(name, "stderr") == 0)        return c->addr_stderr_var;
    if (strcmp(name, "errno") == 0)         return c->addr_errno_var;
    if (strcmp(name, "_sgcc_sig_tbl") == 0) return c->addr_sig_tbl;
    if (strcmp(name, "puts") == 0)          { *is_func = true; return c->addr_rt_puts; }
    if (strcmp(name, "putchar") == 0)       { *is_func = true; return c->addr_rt_putchar; }
    if (strcmp(name, "putint") == 0)        { *is_func = true; return c->addr_rt_putint; }
    if (strcmp(name, "printf") == 0)        { *is_func = true; return c->addr_rt_printf; }
    if (strcmp(name, "fprintf") == 0)       { *is_func = true; return c->addr_rt_fprintf; }
    if (strcmp(name, "sprintf") == 0)       { *is_func = true; return c->addr_rt_sprintf; }
    if (strcmp(name, "snprintf") == 0)      { *is_func = true; return c->addr_rt_snprintf; }
    if (strcmp(name, "vsnprintf") == 0)     { *is_func = true; return c->addr_rt_vsnprintf; }
    if (strcmp(name, "malloc") == 0)        { *is_func = true; return c->addr_rt_malloc; }
    if (strcmp(name, "calloc") == 0)        { *is_func = true; return c->addr_rt_calloc; }
    if (strcmp(name, "realloc") == 0)       { *is_func = true; return c->addr_rt_realloc; }
    if (strcmp(name, "free") == 0)          { *is_func = true; return c->addr_rt_free; }
    if (strcmp(name, "exit") == 0)          { *is_func = true; return c->addr_rt_exit; }
    if (strcmp(name, "abort") == 0)         { *is_func = true; return c->addr_rt_abort; }
    if (strcmp(name, "strlen") == 0)        { *is_func = true; return c->addr_rt_strlen; }
    if (strcmp(name, "strcmp") == 0)        { *is_func = true; return c->addr_rt_strcmp; }
    if (strcmp(name, "strcpy") == 0)        { *is_func = true; return c->addr_rt_strcpy; }
    if (strcmp(name, "strncpy") == 0)       { *is_func = true; return c->addr_rt_strncpy; }
    if (strcmp(name, "memcpy") == 0)        { *is_func = true; return c->addr_rt_memcpy; }
    if (strcmp(name, "memset") == 0)        { *is_func = true; return c->addr_rt_memset; }
    if (strcmp(name, "memcmp") == 0)        { *is_func = true; return c->addr_rt_memcmp; }
    if (strcmp(name, "__sgcc_dtab_var") == 0) return c->addr_dtab_var;
    if (strcmp(name, "__sgcc_f2d") == 0)    { *is_func = true; return c->addr_rt_f2d; }
    if (strcmp(name, "__sgcc_shl64") == 0)  { *is_func = true; return c->addr_rt_shl64; }
    if (strcmp(name, "__sgcc_lsr64") == 0)  { *is_func = true; return c->addr_rt_lsr64; }
    if (strcmp(name, "__sgcc_asr64") == 0)  { *is_func = true; return c->addr_rt_asr64; }
    if (strcmp(name, "__sgcc_udiv64") == 0) { *is_func = true; return c->addr_rt_udiv64; }
    if (strcmp(name, "__sgcc_sdiv64") == 0) { *is_func = true; return c->addr_rt_sdiv64; }
    if (strncmp(name, "__sgcc_df", 9) == 0) {
        const int k = atoi(name + 9);
        *is_func = true;
        *found = ((k >= 0) && (k < DF_N_THUNK));
        return (*found ? c->addr_rt_df[k] : 0u);
    }
    if (strcmp(name, "fabs") == 0)          { *is_func = true; return c->addr_rt_dfabs; }
    if (strcmp(name, "fabsf") == 0)         { *is_func = true; return c->addr_rt_fabs; }
    if (strcmp(name, "sqrtf") == 0)         { *is_func = true; return c->addr_rt_sqrt; }
    for (int mi = 0; mi < N_MATH_STUBS; mi++) {
        if (strcmp(name, k_math_stubs[mi].name) == 0) {
            *is_func = true;
            return c->addr_rt_dmath[mi];
        }
    }
    if (strcmp(name, "setjmp") == 0 || strcmp(name, "_setjmp") == 0)
                                            { *is_func = true; return c->addr_rt_setjmp; }
    if (strcmp(name, "longjmp") == 0 || strcmp(name, "_longjmp") == 0)
                                            { *is_func = true; return c->addr_rt_longjmp; }
    if (strcmp(name, "__builtin_expect") == 0)
                                            { *is_func = true; return c->addr_rt_expect; }
    if (strcmp(name, "__sgx_read_file") == 0)
                                            { *is_func = true; return c->addr_rt_read_file; }
    if (strcmp(name, "__sgx_write_file") == 0)
                                            { *is_func = true; return c->addr_rt_write_file; }
    if (strcmp(name, "__sgx_remove") == 0 || strcmp(name, "remove") == 0)
                                            { *is_func = true; return c->addr_rt_remove; }
    if (strcmp(name, "__sgx_rename") == 0 || strcmp(name, "rename") == 0)
                                            { *is_func = true; return c->addr_rt_rename; }
    if (strcmp(name, "__sgx_ms") == 0)      { *is_func = true; return c->addr_rt_ms; }
    if (strcmp(name, "__sgcc_get_fpscr") == 0) { *is_func = true; return c->addr_rt_get_fpscr; }
    if (strcmp(name, "__sgcc_set_fpscr") == 0) { *is_func = true; return c->addr_rt_set_fpscr; }
    if (strcmp(name, "__sgx_api") == 0)     { *is_func = true; return c->addr_rt_api; }
    for (const sgcc_obj_t *g = c->unit->globals; g; g = g->next) {
        if (strcmp(g->name, name) == 0) {
            *is_func = g->is_func;
            return g->sym_addr;
        }
    }
    *found = false;
    return 0;
}

static bool m33_map_old(m33_ctx_t *c, uint32_t old, uint32_t *out) {
    for (int i = 0; i < c->n_chunks; i++) {
        uint32_t st = c->chunk_old[i];
        uint32_t sz = c->chunks[i].size;
        if (old >= st && old < st + sz) {
            *out = c->chunks[i].vma + (old - st);
            return true;
        }
    }
    return false;
}
static bool m33_resolve_linked(m33_ctx_t *c, const char *name, bool *found,
                               bool *is_func, uint32_t *out) {
    if (!name) { *found = false; return true; }
    uint32_t sv = 0;
    if (sgcc_link_symbol(c->link_script, name, &sv)) {
        *found = true; *is_func = false; *out = sv;
        return true;
    }
    if (name && (strcmp(name, "__sgcc_start") == 0 || strcmp(name, "_sgcc_start") == 0)) {
        uint32_t nv = 0;
        if (!m33_map_old(c, c->entry_off_old, &nv)) return false;
        *found = true; *is_func = true; *out = nv;
        return true;
    }
    bool f = false, fn = false;
    uint32_t old = resolve_sym(c, name, &f, &fn);
    if (!f) { *found = false; return true; }
    uint32_t nv = 0;
    if (!m33_map_old(c, old, &nv)) {
        sgcc_error(c->diag, NULL, 0, "arm: internal symbol '%s' is not in any placed section", name ? name : "?");
        *found = false;
        return false;
    }
    *found = true; *is_func = fn; *out = nv;
    return true;
}
static int m33_cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
static bool emit_linked_m33(m33_ctx_t *c, const sgcc_opts_t *opts,
                            const char *out_path) {
    if (!sgcc_link_layout(c->link_script, c->chunks, c->n_chunks, c->diag))
        return false;
    uint32_t loaded_max_end = 0;
    uint32_t bss_min = 0xFFFFFFFFu, bss_max = 0;
    bool have_bss = false;
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        if (ch->is_bss) {
            if (!have_bss) bss_min = ch->vma;
            have_bss = true;
            uint64_t e = (uint64_t)ch->vma + ch->size;
            if (e > bss_max) bss_max = (uint32_t)e;
        } else {
            if (ch->vma < sizeof(sgx_header_t)) {
                sgcc_error(c->diag, NULL, 0,
                           "arm: section '%s' at 0x%X overlaps the SGX header (0x0..0x%X)",
                           ch->owner ? ch->owner : ch->name, (unsigned)ch->vma,
                           (unsigned)(sizeof(sgx_header_t) - 1u));
                return false;
            }
            if (ch->noload) {
                sgcc_error(c->diag, NULL, 0,
                           "arm: code/data section '%s' cannot be NOLOAD in an SGX image",
                           ch->owner ? ch->owner : ch->name);
                return false;
            }
            if (ch->lma != ch->vma) {
                sgcc_error(c->diag, NULL, 0,
                           "arm: SGX images require VMA == LMA for section '%s' (0x%X != 0x%X)",
                           ch->owner ? ch->owner : ch->name, (unsigned)ch->vma, (unsigned)ch->lma);
                return false;
            }
            uint64_t e = (uint64_t)ch->vma + ch->size;
            if (e > 0xFFFFFFFFu) {
                sgcc_error(c->diag, NULL, 0, "arm: section '%s' overflows 32-bit address space",
                           ch->owner ? ch->owner : ch->name);
                return false;
            }
            if (e > loaded_max_end) loaded_max_end = (uint32_t)e;
        }
    }
    uint32_t image_size = 84;
    uint32_t bss_size = 0;
    if (have_bss) {
        if (bss_min < loaded_max_end) {
            sgcc_error(c->diag, NULL, 0,
                       "arm: .bss at 0x%X is before the end of loaded sections 0x%X (SGX .bss must follow the image)",
                       (unsigned)bss_min, (unsigned)loaded_max_end);
            return false;
        }
        for (int i = 0; i < c->n_chunks; i++) {
            sgcc_link_chunk_t *ch = &c->chunks[i];
            if (!ch->placed || ch->is_bss) continue;
            uint32_t s = ch->vma, e = s + ch->size;
            if (s < bss_max && bss_min < e) {
                sgcc_error(c->diag, NULL, 0,
                           "arm: SGX .bss must be contiguous; loaded section '%s' lies inside the .bss range",
                           ch->owner ? ch->owner : ch->name);
                return false;
            }
        }
        if (bss_min & 3u) {
            sgcc_error(c->diag, NULL, 0, "arm: SGX .bss start 0x%X must be 4-byte aligned",
                       (unsigned)bss_min);
            return false;
        }
        image_size = bss_min;
        bss_size = bss_max - bss_min;
    } else {
        image_size = loaded_max_end;
        while (image_size & 3u) image_size++;
    }
    if (image_size < 84u) image_size = 84u;
    if ((uint64_t)image_size + bss_size > 0xFFFFFFFFu) {
        sgcc_error(c->diag, NULL, 0, "arm: image is too large");
        return false;
    }
    if ((uint64_t)image_size + bss_size > (uint64_t)SGX_LOAD_MAX) {
        sgcc_error(c->diag, NULL, 0,
                   "arm: image + .bss (%lu bytes) exceeds the SGX limit (%u bytes)",
                   (unsigned long)((uint64_t)image_size + bss_size), (unsigned)SGX_LOAD_MAX);
        return false;
    }
    // ENTRY の解決
    uint32_t entry_addr = 0;
    const char *entry_name = sgcc_link_entry(c->link_script);
    if (entry_name && *entry_name) {
        bool found = false, is_func = false;
        uint32_t a = 0;
        if (!m33_resolve_linked(c, entry_name, &found, &is_func, &a) || !found) {
            if (!c->diag->has_error)
                sgcc_error(c->diag, NULL, 0, "arm: ENTRY symbol '%s' is undefined", entry_name);
            return false;
        }
        entry_addr = a | 1u;
    } else {
        uint32_t a = 0;
        if (!m33_map_old(c, c->entry_off_old, &a)) {
            sgcc_error(c->diag, NULL, 0, "arm: startup entry is not in any placed section");
            return false;
        }
        entry_addr = a | 1u;
    }
    if (entry_addr < 84u || entry_addr >= image_size || !(entry_addr & 1u)) {
        sgcc_error(c->diag, NULL, 0,
                   "arm: ENTRY address 0x%X is outside the SGX image (image_size=0x%X)",
                   (unsigned)entry_addr, (unsigned)image_size);
        return false;
    }

    buf_t out = {0};
    buf_reserve(&out, image_size);
    if (!out.data) { sgcc_error(c->diag, NULL, 0, "out of memory"); return false; }
    memset(out.data, 0, image_size);
    out.len = image_size;
    int nouts = 0;
    const sgcc_link_output_t *outs = sgcc_link_outputs(c->link_script, &nouts);
    for (int i = 0; i < nouts; i++) {
        if (outs[i].fill == 0 || outs[i].size == 0) continue;
        uint64_t a = outs[i].vma, e = (uint64_t)outs[i].vma + outs[i].size;
        if (a >= image_size) continue;
        if (e > image_size) e = image_size;
        memset(out.data + a, outs[i].fill, (size_t)(e - a));
    }
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed || ch->is_bss || ch->size == 0) continue;
        uint32_t old = c->chunk_old[i];
        if ((uint64_t)old + ch->size > c->img.len) {
            sgcc_error(c->diag, NULL, 0, "arm: internal chunk range error");
            free(out.data); return false;
        }
        if ((uint64_t)ch->vma + ch->size > image_size) {
            sgcc_error(c->diag, NULL, 0, "arm: loaded section '%s' is outside image_size",
                       ch->owner ? ch->owner : ch->name);
            free(out.data); return false;
        }
        memcpy(out.data + ch->vma, c->img.data + old, ch->size);
    }
    // シンボル参照の fixup を解決
    for (int i = 0; i < c->n_call_fixups; i++) {
        sym_fixup_t *f = &c->call_fixups[i];
        uint32_t loc = 0;
        if (!m33_map_old(c, f->inst_off, &loc)) {
            sgcc_error(c->diag, NULL, 0, "arm: internal fixup location is not in any placed section");
            free(out.data); return false;
        }
        if (f->branch == 4) {
            uint32_t nv = 0;
            if (!m33_map_old(c, (uint32_t)f->addend, &nv)) {
                sgcc_error(c->diag, NULL, 0, "arm: local address fixup is not in any placed section");
                free(out.data); return false;
            }
            if (loc + 4u > out.len) {
                sgcc_error(c->diag, NULL, 0, "arm: literal fixup is outside the image");
                free(out.data); return false;
            }
            patch32_le(&out, loc, nv);
            continue;
        }
        bool found = false, is_func = false;
        uint32_t addr = 0;
        if (!m33_resolve_linked(c, f->sym_name, &found, &is_func, &addr)) {
            free(out.data); return false;
        }
        if (!found) {
            sgcc_error(c->diag, NULL, 0, "undefined reference to '%s'",
                       f->sym_name ? f->sym_name : "?");
            free(out.data); return false;
        }
        if (f->branch) {
            uint32_t tgt = (uint32_t)((int32_t)addr + f->addend);
            if (loc + 4u > out.len) {
                sgcc_error(c->diag, NULL, 0, "arm: branch fixup is outside the image");
                free(out.data); return false;
            }
            if (f->branch == 1) {
                if (tgt & 1u) {
                    sgcc_error(c->diag, NULL, 0, "arm: invalid BL fixup target");
                    free(out.data); return false;
                }
                patch_bw(&out, loc, tgt, true);
            } else if (f->branch == 2) {
                patch_bw(&out, loc, tgt, false);
            } else {
                patch_bcond_w(&out, loc, tgt, f->cond);
            }
        } else {
            uint32_t val = (uint32_t)((int32_t)addr + f->addend);
            if (is_func) val |= 1u;
            if (loc + 4u > out.len) {
                sgcc_error(c->diag, NULL, 0, "arm: literal fixup is outside the image");
                free(out.data); return false;
            }
            patch32_le(&out, loc, val);
        }
    }
    // 再配置表（絶対アドレスの語）を新しい位置へ写す
    u32_vec_t newrel = {0};
    for (uint32_t i = 0; i < c->relocs.n; i++) {
        uint32_t nv = 0;
        if (!m33_map_old(c, c->relocs.offs[i], &nv)) {
            sgcc_error(c->diag, NULL, 0, "arm: relocation site is not in any placed section");
            free(out.data); free(newrel.offs); return false;
        }
        if (nv + 4u > image_size || (nv & 3u)) {
            sgcc_error(c->diag, NULL, 0, "arm: relocation site 0x%X is invalid", (unsigned)nv);
            free(out.data); free(newrel.offs); return false;
        }
        u32_push(&newrel, nv);
    }
    u32_push(&newrel, (uint32_t)offsetof(sgx_header_t, entry));
    if (newrel.n > 1) {
        qsort(newrel.offs, newrel.n, sizeof(uint32_t), m33_cmp_u32);
        uint32_t w = 1;
        for (uint32_t i = 1; i < newrel.n; i++)
            if (newrel.offs[i] != newrel.offs[w - 1]) newrel.offs[w++] = newrel.offs[i];
        newrel.n = w;
    }
    sgx_header_t hdr;
    memset(&hdr, 0, sizeof hdr);
    hdr.magic = SGX_MAGIC;
    hdr.abi_major = SGX_ABI_MAJOR;
    hdr.abi_minor = 43;
    hdr.header_size = (uint32_t)sizeof(sgx_header_t);
    hdr.link_base = SGX_LINK_BASE;
    hdr.image_size = image_size;
    hdr.bss_size = bss_size;
    hdr.entry = entry_addr;
    hdr.stack_size = 0;
    hdr.flags = 0;
    snprintf(hdr.name, sizeof(hdr.name), "%s",
             (opts && opts->app_name) ? opts->app_name : "sgcc_app");
    hdr.reloc_count = newrel.n;
    memcpy(out.data, &hdr, sizeof hdr);

    FILE *fp = fopen(out_path, "wb");
    bool ok = true;
    if (!fp) {
        sgcc_error(c->diag, out_path, 0, "cannot open output file for writing");
        ok = false;
    } else {
        if (image_size > 0 && fwrite(out.data, 1, image_size, fp) != image_size) ok = false;
        for (uint32_t i = 0; ok && i < newrel.n; i++) {
            uint8_t le[4] = {
                (uint8_t)(newrel.offs[i] & 0xFFu),
                (uint8_t)((newrel.offs[i] >> 8) & 0xFFu),
                (uint8_t)((newrel.offs[i] >> 16) & 0xFFu),
                (uint8_t)((newrel.offs[i] >> 24) & 0xFFu)
            };
            if (fwrite(le, 1, 4, fp) != 4) ok = false;
        }
        fclose(fp);
    }
    free(out.data);
    free(newrel.offs);
    return ok;
}


static bool m33_find_chunk_old(const m33_ctx_t *c, uint32_t old, int *ch, uint32_t *coff) {
    for (int i = 0; i < c->n_chunks; i++) {
        uint32_t st = c->chunk_old[i];
        uint32_t sz = c->chunks[i].size;
        if (old >= st && old < st + sz) {
            *ch = i; *coff = old - st; return true;
        }
    }
    return false;
}
static sgcc_obj_t *m33_find_global2(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u ? u->globals : NULL; g; g = g->next)
        if (g->name && strcmp(g->name, name) == 0) return g;
    return NULL;
}
static sgcc_obj_t *m33_find_main(const sgcc_unit_t *u) {
    for (sgcc_obj_t *g = u ? u->globals : NULL; g; g = g->next)
        if (g->is_func && g->is_defined && g->name && strcmp(g->name, "main") == 0)
            return g;
    return NULL;
}
// thumb が真なら ARM ELF の約束どおり STT_FUNC の値の最下位ビットを 1 にする。
static bool m33_obj_add_sym(m33_ctx_t *c, sgcc_elf_module_t *m,
                            const int *csec, const uint32_t *coff,
                            const char *name, uint32_t addr, uint32_t size,
                            int bind, int type, bool thumb, bool abs_ok) {
    int ch = -1; uint32_t choff = 0;
    if (m33_find_chunk_old(c, addr, &ch, &choff)) {
        uint32_t val = coff[ch] + choff;
        if (thumb) val |= 1u;
        return sgcc_elf_module_add_symbol(m, name, csec[ch], val,
                                          size, bind, type, c->diag);
    }
    if (!abs_ok) return true; // 使われない実体の無い名前は飛ばす
    return sgcc_elf_module_add_symbol(m, name, -1, thumb ? (addr | 1u) : addr,
                                      size, bind, type, c->diag);
}
static bool emit_object_m33(m33_ctx_t *c, uint8_t **out_data, uint32_t *out_len) {
    if (!out_data || !out_len) return false;
    *out_data = NULL; *out_len = 0;
    int nch = c->n_chunks;
    int *csec = (int *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(int));
    uint32_t *coff = (uint32_t *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(uint32_t));
    if (!csec || !coff) {
        sgcc_error(c->diag, NULL, 0, "out of memory");
        free(csec); free(coff); return false;
    }
    sgcc_elf_module_t *m = sgcc_elf_module_new(SGCC_ELF_MACHINE_M33, 0x05000000u, false, c->diag);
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
                sgcc_error(c->diag, NULL, 0, "arm: internal chunk range error");
                ok = false; break;
            }
            src = c->img.data + old;
        }
        uint32_t off = sgcc_elf_module_reserve(m, sec, sz, c->chunks[i].align, src, c->diag);
        if (c->diag->has_error) { ok = false; break; }
        csec[i] = sec; coff[i] = off;
    }
    // ユーザーのグローバル関数・変数
    for (sgcc_obj_t *g = c->unit->globals; g && ok; g = g->next) {
        if (g->is_func && !g->is_defined) continue;
        if (!g->is_func && g->is_extern) continue;
        if (!g->name || !*g->name) continue;
        int bind = (g->is_static || g->name[0] == '.') ? SGCC_ELFB_LOCAL : SGCC_ELFB_GLOBAL;
        int type = g->is_func ? SGCC_ELFT_FUNC : SGCC_ELFT_OBJECT;
        uint32_t sz = g->is_func ? 0u : (g->ty && g->ty->size > 0 ? (uint32_t)g->ty->size : 0u);
        if (!m33_obj_add_sym(c, m, csec, coff, g->name, g->sym_addr, sz, bind, type,
                             g->is_func, true)) {
            ok = false; break;
        }
    }
    // 起動入口（main を定義しているオブジェクトにだけ入れる）と組み込み BSS
    if (ok && m33_find_main(c->unit) &&
        !m33_obj_add_sym(c, m, csec, coff, "_sgcc_start", c->entry_off_old, 0,
                         SGCC_ELFB_GLOBAL, SGCC_ELFT_FUNC, true, true)) ok = false;
    // 実行時と組み込み BSS は各オブジェクトに入るが、リンク時に 1 つへ
    // まとめられるよう WEAK にする（起動コードが初期化する変数と各関数の参照が
    // 同じ実体を指す）。
    static const struct { const char *n; size_t off; int bind; } kB[] = {
        {"__sgx_api_var", offsetof(m33_ctx_t, addr_sgx_api_var), SGCC_ELFB_WEAK},
        {"stdin", offsetof(m33_ctx_t, addr_stdin_var), SGCC_ELFB_WEAK},
        {"stdout", offsetof(m33_ctx_t, addr_stdout_var), SGCC_ELFB_WEAK},
        {"stderr", offsetof(m33_ctx_t, addr_stderr_var), SGCC_ELFB_WEAK},
        {"errno", offsetof(m33_ctx_t, addr_errno_var), SGCC_ELFB_WEAK},
        {"_sgcc_sig_tbl", offsetof(m33_ctx_t, addr_sig_tbl), SGCC_ELFB_WEAK},
        {"__sgcc_dtab_var", offsetof(m33_ctx_t, addr_dtab_var), SGCC_ELFB_WEAK},
    };
    for (int i = 0; i < 7 && ok; i++) {
        uint32_t addr = *(const uint32_t *)((const uint8_t *)c + kB[i].off);
        sgcc_obj_t *g = m33_find_global2(c->unit, kB[i].n);
        if (g && g->is_defined) continue;
        if (!m33_obj_add_sym(c, m, csec, coff, kB[i].n, addr, 4, kB[i].bind,
                             SGCC_ELFT_OBJECT, false, true)) ok = false;
    }
    for (unsigned i = 0; i < sizeof kR / sizeof kR[0] && ok; i++) {
        uint32_t addr = *(const uint32_t *)((const uint8_t *)c + kR[i].off);
        if (addr == 0 && strcmp(kR[i].n, "_sgcc_start") != 0) continue;
        sgcc_obj_t *g = m33_find_global2(c->unit, kR[i].n);
        if (g && g->is_defined) continue;
        if (!m33_obj_add_sym(c, m, csec, coff, kR[i].n, addr, 0,
                             SGCC_ELFB_WEAK, SGCC_ELFT_FUNC, true, false)) ok = false;
    }
    for (int mi = 0; mi < N_MATH_STUBS && ok; mi++) {
        uint32_t addr = c->addr_rt_dmath[mi];
        sgcc_obj_t *g = m33_find_global2(c->unit, k_math_stubs[mi].name);
        if (g && g->is_defined) continue;
        if (addr && !m33_obj_add_sym(c, m, csec, coff, k_math_stubs[mi].name, addr, 0,
                                     SGCC_ELFB_WEAK, SGCC_ELFT_FUNC, true, false)) ok = false;
    }
    for (int i = 0; (i < DF_N_THUNK) && ok; i++) {
        if ((c->df_used & (1u << i)) == 0) continue;
        char nm[24];
        snprintf(nm, sizeof(nm), "__sgcc_df%d", i);
        ok = m33_obj_add_sym(c, m, csec, coff, nm, c->addr_rt_df[i], 0, SGCC_ELFB_WEAK,
                             SGCC_ELFT_FUNC, true, false);
    }
    // 再配置（BL / B.W / Bcc.W / 32 ビット絶対値 / ローカル番地）
    for (int i = 0; i < c->n_call_fixups && ok; i++) {
        sym_fixup_t *f = &c->call_fixups[i];
        int ch = -1; uint32_t choff = 0;
        if (!m33_find_chunk_old(c, f->inst_off, &ch, &choff)) {
            sgcc_error(c->diag, NULL, 0, "arm: fixup location is not in any section");
            ok = false; break;
        }
        if (f->branch == 4) {
            int tch = -1; uint32_t toff = 0;
            uint32_t old = (uint32_t)f->addend;
            if (!m33_find_chunk_old(c, old, &tch, &toff)) {
                sgcc_error(c->diag, NULL, 0, "arm: local literal target is not in any section");
                ok = false; break;
            }
            char sn[64];
            snprintf(sn, sizeof sn, ".Larmloc_%d", i);
            if (!sgcc_elf_module_add_symbol(m, sn, csec[tch], coff[tch] + toff, 0,
                                            SGCC_ELFB_LOCAL, SGCC_ELFT_NOTYPE, c->diag)) {
                ok = false; break;
            }
            if (!sgcc_elf_module_add_reloc(m, csec[ch], coff[ch] + choff, 2, sn, 0,
                                           c->diag)) { ok = false; break; }
            continue;
        }
        uint32_t type;
        if (f->branch == 0) type = 2;       // R_ARM_ABS32
        else if (f->branch == 1) type = 10; // R_ARM_THM_CALL
        else if (f->branch == 2) type = 30; // R_ARM_THM_JUMP24
        else type = 51;                     // R_ARM_THM_JUMP19
        if (!sgcc_elf_module_add_reloc(m, csec[ch], coff[ch] + choff, type,
                                       f->sym_name, f->addend, c->diag)) {
            ok = false; break;
        }
    }
    uint8_t *buf = NULL; uint32_t blen = 0;
    if (ok) ok = sgcc_elf_module_write(m, &buf, &blen, c->diag);
    sgcc_elf_module_free(m); free(csec); free(coff);
    if (!ok) { free(buf); return false; }
    *out_data = buf; *out_len = blen;
    return true;
}

static void m33_patch_gotos(m33_ctx_t *c) {
    for (int gi = 0; gi < c->n_gotos; gi++) {
        bool found_lbl = false;
        for (int li = 0; li < c->n_labels; li++) {
            if (strcmp(c->gotos[gi].name, c->labels[li].name) == 0) {
                patch_bw(&c->img, c->gotos[gi].inst_off, c->labels[li].addr, false);
                found_lbl = true;
                break;
            }
        }
        if (!found_lbl) {
            sgcc_error(c->diag, NULL, 0, "undefined label '%s'", c->gotos[gi].name);
            break;
        }
    }
}

// 関数 1 つを最適化つきで組み立てる。できたら 1、前からの生成器に任せるなら 0
static int m33_gen_opt(m33_ctx_t *c, sgcc_obj_t *fn, uint32_t fstart) {
    const int fx0 = c->n_call_fixups;
    const uint32_t rl0 = c->relocs.n;
    c->img.n_items = 0;
    c->points.n = 0;
    c->n_olits = 0;
    if (!o_fn_begin(c, fn)) {
        for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) v->reg = 0;
        c->img.len = fstart;
        return 0;
    }
    c->fo = true;
    c->img.rec = true;
    gen_stmt(c, fn->body);
    if (!c->diag->has_error) m33_patch_gotos(c);
    const uint32_t epi = c->img.len;
    for (uint32_t i = 0; i < c->ret_jumps.n; i++) {
        patch_bw(&c->img, c->ret_jumps.offs[i], epi, false);
    }
    o_fn_end(c);
    c->fo = false;
    bool ok = false;
    if (!c->diag->has_error) ok = m33_fo_finish(c, fstart, fx0);
    c->img.rec = false;
    if (ok || c->diag->has_error) return 1;
    // プールが届かないほど長い文があった: 控えを戻して、前からの生成器で作り直す
    for (int i = fx0; i < c->n_call_fixups; i++) free(c->call_fixups[i].sym_name);
    c->n_call_fixups = fx0;
    c->relocs.n = rl0;
    c->img.len = fstart;
    c->ret_jumps.n = 0;
    c->n_labels = 0;
    c->n_gotos = 0;
    c->n_sw_patches = 0;
    c->loop_depth = 0;
    for (sgcc_obj_t *v = fn->locals; v != NULL; v = v->next) v->reg = 0;
    return 0;
}

static void m33_opt_free(m33_ctx_t *c) {
    free(c->img.items);
    free(c->olits);
    free(c->points.offs);
    free(c->pool.offs);
    free(c->pool_at.offs);
}

static void m33_emit_runtime(m33_ctx_t *c) {
    uint32_t entry_off = 0;
    align4(&c->img);
    const uint32_t start = c->img.len;
    // -c では main を定義しているオブジェクトだけが起動コードを持つ。
    // 実行時は各オブジェクトに入れるので、main の無いライブラリオブジェクトに
    // main への未解決参照が残らない。
    const bool with_startup = ((!c->object_mode) || (m33_find_main(c->unit) != NULL));
    rt_select(c);
    c->rt_pool = (c->opt != SGCC_O0);
    emit_startup_and_runtime(c, &entry_off, with_startup);
    c->rt_pool = false;
    c->entry_off_old = entry_off;
    if (c->img.len > start) {
        m33_chunk_add(c, ".text", "startup/runtime", 4, c->img.len - start, start, false);
    }
}

// 使った倍精度の関数だけ、表へ飛ぶ小さな踏み台を置く
static void m33_emit_df_thunks(m33_ctx_t *c) {
    bool any = (c->df_used != 0);
    for (int i = 0; i < N_MATH_STUBS; i++) any = (any || (c->addr_rt_dmath[i] != 0));
    if (!any) return;
    align4(&c->img);
    const uint32_t start = c->img.len;
    uint32_t at[DF_N_THUNK + N_MATH_STUBS];
    int n = 0;
    for (int i = 0; i < (DF_N_THUNK + N_MATH_STUBS); i++) {
        const int m = (i - DF_N_THUNK);
        const int idx = ((m < 0) ? i : k_math_stubs[m].idx);
        if ((m < 0) ? ((c->df_used & (1u << i)) == 0) : (c->addr_rt_dmath[m] == 0)) continue;
        if (m < 0) c->addr_rt_df[i] = c->img.len;
        else c->addr_rt_dmath[m] = c->img.len;
        at[n++] = c->img.len;
        emit32_inst(&c->img, 0xF8DFu, 0xC000u);                         // LDR.W r12, [pc, #表]
        emit32_inst(&c->img, 0xF8DCu, 0xC000u);                         // LDR.W r12, [r12]
        emit32_inst(&c->img, 0xF8DCu, (uint16_t)(0xF000u | (idx * 4))); // LDR.W pc, [r12, #..]
    }
    const uint32_t lit = c->img.len;
    emit32_le(&c->img, 0u);
    add_abs_fixup(c, lit, "__sgcc_dtab_var", 0);
    for (int i = 0; i < n; i++) patch_ldr_pc(&c->img, at[i], lit, 12);
    m33_chunk_add(c, ".text", "__sgcc_df", 4, c->img.len - start, start, false);
}

static bool m33_emit_impl(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                          const char *out_path, uint8_t **out_data,
                          uint32_t *out_len, sgcc_diag_t *diag) {
    // 大きいのでスタックには置かない（実機のスタックは小さい）
    static m33_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.unit = unit;
    c.diag = diag;
    c.object_mode = (opts && opts->emit_object) ? true : false;
    c.opt = ((opts != NULL) ? opts->opt_level : SGCC_OS);
    if (!c.object_mode && opts && opts->linker_script) {
        c.link_mode = true;
        c.link_script = sgcc_link_parse_file(opts->linker_script, diag);
        if (!c.link_script) return false;
    }

    // 1. sgx_header_t (84 bytes) の領域を確保（オブジェクトでは先頭の頭を出さない）
    if (!c.object_mode) {
        buf_reserve(&c.img, sizeof(sgx_header_t));
        memset(c.img.data, 0, sizeof(sgx_header_t));
        c.img.len = (uint32_t)sizeof(sgx_header_t);
    }

    // 2. スタートアップ & 最小ランタイム（-O1 / -Os は使うものが決まってから後ろに置く）
    if (c.opt == SGCC_O0) m33_emit_runtime(&c);

    // 3. ユーザー定義関数を出力
    for (sgcc_obj_t *fn = unit->globals; fn; fn = fn->next) {
        if (!fn->is_func || !fn->is_defined) continue;
        align4(&c.img);
        uint32_t fstart = c.img.len;
        fn->sym_addr = c.img.len;
        c.ret_jumps.n = 0;
        c.n_labels = 0;
        c.n_gotos = 0;
        c.cur_ret_ty = fn->ty ? fn->ty->ret_ty : NULL;
        c.cur_sret = NULL;
        if (c.cur_ret_ty && ty_is_byval_ret(c.cur_ret_ty))
            c.cur_sret = m33_add_sret_param((sgcc_unit_t *)unit, fn,
                                             (sgcc_type_t *)c.cur_ret_ty);
        m33_scan_call_rets(fn, fn->body);

        if (c.opt > SGCC_O0) {
            const int r = m33_gen_opt(&c, fn, fstart);
            if (diag->has_error) break;
            if (r > 0) {
                m33_chunk_add(&c, (fn->section && *fn->section) ? fn->section : ".text",
                              fn->name, 4, c.img.len - fstart, fstart, false);
                continue;
            }
        }

        // ローカル変数にオフセット割当
        int off = 0;
        for (sgcc_obj_t *l = fn->locals; l; l = l->next) {
            int al = l->ty->align < 4 ? 4 : l->ty->align;
            int sz = l->ty->size < 4 ? 4 : l->ty->size;
            off = (off + al - 1) & ~(al - 1);
            off += sz;
            l->offset = off;
        }
        fn->stack_size = (off + 7) & ~7; // 8-byte align

        // プロローグ: 可変長関数は r0〜r3 を控えて、呼び出し元のスタック引数と
        // つながった 1 本の並びにする（va_start / sgx->vsnprintf にそのまま渡せる）。
        bool is_variadic = fn->ty && fn->ty->kind == TY_FUNC && fn->ty->is_variadic;
        if (is_variadic) emit16(&c.img, 0xB40Fu); // PUSH {r0, r1, r2, r3}
        emit16(&c.img, 0xB5F8u); // PUSH {r3, r4, r5, r6, r7, lr} (8-byte aligned)
        emit16(&c.img, 0x466Fu); // MOV r7, sp
        if (fn->stack_size > 0) t_sub_reg_imm(&c.img, 13, 13, (uint32_t)fn->stack_size);
        uint32_t stack_args_base = is_variadic ? 40u : 24u; // スタック引数の始まり（r7 から）

        // パラメータ（fn->params から末尾までが逆順に入っている）を配列に集めて r0..r3 / スタックから保存
        sgcc_obj_t *plist[16];
        int np = 0;
        for (sgcc_obj_t *p = fn->params; p && np < 16; p = p->next) plist[np++] = p;
        // 逆順なので plist[np-1] が第 1 引数。置き場は呼び出し側と同じ AAPCS の決め方
        int p_ncrn = 0, p_nsaa = 0;
        for (int i = 0; i < np; i++) {
            sgcc_obj_t *po = plist[np - 1 - i];
            bool wide = ty_two_words(po->ty);
            int w = aapcs_slot(wide, &p_ncrn, &p_nsaa);
            int nw = wide ? 2 : 1;
            for (int k = 0; k < nw; k++) {
                int wk = w + k;
                t_sub_reg_imm(&c.img, 12, 7, (uint32_t)po->offset);
                if (wk < 4) {
                    // STR.W r<wk>, [r12, #k*4]
                    emit32_inst(&c.img, 0xF8CCu, (uint16_t)(((uint16_t)wk << 12) | (uint16_t)(k * 4)));
                } else {
                    // 5 語目以降: 呼び出し元のスタック [r7, #base + (wk-4)*4]
                    uint32_t src_off = stack_args_base + (uint32_t)(wk - 4) * 4u;
                    emit32_inst(&c.img, 0xF8D7u, (uint16_t)(src_off & 0xFFFu)); // LDR.W r0, [r7, #src_off]
                    emit32_inst(&c.img, 0xF8CCu, (uint16_t)(k * 4));            // STR.W r0, [r12, #k*4]
                }
            }
        }
        // 構造体・共用体を値で渡された引数は、呼ぶ側が値の番地を 1 語で渡す。
        // 仮引数の局所へ中身を複写する（C99 6.5.2.2 の値渡し）
        for (int i = 0; i < np; i++) {
            sgcc_obj_t *po = plist[np - 1 - i] ? plist[np - 1 - i] : plist[i];
            if (!po || !po->ty || (po->ty->kind != TY_STRUCT && po->ty->kind != TY_UNION &&
                                   po->ty->kind != TY_COMPLEX)) continue;
            uint32_t sz = (uint32_t)po->ty->size;
            if (sz == 0) continue;
            t_sub_reg_imm(&c.img, 0, 7, (uint32_t)po->offset); // r0 = 局所の先頭
            emit16(&c.img, 0x6801u);                           // LDR r1, [r0, #0]（呼ぶ側が渡した番地）
            t_mov_imm32(&c.img, 2, sz);
            uint32_t bl_cp = c.img.len;
            emit32_inst(&c.img, 0xF000u, 0xD000u);
            add_call_fixup(&c, bl_cp, "memcpy");
        }
        // 可変長引数の先頭の r7 からのオフセット。r0〜r3 の控えが r7+24 から並び、
        // 名前つき引数が使った語の次から始まる（r0〜r3 を使い切ったらスタック引数へ続く）
        c.cur_va_off = (uint32_t)(24 + 4 * p_ncrn + 4 * p_nsaa);

        gen_stmt(&c, fn->body);
        if (diag->has_error) break;

        m33_patch_gotos(&c);
        if (diag->has_error) break;

        // エピローグ
        uint32_t lbl_epi = c.img.len;
        for (uint32_t i = 0; i < c.ret_jumps.n; i++) {
            patch_bw(&c.img, c.ret_jumps.offs[i], lbl_epi, false);
        }
        emit16(&c.img, 0x46BDu); // MOV sp, r7
        if (is_variadic) {
            // r0〜r3 の控え（16 バイト）を飛ばして r4〜r7 と lr を戻し、sp を呼び出し元へ戻す
            emit16(&c.img, 0xB001u); // ADD sp, #4（r3 の控えを飛ばす）
            emit16(&c.img, 0xBCF0u); // POP {r4, r5, r6, r7}
            emit32_inst(&c.img, 0xF8DDu, 0xC000u); // LDR.W r12, [sp, #0]（lr）
            emit16(&c.img, 0xB005u); // ADD sp, #20（残りの控えと保存分）
            emit16(&c.img, 0x4760u); // BX r12
        } else {
            emit16(&c.img, 0xBDF8u); // POP {r3, r4, r5, r6, r7, pc}
        }
        flush_literal_pool(&c);
        m33_chunk_add(&c, (fn->section && *fn->section) ? fn->section : ".text",
                      fn->name, 4, c.img.len - fstart, fstart, false);
    }

    if ((c.opt != SGCC_O0) && (!diag->has_error)) {
        m33_emit_runtime(&c);
        m33_emit_df_thunks(&c);
    }

    // 4. .rodata / .data（初期値ありグローバル変数 & 文字列リテラル）
    align4_zero(&c.img);
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func || !g->has_init) continue;
        align4_zero(&c.img);
        uint32_t gstart = c.img.len;
        g->sym_addr = c.img.len;
        if (g->init_data) {
            buf_reserve(&c.img, (uint32_t)g->init_len);
            memcpy(c.img.data + c.img.len, g->init_data, (size_t)g->init_len);
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
                add_abs_fixup(&c, g->sym_addr + (uint32_t)gr->offset, gr->sym_name, (int32_t)gr->addend);
            }
            c.img.len += (uint32_t)g->init_len;
        } else {
            emit32_le(&c.img, (uint32_t)g->init_ival);
        }
        m33_chunk_add(&c, m33_obj_section_name(g), g->name, 4,
                      c.img.len - gstart, gstart, false);
    }
    align4_zero(&c.img);
    uint32_t image_size = c.img.len;

    // 5. .bss（__sgx_api_var + stdin/stdout/stderr + errno + 初期値なしグローバル変数）
    uint32_t bss_off = image_size;
    uint32_t builtin_bss_start = bss_off;
    c.addr_sgx_api_var = bss_off; bss_off += 4u;
    c.addr_stdin_var   = bss_off; bss_off += 4u;
    c.addr_stdout_var  = bss_off; bss_off += 4u;
    c.addr_stderr_var  = bss_off; bss_off += 4u;
    c.addr_errno_var   = bss_off; bss_off += 4u;
    c.addr_sig_tbl     = bss_off; bss_off += 64u;
    c.addr_dtab_var    = bss_off; bss_off += 4u;
    m33_chunk_add(&c, ".bss", "__builtins", 4, bss_off - builtin_bss_start,
                  builtin_bss_start, true);
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func || g->has_init || g->is_extern) continue;
        uint32_t al = (uint32_t)(g->ty->align < 4 ? 4 : g->ty->align);
        uint32_t sz = (uint32_t)(g->ty->size < 4 ? 4 : g->ty->size);
        bss_off = (bss_off + al - 1u) & ~(al - 1u);
        g->sym_addr = bss_off;
        m33_chunk_add(&c, m33_obj_section_name(g), g->name, al, sz, bss_off, true);
        bss_off += sz;
    }
    bss_off = (bss_off + 3u) & ~3u;
    uint32_t bss_size = bss_off - image_size;

    if (c.object_mode) {
        bool ok = emit_object_m33(&c, out_data, out_len);
        for (int i = 0; i < c.n_call_fixups; i++) free(c.call_fixups[i].sym_name);
        free(c.call_fixups);
        for (int i = 0; i < c.n_lits; i++) free(c.lits[i].sym_name);
        free(c.lits);
        free(c.ret_jumps.offs);
    m33_opt_free(&c);
        for (int i = 0; i < M33_MAX_LOOPS; i++) {
            free(c.break_jumps[i].offs);
            free(c.cont_jumps[i].offs);
        }
        free(c.relocs.offs);
        free(c.chunks);
        free(c.chunk_old);
        free(c.img.data);
        return ok;
    }
    if (c.link_mode) {
        bool ok = emit_linked_m33(&c, opts, out_path);
        for (int i = 0; i < c.n_call_fixups; i++) free(c.call_fixups[i].sym_name);
        free(c.call_fixups);
        for (int i = 0; i < c.n_lits; i++) free(c.lits[i].sym_name);
        free(c.lits);
        free(c.ret_jumps.offs);
    m33_opt_free(&c);
        for (int i = 0; i < M33_MAX_LOOPS; i++) {
            free(c.break_jumps[i].offs);
            free(c.cont_jumps[i].offs);
        }
        free(c.relocs.offs);
        free(c.chunks);
        free(c.chunk_old);
        sgcc_link_free(c.link_script);
        free(c.img.data);
        return ok;
    }

    // 6. シンボル解決（BL とリテラルプール / グローバル初期値）
    for (int i = 0; i < c.n_call_fixups && !diag->has_error; i++) {
        sym_fixup_t *f = &c.call_fixups[i];
        if (f->branch == 4) {
            patch32_le(&c.img, f->inst_off, (uint32_t)f->addend);
            continue;
        }
        bool found = false, is_func = false;
        uint32_t addr = resolve_sym(&c, f->sym_name, &found, &is_func);
        if (!found) {
            sgcc_error(diag, NULL, 0, "undefined reference to '%s'", f->sym_name);
            break;
        }
        if (f->branch) {
            uint32_t tgt = (uint32_t)((int32_t)addr + f->addend);
            if (f->branch == 1) patch_bw(&c.img, f->inst_off, tgt, true);
            else if (f->branch == 2) patch_bw(&c.img, f->inst_off, tgt, false);
            else patch_bcond_w(&c.img, f->inst_off, tgt, f->cond);
        } else {
            uint32_t val = (uint32_t)((int32_t)addr + f->addend);
            if (is_func) val |= 1u; // Thumb bit for function pointers
            patch32_le(&c.img, f->inst_off, val);
        }
    }

    // 再配置表の位置を重複なく並べる（指示子の上書きなどで同じ語が複数回登録され得る）
    if (c.relocs.n > 1) {
        qsort(c.relocs.offs, c.relocs.n, sizeof(uint32_t), m33_cmp_u32);
        uint32_t w = 1;
        for (uint32_t i = 1; i < c.relocs.n; i++)
            if (c.relocs.offs[i] != c.relocs.offs[w - 1]) c.relocs.offs[w++] = c.relocs.offs[i];
        c.relocs.n = w;
    }

    // 7. sgx_header_t を書き込んでファイル出力
    //    hdr.entry 自体もロード時に base が加算されるよう再配置表へ登録する！
    bool ok = !diag->has_error;
    if (ok) {
        u32_push(&c.relocs, (uint32_t)offsetof(sgx_header_t, entry));
        sgx_header_t hdr;
        memset(&hdr, 0, sizeof(hdr));
        hdr.magic = SGX_MAGIC;
        hdr.abi_major = SGX_ABI_MAJOR;
        hdr.abi_minor = 43;
        hdr.header_size = (uint32_t)sizeof(sgx_header_t);
        hdr.link_base = SGX_LINK_BASE;
        hdr.image_size = image_size;
        hdr.bss_size = bss_size;
        hdr.entry = c.entry_off_old | 1u; // Thumb bit
        hdr.stack_size = 0;
        hdr.flags = 0;
        snprintf(hdr.name, sizeof(hdr.name), "%s",
                 (opts && opts->app_name) ? opts->app_name : "sgcc_app");
        hdr.reloc_count = c.relocs.n;
        memcpy(c.img.data, &hdr, sizeof(hdr));

        FILE *fp = fopen(out_path, "wb");
        if (!fp) {
            sgcc_error(diag, out_path, 0, "cannot open output file for writing");
            ok = false;
        } else {
            if (fwrite(c.img.data, 1, image_size, fp) != image_size) ok = false;
            for (uint32_t i = 0; ok && i < c.relocs.n; i++) {
                uint8_t le[4] = {
                    (uint8_t)(c.relocs.offs[i] & 0xFFu),
                    (uint8_t)((c.relocs.offs[i] >> 8) & 0xFFu),
                    (uint8_t)((c.relocs.offs[i] >> 16) & 0xFFu),
                    (uint8_t)((c.relocs.offs[i] >> 24) & 0xFFu)
                };
                if (fwrite(le, 1, 4, fp) != 4) ok = false;
            }
            fclose(fp);
        }
    }

    // 後片付け
    for (int i = 0; i < c.n_call_fixups; i++) free(c.call_fixups[i].sym_name);
    free(c.call_fixups);
    for (int i = 0; i < c.n_lits; i++) free(c.lits[i].sym_name);
    free(c.lits);
    free(c.ret_jumps.offs);
    m33_opt_free(&c);
    for (int i = 0; i < M33_MAX_LOOPS; i++) {
        free(c.break_jumps[i].offs);
        free(c.cont_jumps[i].offs);
    }
    free(c.relocs.offs);
    free(c.chunks);
    free(c.chunk_old);
    sgcc_link_free(c.link_script);
    free(c.img.data);
    return ok;
}

static bool m33_emit_sgx(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                         const char *out_path, sgcc_diag_t *diag) {
    return m33_emit_impl(unit, opts, out_path, NULL, NULL, diag);
}
static bool m33_build_object(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                             uint8_t **out, uint32_t *out_len, sgcc_diag_t *diag) {
    return m33_emit_impl(unit, opts, NULL, out, out_len, diag);
}

static const char *const k_m33_predefs[] = {
    "__arm__=1",
    "__thumb__=1",
    "__thumb2__=1",
    "__ARM_ARCH=8",
    "__sgnano__=1",
    "__SIZEOF_INT__=4",
    "__SIZEOF_LONG__=4",
    "__SIZEOF_POINTER__=4",
    "__SIZEOF_SHORT__=2",
    "__SIZEOF_LONG_LONG__=8",
    "__ILP32__=1",
    NULL
};

const sgcc_target_t g_sgcc_target_m33 = {
    .name = "m33-sgx",
    .desc = "ARM Cortex-M33 (ARMv8-M Mainline Thumb-2) -> sgnano .sgx",
    .ptr_size = 4,
    .ptr_align = 4,
    .long_size = 4,
    .long_align = 4,
    .int_size = 4,
    .int_align = 4,
    .double_align = 8,
    .is_little_endian = true,
    .char_is_unsigned = true,
    .out_ext = ".sgx",
    .predef_macros = k_m33_predefs,
    .emit_file = m33_emit_sgx,
    .emit_asm = NULL,
    .build_object = m33_build_object,
};
