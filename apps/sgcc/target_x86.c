// target_x86.c — Intel 8086/80186/80286（16 ビット DOS .COM）バックエンド
// 2026-12-15 (MIT License)
//
//   sgcc --target=x86 --cpu=8086|186|286 --fpu=none|8087|287 file.c -o file.com
//
// いまは .COM のみ。小さなモデル（CS=DS=ES=SS の 1 セグメント、near 16 ビット
// ポインタ）で、関数の引数は全部スタックに積む（呼ぶ側が片づける）。int は 16 ビット、
// long は 32 ビット。浮動小数点は --fpu=8087/287 のときだけ x87 で生成し、
// --fpu=none で浮動小数点を使うとエラーにする。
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
    // -O1 / -Os のためのもの（sgcc_x86_opt.inc）
    uint32_t *j; // 分岐の位置（最上位ビット = 条件つき）
    uint32_t n_j, cap_j;
    uint32_t ax_at, zf_at; // len がこの値のままなら、AX に局所変数 ax_d・ZF に AX の真偽がある
    int ax_d, ax_size;
} xbuf_t;

static void xb_reserve(xbuf_t *b, uint32_t add) {
    if (b->len + add <= b->cap) return;
    uint32_t nc = b->cap ? b->cap * 2u : 4096u;
    while (nc < b->len + add) nc *= 2u;
    uint8_t *nd = (uint8_t *)realloc(b->data, nc);
    if (!nd) return;
    b->data = nd;
    b->cap = nc;
}

static void xb8(xbuf_t *b, uint8_t v) {
    xb_reserve(b, 1);
    b->data[b->len++] = v;
}
static void xb16(xbuf_t *b, uint16_t v) {
    xb8(b, (uint8_t)(v & 0xFFu));
    xb8(b, (uint8_t)(v >> 8));
}
static void xb_patch16(xbuf_t *b, uint32_t off, uint16_t v) {
    b->data[off] = (uint8_t)(v & 0xFFu);
    b->data[off + 1] = (uint8_t)(v >> 8);
}
static void xb_align2(xbuf_t *b) {
    if (b->len & 1u) xb8(b, 0x90u); // NOP
}

static void xb_note_jump(xbuf_t *b, uint32_t at) {
    if (b->n_j >= b->cap_j) {
        const uint32_t nc = ((b->cap_j != 0u) ? (b->cap_j * 2u) : 64u);
        uint32_t *nj = (uint32_t *)realloc(b->j, (nc * sizeof(uint32_t)));
        if (nj == NULL) return;
        b->j = nj;
        b->cap_j = nc;
    }
    b->j[b->n_j++] = at;
}

// ---- x86 の世代と FPU ----
typedef enum { X86_CPU_8086 = 0, X86_CPU_186 = 1, X86_CPU_286 = 2 } x86_cpu_t;
typedef enum { X86_FPU_NONE = 0, X86_FPU_8087 = 1, X86_FPU_287 = 2 } x86_fpu_t;

static bool eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
        a++;
        b++;
    }
    return (*a == 0 && *b == 0);
}

static bool x86_parse_opts(const sgcc_opts_t *opts, x86_cpu_t *cpu, x86_fpu_t *fpu,
                           sgcc_diag_t *diag) {
    *cpu = X86_CPU_8086;
    *fpu = X86_FPU_NONE;
    if (opts && opts->cpu_name && *opts->cpu_name) {
        if (eq_ci(opts->cpu_name, "8086") || eq_ci(opts->cpu_name, "i8086") ||
            eq_ci(opts->cpu_name, "86")) {
            *cpu = X86_CPU_8086;
        } else if (eq_ci(opts->cpu_name, "186") || eq_ci(opts->cpu_name, "80186") ||
                   eq_ci(opts->cpu_name, "i186")) {
            *cpu = X86_CPU_186;
        } else if (eq_ci(opts->cpu_name, "286") || eq_ci(opts->cpu_name, "80286") ||
                   eq_ci(opts->cpu_name, "i286")) {
            *cpu = X86_CPU_286;
        } else {
            sgcc_error(diag, NULL, 0,
                       "x86: unknown CPU '%s' (use 8086, 186 or 286)", opts->cpu_name);
            return false;
        }
    }
    if (opts && opts->fpu_name && *opts->fpu_name) {
        if (eq_ci(opts->fpu_name, "none") || eq_ci(opts->fpu_name, "no") ||
            eq_ci(opts->fpu_name, "off") || eq_ci(opts->fpu_name, "0")) {
            *fpu = X86_FPU_NONE;
        } else if (eq_ci(opts->fpu_name, "8087")) {
            *fpu = X86_FPU_8087;
        } else if (eq_ci(opts->fpu_name, "87") || eq_ci(opts->fpu_name, "on") ||
                   eq_ci(opts->fpu_name, "yes") || eq_ci(opts->fpu_name, "1")) {
            *fpu = (*cpu == X86_CPU_286) ? X86_FPU_287 : X86_FPU_8087;
        } else if (eq_ci(opts->fpu_name, "287")) {
            *fpu = X86_FPU_287;
        } else {
            sgcc_error(diag, NULL, 0,
                       "x86: unknown FPU '%s' (use none, 8087 or 287)", opts->fpu_name);
            return false;
        }
    }
    return true;
}

// ---- .COM の配置 ----
// ファイルの先頭がセグメントの 0x100。コード・初期値ありデータ・bss の順。
#define X86_COM_BASE 0x100u
#define X86_COM_LIMIT 0xF000u // スタック（SP=0xFFFE）とぶつからない上限の目安

typedef enum {
    X86_FIX_ABS16 = 0,
    X86_FIX_REL16 = 1,
    X86_FIX_FPCONST = 2 // 浮動小数点の定数（addend は fpdata の中の位置）
} x86_fix_kind_t;

typedef struct x86_fixup {
    uint32_t off; // 書き換える位置（コードまたはデータ）
    x86_fix_kind_t kind;
    bool in_data;
    char *sym;
    int32_t addend;
    struct x86_fixup *next;
} x86_fixup_t;

typedef struct {
    const char *name;
    uint32_t addr;
} x86_label_t;

typedef struct {
    const char *name;
    uint32_t inst_off;
} x86_goto_t;

typedef struct {
    const sgcc_node_t *node;
    uint32_t j_off;
    bool is_default;
} x86_sw_patch_t;

#define X86_MAX_CASES 1024 // 入れ子の switch を合わせた case の数
#define X86_MAX_LABELS 256
#define X86_MAX_LOOPS 64

typedef struct {
    const sgcc_unit_t *unit;
    sgcc_diag_t *diag;
    const sgcc_opts_t *opts;
    x86_cpu_t cpu;
    x86_fpu_t fpu;

    xbuf_t code;
    xbuf_t data;
    xbuf_t fpdata;

    x86_fixup_t *fixups;

    uint32_t *ret_jumps;
    uint32_t n_ret, cap_ret;
    uint32_t *break_jumps[X86_MAX_LOOPS];
    uint32_t n_break[X86_MAX_LOOPS], cap_break[X86_MAX_LOOPS];
    uint32_t *cont_jumps[X86_MAX_LOOPS];
    uint32_t n_cont[X86_MAX_LOOPS], cap_cont[X86_MAX_LOOPS];
    bool is_switch_frame[X86_MAX_LOOPS];
    int loop_depth;

    x86_label_t labels[X86_MAX_LABELS];
    int n_labels;
    x86_goto_t gotos[X86_MAX_LABELS];
    int n_gotos;

    x86_sw_patch_t sw_patches[X86_MAX_CASES + 16]; // 後ろの 16 は default の分
    int n_sw_patches;

    const sgcc_type_t *cur_ret_ty;
    uint32_t cur_va_off;

    // -O1 / -Os（sgcc_x86_opt.inc）
    int opt;
    bool fo;                        // いまの関数を新しい形で出している
    uint32_t *ol;                   // 札の番地
    uint32_t n_ol, cap_ol;
    uint32_t *op;                   // 分岐の位置と札の番号の組
    uint32_t n_op, cap_op;
    int obrk[X86_MAX_LOOPS];
    int ocont[X86_MAX_LOOPS];

    // 最終配置で決まるもの
    uint32_t data_file_off; // データのファイル内の位置
    uint32_t data_len;
    uint32_t bss_start; // セグメント内の番地
    uint32_t bss_size;
    uint32_t rt_base; // ランタイムのコード内の位置
    uint32_t fp_base_addr; // 浮動小数点の定数の並びのセグメント内番地
    uint32_t startup_bss_start_off;
    uint32_t startup_bss_words_off;
    uint32_t startup_main_call_off;
    uint32_t addr_stdin;
    uint32_t addr_stdout;
    uint32_t addr_stderr;
    uint32_t addr_errno;
    uint32_t addr_sig_tbl;
    uint32_t addr_image_end; // 像と .bss の終わり（__bss_end）

    // リンカースクリプト（-T）のときの断片と ELF オブジェクト（-c）
    bool link_mode;
    bool object_mode;
    sgcc_link_script_t *link_script;
    sgcc_link_chunk_t *chunks;
    uint32_t *chunk_old;
    uint8_t *chunk_kind; // 0 = code、1 = data、2 = bss
    int n_chunks, cap_chunks;
    int startup_chunk, runtime_chunk, fp_chunk, builtins_chunk;
    uint32_t old_data_base, old_bss_base;
} x86_ctx_t;

static void x86_error(x86_ctx_t *c, const sgcc_node_t *n, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void x86_error(x86_ctx_t *c, const sgcc_node_t *n, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sgcc_error(c->diag, NULL, n ? n->line : 0, "%s", buf);
}

static void u32_vec_push(uint32_t **arr, uint32_t *n, uint32_t *cap, uint32_t v) {
    if (*n >= *cap) {
        uint32_t nc = *cap ? *cap * 2u : 64u;
        uint32_t *na = (uint32_t *)realloc(*arr, (size_t)nc * sizeof(uint32_t));
        if (!na) return;
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*n)++] = v;
}

static void add_fix(x86_ctx_t *c, uint32_t off, x86_fix_kind_t kind, bool in_data,
                    const char *sym, int32_t addend) {
    x86_fixup_t *f = (x86_fixup_t *)calloc(1, sizeof(x86_fixup_t));
    if (!f) return;
    f->off = off;
    f->kind = kind;
    f->in_data = in_data;
    size_t l = strlen(sym);
    f->sym = (char *)malloc(l + 1);
    if (f->sym) memcpy(f->sym, sym, l + 1);
    f->addend = addend;
    f->next = c->fixups;
    c->fixups = f;
}

// ---- x86 命令の小道具（すべて 8086 の範囲。CPU 世代で使えるものだけ選ぶ）----
enum {
    R_AX = 0, R_CX = 1, R_DX = 2, R_BX = 3,
    R_SP = 4, R_BP = 5, R_SI = 6, R_DI = 7
};

static void xb_push_reg(xbuf_t *b, int r) { xb8(b, (uint8_t)(0x50u + (uint8_t)r)); }
static void xb_pop_reg(xbuf_t *b, int r) { xb8(b, (uint8_t)(0x58u + (uint8_t)r)); }
static void xb_mov_reg_imm16(xbuf_t *b, int r, uint16_t v) {
    xb8(b, (uint8_t)(0xB8u + (uint8_t)r));
    xb16(b, v);
}
static void xb_mov_rr(xbuf_t *b, int dst, int src) {
    xb8(b, 0x89u);
    xb8(b, (uint8_t)(0xC0u | ((uint8_t)src << 3) | (uint8_t)dst));
}
static void xb_alu_rr(xbuf_t *b, uint8_t op, int dst, int src) {
    xb8(b, op);
    xb8(b, (uint8_t)(0xC0u | ((uint8_t)src << 3) | (uint8_t)dst));
}
static void xb_alu_ax_imm16(xbuf_t *b, uint8_t op, uint16_t v) {
    xb8(b, op);
    xb16(b, v);
}
static void xb_lea_ax_bp(xbuf_t *b, uint16_t disp) {
    xb8(b, 0x8Du);
    xb8(b, 0x86u); // mod=10, reg=AX, rm=BP
    xb16(b, disp);
}
static void xb_mov_ax_mem_bp(xbuf_t *b, uint16_t disp) {
    xb8(b, 0x8Bu);
    xb8(b, 0x86u);
    xb16(b, disp);
}
static void xb_mov_ax_mem_bx(xbuf_t *b) { xb8(b, 0x8Bu); xb8(b, 0x07u); }
static void xb_mov_mem_bx_ax(xbuf_t *b) { xb8(b, 0x89u); xb8(b, 0x07u); }
static void xb_mov_al_mem_bx(xbuf_t *b) { xb8(b, 0x8Au); xb8(b, 0x07u); }
static void xb_mov_mem_bx_al(xbuf_t *b) { xb8(b, 0x88u); xb8(b, 0x07u); }
static void xb_mov_ax_mem_bx_disp8(xbuf_t *b, uint8_t disp) {
    xb8(b, 0x8Bu);
    xb8(b, 0x47u);
    xb8(b, disp);
}
static void xb_mov_dx_mem_bx_disp8(xbuf_t *b, uint8_t disp) {
    xb8(b, 0x8Bu);
    xb8(b, 0x57u);
    xb8(b, disp);
}
static void xb_mov_mem_bx_disp8_dx(xbuf_t *b, uint8_t disp) {
    xb8(b, 0x89u);
    xb8(b, 0x57u);
    xb8(b, disp);
}
static void xb_mov_bx_sp(xbuf_t *b) { xb8(b, 0x89u); xb8(b, 0xE3u); }
static void xb_sub_sp_imm16(xbuf_t *b, uint16_t v) {
    xb8(b, 0x81u); xb8(b, 0xECu); xb16(b, v);
}
static void xb_add_sp_imm16(xbuf_t *b, uint16_t v) {
    xb8(b, 0x81u); xb8(b, 0xC4u); xb16(b, v);
}
static void xb_cbw(xbuf_t *b) { xb8(b, 0x98u); }
static void xb_cwd(xbuf_t *b) { xb8(b, 0x99u); }

// 16 ビットの比較結果を AX=0/1 にする。CX との CMP 直後に使う。
static void xb_setcc_16(xbuf_t *b, int cond) {
    xb_mov_reg_imm16(b, R_AX, 0); // MOV AX,0（フラグは変えない）
    xb8(b, (uint8_t)(0x70u + (uint8_t)(cond ^ 1))); // J<!cond> short
    xb8(b, 0x03u);                                  // 3 バイト先（MOV AX,1）へ
    xb_mov_reg_imm16(b, R_AX, 1);
}

// 近い Jcc / JMP / CALL（rel16）を置き、あとで埋める
static uint32_t xb_jmp_placeholder(xbuf_t *b) {
    uint32_t off = b->len;
    xb_note_jump(b, off);
    xb8(b, 0xE9u);
    xb16(b, 0);
    return off;
}
// 8086/286 には近い Jcc（0F 8x）が無いので、逆の短い Jcc で JMP rel16 を飛ばす:
//   J!cond short +3 ; JMP rel16 target
static uint32_t xb_jcc_placeholder(xbuf_t *b, int cond) {
    xb8(b, (uint8_t)(0x70u + (uint8_t)(cond ^ 1)));
    xb8(b, 0x03u);
    uint32_t off = b->len;
    xb_note_jump(b, (off | 0x80000000u));
    xb8(b, 0xE9u);
    xb16(b, 0);
    return off;
}
static uint32_t xb_call_placeholder(xbuf_t *b) {
    uint32_t off = b->len;
    xb8(b, 0xE8u);
    xb16(b, 0);
    return off;
}
static void xb_patch_rel16(xbuf_t *b, uint32_t inst_off, uint32_t target) {
    int32_t d = (int32_t)target - (int32_t)(inst_off + 3u);
    if (target == b->len) { // ここで合流する
        b->ax_at = 0xFFFFFFFFu;
        b->zf_at = 0xFFFFFFFFu;
    }
    xb_patch16(b, inst_off + 1u, (uint16_t)d);
}
static void xb_patch_jcc16(xbuf_t *b, uint32_t inst_off, uint32_t target) {
    xb_patch_rel16(b, inst_off, target);
}

// ---- 実行時の関数（x86_runtime.s を as で組み、そのバイト列）----
#include "target_x86_rt.inc"

// ---- 型の幅 ----
static bool ty_is_i64(const sgcc_type_t *t) { return t && t->kind == TY_LLONG; }
static bool ty_is_fp(const sgcc_type_t *t) {
    return t && (t->kind == TY_FLOAT || t->kind == TY_DOUBLE);
}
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
static int ty_bytes(const sgcc_type_t *t) {
    if (!t) return 2;
    if (t->kind == TY_PTR || t->kind == TY_ARRAY || t->kind == TY_FUNC)
        return 2;
    return t->size;
}
static bool ty_is_unsigned(const sgcc_type_t *t) {
    return t && t->is_unsigned;
}
static bool expr_is_32(const sgcc_node_t *n) {
    return n && n->ty && n->ty->size == 4;
}

static const sgcc_type_t k_ty_int_x86 = {
    .kind = TY_INT, .size = 2, .align = 2, .is_unsigned = false};
static const sgcc_type_t k_ty_long32_x86 = {
    .kind = TY_LONG, .size = 4, .align = 2, .is_unsigned = false};
static const sgcc_type_t k_ty_ulong32_x86 = {
    .kind = TY_LONG, .size = 4, .align = 2, .is_unsigned = true};
static const sgcc_type_t k_ty_float_x86 = {
    .kind = TY_FLOAT, .size = 4, .align = 2, .is_unsigned = false};
static const sgcc_type_t k_ty_double_x86 = {
    .kind = TY_DOUBLE, .size = 8, .align = 2, .is_unsigned = false};

static bool common_is_unsigned(const sgcc_type_t *a, const sgcc_type_t *b) {
    // int より狭い型は、符号なしでも int に上がる（2026-12-18 に直した）
    if (a && a->size < 2) a = &k_ty_int_x86;
    if (b && b->size < 2) b = &k_ty_int_x86;
    if (!a) return (b && b->is_unsigned);
    if (!b) return a->is_unsigned;
    if (a->size != b->size) return (a->size > b->size) ? a->is_unsigned : b->is_unsigned;
    return (a->is_unsigned || b->is_unsigned);
}

static const sgcc_type_t *call_func_type(const sgcc_node_t *n) {
    const sgcc_type_t *t = NULL;
    if (n->var && n->var->ty) t = n->var->ty;
    else if (n->lhs && n->lhs->ty) t = n->lhs->ty;
    if (t && t->kind == TY_PTR) t = t->base;
    return (t && t->kind == TY_FUNC) ? t : NULL;
}

static void gen_expr(x86_ctx_t *c, const sgcc_node_t *n);
static void gen_stmt(x86_ctx_t *c, const sgcc_node_t *n);
static void gen_addr(x86_ctx_t *c, const sgcc_node_t *n);

static bool x86_fpu_on(x86_ctx_t *c) { return c->fpu != X86_FPU_NONE; }

// 条件のための「0 かどうか」。ZF=1 のとき 0（浮動小数点では NaN は 0 でない）
static void emit_test_zero(x86_ctx_t *c, const sgcc_type_t *ty) {
    if (ty_is_fp(ty)) {
        if (!x86_fpu_on(c)) {
            x86_error(c, NULL, "floating point requires --fpu=8087 or --fpu=287");
            return;
        }
        xb8(&c->code, 0xD9u); xb8(&c->code, 0xE4u); // FTST
        xb8(&c->code, 0xDFu); xb8(&c->code, 0xE0u); // FNSTSW AX
        xb_alu_ax_imm16(&c->code, 0x25u, 0x4500u);   // AND AX,C3|C2|C0
        xb_alu_ax_imm16(&c->code, 0x3Du, 0x4000u);   // CMP AX,C3（0 のときだけ等しい）
        xb8(&c->code, 0xDDu); xb8(&c->code, 0xD8u); // FSTP ST(0)（値を捨てる）
    } else if (ty_bytes(ty) == 4) {
        xb_mov_rr(&c->code, R_CX, R_AX);
        xb_alu_rr(&c->code, 0x0Bu, R_CX, R_DX); // OR CX,DX
    } else {
        xb_alu_rr(&c->code, 0x09u, R_AX, R_AX); // OR AX,AX
    }
}

// 浮動小数点の値を x87 の ST(0) に置く。保存先はデータの末尾の fpdata。
static void emit_fp_const(x86_ctx_t *c, double val, const sgcc_type_t *ty) {
    uint32_t off = c->fpdata.len;
    if (ty->kind == TY_FLOAT) {
        uint32_t bits = sgcc_f64_to_f32_bits(val);
        xb8(&c->fpdata, (uint8_t)(bits & 0xFFu));
        xb8(&c->fpdata, (uint8_t)((bits >> 8) & 0xFFu));
        xb8(&c->fpdata, (uint8_t)((bits >> 16) & 0xFFu));
        xb8(&c->fpdata, (uint8_t)((bits >> 24) & 0xFFu));
    } else {
        uint64_t bits = 0;
        memcpy(&bits, &val, 8);
        for (int i = 0; i < 8; i++) xb8(&c->fpdata, (uint8_t)((bits >> (8 * i)) & 0xFFu));
    }
    xb8(&c->code, 0xB8u); // MOV AX, imm16（fpdata の番地）
    uint32_t w = c->code.len;
    xb16(&c->code, 0);
    add_fix(c, w, X86_FIX_FPCONST, false, "", (int32_t)off);
    xb_mov_rr(&c->code, R_BX, R_AX);
    xb8(&c->code, (ty->kind == TY_FLOAT) ? 0xD9u : 0xDDu);
    xb8(&c->code, 0x07u); // FLD dword/qword [BX]
}

static void emit_fp_load_bx(x86_ctx_t *c, const sgcc_type_t *t) {
    xb8(&c->code, (t->kind == TY_FLOAT) ? 0xD9u : 0xDDu);
    xb8(&c->code, 0x07u); // FLD [BX]
}

static void emit_fp_store_bx(x86_ctx_t *c, const sgcc_type_t *t, bool pop) {
    xb8(&c->code, (t->kind == TY_FLOAT) ? 0xD9u : 0xDDu);
    xb8(&c->code, pop ? 0x1Fu : 0x17u); // FSTP/FST dword/qword [BX]
}

// ST0 を整数へ（切り捨て）。FISTP の既定の丸めを避けるため、制御語を一時的に切り捨てに
static void emit_fp_to_int_real(x86_ctx_t *c, int sz) {
    int need = sz + 4;
    xb_sub_sp_imm16(&c->code, (uint16_t)need);
    xb_mov_bx_sp(&c->code);
    xb8(&c->code, 0xD9u); xb8(&c->code, 0x3Fu); // FNSTCW [BX]
    xb_mov_ax_mem_bx(&c->code);
    xb_alu_ax_imm16(&c->code, 0x0Du, 0x0C00u); // OR AX,0C00h
    xb8(&c->code, 0x89u); xb8(&c->code, 0x47u); xb8(&c->code, 0x02u); // MOV [BX+2],AX
    xb8(&c->code, 0xD9u); xb8(&c->code, 0x6Fu); xb8(&c->code, 0x02u); // FLDCW [BX+2]
    if (sz == 2) {
        xb8(&c->code, 0xDFu); xb8(&c->code, 0x5Fu); xb8(&c->code, 0x02u); // FISTP word [BX+2]
        xb_mov_ax_mem_bx_disp8(&c->code, 2);
    } else {
        xb8(&c->code, 0xDBu); xb8(&c->code, 0x5Fu); xb8(&c->code, 0x02u); // FISTP dword [BX+2]
        xb_mov_ax_mem_bx_disp8(&c->code, 2);
        xb_mov_dx_mem_bx_disp8(&c->code, 4);
    }
    xb8(&c->code, 0xD9u); xb8(&c->code, 0x2Fu); // FLDCW [BX]（元へ）
    xb_add_sp_imm16(&c->code, (uint16_t)need);
}

// ---- 式の値（AX / DX:AX、浮動小数点は x87 の ST0）----
static void emit_convert(x86_ctx_t *c, const sgcc_type_t *from, const sgcc_type_t *to) {
    if (!from || !to) return;
    if (ty_is_agg(from) || ty_is_agg(to)) return;
    if (ty_is_fp(from) || ty_is_fp(to)) {
        if (!x86_fpu_on(c)) {
            x86_error(c, NULL, "floating point requires --fpu=8087 or --fpu=287");
            return;
        }
        if (ty_is_fp(from) && ty_is_fp(to)) return; // ST0 のまま
        if (ty_is_fp(from)) {
            if (to->kind == TY_BOOL) {
                emit_test_zero(c, from);
                xb_mov_reg_imm16(&c->code, R_AX, 0);
                xb8(&c->code, 0x74u); xb8(&c->code, 0x03u); // JE +3
                xb_mov_reg_imm16(&c->code, R_AX, 1);
                return;
            }
            if (ty_bytes(to) == 4) {
                emit_fp_to_int_real(c, 4);
                return;
            }
            emit_fp_to_int_real(c, 2);
            if (ty_bytes(to) == 1) {
                if (ty_is_unsigned(to)) { xb8(&c->code, 0x30u); xb8(&c->code, 0xE4u); }
                else xb_cbw(&c->code);
            }
            return;
        }
        // 整数から浮動小数点へ
        if (ty_bytes(from) == 4) {
            xb_push_reg(&c->code, R_DX);
            xb_push_reg(&c->code, R_AX);
            xb_mov_bx_sp(&c->code);
            xb8(&c->code, 0xDBu); xb8(&c->code, 0x07u); // FILD dword [BX]
            xb_add_sp_imm16(&c->code, 4);
        } else if (ty_is_unsigned(from)) {
            xb8(&c->code, 0x31u); xb8(&c->code, 0xD2u); // XOR DX,DX
            xb_push_reg(&c->code, R_DX);
            xb_push_reg(&c->code, R_AX);
            xb_mov_bx_sp(&c->code);
            xb8(&c->code, 0xDBu); xb8(&c->code, 0x07u); // FILD dword [BX]
            xb_add_sp_imm16(&c->code, 4);
        } else {
            xb_push_reg(&c->code, R_AX);
            xb_mov_bx_sp(&c->code);
            xb8(&c->code, 0xDFu); xb8(&c->code, 0x07u); // FILD word [BX]
            xb_add_sp_imm16(&c->code, 2);
        }
        return;
    }
    if (ty_is_i64(from) || ty_is_i64(to)) {
        x86_error(c, NULL, "long long is not implemented for x86 yet");
        return;
    }
    if (to->kind == TY_BOOL) {
        if (ty_bytes(from) == 4) {
            xb_mov_rr(&c->code, R_CX, R_AX);
            xb_alu_rr(&c->code, 0x0Bu, R_CX, R_DX); // OR CX,DX
        } else {
            xb_alu_rr(&c->code, 0x09u, R_AX, R_AX); // OR AX,AX
        }
        xb_mov_reg_imm16(&c->code, R_AX, 0);
        xb8(&c->code, 0x74u); // JE +3（0 なら 0 のまま）
        xb8(&c->code, 0x03u);
        xb_mov_reg_imm16(&c->code, R_AX, 1);
        return;
    }
    int fsz = ty_bytes(from), tsz = ty_bytes(to);
    if (tsz == 1) {
        if (ty_is_unsigned(to)) {
            xb8(&c->code, 0x30u); xb8(&c->code, 0xE4u); // XOR AH,AH
        } else {
            xb_cbw(&c->code);
        }
        return;
    }
    if (tsz == 2 && fsz == 4) return; // 下位 16 ビット
    if (tsz == 4 && fsz < 4) {
        if (ty_is_unsigned(from)) {
            xb8(&c->code, 0x31u); xb8(&c->code, 0xD2u); // XOR DX,DX
        } else {
            xb_cwd(&c->code);
        }
    }
    if (tsz == 2 && fsz == 1) {
        if (ty_is_unsigned(from)) { xb8(&c->code, 0x30u); xb8(&c->code, 0xE4u); }
        else xb_cbw(&c->code);
    }
}

static void emit_load_from_bx(x86_ctx_t *c, const sgcc_type_t *t) {
    if (!t || ty_is_agg(t)) return;
    if (ty_is_fp(t) || ty_is_i64(t)) {
        x86_error(c, NULL, "type is not supported on x86 yet");
        return;
    }
    if (t->size == 1) {
        xb_mov_al_mem_bx(&c->code);
        if (ty_is_unsigned(t)) { xb8(&c->code, 0x30u); xb8(&c->code, 0xE4u); }
        else xb_cbw(&c->code);
    } else if (t->size == 2) {
        xb_mov_ax_mem_bx(&c->code);
    } else if (t->size == 4) {
        xb_mov_ax_mem_bx(&c->code);
        xb_mov_dx_mem_bx_disp8(&c->code, 2);
    } else {
        x86_error(c, NULL, "type size %d is not supported on x86 yet", t->size);
    }
}

static void emit_store_to_bx(x86_ctx_t *c, const sgcc_type_t *t) {
    if (!t || ty_is_agg(t)) return;
    if (ty_is_fp(t) || ty_is_i64(t)) {
        x86_error(c, NULL, "type is not supported on x86 yet");
        return;
    }
    if (t->size == 1) xb_mov_mem_bx_al(&c->code);
    else if (t->size == 2) xb_mov_mem_bx_ax(&c->code);
    else if (t->size == 4) {
        xb_mov_mem_bx_ax(&c->code);
        xb_mov_mem_bx_disp8_dx(&c->code, 2);
    } else {
        x86_error(c, NULL, "type size %d is not supported on x86 yet", t->size);
    }
}

static int loop_enter(x86_ctx_t *c, const sgcc_node_t *n);
static uint32_t align_up(uint32_t v, uint32_t a);
#include "sgcc_x86_opt.inc"

// ---- アドレス ----
static void gen_addr(x86_ctx_t *c, const sgcc_node_t *n) {
    if (!n) return;
    if (c->fo && ox_addr(c, n)) return;
    if (n->kind == ND_VAR && n->var) {
        if (n->var->is_local) {
            uint16_t d = (uint16_t)(0u - (uint16_t)n->var->offset);
            xb_lea_ax_bp(&c->code, d);
        } else {
            xb8(&c->code, 0xB8u); // MOV AX, imm16
            uint32_t w = c->code.len;
            xb16(&c->code, 0);
            add_fix(c, w, X86_FIX_ABS16, false, n->var->name, 0);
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
            xb_alu_ax_imm16(&c->code, 0x05u, (uint16_t)n->member->offset);
        }
        return;
    }
    if (n->kind == ND_CPART) {
        gen_expr(c, n->lhs);
        if (n->ival != 0) {
            int sz = (n->lhs && n->lhs->ty && n->lhs->ty->base) ? n->lhs->ty->base->size : 8;
            xb_alu_ax_imm16(&c->code, 0x05u, (uint16_t)sz);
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
                  ty_is_mem(n->ty))) {
        gen_expr(c, n);
        return;
    }
    x86_error(c, n, "not an lvalue");
}

// ---- 式 ----
static void gen_expr(x86_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (c->fo && ox_expr(c, n)) return;
    switch (n->kind) {
    case ND_NUM:
        if (ty_is_fp(n->ty)) {
            if (!x86_fpu_on(c)) {
                x86_error(c, n, "floating point requires --fpu=8087 or --fpu=287");
                return;
            }
            emit_fp_const(c, n->fval, n->ty);
            return;
        }
        if (ty_is_i64(n->ty)) {
            x86_error(c, n, "long long is not implemented for x86 yet");
            return;
        }
        xb_mov_reg_imm16(&c->code, R_AX, (uint16_t)n->ival);
        if (ty_bytes(n->ty) == 4)
            xb_mov_reg_imm16(&c->code, R_DX, (uint16_t)((uint64_t)n->ival >> 16));
        return;
    case ND_VAR:
        gen_addr(c, n);
        if (!ty_is_agg(n->ty)) {
            xb_mov_rr(&c->code, R_BX, R_AX);
            if (ty_is_fp(n->ty)) {
                if (!x86_fpu_on(c)) {
                    x86_error(c, n, "floating point requires --fpu=8087 or --fpu=287");
                    return;
                }
                emit_fp_load_bx(c, n->ty);
            } else {
                emit_load_from_bx(c, n->ty);
            }
        }
        return;
    case ND_STR:
        gen_addr(c, n);
        return;
    case ND_ADDR:
        gen_addr(c, n->lhs);
        return;
    case ND_DEREF:
        gen_expr(c, n->lhs);
        if (!ty_is_agg(n->ty)) {
            xb_mov_rr(&c->code, R_BX, R_AX);
            if (ty_is_fp(n->ty)) emit_fp_load_bx(c, n->ty);
            else emit_load_from_bx(c, n->ty);
        }
        return;
    case ND_MEMBER:
        gen_addr(c, n);
        if (!ty_is_agg(n->ty)) {
            xb_mov_rr(&c->code, R_BX, R_AX);
            if (ty_is_fp(n->ty)) emit_fp_load_bx(c, n->ty);
            else emit_load_from_bx(c, n->ty);
        }
        return;
    case ND_CPART:
        gen_addr(c, n);
        if (!ty_is_agg(n->ty)) {
            xb_mov_rr(&c->code, R_BX, R_AX);
            if (ty_is_fp(n->ty)) {
                if (!x86_fpu_on(c)) {
                    x86_error(c, n, "floating point requires --fpu=8087 or --fpu=287");
                    return;
                }
                emit_fp_load_bx(c, n->ty);
            } else {
                emit_load_from_bx(c, n->ty);
            }
        }
        return;
    case ND_STMT_EXPR:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
        return;
    case ND_CAST:
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty);
        return;
    case ND_NEG:
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, n->ty);
        if (ty_is_fp(n->ty)) {
            xb8(&c->code, 0xD9u); xb8(&c->code, 0xE0u); // FCHS
            return;
        }
        if (ty_bytes(n->ty) == 4) {
            xb8(&c->code, 0xF7u); xb8(&c->code, 0xD0u); // NOT AX
            xb8(&c->code, 0xF7u); xb8(&c->code, 0xD2u); // NOT DX
            xb_alu_ax_imm16(&c->code, 0x05u, 1);          // ADD AX,1
            xb8(&c->code, 0x81u); xb8(&c->code, 0xD2u); xb16(&c->code, 0); // ADC DX,0
        } else {
            xb8(&c->code, 0xF7u); xb8(&c->code, 0xD8u); // NEG AX
        }
        return;
    case ND_BITNOT:
        gen_expr(c, n->lhs);
        if (ty_bytes(n->ty) == 4) {
            xb8(&c->code, 0xF7u); xb8(&c->code, 0xD0u);
            xb8(&c->code, 0xF7u); xb8(&c->code, 0xD2u);
        } else {
            xb8(&c->code, 0xF7u); xb8(&c->code, 0xD0u);
        }
        return;
    case ND_LOGNOT:
        gen_expr(c, n->lhs);
        emit_test_zero(c, n->lhs->ty);
        xb_mov_reg_imm16(&c->code, R_AX, 0);
        xb8(&c->code, 0x75u); xb8(&c->code, 0x03u); // JNE +3
        xb_mov_reg_imm16(&c->code, R_AX, 1);
        return;
    case ND_ASSIGN: {
        if (n->lhs->ty &&
            (n->lhs->ty->kind == TY_STRUCT || n->lhs->ty->kind == TY_UNION ||
             n->lhs->ty->kind == TY_COMPLEX || ty_is_mem(n->lhs->ty))) {
            // 構造体・共用体・複素数・メモリ型はアドレスからアドレスへバイト写し
            gen_expr(c, n->rhs);
            xb_push_reg(&c->code, R_AX);
            gen_addr(c, n->lhs);
            xb_mov_rr(&c->code, R_BX, R_AX);
            xb_pop_reg(&c->code, R_AX);
            xb8(&c->code, 0x06u); // PUSH ES
            xb8(&c->code, 0x1Eu); // PUSH DS
            xb8(&c->code, 0x07u); // POP ES
            xb8(&c->code, 0x89u); xb8(&c->code, 0xC6u); // MOV SI,AX
            xb8(&c->code, 0x89u); xb8(&c->code, 0xDFu); // MOV DI,BX
            xb8(&c->code, 0xB9u); xb16(&c->code, (uint16_t)n->lhs->ty->size); // MOV CX,size
            xb8(&c->code, 0xFCu); // CLD
            xb8(&c->code, 0xF3u); xb8(&c->code, 0xA4u); // REP MOVSB
            xb8(&c->code, 0x07u); // POP ES
            xb_mov_rr(&c->code, R_AX, R_BX); // 式の値は左辺の番地
            return;
        }
        if (ty_is_fp(n->lhs->ty)) {
            if (!x86_fpu_on(c)) {
                x86_error(c, n, "floating point requires --fpu=8087 or --fpu=287");
                return;
            }
            gen_expr(c, n->rhs);
            emit_convert(c, n->rhs->ty, n->lhs->ty);
            gen_addr(c, n->lhs);
            xb_mov_rr(&c->code, R_BX, R_AX);
            emit_fp_store_bx(c, n->lhs->ty, false); // FST（値を残す）
            return;
        }
        bool w32 = ty_bytes(n->lhs->ty) == 4;
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, n->lhs->ty);
        if (w32) {
            xb_push_reg(&c->code, R_DX);
            xb_push_reg(&c->code, R_AX);
        } else {
            xb_push_reg(&c->code, R_AX);
        }
        gen_addr(c, n->lhs);
        xb_mov_rr(&c->code, R_BX, R_AX);
        if (w32) {
            xb_pop_reg(&c->code, R_AX);
            xb_pop_reg(&c->code, R_DX);
        } else {
            xb_pop_reg(&c->code, R_AX);
        }
        emit_store_to_bx(c, n->lhs->ty);
        return;
    }
    case ND_COMMA:
        gen_expr(c, n->lhs);
        gen_expr(c, n->rhs);
        return;
    case ND_COND: {
        gen_expr(c, n->cond);
        emit_test_zero(c, n->cond->ty);
        uint32_t j_else = xb_jcc_placeholder(&c->code, 4); // JE
        gen_expr(c, n->then_br);
        emit_convert(c, n->then_br->ty, n->ty);
        uint32_t j_end = xb_jmp_placeholder(&c->code);
        uint32_t lbl_else = c->code.len;
        gen_expr(c, n->else_br);
        emit_convert(c, n->else_br->ty, n->ty);
        uint32_t lbl_end = c->code.len;
        xb_patch_jcc16(&c->code, j_else, lbl_else);
        xb_patch_rel16(&c->code, j_end, lbl_end);
        return;
    }
    case ND_LOGAND:
    case ND_LOGOR: {
        bool is_and = (n->kind == ND_LOGAND);
        gen_expr(c, n->lhs);
        emit_test_zero(c, n->lhs->ty);
        uint32_t j1 = xb_jcc_placeholder(&c->code, is_and ? 4 : 5); // JE / JNE
        gen_expr(c, n->rhs);
        emit_test_zero(c, n->rhs->ty);
        uint32_t j2 = xb_jcc_placeholder(&c->code, is_and ? 4 : 5);
        xb_mov_reg_imm16(&c->code, R_AX, is_and ? 1 : 0);
        uint32_t j_end = xb_jmp_placeholder(&c->code);
        uint32_t lbl_short = c->code.len;
        xb_mov_reg_imm16(&c->code, R_AX, is_and ? 0 : 1);
        uint32_t lbl_end = c->code.len;
        xb_patch_jcc16(&c->code, j1, lbl_short);
        xb_patch_jcc16(&c->code, j2, lbl_short);
        xb_patch_rel16(&c->code, j_end, lbl_end);
        return;
    }
    case ND_CALL: {
        bool indirect = (n->func_name == NULL);
        if (!indirect && strcmp(n->func_name, "__sgcc_va_start") == 0) {
            xb_lea_ax_bp(&c->code, (uint16_t)c->cur_va_off);
            return;
        }
        const sgcc_type_t *fty = call_func_type(n);
        const sgcc_node_t *argv[16];
        const sgcc_type_t *aty[16];
        int argc = 0;
        for (const sgcc_node_t *a = n->args; a && argc < 16; a = a->next) argv[argc++] = a;
        for (int i = 0; i < argc; i++) {
            const sgcc_type_t *t = argv[i]->ty;
            if (fty && fty->has_proto && i < fty->n_params && fty->param_tys && fty->param_tys[i])
                t = fty->param_tys[i];
            else if (t && t->size == 1) t = &k_ty_int_x86;
            else if (t && t->kind == TY_FLOAT) t = &k_ty_double_x86;
            aty[i] = t;
        }
        bool ret_mem = n->ty && (ty_is_mem(n->ty) ||
                                 n->ty->kind == TY_STRUCT ||
                                 n->ty->kind == TY_UNION);
        uint32_t total = 0;
        if (indirect) {
            gen_expr(c, n->lhs);
            xb_push_reg(&c->code, R_AX);
            total += 2;
        }
        for (int i = argc - 1; i >= 0; i--) {
            if (ty_is_mem(aty[i]) || aty[i]->kind == TY_STRUCT ||
                aty[i]->kind == TY_UNION) {
                gen_expr(c, argv[i]); // 番地を 1 語で渡す
                xb_push_reg(&c->code, R_AX);
                total += 2;
                continue;
            }
            if (ty_is_fp(aty[i])) {
                int asz = ty_bytes(aty[i]);
                if (!x86_fpu_on(c)) {
                    x86_error(c, argv[i], "floating point requires --fpu=8087 or --fpu=287");
                    return;
                }
                gen_expr(c, argv[i]);
                emit_convert(c, argv[i]->ty, aty[i]);
                int nn = (asz == 4) ? 4 : 8;
                xb_sub_sp_imm16(&c->code, (uint16_t)nn);
                xb_mov_bx_sp(&c->code);
                emit_fp_store_bx(c, aty[i], true);
                total += (uint32_t)nn;
                continue;
            }
            int asz = ty_bytes(aty[i]);
            if (asz > 8) {
                x86_error(c, argv[i], "argument size is not supported on x86 yet");
                return;
            }
            gen_expr(c, argv[i]);
            emit_convert(c, argv[i]->ty, aty[i]);
            if (asz == 4) {
                xb_push_reg(&c->code, R_DX);
                xb_push_reg(&c->code, R_AX);
                total += 4;
            } else {
                xb_push_reg(&c->code, R_AX);
                total += 2;
            }
        }
        if (ret_mem) {
            if (!n->ret_var) {
                x86_error(c, n, "missing hidden return storage");
                return;
            }
            uint16_t d = (uint16_t)(0u - (uint16_t)n->ret_var->offset);
            xb_lea_ax_bp(&c->code, d);
            xb_push_reg(&c->code, R_AX);
            total += 2;
        }
        uint32_t arg_total = total;
        if (indirect) {
            uint32_t off = arg_total - 2u;
            xb_mov_bx_sp(&c->code);
            xb8(&c->code, 0x8Bu); // MOV BX,[BX+off]
            xb8(&c->code, 0x9Fu);
            xb16(&c->code, (uint16_t)off);
            xb8(&c->code, 0xFFu); xb8(&c->code, 0xD3u); // CALL BX
        } else {
            uint32_t co = xb_call_placeholder(&c->code);
            add_fix(c, co, X86_FIX_REL16, false, n->func_name, 0);
        }
        if (arg_total) xb_add_sp_imm16(&c->code, (uint16_t)arg_total);
        if (ret_mem) {
            if (n->ret_var) {
                uint16_t d = (uint16_t)(0u - (uint16_t)n->ret_var->offset);
                xb_lea_ax_bp(&c->code, d);
            }
        }
        return;
    }
    default:
        break;
    }

    // 二項演算・比較
    bool cmp = (n->kind == ND_EQ || n->kind == ND_NE || n->kind == ND_LT || n->kind == ND_LE);
    bool shift = (n->kind == ND_SHL || n->kind == ND_SHR);
    bool w32 = expr_is_32(n->lhs) || expr_is_32(n->rhs) ||
               (n->ty && n->ty->size == 4);
    bool is_u = common_is_unsigned(n->lhs->ty, n->rhs->ty);
    if (shift) is_u = (n->ty && n->ty->is_unsigned);
    if (ty_is_fp(n->lhs->ty) || ty_is_fp(n->rhs->ty)) {
        if (!x86_fpu_on(c)) {
            x86_error(c, n, "floating point requires --fpu=8087 or --fpu=287");
            return;
        }
        if (ty_is_i64(n->lhs->ty) || ty_is_i64(n->rhs->ty)) {
            x86_error(c, n, "long long expressions are not implemented for x86 yet");
            return;
        }
        bool is_cmp = (n->kind == ND_EQ || n->kind == ND_NE ||
                       n->kind == ND_LT || n->kind == ND_LE);
        const sgcc_type_t *cty =
            ((n->ty && n->ty->kind == TY_DOUBLE) ||
             (n->lhs->ty && n->lhs->ty->kind == TY_DOUBLE) ||
             (n->rhs->ty && n->rhs->ty->kind == TY_DOUBLE))
                ? &k_ty_double_x86 : &k_ty_float_x86;
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, cty);
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, cty);
        if (is_cmp) {
            xb8(&c->code, 0xD9u); xb8(&c->code, 0xC9u); // FXCH ST(1)
            xb8(&c->code, 0xDEu); xb8(&c->code, 0xD9u); // FCOMPP
            xb8(&c->code, 0xDFu); xb8(&c->code, 0xE0u); // FNSTSW AX
            xb8(&c->code, 0x9Eu);                        // SAHF: CF=C0 ZF=C3 PF=C2
            if (n->kind == ND_EQ) {
                uint32_t j_pf = xb_jcc_placeholder(&c->code, 0xA); // JP
                uint32_t j_nz = xb_jcc_placeholder(&c->code, 5);   // JNE
                xb_mov_reg_imm16(&c->code, R_AX, 1);
                uint32_t j_end = xb_jmp_placeholder(&c->code);
                uint32_t lbl_false = c->code.len;
                xb_mov_reg_imm16(&c->code, R_AX, 0);
                uint32_t lbl_end = c->code.len;
                xb_patch_jcc16(&c->code, j_pf, lbl_false);
                xb_patch_jcc16(&c->code, j_nz, lbl_false);
                xb_patch_rel16(&c->code, j_end, lbl_end);
            } else if (n->kind == ND_NE) {
                uint32_t j_pf = xb_jcc_placeholder(&c->code, 0xA); // JP
                uint32_t j_nz = xb_jcc_placeholder(&c->code, 5);   // JNE
                xb_mov_reg_imm16(&c->code, R_AX, 0);
                uint32_t j_end = xb_jmp_placeholder(&c->code);
                uint32_t lbl_true = c->code.len;
                xb_mov_reg_imm16(&c->code, R_AX, 1);
                uint32_t lbl_end = c->code.len;
                xb_patch_jcc16(&c->code, j_pf, lbl_true);
                xb_patch_jcc16(&c->code, j_nz, lbl_true);
                xb_patch_rel16(&c->code, j_end, lbl_end);
            } else {
                uint32_t j_pf = xb_jcc_placeholder(&c->code, 0xA); // JP -> false
                uint32_t j_true = xb_jcc_placeholder(
                    &c->code, (n->kind == ND_LT) ? 2 : 4); // JB / JE
                uint32_t j_true2 = 0;
                if (n->kind == ND_LE) j_true2 = xb_jcc_placeholder(&c->code, 2); // JB
                uint32_t lbl_false = c->code.len;
                xb_mov_reg_imm16(&c->code, R_AX, 0);
                uint32_t j_end = xb_jmp_placeholder(&c->code);
                uint32_t lbl_true = c->code.len;
                xb_mov_reg_imm16(&c->code, R_AX, 1);
                uint32_t lbl_end = c->code.len;
                xb_patch_jcc16(&c->code, j_pf, lbl_false);
                xb_patch_jcc16(&c->code, j_true, lbl_true);
                if (j_true2) xb_patch_jcc16(&c->code, j_true2, lbl_true);
                xb_patch_rel16(&c->code, j_end, lbl_end);
            }
            return;
        }
        switch (n->kind) {
        case ND_ADD: xb8(&c->code, 0xDEu); xb8(&c->code, 0xC1u); break; // FADDP
        case ND_MUL: xb8(&c->code, 0xDEu); xb8(&c->code, 0xC9u); break; // FMULP
        case ND_SUB: xb8(&c->code, 0xDEu); xb8(&c->code, 0xE9u); break; // FSUBP
        case ND_DIV: xb8(&c->code, 0xDEu); xb8(&c->code, 0xF9u); break; // FDIVP
        default:
            x86_error(c, n, "unsupported floating point operation");
            return;
        }
        return;
    }
    if (ty_is_i64(n->lhs->ty) || ty_is_i64(n->rhs->ty)) {
        x86_error(c, n, "long long expressions are not implemented for x86 yet");
        return;
    }
    if (!w32) {
        gen_expr(c, n->lhs);
        xb_push_reg(&c->code, R_AX);
        gen_expr(c, n->rhs);
        xb_mov_rr(&c->code, R_CX, R_AX);
        xb_pop_reg(&c->code, R_AX);
        if (shift) {
            int sh = 0;
            bool const_shift = (n->rhs->kind == ND_NUM);
            if (const_shift) sh = (int)(n->rhs->ival & 31);
            if (const_shift && (c->cpu >= X86_CPU_186)) {
                uint8_t op = 0xC1u;
                xb8(&c->code, op);
                if (n->kind == ND_SHL) xb8(&c->code, 0xE0u);
                else if (is_u) xb8(&c->code, 0xE8u);
                else xb8(&c->code, 0xF8u);
                xb8(&c->code, (uint8_t)sh);
            } else {
                // 変数の回数はもう CX にある（AX で上書きしていた。2026-12-18）
                if (const_shift) {
                    xb8(&c->code, 0xB1u);
                    xb8(&c->code, (uint8_t)sh);
                }
                if (n->kind == ND_SHL) xb8(&c->code, 0xD3u), xb8(&c->code, 0xE0u);
                else if (is_u) xb8(&c->code, 0xD3u), xb8(&c->code, 0xE8u);
                else xb8(&c->code, 0xD3u), xb8(&c->code, 0xF8u);
            }
            return;
        }
        if (cmp) {
            xb_alu_rr(&c->code, 0x39u, R_AX, R_CX); // CMP AX,CX
            int cond = 4;
            switch (n->kind) {
            case ND_EQ: cond = 4; break;
            case ND_NE: cond = 5; break;
            case ND_LT: cond = is_u ? 2 : 12; break;
            case ND_LE: cond = is_u ? 6 : 14; break;
            default: break;
            }
            xb_setcc_16(&c->code, cond);
            return;
        }
        switch (n->kind) {
        case ND_ADD: xb_alu_rr(&c->code, 0x01u, R_AX, R_CX); break;
        case ND_SUB: xb_alu_rr(&c->code, 0x29u, R_AX, R_CX); break;
        case ND_BITAND: xb_alu_rr(&c->code, 0x21u, R_AX, R_CX); break;
        case ND_BITOR: xb_alu_rr(&c->code, 0x09u, R_AX, R_CX); break;
        case ND_BITXOR: xb_alu_rr(&c->code, 0x31u, R_AX, R_CX); break;
        case ND_MUL:
            if (is_u) { xb8(&c->code, 0xF7u); xb8(&c->code, 0xE1u); } // MUL CX
            else { xb8(&c->code, 0xF7u); xb8(&c->code, 0xE9u); }      // IMUL CX
            break;
        case ND_DIV:
            if (is_u) { xb8(&c->code, 0x31u); xb8(&c->code, 0xD2u); }
            else xb_cwd(&c->code);
            if (is_u) { xb8(&c->code, 0xF7u); xb8(&c->code, 0xF1u); } // DIV CX
            else { xb8(&c->code, 0xF7u); xb8(&c->code, 0xF9u); }      // IDIV CX
            break;
        case ND_MOD:
            if (is_u) { xb8(&c->code, 0x31u); xb8(&c->code, 0xD2u); }
            else xb_cwd(&c->code);
            if (is_u) { xb8(&c->code, 0xF7u); xb8(&c->code, 0xF1u); }
            else { xb8(&c->code, 0xF7u); xb8(&c->code, 0xF9u); }
            xb_mov_rr(&c->code, R_AX, R_DX);
            break;
        default:
            x86_error(c, n, "unsupported expression node %d", (int)n->kind);
            break;
        }
        return;
    }

    // 32 ビット（long）: 左を DX:AX、右を CX:BX に置く
    const sgcc_type_t *lt32 = (n->lhs->ty && (n->lhs->ty->is_unsigned ||
                                               n->lhs->ty->kind == TY_PTR))
                                  ? &k_ty_ulong32_x86 : &k_ty_long32_x86;
    const sgcc_type_t *rt32 = (n->rhs->ty && (n->rhs->ty->is_unsigned ||
                                               n->rhs->ty->kind == TY_PTR))
                                  ? &k_ty_ulong32_x86 : &k_ty_long32_x86;
    if (shift) {
        gen_expr(c, n->lhs);
        emit_convert(c, n->lhs->ty, lt32);
        xb_push_reg(&c->code, R_DX);
        xb_push_reg(&c->code, R_AX);
        gen_expr(c, n->rhs);
        emit_convert(c, n->rhs->ty, &k_ty_int_x86);
        xb_push_reg(&c->code, R_AX); // 回数
        uint32_t co = xb_call_placeholder(&c->code);
        add_fix(c, co, X86_FIX_REL16, false,
                (n->kind == ND_SHL) ? "shl32" : (is_u ? "lsr32" : "asr32"), 0);
        xb_add_sp_imm16(&c->code, 6);
        return;
    }
    gen_expr(c, n->lhs);
    emit_convert(c, n->lhs->ty, lt32);
    xb_push_reg(&c->code, R_DX);
    xb_push_reg(&c->code, R_AX);
    gen_expr(c, n->rhs);
    emit_convert(c, n->rhs->ty, rt32);
    xb_mov_rr(&c->code, R_CX, R_DX);
    xb_mov_rr(&c->code, R_BX, R_AX);
    xb_pop_reg(&c->code, R_AX);
    xb_pop_reg(&c->code, R_DX);
    if (cmp) {
        // いったん 0/1 を AX に作る（高語 → 低語の順に比べる）
        if (n->kind == ND_EQ || n->kind == ND_NE) {
            xb_alu_rr(&c->code, 0x39u, R_DX, R_CX); // CMP DX,CX
            uint32_t j_false = xb_jcc_placeholder(&c->code, 5); // JNE
            xb_alu_rr(&c->code, 0x39u, R_AX, R_BX);
            uint32_t j_false2 = xb_jcc_placeholder(&c->code, 5);
            xb_mov_reg_imm16(&c->code, R_AX, 1);
            uint32_t j_end = xb_jmp_placeholder(&c->code);
            uint32_t lbl_false = c->code.len;
            xb_mov_reg_imm16(&c->code, R_AX, 0);
            uint32_t lbl_end = c->code.len;
            xb_patch_jcc16(&c->code, j_false, lbl_false);
            xb_patch_jcc16(&c->code, j_false2, lbl_false);
            xb_patch_rel16(&c->code, j_end, lbl_end);
            if (n->kind == ND_NE) {
                xb8(&c->code, 0x34u); xb8(&c->code, 0x01u); // XOR AL,1
            }
            return;
        }
        int hi_cond = is_u ? 2 : 12; // JB / JL
        // 下位の語は符号によらず符号なしで比べる（2026-12-18 に直した）
        int lo_cond = (n->kind == ND_LE) ? 6 : 2; // JBE / JB
        xb_alu_rr(&c->code, 0x39u, R_DX, R_CX); // CMP DX,CX
        uint32_t j_true1 = xb_jcc_placeholder(&c->code, hi_cond);
        uint32_t j_false1 = xb_jcc_placeholder(&c->code, 5); // JNE
        xb_alu_rr(&c->code, 0x39u, R_AX, R_BX); // CMP AX,BX
        uint32_t j_true2 = xb_jcc_placeholder(&c->code, lo_cond);
        uint32_t lbl_false = c->code.len;
        xb_mov_reg_imm16(&c->code, R_AX, 0);
        uint32_t j_end = xb_jmp_placeholder(&c->code);
        uint32_t lbl_true = c->code.len;
        xb_mov_reg_imm16(&c->code, R_AX, 1);
        uint32_t lbl_end = c->code.len;
        xb_patch_jcc16(&c->code, j_true1, lbl_true);
        xb_patch_jcc16(&c->code, j_false1, lbl_false);
        xb_patch_jcc16(&c->code, j_true2, lbl_true);
        xb_patch_rel16(&c->code, j_end, lbl_end);
        return;
    }
    switch (n->kind) {
    case ND_DIV:
    case ND_MOD: {
        xb_push_reg(&c->code, R_CX);
        xb_push_reg(&c->code, R_BX);
        xb_push_reg(&c->code, R_DX);
        xb_push_reg(&c->code, R_AX);
        uint32_t co = xb_call_placeholder(&c->code);
        add_fix(c, co, X86_FIX_REL16, false,
                is_u ? "udiv32" : "sdiv32", 0);
        xb_add_sp_imm16(&c->code, 8);
        if (n->kind == ND_MOD) {
            xb_mov_rr(&c->code, R_AX, R_BX); // 余りは CX:BX（BX が下位）
            xb_mov_rr(&c->code, R_DX, R_CX);
        }
        break;
    }
    case ND_ADD:
        xb_alu_rr(&c->code, 0x01u, R_AX, R_BX);
        xb_alu_rr(&c->code, 0x11u, R_DX, R_CX);
        break;
    case ND_SUB:
        xb_alu_rr(&c->code, 0x29u, R_AX, R_BX);
        xb_alu_rr(&c->code, 0x19u, R_DX, R_CX);
        break;
    case ND_BITAND:
        xb_alu_rr(&c->code, 0x21u, R_AX, R_BX);
        xb_alu_rr(&c->code, 0x21u, R_DX, R_CX);
        break;
    case ND_BITOR:
        xb_alu_rr(&c->code, 0x09u, R_AX, R_BX);
        xb_alu_rr(&c->code, 0x09u, R_DX, R_CX);
        break;
    case ND_BITXOR:
        xb_alu_rr(&c->code, 0x31u, R_AX, R_BX);
        xb_alu_rr(&c->code, 0x31u, R_DX, R_CX);
        break;
    case ND_MUL:
        // 左 DX:AX, 右 CX:BX。低位 32 ビットだけを求める
        xb_push_reg(&c->code, R_DX); // 左の上位
        xb_push_reg(&c->code, R_AX); // 左の下位
        xb_push_reg(&c->code, R_CX); // 右の上位
        xb_push_reg(&c->code, R_BX); // 右の下位
        xb8(&c->code, 0x89u); xb8(&c->code, 0xE7u); // MOV DI,SP
        xb8(&c->code, 0x8Bu); xb8(&c->code, 0x05u); // MOV AX,[DI] (右の下位)
        xb8(&c->code, 0xF7u); xb8(&c->code, 0x65u); xb8(&c->code, 0x04u); // MUL word [DI+4]
        xb_mov_rr(&c->code, R_BX, R_AX);
        xb_mov_rr(&c->code, R_CX, R_DX);
        xb8(&c->code, 0x8Bu); xb8(&c->code, 0x05u); // MOV AX,[DI]
        xb8(&c->code, 0xF7u); xb8(&c->code, 0x65u); xb8(&c->code, 0x06u); // MUL word [DI+6]
        xb_alu_rr(&c->code, 0x01u, R_CX, R_AX);
        xb8(&c->code, 0x8Bu); xb8(&c->code, 0x45u); xb8(&c->code, 0x02u); // MOV AX,[DI+2]
        xb8(&c->code, 0xF7u); xb8(&c->code, 0x65u); xb8(&c->code, 0x04u); // MUL word [DI+4]
        xb_alu_rr(&c->code, 0x01u, R_CX, R_AX);
        xb_mov_rr(&c->code, R_AX, R_BX);
        xb_mov_rr(&c->code, R_DX, R_CX);
        xb_add_sp_imm16(&c->code, 8);
        break;
    default:
        x86_error(c, n, "unsupported 32-bit expression node %d", (int)n->kind);
        break;
    }
}

// ---- 文 ----
#include "sgcc_inline_x86.inc"

// 輪・switch の入れ子に入る。深すぎれば -1
static int loop_enter(x86_ctx_t *c, const sgcc_node_t *n) {
    if (c->loop_depth >= X86_MAX_LOOPS) {
        sgcc_error(c->diag, NULL, n->line, "loops are nested too deeply");
        return -1;
    }
    return c->loop_depth++;
}

static void gen_stmt(x86_ctx_t *c, const sgcc_node_t *n) {
    if (!n || c->diag->has_error) return;
    if (c->fo && ox_stmt(c, n)) return;
    switch (n->kind) {
    case ND_BLOCK:
        for (const sgcc_node_t *s = n->body; s; s = s->next) gen_stmt(c, s);
        return;
    case ND_ASM:
        emit_inline_asm_x86(c, n->asm_text, n->line);
        return;
    case ND_EXPR_STMT:
        gen_expr(c, n->lhs);
        return;
    case ND_RETURN:
        if (n->lhs) {
            gen_expr(c, n->lhs);
            if (c->cur_ret_ty && c->cur_ret_ty->kind != TY_VOID)
                emit_convert(c, n->lhs->ty, c->cur_ret_ty);
        }
        u32_vec_push(&c->ret_jumps, &c->n_ret, &c->cap_ret, c->code.len);
        xb_jmp_placeholder(&c->code);
        return;
    case ND_BREAK:
        if (c->loop_depth <= 0) {
            x86_error(c, n, "break outside loop");
            return;
        }
        u32_vec_push(&c->break_jumps[c->loop_depth - 1],
                     &c->n_break[c->loop_depth - 1],
                     &c->cap_break[c->loop_depth - 1], c->code.len);
        xb_jmp_placeholder(&c->code);
        return;
    case ND_CONTINUE: {
        int d = c->loop_depth - 1;
        while (d >= 0 && c->is_switch_frame[d]) d--;
        if (d < 0) {
            x86_error(c, n, "continue outside loop");
            return;
        }
        u32_vec_push(&c->cont_jumps[d], &c->n_cont[d], &c->cap_cont[d], c->code.len);
        xb_jmp_placeholder(&c->code);
        return;
    }
    case ND_LABEL:
        if (c->n_labels < X86_MAX_LABELS && n->label_name) {
            c->labels[c->n_labels].name = n->label_name;
            c->labels[c->n_labels].addr = c->code.len;
            c->n_labels++;
        } else {
            x86_error(c, n, "too many labels");
        }
        gen_stmt(c, n->lhs);
        return;
    case ND_GOTO:
        if (c->n_gotos < X86_MAX_LABELS && n->label_name) {
            c->gotos[c->n_gotos].name = n->label_name;
            c->gotos[c->n_gotos].inst_off = c->code.len;
            c->n_gotos++;
            xb_jmp_placeholder(&c->code);
        } else {
            x86_error(c, n, "too many goto statements");
        }
        return;
    case ND_SWITCH: {
        gen_expr(c, n->cond);
        const bool sw32 = (ty_bytes(n->cond->ty) == 4);
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->n_break[d] = 0;
        c->n_cont[d] = 0;
        c->is_switch_frame[d] = true;
        int sw_base = c->n_sw_patches;
        for (const sgcc_node_t *cs = n->case_next; cs; cs = cs->case_next) {
            uint32_t j_hi = 0;
            if (sw32) {
                xb_mov_reg_imm16(&c->code, R_CX,
                                 (uint16_t)((uint64_t)cs->ival >> 16));
                xb_alu_rr(&c->code, 0x39u, R_DX, R_CX); // CMP DX,CX
                j_hi = xb_jcc_placeholder(&c->code, 5); // JNE 次の case
            }
            xb_mov_reg_imm16(&c->code, R_CX, (uint16_t)cs->ival);
            xb_alu_rr(&c->code, 0x39u, R_AX, R_CX);
            // 埋める位置は短い Jcc の後ろの JMP（戻り値）。前は Jcc の頭を書き潰していた
            uint32_t j_case = xb_jcc_placeholder(&c->code, 4);
            if (sw32) xb_patch_jcc16(&c->code, j_hi, c->code.len);
            if (c->n_sw_patches >= X86_MAX_CASES) {
                x86_error(c, cs, "too many case labels");
                return;
            }
            c->sw_patches[c->n_sw_patches].node = cs;
            c->sw_patches[c->n_sw_patches].j_off = j_case;
            c->sw_patches[c->n_sw_patches].is_default = false;
            c->n_sw_patches++;
        }
        uint32_t j_def = xb_jmp_placeholder(&c->code);
        if (n->default_case && c->n_sw_patches < (X86_MAX_CASES + 16)) {
            c->sw_patches[c->n_sw_patches].node = n->default_case;
            c->sw_patches[c->n_sw_patches].j_off = j_def;
            c->sw_patches[c->n_sw_patches].is_default = true;
            c->n_sw_patches++;
        }
        gen_stmt(c, n->then_br);
        uint32_t lbl_end = c->code.len;
        if (!n->default_case) xb_patch_rel16(&c->code, j_def, lbl_end);
        for (uint32_t i = 0; i < c->n_break[d]; i++)
            xb_patch_rel16(&c->code, c->break_jumps[d][i], lbl_end);
        c->n_sw_patches = sw_base;
        c->is_switch_frame[d] = false;
        c->loop_depth--;
        return;
    }
    case ND_CASE:
    case ND_DEFAULT:
        for (int i = 0; i < c->n_sw_patches; i++) {
            if (c->sw_patches[i].node == n) {
                if (c->sw_patches[i].is_default)
                    xb_patch_rel16(&c->code, c->sw_patches[i].j_off, c->code.len);
                else
                    xb_patch_jcc16(&c->code, c->sw_patches[i].j_off, c->code.len);
                break;
            }
        }
        gen_stmt(c, n->lhs);
        return;
    case ND_IF: {
        gen_expr(c, n->cond);
        emit_test_zero(c, n->cond->ty);
        uint32_t j_else = xb_jcc_placeholder(&c->code, 4);
        gen_stmt(c, n->then_br);
        if (n->else_br) {
            uint32_t j_end = xb_jmp_placeholder(&c->code);
            uint32_t lbl_else = c->code.len;
            gen_stmt(c, n->else_br);
            uint32_t lbl_end = c->code.len;
            xb_patch_jcc16(&c->code, j_else, lbl_else);
            xb_patch_rel16(&c->code, j_end, lbl_end);
        } else {
            uint32_t lbl_end = c->code.len;
            xb_patch_jcc16(&c->code, j_else, lbl_end);
        }
        return;
    }
    case ND_WHILE: {
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->n_break[d] = 0;
        c->n_cont[d] = 0;
        uint32_t lbl_top = c->code.len;
        gen_expr(c, n->cond);
        emit_test_zero(c, n->cond->ty);
        uint32_t j_end = xb_jcc_placeholder(&c->code, 4);
        gen_stmt(c, n->then_br);
        uint32_t b_top = xb_jmp_placeholder(&c->code);
        uint32_t lbl_end = c->code.len;
        xb_patch_jcc16(&c->code, j_end, lbl_end);
        xb_patch_rel16(&c->code, b_top, lbl_top);
        for (uint32_t i = 0; i < c->n_break[d]; i++)
            xb_patch_rel16(&c->code, c->break_jumps[d][i], lbl_end);
        for (uint32_t i = 0; i < c->n_cont[d]; i++)
            xb_patch_rel16(&c->code, c->cont_jumps[d][i], lbl_top);
        c->loop_depth--;
        return;
    }
    case ND_DO: {
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->n_break[d] = 0;
        c->n_cont[d] = 0;
        uint32_t lbl_top = c->code.len;
        gen_stmt(c, n->then_br);
        uint32_t lbl_cond = c->code.len;
        gen_expr(c, n->cond);
        emit_test_zero(c, n->cond->ty);
        uint32_t j_top = xb_jcc_placeholder(&c->code, 5);
        uint32_t lbl_end = c->code.len;
        xb_patch_jcc16(&c->code, j_top, lbl_top);
        for (uint32_t i = 0; i < c->n_break[d]; i++)
            xb_patch_rel16(&c->code, c->break_jumps[d][i], lbl_end);
        for (uint32_t i = 0; i < c->n_cont[d]; i++)
            xb_patch_rel16(&c->code, c->cont_jumps[d][i], lbl_cond);
        c->loop_depth--;
        return;
    }
    case ND_FOR: {
        int d = loop_enter(c, n);
        if (d < 0) return;
        c->n_break[d] = 0;
        c->n_cont[d] = 0;
        if (n->init) gen_stmt(c, n->init);
        uint32_t lbl_cond = c->code.len;
        uint32_t j_end = 0;
        if (n->cond) {
            gen_expr(c, n->cond);
            emit_test_zero(c, n->cond->ty);
            j_end = xb_jcc_placeholder(&c->code, 4);
        }
        gen_stmt(c, n->then_br);
        uint32_t lbl_inc = c->code.len;
        if (n->inc) gen_expr(c, n->inc);
        uint32_t b_cond = xb_jmp_placeholder(&c->code);
        uint32_t lbl_end = c->code.len;
        if (n->cond) xb_patch_jcc16(&c->code, j_end, lbl_end);
        xb_patch_rel16(&c->code, b_cond, lbl_cond);
        for (uint32_t i = 0; i < c->n_break[d]; i++)
            xb_patch_rel16(&c->code, c->break_jumps[d][i], lbl_end);
        for (uint32_t i = 0; i < c->n_cont[d]; i++)
            xb_patch_rel16(&c->code, c->cont_jumps[d][i], lbl_inc);
        c->loop_depth--;
        return;
    }
    default:
        x86_error(c, n, "unsupported statement node %d", (int)n->kind);
        return;
    }
}

// ---- データ・シンボルの配置 ----
typedef struct {
    sgcc_obj_t *g;
    uint32_t off;
} x86_glob_t;

static uint32_t align_up(uint32_t v, uint32_t a) {
    if (a <= 1) return v;
    return (v + a - 1u) & ~(a - 1u);
}

static const char *x86_obj_section_name(const sgcc_obj_t *g) {
    if (g->section && *g->section) return g->section;
    if (g->name && strncmp(g->name, ".Lstr_", 6) == 0) return ".rodata";
    if (g->has_init) return ".data";
    return ".bss";
}
static int x86_chunk_add(x86_ctx_t *c, const char *name, const char *owner,
                         uint32_t align, uint32_t size, uint32_t old_off,
                         uint8_t kind) {
    if (!c->link_mode && !c->object_mode) return -1;
    if (c->n_chunks >= c->cap_chunks) {
        int nc = c->cap_chunks ? c->cap_chunks * 2 : 32;
        sgcc_link_chunk_t *nch = (sgcc_link_chunk_t *)realloc(c->chunks, (size_t)nc * sizeof *nch);
        uint32_t *nold = (uint32_t *)realloc(c->chunk_old, (size_t)nc * sizeof *nold);
        uint8_t *nk = (uint8_t *)realloc(c->chunk_kind, (size_t)nc * sizeof *nk);
        if (!nch || !nold || !nk) {
            if (nch) c->chunks = nch;
            if (nold) c->chunk_old = nold;
            if (nk) c->chunk_kind = nk;
            sgcc_error(c->diag, NULL, 0, "x86: out of memory");
            return -1;
        }
        c->chunks = nch; c->chunk_old = nold; c->chunk_kind = nk; c->cap_chunks = nc;
    }
    int idx = c->n_chunks++;
    memset(&c->chunks[idx], 0, sizeof c->chunks[idx]);
    c->chunks[idx].name = name;
    c->chunks[idx].owner = owner;
    c->chunks[idx].align = align < 1 ? 1 : align;
    c->chunks[idx].size = size;
    c->chunks[idx].is_bss = (kind == 2);
    c->chunk_old[idx] = old_off;
    c->chunk_kind[idx] = kind;
    return idx;
}

static bool x86_lookup_runtime(const char *name, uint32_t *off) {
    for (int i = 0; k_x86_rt_syms[i].name != NULL; i++) {
        if (strcmp(name, k_x86_rt_syms[i].name) == 0) {
            *off = k_x86_rt_syms[i].off;
            return true;
        }
    }
    return false;
}

static bool x86_resolve(x86_ctx_t *c, const char *name, uint32_t *addr) {
    uint32_t roff = 0;
    // プログラムが自分で定義した同じ名前の関数を先に（2026-12-19）
    for (sgcc_obj_t *g = c->unit->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && (g->sym_addr != 0) && (strcmp(g->name, name) == 0)) {
            *addr = g->sym_addr;
            return true;
        }
    }
    if (x86_lookup_runtime(name, &roff)) {
        *addr = (uint32_t)X86_COM_BASE + c->rt_base + roff;
        return true;
    }
    if (strcmp(name, "stdin") == 0) { *addr = c->addr_stdin; return true; }
    if (strcmp(name, "stdout") == 0) { *addr = c->addr_stdout; return true; }
    if (strcmp(name, "stderr") == 0) { *addr = c->addr_stderr; return true; }
    if (strcmp(name, "errno") == 0) { *addr = c->addr_errno; return true; }
    if (strcmp(name, "_sgcc_sig_tbl") == 0) { *addr = c->addr_sig_tbl; return true; }
    // 像と .bss の終わり。malloc のヒープの始まり（2026-12-19）
    if (strcmp(name, "__bss_end") == 0) { *addr = c->addr_image_end; return true; }
    // 内蔵ヘッダの静的な関数が参照する外部名の受け皿
    if (strcmp(name, "__sgx_read_file") == 0 || strcmp(name, "__sgx_write_file") == 0 ||
        strcmp(name, "remove") == 0 || strcmp(name, "rename") == 0) {
        *addr = (uint32_t)X86_COM_BASE + c->rt_base + 0x344u; // rt_err
        return true;
    }
    if (strcmp(name, "__sgx_ms") == 0 || strcmp(name, "malloc") == 0 ||
        strcmp(name, "calloc") == 0 || strcmp(name, "realloc") == 0 ||
        strcmp(name, "__sgcc_get_fpscr") == 0) {
        *addr = (uint32_t)X86_COM_BASE + c->rt_base + 0x341u; // rt_zero
        return true;
    }
    if (strcmp(name, "free") == 0 || strcmp(name, "__sgcc_set_fpscr") == 0) {
        *addr = (uint32_t)X86_COM_BASE + c->rt_base + 0x348u; // rt_noop
        return true;
    }
    for (sgcc_obj_t *g = c->unit->globals; g; g = g->next) {
        if (strcmp(g->name, name) == 0 && g->sym_addr != 0) {
            *addr = g->sym_addr;
            return true;
        }
    }
    return false;
}

static void x86_emit_function(x86_ctx_t *c, sgcc_obj_t *fn) {
    if ((c->opt != SGCC_O0) && ox_function(c, fn)) return;
    // ローカルのオフセット
    int off = 0;
    for (sgcc_obj_t *l = fn->locals; l; l = l->next) {
        int al = (l->ty->align > 0) ? l->ty->align : 1;
        int sz = (l->ty->size > 0) ? l->ty->size : 1;
        off = (int)align_up((uint32_t)off, (uint32_t)al);
        off += sz;
        l->offset = off;
    }
    int frame_size = (off + 1) & ~1;
    fn->stack_size = frame_size;
    fn->sym_addr = (uint32_t)X86_COM_BASE + c->code.len;

    xb8(&c->code, 0x55u);             // PUSH BP
    xb8(&c->code, 0x89u); xb8(&c->code, 0xE5u); // MOV BP,SP
    if (frame_size > 0) xb_sub_sp_imm16(&c->code, (uint16_t)frame_size);

    // 仮引数を呼び出し元のスタックからローカルへ写す
    sgcc_obj_t *plist[16];
    int np = 0;
    for (sgcc_obj_t *p = fn->params; p && np < 16; p = p->next) plist[np++] = p;
    int in_off = 4;
    for (int i = 0; i < np; i++) {
        sgcc_obj_t *po = plist[np - 1 - i];
        int sz = ty_bytes(po->ty);
        int words = (sz + 1) >> 1;
        for (int w = 0; w < words; w++) {
            xb_mov_ax_mem_bp(&c->code, (uint16_t)(in_off + w * 2));
            uint16_t d = (uint16_t)(0u - (uint16_t)po->offset + (uint16_t)(w * 2));
            if (sz == 1) {
                xb8(&c->code, 0x88u); xb8(&c->code, 0x86u); // MOV [BP+d], AL
                xb16(&c->code, (uint16_t)(0u - (uint16_t)po->offset));
                break;
            }
            xb8(&c->code, 0x89u); xb8(&c->code, 0x86u); // MOV [BP+d], AX
            xb16(&c->code, d);
        }
        in_off += (sz + 1) & ~1;
    }
    c->cur_va_off = (uint32_t)in_off;

    c->cur_ret_ty = fn->ty ? fn->ty->ret_ty : NULL;
    c->n_ret = 0;
    c->n_labels = 0;
    c->n_gotos = 0;
    c->loop_depth = 0;
    gen_stmt(c, fn->body);

    uint32_t lbl_epi = c->code.len;
    for (uint32_t i = 0; i < c->n_ret; i++)
        xb_patch_rel16(&c->code, c->ret_jumps[i], lbl_epi);
    for (int gi = 0; gi < c->n_gotos; gi++) {
        bool found = false;
        for (int li = 0; li < c->n_labels; li++) {
            if (strcmp(c->gotos[gi].name, c->labels[li].name) == 0) {
                xb_patch_rel16(&c->code, c->gotos[gi].inst_off, c->labels[li].addr);
                found = true;
                break;
            }
        }
        if (!found) {
            x86_error(c, NULL, "undefined label '%s'", c->gotos[gi].name);
            break;
        }
    }
    xb8(&c->code, 0x89u); xb8(&c->code, 0xECu); // MOV SP,BP
    xb8(&c->code, 0x5Du);                        // POP BP
    xb8(&c->code, 0xC3u);                        // RET
}

static bool x86_map_old_addr(x86_ctx_t *c, uint32_t old, uint32_t *out) {
    if (old == 0) return false;
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        uint32_t base_old;
        if (c->chunk_kind[i] == 0) base_old = (uint32_t)X86_COM_BASE + c->chunk_old[i];
        else if (c->chunk_kind[i] == 1) base_old = c->old_data_base + c->chunk_old[i];
        else base_old = c->old_bss_base + c->chunk_old[i];
        if (old >= base_old && old < base_old + ch->size) {
            *out = ch->vma + (old - base_old);
            return true;
        }
    }
    return false;
}
static bool x86_resolve_linked(x86_ctx_t *c, const char *name, uint32_t *addr) {
    uint32_t sv = 0;
    if (sgcc_link_symbol(c->link_script, name, &sv)) {
        *addr = sv;
        return true;
    }
    uint32_t a = 0;
    if (x86_resolve(c, name, &a) && a != 0) {
        *addr = a;
        return true;
    }
    return false;
}
static bool x86_locate_fixup(x86_ctx_t *c, const x86_fixup_t *f, uint32_t *loc) {
    uint8_t want_kind = f->in_data ? 1 : 0;
    for (int i = 0; i < c->n_chunks; i++) {
        if (c->chunk_kind[i] != want_kind) continue;
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        uint32_t off = c->chunk_old[i];
        if (f->off >= off && f->off < off + ch->size) {
            *loc = ch->vma + (f->off - off);
            return true;
        }
    }
    return false;
}
static void x86_put16_out(uint8_t *buf, uint32_t file_len, uint32_t addr, uint16_t v) {
    if (addr < X86_COM_BASE) return;
    uint32_t pos = addr - X86_COM_BASE;
    if (pos + 1u >= file_len) return;
    buf[pos] = (uint8_t)(v & 0xFFu);
    buf[pos + 1u] = (uint8_t)(v >> 8);
}
static bool emit_linked_x86(x86_ctx_t *c, const sgcc_unit_t *unit, const char *out_path) {
    if (!sgcc_link_layout(c->link_script, c->chunks, c->n_chunks, c->diag))
        return false;
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        if (ch->vma < X86_COM_BASE) {
            sgcc_error(c->diag, NULL, 0,
                       "x86: section '%s' at 0x%04X is below the .COM load address 0x0100",
                       ch->owner ? ch->owner : ch->name, (unsigned)ch->vma);
            return false;
        }
        if ((uint64_t)ch->vma + ch->size > 0x10000u) {
            sgcc_error(c->diag, NULL, 0, "x86: section '%s' overflows the 16-bit address space",
                       ch->owner ? ch->owner : ch->name);
            return false;
        }
        if (c->chunk_kind[i] != 2) {
            if (ch->noload) {
                sgcc_error(c->diag, NULL, 0,
                           "x86: code/data section '%s' cannot be NOLOAD in a .COM image",
                           ch->owner ? ch->owner : ch->name);
                return false;
            }
            if (ch->lma != ch->vma) {
                sgcc_error(c->diag, NULL, 0,
                           "x86: .COM requires VMA == LMA for section '%s' (0x%04X != 0x%04X)",
                           ch->owner ? ch->owner : ch->name, (unsigned)ch->vma, (unsigned)ch->lma);
                return false;
            }
        }
    }
    if (c->startup_chunk < 0 || c->startup_chunk >= c->n_chunks ||
        !c->chunks[c->startup_chunk].placed ||
        c->chunks[c->startup_chunk].vma != X86_COM_BASE) {
        sgcc_error(c->diag, NULL, 0,
                   "x86: .COM startup code must be placed at 0x0100 (put .text/startup first at 0x0100)");
        return false;
    }
    uint32_t startup_vma = c->chunks[c->startup_chunk].vma;
    uint32_t startup_old = c->chunk_old[c->startup_chunk];

    // 再配置のためのシンボル（グローバル・実行時関数）を新しい番地へ更新
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->sym_addr == 0) continue;
        uint32_t nv = 0;
        if (!x86_map_old_addr(c, g->sym_addr, &nv)) {
            if (!g->is_extern) {
                sgcc_error(c->diag, NULL, 0, "x86: symbol '%s' is not in any placed section", g->name);
                return false;
            }
            continue;
        }
        g->sym_addr = nv;
    }
    uint32_t nv = 0;
    if (x86_map_old_addr(c, c->addr_stdin, &nv)) c->addr_stdin = nv;
    if (x86_map_old_addr(c, c->addr_stdout, &nv)) c->addr_stdout = nv;
    if (x86_map_old_addr(c, c->addr_stderr, &nv)) c->addr_stderr = nv;
    if (x86_map_old_addr(c, c->addr_errno, &nv)) c->addr_errno = nv;
    if (x86_map_old_addr(c, c->addr_sig_tbl, &nv)) c->addr_sig_tbl = nv;
    if (c->runtime_chunk < 0 || c->runtime_chunk >= c->n_chunks ||
        !c->chunks[c->runtime_chunk].placed) {
        sgcc_error(c->diag, NULL, 0, "x86: runtime section is not placed");
        return false;
    }
    c->rt_base = c->chunks[c->runtime_chunk].vma - X86_COM_BASE;
    if (c->fp_chunk >= 0 && c->fp_chunk < c->n_chunks && c->chunks[c->fp_chunk].placed)
        c->fp_base_addr = c->chunks[c->fp_chunk].vma;

    uint32_t file_end = X86_COM_BASE;
    uint32_t bss_lo = 0xFFFFFFFFu, bss_hi = 0;
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed) continue;
        uint32_t end = ch->vma + ch->size;
        if (c->chunk_kind[i] == 2) {
            if (ch->size == 0) continue;
            if (ch->vma < bss_lo) bss_lo = ch->vma;
            if (end > bss_hi) bss_hi = end;
        } else if (end > file_end) {
            file_end = end;
        }
    }
    uint32_t zero_start = 0, zero_end = 0;
    if (bss_hi > bss_lo) {
        zero_start = bss_lo & ~1u;
        zero_end = align_up(bss_hi, 2);
        for (int i = 0; i < c->n_chunks; i++) {
            if (c->chunk_kind[i] == 2 || !c->chunks[i].placed) continue;
            uint32_t s = c->chunks[i].vma, e = s + c->chunks[i].size;
            if (s < zero_end && zero_start < e) {
                sgcc_error(c->diag, NULL, 0,
                           "x86: .bss region [0x%04X,0x%04X) overlaps loaded section '%s'",
                           (unsigned)zero_start, (unsigned)zero_end,
                           c->chunks[i].owner ? c->chunks[i].owner : c->chunks[i].name);
                return false;
            }
        }
    }
    if (file_end < X86_COM_BASE + 1u) file_end = X86_COM_BASE + 1u;
    c->addr_image_end = (zero_end > file_end) ? zero_end : align_up(file_end, 2);
    uint32_t file_len = file_end - X86_COM_BASE;
    uint8_t *buf = (uint8_t *)calloc(1, file_len ? file_len : 1);
    if (!buf) { sgcc_error(c->diag, NULL, 0, "x86: out of memory"); return false; }
    int nouts = 0;
    const sgcc_link_output_t *outs = sgcc_link_outputs(c->link_script, &nouts);
    for (int i = 0; i < nouts; i++) {
        if (outs[i].fill == 0 || outs[i].size == 0 || outs[i].vma < X86_COM_BASE) continue;
        uint64_t a = outs[i].vma, e = (uint64_t)outs[i].vma + outs[i].size;
        if (a >= file_end) continue;
        if (e > file_end) e = file_end;
        memset(buf + (a - X86_COM_BASE), outs[i].fill, (size_t)(e - a));
    }
    for (int i = 0; i < c->n_chunks; i++) {
        sgcc_link_chunk_t *ch = &c->chunks[i];
        if (!ch->placed || c->chunk_kind[i] == 2 || ch->size == 0) continue;
        const xbuf_t *src = (c->chunk_kind[i] == 0) ? &c->code : &c->data;
        uint32_t off = c->chunk_old[i];
        if ((uint64_t)off + ch->size > src->len) {
            sgcc_error(c->diag, NULL, 0, "x86: internal chunk range error");
            free(buf); return false;
        }
        memcpy(buf + (ch->vma - X86_COM_BASE), src->data + off, ch->size);
    }
    // fixup を新しい配置へ適用
    for (x86_fixup_t *f = c->fixups; f; f = f->next) {
        uint32_t loc = 0;
        if (!x86_locate_fixup(c, f, &loc)) {
            sgcc_error(c->diag, NULL, 0, "x86: internal fixup location not found");
            free(buf); return false;
        }
        uint32_t addr = 0;
        if (f->kind == X86_FIX_FPCONST) {
            if (c->fp_chunk < 0 || c->fp_chunk >= c->n_chunks || !c->chunks[c->fp_chunk].placed) {
                sgcc_error(c->diag, NULL, 0, "x86: floating-point constants are not placed");
                free(buf); return false;
            }
            addr = c->chunks[c->fp_chunk].vma + (uint32_t)f->addend;
            uint32_t p = loc - X86_COM_BASE;
            if (p + 1u >= file_len) {
                sgcc_error(c->diag, NULL, 0, "x86: fixup is outside the image");
                free(buf); return false;
            }
            buf[p] = (uint8_t)(addr & 0xFFu);
            buf[p + 1u] = (uint8_t)((addr >> 8) & 0xFFu);
            continue;
        }
        if (!x86_resolve_linked(c, f->sym, &addr)) {
            if (strcmp(f->sym, "main") == 0) {
                for (sgcc_obj_t *g = unit->globals; g; g = g->next)
                    if (g->is_func && g->is_defined && strcmp(g->name, "main") == 0)
                        addr = g->sym_addr;
            }
        }
        if (addr == 0) {
            sgcc_error(c->diag, NULL, 0, "x86: undefined reference to '%s'", f->sym);
            free(buf); return false;
        }
        addr = (uint32_t)(addr + (uint32_t)f->addend);
        uint32_t p = loc - X86_COM_BASE;
        if (f->in_data) {
            if (p + 1u >= file_len) {
                sgcc_error(c->diag, NULL, 0, "x86: data fixup is outside the image");
                free(buf); return false;
            }
            buf[p] = (uint8_t)(addr & 0xFFu);
            buf[p + 1u] = (uint8_t)((addr >> 8) & 0xFFu);
        } else if (f->kind == X86_FIX_ABS16) {
            if (p + 1u >= file_len) {
                sgcc_error(c->diag, NULL, 0, "x86: fixup is outside the image");
                free(buf); return false;
            }
            buf[p] = (uint8_t)(addr & 0xFFu);
            buf[p + 1u] = (uint8_t)((addr >> 8) & 0xFFu);
        } else {
            int32_t d = (int32_t)addr - (int32_t)(loc + 3u);
            if (p + 2u >= file_len) {
                sgcc_error(c->diag, NULL, 0, "x86: relative fixup is outside the image");
                free(buf); return false;
            }
            buf[p + 1u] = (uint8_t)(d & 0xFF);
            buf[p + 2u] = (uint8_t)((uint32_t)d >> 8);
        }
    }
    // 起動コードの bss クリア範囲と main 呼び出し
    uint32_t loc_bss_start = startup_vma + (c->startup_bss_start_off - startup_old);
    uint32_t loc_bss_words = startup_vma + (c->startup_bss_words_off - startup_old);
    uint32_t loc_main = startup_vma + (c->startup_main_call_off - startup_old);
    if (loc_bss_start + 1u >= file_end || loc_bss_words + 1u >= file_end || loc_main + 2u >= file_end) {
        sgcc_error(c->diag, NULL, 0, "x86: startup code is not inside the image");
        free(buf); return false;
    }
    uint32_t bss_words = zero_end > zero_start ? (zero_end - zero_start) / 2u : 0u;
    if (bss_words > 0xFFFFu) {
        sgcc_error(c->diag, NULL, 0, "x86: bss is too large for a .COM file");
        free(buf); return false;
    }
    x86_put16_out(buf, file_len, loc_bss_start, (uint16_t)zero_start);
    x86_put16_out(buf, file_len, loc_bss_words, (uint16_t)bss_words);
    uint32_t main_addr = 0;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next)
        if (g->is_func && g->is_defined && strcmp(g->name, "main") == 0)
            main_addr = g->sym_addr;
    if (main_addr == 0) {
        sgcc_error(c->diag, NULL, 0, "x86: main() is not defined");
        free(buf); return false;
    }
    int32_t md = (int32_t)main_addr - (int32_t)(loc_main + 3u);
    {
        uint32_t p = loc_main - X86_COM_BASE;
        buf[p + 1u] = (uint8_t)(md & 0xFF);
        buf[p + 2u] = (uint8_t)((uint32_t)md >> 8);
    }
    uint32_t max_end = file_end;
    if (zero_end > max_end) max_end = zero_end;
    if ((uint64_t)(max_end - X86_COM_BASE) >= X86_COM_LIMIT) {
        sgcc_error(c->diag, NULL, 0, "x86: .COM image is too large (%lu bytes)",
                   (unsigned long)(max_end - X86_COM_BASE));
        free(buf); return false;
    }
    FILE *fp = fopen(out_path, "wb");
    bool ok = true;
    if (!fp) {
        sgcc_error(c->diag, out_path, 0, "cannot open output file for writing");
        ok = false;
    } else {
        if (file_len > 0 && fwrite(buf, 1, file_len, fp) != file_len) ok = false;
        fclose(fp);
    }
    free(buf);
    return ok;
}

typedef struct {
    const sgcc_unit_t *unit;
    const char **names;
    int n, cap;
    bool has_asm;
} x86_reach_t;
static sgcc_obj_t *x86_find_defined_func(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u->globals; g; g = g->next)
        if (g->is_func && g->is_defined && strcmp(g->name, name) == 0) return g;
    return NULL;
}
static bool x86_reach_has(const x86_reach_t *r, const char *name) {
    for (int i = 0; i < r->n; i++) if (strcmp(r->names[i], name) == 0) return true;
    return false;
}
static void x86_reach_mark(x86_reach_t *r, const char *name) {
    if (!name || !*name || x86_reach_has(r, name)) return;
    const sgcc_obj_t *const fn = x86_find_defined_func(r->unit, name);
    if (fn == NULL) return;
    if (r->n >= r->cap) {
        int nc = r->cap ? r->cap * 2 : 64;
        const char **na = (const char **)realloc(r->names, (size_t)nc * sizeof(char *));
        if (!na) return;
        r->names = na; r->cap = nc;
    }
    r->names[r->n++] = fn->name; // 節の名前は先に返されるので、関数の側の名前を持つ
}
static void x86_reach_walk(x86_reach_t *r, const sgcc_node_t *n) {
    if (!n) return;
    if (n->kind == ND_ASM) r->has_asm = true;
    if (n->kind == ND_CALL && n->func_name) x86_reach_mark(r, n->func_name);
    if (n->kind == ND_VAR && n->var && n->var->is_func) x86_reach_mark(r, n->var->name);
    x86_reach_walk(r, n->lhs); x86_reach_walk(r, n->rhs);
    x86_reach_walk(r, n->cond); x86_reach_walk(r, n->then_br);
    x86_reach_walk(r, n->else_br); x86_reach_walk(r, n->init);
    x86_reach_walk(r, n->inc);
    for (const sgcc_node_t *x = n->body; x; x = x->next) x86_reach_walk(r, x);
    for (const sgcc_node_t *x = n->args; x; x = x->next) x86_reach_walk(r, x);
}
static void x86_build_reach(const sgcc_unit_t *u, x86_reach_t *r, bool all_globals) {
    memset(r, 0, sizeof *r);
    r->unit = u;
    if (u->reach_roots) {
        for (int i = 0; i < u->n_reach_roots; i++) x86_reach_mark(r, u->reach_roots[i]);
    } else {
        x86_reach_mark(r, u->args_wrapper ? "__sgcc_start_main" : "main");
        for (sgcc_obj_t *g = u->globals; g; g = g->next) {
            if (g->is_func && g->is_defined && !g->is_static &&
                (all_globals || strncmp(g->name, "__sgcc_", 7) != 0))
                x86_reach_mark(r, g->name);
        }
    }
    for (sgcc_obj_t *g = u->globals; g; g = g->next) {
        if (!g->is_func) {
            for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next)
                x86_reach_mark(r, gr->sym_name);
        }
    }
    for (int i = 0; i < r->n; i++) {
        const sgcc_obj_t *fn = x86_find_defined_func(u, r->names[i]);
        if (fn) x86_reach_walk(r, fn->body);
    }
    if (r->has_asm) {
        for (sgcc_obj_t *g = u->globals; g; g = g->next)
            if (g->is_func && g->is_defined) x86_reach_mark(r, g->name);
        for (int i = 0; i < r->n; i++) {
            const sgcc_obj_t *fn = x86_find_defined_func(u, r->names[i]);
            if (fn) x86_reach_walk(r, fn->body);
        }
    }
}


static bool x86_find_chunk_old(const x86_ctx_t *c, uint8_t kind, uint32_t old,
                               int *ch, uint32_t *coff) {
    for (int i = 0; i < c->n_chunks; i++) {
        if (c->chunk_kind[i] != kind) continue;
        uint32_t st = c->chunk_old[i], en = st + c->chunks[i].size;
        if (old >= st && old < en) { *ch = i; *coff = old - st; return true; }
    }
    return false;
}
static sgcc_obj_t *x86_find_global2(const sgcc_unit_t *u, const char *name) {
    for (sgcc_obj_t *g = u ? u->globals : NULL; g; g = g->next)
        if (g->name && strcmp(g->name, name) == 0) return g;
    return NULL;
}
static const char *x86_alias_sym(const sgcc_unit_t *u, const char *s) {
    if (!s) return s;
    const char *const lc = sgcc_libc_ref(u, s); // malloc・ファイルはリンクで足す
    if (lc != NULL) return lc;
    if (strcmp(s, "__sgx_ms") == 0 || strcmp(s, "__sgcc_get_fpscr") == 0)
        return "rt_zero";
    if (strcmp(s, "__sgcc_set_fpscr") == 0)
        return "rt_noop";
    return s;
}
static bool emit_object_x86(x86_ctx_t *c, uint8_t **out_data, uint32_t *out_len) {
    if (!out_data || !out_len) return false;
    *out_data = NULL; *out_len = 0;
    int nch = c->n_chunks;
    int *csec = (int *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(int));
    uint32_t *coff = (uint32_t *)calloc((size_t)(nch > 0 ? nch : 1), sizeof(uint32_t));
    if (!csec || !coff) {
        sgcc_error(c->diag, NULL, 0, "x86: out of memory");
        free(csec); free(coff); return false;
    }
    uint32_t flags = (uint32_t)c->cpu | ((uint32_t)c->fpu << 8);
    sgcc_elf_module_t *m = sgcc_elf_module_new(SGCC_ELF_MACHINE_X86, flags, false, c->diag);
    if (!m) { free(csec); free(coff); return false; }
    bool ok = true;
    for (int i = 0; i < nch && ok; i++) {
        const char *nm = c->chunks[i].name ? c->chunks[i].name : ".text";
        bool is_bss = (c->chunk_kind[i] == 2) || strncmp(nm, ".bss", 4) == 0;
        int sec = sgcc_elf_module_add_section(m, nm, c->chunks[i].align, is_bss, c->diag);
        if (sec < 0) { ok = false; break; }
        uint32_t sz = c->chunks[i].size, old = c->chunk_old[i];
        const uint8_t *src = NULL;
        if (c->chunk_kind[i] == 0) {
            if ((uint64_t)old + sz > c->code.len) {
                sgcc_error(c->diag, NULL, 0, "x86: internal chunk range error");
                ok = false; break;
            }
            src = c->code.data + old;
        } else if (c->chunk_kind[i] == 1) {
            if ((uint64_t)old + sz > c->data.len) {
                sgcc_error(c->diag, NULL, 0, "x86: internal chunk range error");
                ok = false; break;
            }
            src = c->data.data + old;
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
        int kind = g->is_func ? 0 : (g->has_init ? 1 : 2);
        uint32_t old = g->is_func ? (g->sym_addr - (uint32_t)X86_COM_BASE)
                                  : (g->has_init ? (g->sym_addr - c->old_data_base)
                                                 : (g->sym_addr - c->old_bss_base));
        int ch = -1; uint32_t choff = 0;
        if (!x86_find_chunk_old(c, (uint8_t)kind, old, &ch, &choff)) continue;
        int bind = (g->is_static || g->name[0] == '.') ? SGCC_ELFB_LOCAL : SGCC_ELFB_GLOBAL;
        int type = g->is_func ? SGCC_ELFT_FUNC : SGCC_ELFT_OBJECT;
        uint32_t sz = g->is_func ? 0u : (g->ty && g->ty->size > 0 ? (uint32_t)g->ty->size : 0u);
        if (!sgcc_elf_module_add_symbol(m, g->name, csec[ch], coff[ch] + choff, sz,
                                        bind, type, c->diag)) { ok = false; break; }
    }
    // 組み込み BSS
    static const struct { const char *n; size_t off; } kB[] = {
        {"stdin", offsetof(x86_ctx_t, addr_stdin)},
        {"stdout", offsetof(x86_ctx_t, addr_stdout)},
        {"stderr", offsetof(x86_ctx_t, addr_stderr)},
        {"errno", offsetof(x86_ctx_t, addr_errno)},
        {"_sgcc_sig_tbl", offsetof(x86_ctx_t, addr_sig_tbl)},
    };
    for (int i = 0; i < 5 && ok; i++) {
        uint32_t old = (*(const uint32_t *)((const uint8_t *)c + kB[i].off)) - c->old_bss_base;
        int ch = -1; uint32_t choff = 0;
        if (!x86_find_chunk_old(c, 2, old, &ch, &choff)) continue;
        sgcc_obj_t *g = x86_find_global2(c->unit, kB[i].n);
        if (g && g->is_defined) continue;
        if (!sgcc_elf_module_add_symbol(m, kB[i].n, csec[ch], coff[ch] + choff, 2,
                                        SGCC_ELFB_LOCAL, SGCC_ELFT_OBJECT, c->diag)) {
            ok = false; break;
        }
    }
    // ランタイムのシンボル（k_x86_rt_syms）
    if (ok && c->runtime_chunk >= 0 && c->runtime_chunk < nch) {
        int rch = c->runtime_chunk;
        for (int i = 0; k_x86_rt_syms[i].name != NULL && ok; i++) {
            sgcc_obj_t *g = x86_find_global2(c->unit, k_x86_rt_syms[i].name);
            if (g && g->is_defined) continue;
            if (!sgcc_elf_module_add_symbol(m, k_x86_rt_syms[i].name, csec[rch],
                                            coff[rch] + k_x86_rt_syms[i].off, 0,
                                            SGCC_ELFB_LOCAL, SGCC_ELFT_FUNC, c->diag)) {
                ok = false; break;
            }
        }
    }
    // fp 定数の先頭シンボル
    if (ok && c->fp_chunk >= 0 && c->fp_chunk < nch) {
        if (!sgcc_elf_module_add_symbol(m, "__x86_fpconst", csec[c->fp_chunk],
                                        coff[c->fp_chunk], 0, SGCC_ELFB_LOCAL,
                                        SGCC_ELFT_OBJECT, c->diag)) ok = false;
    }
    // 再配置
    for (x86_fixup_t *f = c->fixups; f && ok; f = f->next) {
        int ch = -1; uint32_t choff = 0;
        uint8_t kind = f->in_data ? 1 : 0;
        if (!x86_find_chunk_old(c, kind, f->off, &ch, &choff)) {
            sgcc_error(c->diag, NULL, 0, "x86: fixup offset is not in any section");
            ok = false; break;
        }
        uint32_t type;
        const char *sym;
        int32_t addend = f->addend;
        if (f->kind == X86_FIX_FPCONST) {
            type = 20; // R_386_16
            sym = "__x86_fpconst";
        } else if (f->kind == X86_FIX_ABS16) {
            type = 20;
            sym = x86_alias_sym(c->unit, f->sym);
        } else {
            type = 21; // R_386_PC16
            sym = x86_alias_sym(c->unit, f->sym);
            // 命令は E8/E9 + rel16。再配置位置は rel16 の先頭（命令 + 1）、
            // PC は命令 + 3 なので ELF の S + A - P に合わせて A を -2 にする。
            choff += 1u;
            addend -= 2;
        }
        if (!sgcc_elf_module_add_reloc(m, csec[ch], coff[ch] + choff, type, sym,
                                       addend, c->diag)) { ok = false; break; }
    }
    uint8_t *buf = NULL; uint32_t blen = 0;
    if (ok) ok = sgcc_elf_module_write(m, &buf, &blen, c->diag);
    sgcc_elf_module_free(m); free(csec); free(coff);
    if (!ok) { free(buf); return false; }
    *out_data = buf; *out_len = blen;
    return true;
}

static bool x86_emit_impl(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                          const char *out_path, uint8_t **out_data,
                          uint32_t *out_len, sgcc_diag_t *diag) {
    // 大きいのでスタックには置かない（実機のスタックは小さい）
    static x86_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.unit = unit;
    c.diag = diag;
    c.opts = opts;
    c.startup_chunk = c.runtime_chunk = c.fp_chunk = c.builtins_chunk = -1;
    if (!x86_parse_opts(opts, &c.cpu, &c.fpu, diag)) return false;
    c.opt = ((opts != NULL) ? opts->opt_level : SGCC_OS);
    c.object_mode = (opts && opts->emit_object) ? true : false;
    if (!c.object_mode && opts && opts->linker_script) {
        c.link_mode = true;
        c.link_script = sgcc_link_parse_file(opts->linker_script, diag);
        if (!c.link_script) return false;
    }

    int main_np = 0;
    bool has_main = false;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func && g->is_defined && strcmp(g->name, "main") == 0) {
            has_main = true;
            if (g->ty && g->ty->kind == TY_FUNC) main_np = g->ty->n_params;
        }
    }
    if (unit->args_wrapper) main_np = 0; // __sgcc_start_main が main(argc, argv) を呼ぶ
    const char *entry_sym = unit->args_wrapper ? "__sgcc_start_main" : "main";

    // スタートアップ（オブジェクトでは main のあるファイルだけ .text.startup へ）
    if (!c.object_mode || has_main) {
        xb8(&c.code, 0x8Cu); xb8(&c.code, 0xC8u); // MOV AX,CS
        xb8(&c.code, 0x8Eu); xb8(&c.code, 0xD8u); // MOV DS,AX
        xb8(&c.code, 0x8Eu); xb8(&c.code, 0xC0u); // MOV ES,AX
        xb8(&c.code, 0x31u); xb8(&c.code, 0xC0u); // XOR AX,AX
        xb8(&c.code, 0xFCu);                        // CLD
        xb8(&c.code, 0xBFu);                        // MOV DI, bss_start
        c.startup_bss_start_off = c.code.len;
        xb16(&c.code, 0);
        xb8(&c.code, 0xB9u);                        // MOV CX, bss_words
        c.startup_bss_words_off = c.code.len;
        xb16(&c.code, 0);
        xb8(&c.code, 0xF3u); xb8(&c.code, 0xABu);   // REP STOSW
        xb8(&c.code, 0x31u); xb8(&c.code, 0xC0u);   // XOR AX,AX
        for (int i = 0; i < main_np; i++) xb_push_reg(&c.code, R_AX); // argc/argv はラッパーが渡す
        c.startup_main_call_off = xb_call_placeholder(&c.code);
        if (main_np > 0) xb_add_sp_imm16(&c.code, (uint16_t)(main_np * 2));
        xb8(&c.code, 0xB4u); xb8(&c.code, 0x4Cu);   // MOV AH,4Ch
        xb8(&c.code, 0xCDu); xb8(&c.code, 0x21u);   // INT 21h
        c.startup_chunk = x86_chunk_add(
            &c, c.object_mode ? ".text.startup" : ".text", "startup",
            2, c.code.len, 0, 0);
        if (c.object_mode) {
            // オブジェクトでは BSS の範囲と main の呼び出しを再配置にする
            add_fix(&c, c.startup_bss_start_off, X86_FIX_ABS16, false,
                    "__x86_bss_start", 0);
            add_fix(&c, c.startup_bss_words_off, X86_FIX_ABS16, false,
                    "__x86_bss_words", 0);
            add_fix(&c, c.startup_main_call_off, X86_FIX_REL16, false,
                    entry_sym, 0);
        }
    }

    // 関数（main から届くものだけ）
    x86_reach_t reach;
    x86_build_reach(unit, &reach, c.object_mode);
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (!g->is_func || !g->is_defined) continue;
        if (!x86_reach_has(&reach, g->name)) continue;
        uint32_t cstart = c.code.len;
        x86_emit_function(&c, g);
        x86_chunk_add(&c, (g->section && *g->section) ? g->section : ".text",
                      g->name, 1, c.code.len - cstart, cstart, 0);
        sgcc_fn_emitted(unit, g);
    }
    free(reach.names);

    if (diag->has_error) {
        for (x86_fixup_t *f = c.fixups; f;) {
            x86_fixup_t *nx = f->next;
            free(f->sym);
            free(f);
            f = nx;
        }
        for (int i = 0; i < 16; i++) {
            free(c.break_jumps[i]);
            free(c.cont_jumps[i]);
        }
        free(c.ret_jumps);
        free(c.code.data);
        free(c.code.j);
        free(c.ol);
        free(c.op);
        free(c.fpdata.data);
        return false;
    }

    // ランタイム
    xb_align2(&c.code);
    c.rt_base = c.code.len;
    for (uint32_t i = 0; i < (uint32_t)sizeof k_x86_rt; i++) xb8(&c.code, k_x86_rt[i]);
    c.runtime_chunk = x86_chunk_add(&c, ".text", "runtime", 2,
                                    (uint32_t)sizeof k_x86_rt, c.rt_base, 0);

    // グローバル・文字列のデータ配置
    uint32_t data_off = 0;
    int n_glob = 0;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) n_glob++;
    x86_glob_t *gl = (x86_glob_t *)calloc((size_t)(n_glob > 0 ? n_glob : 1), sizeof(x86_glob_t));
    if (!gl) {
        sgcc_error(diag, NULL, 0, "x86: out of memory");
        return false;
    }
    int gi = 0;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func || !g->has_init || g->is_extern) continue;
        uint32_t al = (g->ty->align > 0) ? (uint32_t)g->ty->align : 1u;
        if (al > 2u) al = 2u; // .COM の小さなモデル
        data_off = align_up(data_off, al);
        gl[gi].g = g;
        gl[gi].off = data_off;
        uint32_t gsz = (uint32_t)(g->init_len > 0 ? g->init_len : 1);
        x86_chunk_add(&c, x86_obj_section_name(g), g->name, al, gsz, data_off, 1);
        data_off += gsz;
        gi++;
    }
    xb_align2(&c.data);
    data_off = align_up(data_off, 2);
    uint32_t fp_base_off = data_off;
    data_off += c.fpdata.len;
    c.data_len = data_off;
    if (c.fpdata.len > 0)
        c.fp_chunk = x86_chunk_add(&c, ".rodata", "__fpconst", 2,
                                   c.fpdata.len, fp_base_off, 1);

    // bss（いったん bss の中の相対位置を sym_addr に置く）
    uint32_t bss_off = 0;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func || g->has_init || g->is_extern) continue;
        uint32_t al = (g->ty->align > 0) ? (uint32_t)g->ty->align : 1u;
        if (al > 2u) al = 2u;
        uint32_t sz = (g->ty->size > 0) ? (uint32_t)g->ty->size : 1u;
        bss_off = align_up(bss_off, al);
        g->sym_addr = bss_off;
        x86_chunk_add(&c, x86_obj_section_name(g), g->name, al, sz, bss_off, 2);
        bss_off += sz;
    }
    uint32_t builtin_off = bss_off;
    uint32_t bss_builtin = 0;
    c.addr_stdin = bss_off + bss_builtin; bss_builtin += 2;
    c.addr_stdout = bss_off + bss_builtin; bss_builtin += 2;
    c.addr_stderr = bss_off + bss_builtin; bss_builtin += 2;
    c.addr_errno = bss_off + bss_builtin; bss_builtin += 2;
    c.addr_sig_tbl = bss_off + bss_builtin; bss_builtin += 32;
    if (bss_builtin > 0)
        c.builtins_chunk = x86_chunk_add(&c, ".bss", "__builtins", 2,
                                         bss_builtin, builtin_off, 2);
    bss_off += bss_builtin;
    bss_off = align_up(bss_off, 2);
    c.bss_size = bss_off;

    // コード＋データの絶対番地
    uint32_t code_end = c.code.len;
    c.data_file_off = align_up(code_end, 2);
    while (c.code.len < c.data_file_off) xb8(&c.code, 0);
    c.bss_start = (uint32_t)X86_COM_BASE + c.data_file_off + c.data_len;
    uint32_t data_seg_base = (uint32_t)X86_COM_BASE + c.data_file_off;
    uint32_t bss_seg_base = c.bss_start;
    c.fp_base_addr = data_seg_base + fp_base_off;
    c.old_data_base = data_seg_base;
    c.old_bss_base = bss_seg_base;

    // 初期値データを作る
    for (int i = 0; i < gi; i++) {
        sgcc_obj_t *g = gl[i].g;
        g->sym_addr = data_seg_base + gl[i].off;
        if (g->init_data && g->init_len > 0) {
            // データはあとで code の後ろに付けるので、いったん data に保持
        }
    }
    // data を c.data に詰める
    c.data.len = 0;
    uint32_t need = c.data_len;
    xb_reserve(&c.data, need);
    while (c.data.len < need) xb8(&c.data, 0);
    for (int i = 0; i < gi; i++) {
        sgcc_obj_t *g = gl[i].g;
        uint32_t n = (uint32_t)(g->init_len > 0 ? g->init_len : 1);
        if (g->init_data && n > 0)
            memcpy(c.data.data + gl[i].off, g->init_data, (size_t)n);
        for (const sgcc_greloc_t *gr = g->init_relocs; gr; gr = gr->next) {
            add_fix(&c, gl[i].off + (uint32_t)gr->offset, X86_FIX_ABS16, true,
                    gr->sym_name, (int32_t)gr->addend);
        }
    }
    if (c.fpdata.len > 0 && c.fpdata.data != NULL) {
        memcpy(c.data.data + fp_base_off, c.fpdata.data, c.fpdata.len);
    }

    // bss の絶対番地
    for (sgcc_obj_t *g = unit->globals; g; g = g->next) {
        if (g->is_func || g->has_init || g->is_extern) continue;
        g->sym_addr = bss_seg_base + g->sym_addr;
    }
    c.addr_stdin = bss_seg_base + c.addr_stdin;
    c.addr_stdout = bss_seg_base + c.addr_stdout;
    c.addr_stderr = bss_seg_base + c.addr_stderr;
    c.addr_errno = bss_seg_base + c.addr_errno;
    c.addr_sig_tbl = bss_seg_base + c.addr_sig_tbl;

    if (c.object_mode) {
        bool ok = emit_object_x86(&c, out_data, out_len);
        for (x86_fixup_t *f = c.fixups; f;) {
            x86_fixup_t *nx = f->next;
            free(f->sym);
            free(f);
            f = nx;
        }
        for (int i = 0; i < 16; i++) {
            free(c.break_jumps[i]);
            free(c.cont_jumps[i]);
        }
        free(c.ret_jumps);
        free(gl);
        free(c.chunks);
        free(c.chunk_old);
        free(c.chunk_kind);
        free(c.code.data);
        free(c.code.j);
        free(c.ol);
        free(c.op);
        free(c.data.data);
        free(c.fpdata.data);
        return ok;
    }
    if (c.link_mode) {
        bool ok = emit_linked_x86(&c, unit, out_path);
        for (x86_fixup_t *f = c.fixups; f;) {
            x86_fixup_t *nx = f->next;
            free(f->sym);
            free(f);
            f = nx;
        }
        for (int i = 0; i < 16; i++) {
            free(c.break_jumps[i]);
            free(c.cont_jumps[i]);
        }
        free(c.ret_jumps);
        free(gl);
        free(c.chunks);
        free(c.chunk_old);
        free(c.chunk_kind);
        sgcc_link_free(c.link_script);
        free(c.code.data);
        free(c.code.j);
        free(c.ol);
        free(c.op);
        free(c.data.data);
        free(c.fpdata.data);
        return ok;
    }

    c.addr_image_end = c.bss_start + c.bss_size;
    // 起動コードの bss と main の埋め
    if (c.bss_size > 0xFFFFu) {
        sgcc_error(diag, NULL, 0, "x86: bss is too large for a .COM file");
        return false;
    }
    xb_patch16(&c.code, c.startup_bss_start_off, (uint16_t)c.bss_start);
    xb_patch16(&c.code, c.startup_bss_words_off, (uint16_t)(c.bss_size / 2u));

    // シンボル解決（コードとデータの fixup）
    for (x86_fixup_t *f = c.fixups; f; f = f->next) {
        uint32_t addr = 0;
        if (f->kind == X86_FIX_FPCONST) {
            addr = c.fp_base_addr + (uint32_t)f->addend;
            xb_patch16(&c.code, f->off, (uint16_t)(addr & 0xFFFFu));
            continue;
        }
        if (!x86_resolve(&c, f->sym, &addr)) {
            // main は関数として登録されている
            if (strcmp(f->sym, "main") == 0) {
                for (sgcc_obj_t *g = unit->globals; g; g = g->next)
                    if (g->is_func && g->is_defined && strcmp(g->name, "main") == 0)
                        addr = g->sym_addr;
            }
        }
        if (addr == 0) {
            sgcc_error(diag, NULL, 0, "x86: undefined reference to '%s'", f->sym);
            return false;
        }
        addr = (uint32_t)(addr + (uint32_t)f->addend);
        if (f->in_data) {
            xb_patch16(&c.data, f->off, (uint16_t)(addr & 0xFFFFu));
        } else if (f->kind == X86_FIX_ABS16) {
            xb_patch16(&c.code, f->off, (uint16_t)(addr & 0xFFFFu));
        } else {
            xb_patch_rel16(&c.code, f->off, addr - (uint32_t)X86_COM_BASE);
        }
    }
    // 起動の main 呼び出しは fixup に入れていないので、名前で解決
    uint32_t main_addr = 0;
    for (sgcc_obj_t *g = unit->globals; g; g = g->next)
        if (g->is_func && g->is_defined && strcmp(g->name, entry_sym) == 0)
            main_addr = g->sym_addr;
    if (main_addr == 0) {
        sgcc_error(diag, NULL, 0, "x86: main() is not defined");
        return false;
    }
    xb_patch_rel16(&c.code, c.startup_main_call_off, main_addr - (uint32_t)X86_COM_BASE);

    // ファイル: コード + データ（.COM は先頭が 0x100）
    uint32_t image_size = c.data_file_off + c.data_len;
    if ((image_size + c.bss_size) >= X86_COM_LIMIT) {
        sgcc_error(diag, NULL, 0, "x86: .COM image is too large (%lu bytes)", (unsigned long)image_size);
        return false;
    }
    FILE *fp = fopen(out_path, "wb");
    if (!fp) {
        sgcc_error(diag, out_path, 0, "cannot open output file for writing");
        return false;
    }
    bool ok = true;
    if (fwrite(c.code.data, 1, c.data_file_off, fp) != c.data_file_off) ok = false;
    if (ok && (c.data_len != 0) &&
        (fwrite(c.data.data, 1, c.data_len, fp) != c.data_len)) {
        ok = false;
    }
    fclose(fp);

    // 後片付け
    for (x86_fixup_t *f = c.fixups; f;) {
        x86_fixup_t *nx = f->next;
        free(f->sym);
        free(f);
        f = nx;
    }
    for (int i = 0; i < 16; i++) {
        free(c.break_jumps[i]);
        free(c.cont_jumps[i]);
    }
    free(c.ret_jumps);
    free(gl);
    free(c.code.data);
    free(c.code.j);
    free(c.ol);
    free(c.op);
    free(c.data.data);
    free(c.fpdata.data);
    return ok;
}

static bool x86_emit_file(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                          const char *out_path, sgcc_diag_t *diag) {
    return x86_emit_impl(unit, opts, out_path, NULL, NULL, diag);
}
static bool x86_build_object(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                             uint8_t **out, uint32_t *out_len, sgcc_diag_t *diag) {
    return x86_emit_impl(unit, opts, NULL, out, out_len, diag);
}

static const char *const k_x86_predefs[] = {
    "__SGCC_X86__=1",
    "__X86__=1",
    "__DOS__=1",
    "__i86__=1",
    "__SMALL__=1",
    "__SIZEOF_INT__=2",
    "__SIZEOF_LONG__=4",
    "__SIZEOF_POINTER__=2",
    NULL
};

const sgcc_target_t g_sgcc_target_x86 = {
    .name = "x86",
    .desc = "Intel 8086/80186/80286 (16-bit DOS .COM; --cpu=8086|186|286 --fpu=none|8087|287)",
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
    .predef_macros = k_x86_predefs,
    .emit_file = x86_emit_file,
    .emit_asm = NULL,
    .build_object = x86_build_object,
};
