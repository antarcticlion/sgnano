// m6502asm.c — sgas の 6502 / 65C02 バックエンド（CP/M-65 再配置可能 .COM）
// 2026-12-15 (MIT License)
//
//   sgas --target=6502 [--cpu=6502|65c02] input.s -o out.com
//
// CP/M-65 の再配置可能 .COM（7 バイトの頭 + コード + ZP/TEXT の再配置表）を
// 直接出力する。--raw はフラットな生バイナリ（起点 0、.org で変更可）。
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m6502asm.h"
#include "sgas_obj.h"
#include "sgas_pp.h"

#define M6502_NAME_MAX 128
#define CPM_LOAD_BASE 0x0200u
#define CPM_ENTRY_OFF 7u
#define CPM_PBLOCK_SIZE 165u
#define CPM_MAX_IMAGE 0xFD00u
#define CPM_MAX_PAGES 253u

// ---- バイトバッファ ----
typedef struct {
    uint8_t *data;
    uint32_t len, cap;
} buf_t;

static void buf_reserve(buf_t *b, uint32_t add) {
    if (b->len + add <= b->cap) return;
    uint32_t nc = b->cap ? b->cap * 2u : 4096u;
    while (nc < b->len + add) {
        if (nc > 0x40000000u) break;
        nc *= 2u;
    }
    if (nc < b->len + add) nc = b->len + add;
    uint8_t *nd = (uint8_t *)realloc(b->data, nc);
    if (!nd) return;
    b->data = nd;
    b->cap = nc;
}
static void buf8(buf_t *b, uint8_t v) {
    if (b->len >= b->cap) {
        buf_reserve(b, 1);
        if (b->len >= b->cap) return;
    }
    b->data[b->len++] = v;
}
static void buf_copy(buf_t *b, const uint8_t *p, uint32_t n) {
    if (n == 0) return;
    buf_reserve(b, n);
    if (b->len + n > b->cap) return;
    memcpy(b->data + b->len, p, n);
    b->len += n;
}
static void buf_zeros(buf_t *b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) buf8(b, 0);
}
static void buf_fill(buf_t *b, uint32_t n, uint8_t v) {
    for (uint32_t i = 0; i < n; i++) buf8(b, v);
}

// ---- 6502 命令表 ----
enum {
    MODE_IMP = 0,
    MODE_ACC,
    MODE_IMM,
    MODE_ZP,
    MODE_ZPX,
    MODE_ZPY,
    MODE_ABS,
    MODE_ABSX,
    MODE_ABSY,
    MODE_IND,
    MODE_INDX,
    MODE_INDY,
    MODE_ZPIND,
    MODE_ABSINDX,
    MODE_REL,
    MODE_COUNT
};

enum { CPU_ANY = 0, CPU_65C02 = 1 };

typedef struct {
    const char *mnem;
    uint8_t mode;
    uint8_t opcode;
    uint8_t cpu;
} op_entry_t;

// 公式 NMOS 6502 命令 151 種 + 65C02 の追加分（comrun の cpu6502.c が実行できる範囲）。
// 65C02 の WAI/STP は comrun がまだ実行しないのでここには入れない。
static const op_entry_t k_ops[] = {
    // ADC
    {"ADC", MODE_INDX, 0x61, CPU_ANY}, {"ADC", MODE_ZP, 0x65, CPU_ANY},
    {"ADC", MODE_IMM, 0x69, CPU_ANY}, {"ADC", MODE_ABS, 0x6D, CPU_ANY},
    {"ADC", MODE_INDY, 0x71, CPU_ANY}, {"ADC", MODE_ZPX, 0x75, CPU_ANY},
    {"ADC", MODE_ABSY, 0x79, CPU_ANY}, {"ADC", MODE_ABSX, 0x7D, CPU_ANY},
    {"ADC", MODE_ZPIND, 0x72, CPU_65C02},
    // AND
    {"AND", MODE_INDX, 0x21, CPU_ANY}, {"AND", MODE_ZP, 0x25, CPU_ANY},
    {"AND", MODE_IMM, 0x29, CPU_ANY}, {"AND", MODE_ABS, 0x2D, CPU_ANY},
    {"AND", MODE_INDY, 0x31, CPU_ANY}, {"AND", MODE_ZPX, 0x35, CPU_ANY},
    {"AND", MODE_ABSY, 0x39, CPU_ANY}, {"AND", MODE_ABSX, 0x3D, CPU_ANY},
    {"AND", MODE_ZPIND, 0x32, CPU_65C02},
    // ASL
    {"ASL", MODE_ACC, 0x0A, CPU_ANY}, {"ASL", MODE_ZP, 0x06, CPU_ANY},
    {"ASL", MODE_ZPX, 0x16, CPU_ANY}, {"ASL", MODE_ABS, 0x0E, CPU_ANY},
    {"ASL", MODE_ABSX, 0x1E, CPU_ANY},
    // Bcc
    {"BCC", MODE_REL, 0x90, CPU_ANY}, {"BCS", MODE_REL, 0xB0, CPU_ANY},
    {"BEQ", MODE_REL, 0xF0, CPU_ANY}, {"BMI", MODE_REL, 0x30, CPU_ANY},
    {"BNE", MODE_REL, 0xD0, CPU_ANY}, {"BPL", MODE_REL, 0x10, CPU_ANY},
    {"BVC", MODE_REL, 0x50, CPU_ANY}, {"BVS", MODE_REL, 0x70, CPU_ANY},
    {"BRA", MODE_REL, 0x80, CPU_65C02},
    // BIT
    {"BIT", MODE_ZP, 0x24, CPU_ANY}, {"BIT", MODE_ABS, 0x2C, CPU_ANY},
    {"BIT", MODE_IMM, 0x89, CPU_65C02}, {"BIT", MODE_ZPX, 0x34, CPU_65C02},
    {"BIT", MODE_ABSX, 0x3C, CPU_65C02},
    // BRK, flags
    {"BRK", MODE_IMP, 0x00, CPU_ANY},
    {"CLC", MODE_IMP, 0x18, CPU_ANY}, {"CLD", MODE_IMP, 0xD8, CPU_ANY},
    {"CLI", MODE_IMP, 0x58, CPU_ANY}, {"CLV", MODE_IMP, 0xB8, CPU_ANY},
    {"SEC", MODE_IMP, 0x38, CPU_ANY}, {"SED", MODE_IMP, 0xF8, CPU_ANY},
    {"SEI", MODE_IMP, 0x78, CPU_ANY},
    // CMP
    {"CMP", MODE_INDX, 0xC1, CPU_ANY}, {"CMP", MODE_ZP, 0xC5, CPU_ANY},
    {"CMP", MODE_IMM, 0xC9, CPU_ANY}, {"CMP", MODE_ABS, 0xCD, CPU_ANY},
    {"CMP", MODE_INDY, 0xD1, CPU_ANY}, {"CMP", MODE_ZPX, 0xD5, CPU_ANY},
    {"CMP", MODE_ABSY, 0xD9, CPU_ANY}, {"CMP", MODE_ABSX, 0xDD, CPU_ANY},
    {"CMP", MODE_ZPIND, 0xD2, CPU_65C02},
    // CPX, CPY
    {"CPX", MODE_IMM, 0xE0, CPU_ANY}, {"CPX", MODE_ZP, 0xE4, CPU_ANY},
    {"CPX", MODE_ABS, 0xEC, CPU_ANY},
    {"CPY", MODE_IMM, 0xC0, CPU_ANY}, {"CPY", MODE_ZP, 0xC4, CPU_ANY},
    {"CPY", MODE_ABS, 0xCC, CPU_ANY},
    // DEC, DEX, DEY
    {"DEC", MODE_ZP, 0xC6, CPU_ANY}, {"DEC", MODE_ZPX, 0xD6, CPU_ANY},
    {"DEC", MODE_ABS, 0xCE, CPU_ANY}, {"DEC", MODE_ABSX, 0xDE, CPU_ANY},
    {"DEC", MODE_ACC, 0x3A, CPU_65C02},
    {"DEX", MODE_IMP, 0xCA, CPU_ANY}, {"DEY", MODE_IMP, 0x88, CPU_ANY},
    // EOR
    {"EOR", MODE_INDX, 0x41, CPU_ANY}, {"EOR", MODE_ZP, 0x45, CPU_ANY},
    {"EOR", MODE_IMM, 0x49, CPU_ANY}, {"EOR", MODE_ABS, 0x4D, CPU_ANY},
    {"EOR", MODE_INDY, 0x51, CPU_ANY}, {"EOR", MODE_ZPX, 0x55, CPU_ANY},
    {"EOR", MODE_ABSY, 0x59, CPU_ANY}, {"EOR", MODE_ABSX, 0x5D, CPU_ANY},
    {"EOR", MODE_ZPIND, 0x52, CPU_65C02},
    // INC, INX, INY
    {"INC", MODE_ZP, 0xE6, CPU_ANY}, {"INC", MODE_ZPX, 0xF6, CPU_ANY},
    {"INC", MODE_ABS, 0xEE, CPU_ANY}, {"INC", MODE_ABSX, 0xFE, CPU_ANY},
    {"INC", MODE_ACC, 0x1A, CPU_65C02},
    {"INX", MODE_IMP, 0xE8, CPU_ANY}, {"INY", MODE_IMP, 0xC8, CPU_ANY},
    // JMP, JSR
    {"JMP", MODE_ABS, 0x4C, CPU_ANY}, {"JMP", MODE_IND, 0x6C, CPU_ANY},
    {"JMP", MODE_ABSINDX, 0x7C, CPU_65C02},
    {"JSR", MODE_ABS, 0x20, CPU_ANY},
    // LDA
    {"LDA", MODE_INDX, 0xA1, CPU_ANY}, {"LDA", MODE_ZP, 0xA5, CPU_ANY},
    {"LDA", MODE_IMM, 0xA9, CPU_ANY}, {"LDA", MODE_ABS, 0xAD, CPU_ANY},
    {"LDA", MODE_INDY, 0xB1, CPU_ANY}, {"LDA", MODE_ZPX, 0xB5, CPU_ANY},
    {"LDA", MODE_ABSY, 0xB9, CPU_ANY}, {"LDA", MODE_ABSX, 0xBD, CPU_ANY},
    {"LDA", MODE_ZPIND, 0xB2, CPU_65C02},
    // LDX, LDY
    {"LDX", MODE_IMM, 0xA2, CPU_ANY}, {"LDX", MODE_ZP, 0xA6, CPU_ANY},
    {"LDX", MODE_ZPY, 0xB6, CPU_ANY}, {"LDX", MODE_ABS, 0xAE, CPU_ANY},
    {"LDX", MODE_ABSY, 0xBE, CPU_ANY},
    {"LDY", MODE_IMM, 0xA0, CPU_ANY}, {"LDY", MODE_ZP, 0xA4, CPU_ANY},
    {"LDY", MODE_ZPX, 0xB4, CPU_ANY}, {"LDY", MODE_ABS, 0xAC, CPU_ANY},
    {"LDY", MODE_ABSX, 0xBC, CPU_ANY},
    // LSR
    {"LSR", MODE_ACC, 0x4A, CPU_ANY}, {"LSR", MODE_ZP, 0x46, CPU_ANY},
    {"LSR", MODE_ZPX, 0x56, CPU_ANY}, {"LSR", MODE_ABS, 0x4E, CPU_ANY},
    {"LSR", MODE_ABSX, 0x5E, CPU_ANY},
    // NOP
    {"NOP", MODE_IMP, 0xEA, CPU_ANY},
    // ORA
    {"ORA", MODE_INDX, 0x01, CPU_ANY}, {"ORA", MODE_ZP, 0x05, CPU_ANY},
    {"ORA", MODE_IMM, 0x09, CPU_ANY}, {"ORA", MODE_ABS, 0x0D, CPU_ANY},
    {"ORA", MODE_INDY, 0x11, CPU_ANY}, {"ORA", MODE_ZPX, 0x15, CPU_ANY},
    {"ORA", MODE_ABSY, 0x19, CPU_ANY}, {"ORA", MODE_ABSX, 0x1D, CPU_ANY},
    {"ORA", MODE_ZPIND, 0x12, CPU_65C02},
    // Stack, PHX/PLX/PHY/PLY
    {"PHA", MODE_IMP, 0x48, CPU_ANY}, {"PHP", MODE_IMP, 0x08, CPU_ANY},
    {"PLA", MODE_IMP, 0x68, CPU_ANY}, {"PLP", MODE_IMP, 0x28, CPU_ANY},
    {"PHX", MODE_IMP, 0xDA, CPU_65C02}, {"PLX", MODE_IMP, 0xFA, CPU_65C02},
    {"PHY", MODE_IMP, 0x5A, CPU_65C02}, {"PLY", MODE_IMP, 0x7A, CPU_65C02},
    // ROL, ROR, RTI, RTS
    {"ROL", MODE_ACC, 0x2A, CPU_ANY}, {"ROL", MODE_ZP, 0x26, CPU_ANY},
    {"ROL", MODE_ZPX, 0x36, CPU_ANY}, {"ROL", MODE_ABS, 0x2E, CPU_ANY},
    {"ROL", MODE_ABSX, 0x3E, CPU_ANY},
    {"ROR", MODE_ACC, 0x6A, CPU_ANY}, {"ROR", MODE_ZP, 0x66, CPU_ANY},
    {"ROR", MODE_ZPX, 0x76, CPU_ANY}, {"ROR", MODE_ABS, 0x6E, CPU_ANY},
    {"ROR", MODE_ABSX, 0x7E, CPU_ANY},
    {"RTI", MODE_IMP, 0x40, CPU_ANY}, {"RTS", MODE_IMP, 0x60, CPU_ANY},
    // SBC
    {"SBC", MODE_INDX, 0xE1, CPU_ANY}, {"SBC", MODE_ZP, 0xE5, CPU_ANY},
    {"SBC", MODE_IMM, 0xE9, CPU_ANY}, {"SBC", MODE_ABS, 0xED, CPU_ANY},
    {"SBC", MODE_INDY, 0xF1, CPU_ANY}, {"SBC", MODE_ZPX, 0xF5, CPU_ANY},
    {"SBC", MODE_ABSY, 0xF9, CPU_ANY}, {"SBC", MODE_ABSX, 0xFD, CPU_ANY},
    {"SBC", MODE_ZPIND, 0xF2, CPU_65C02},
    // STA
    {"STA", MODE_INDX, 0x81, CPU_ANY}, {"STA", MODE_ZP, 0x85, CPU_ANY},
    {"STA", MODE_ABS, 0x8D, CPU_ANY}, {"STA", MODE_INDY, 0x91, CPU_ANY},
    {"STA", MODE_ZPX, 0x95, CPU_ANY}, {"STA", MODE_ABSY, 0x99, CPU_ANY},
    {"STA", MODE_ABSX, 0x9D, CPU_ANY}, {"STA", MODE_ZPIND, 0x92, CPU_65C02},
    // STX, STY, STZ
    {"STX", MODE_ZP, 0x86, CPU_ANY}, {"STX", MODE_ZPY, 0x96, CPU_ANY},
    {"STX", MODE_ABS, 0x8E, CPU_ANY},
    {"STY", MODE_ZP, 0x84, CPU_ANY}, {"STY", MODE_ZPX, 0x94, CPU_ANY},
    {"STY", MODE_ABS, 0x8C, CPU_ANY},
    {"STZ", MODE_ZP, 0x64, CPU_65C02}, {"STZ", MODE_ZPX, 0x74, CPU_65C02},
    {"STZ", MODE_ABS, 0x9C, CPU_65C02}, {"STZ", MODE_ABSX, 0x9E, CPU_65C02},
    // Transfers
    {"TAX", MODE_IMP, 0xAA, CPU_ANY}, {"TAY", MODE_IMP, 0xA8, CPU_ANY},
    {"TSX", MODE_IMP, 0xBA, CPU_ANY}, {"TXA", MODE_IMP, 0x8A, CPU_ANY},
    {"TXS", MODE_IMP, 0x9A, CPU_ANY}, {"TYA", MODE_IMP, 0x98, CPU_ANY},
    // TSB, TRB
    {"TSB", MODE_ZP, 0x04, CPU_65C02}, {"TSB", MODE_ABS, 0x0C, CPU_65C02},
    {"TRB", MODE_ZP, 0x14, CPU_65C02}, {"TRB", MODE_ABS, 0x1C, CPU_65C02},
};

// ---- シンボル・式・項目 ----
typedef enum { SYM_UNDEF = 0, SYM_ZP, SYM_BSS, SYM_TEXT, SYM_EQU, SYM_EXT } sym_kind_t;
typedef enum { EK_CONST = 0, EK_ZP, EK_BSS, EK_TEXT, EK_EXT } ekind_t;

typedef struct {
    char *name;
    sym_kind_t kind;
    bool defined;
    bool alias;
    int alias_sym;
    int64_t value;
    int line;
} sym_t;

enum { PP_NONE = 0, PP_LO = 1, PP_HI = 2 };

typedef struct {
    int sym; // -1 = 定数、-2 = 現在地 (*)、>=0 = シンボル
    int64_t addend;
    uint8_t pp;
} expr_t;

typedef enum {
    IT_BYTES = 0,
    IT_SPACE,
    IT_ALIGN,
    IT_ORG,
    IT_LABEL,
    IT_DATA,
    IT_INSN
} item_kind_t;

typedef enum {
    FORM_NONE = 0,
    FORM_ACC,
    FORM_IMM,
    FORM_EXPR,
    FORM_X,
    FORM_Y,
    FORM_PAREN,
    FORM_PAREN_X,
    FORM_PAREN_Y
} op_form_t;

typedef struct {
    char mnem[16];
    op_form_t form;
    uint8_t mode;
    uint8_t opcode;
    bool allow_long;
    bool long_form;
    expr_t expr;
} insn_item_t;

typedef struct {
    item_kind_t kind;
    int line;
    uint32_t addr;
    uint32_t size;
    union {
        struct {
            uint8_t *data;
            uint32_t len;
        } bytes;
        struct {
            uint32_t count;
            uint8_t fill;
        } space;
        struct {
            uint32_t align;
        } align;
        struct {
            uint32_t target;
        } org;
        struct {
            int sym;
        } label;
        struct {
            expr_t expr;
            uint8_t width;
        } data;
        insn_item_t insn;
    } u;
} item_t;

typedef struct {
    const char *filename;
    m6502asm_error_fn errfn;
    bool has_error;
    int cpu;
    bool raw;

    sym_t *syms;
    int n_syms, cap_syms;
    item_t *items;
    int n_items, cap_items;

    uint32_t zp_usage;
    uint32_t bss_usage;
    bool default_expand_long;
    bool seen_content;
    bool seen_org;
    uint32_t base_origin; // 出力の先頭のアドレス（CP/M-65 は 7、raw は .org で変わる）
    uint32_t bss_base;    // BSS の先頭（最終配置後に決まる）

    uint32_t *zp_sites;
    int n_zp, cap_zp;
    uint32_t *mem_sites;
    int n_mem, cap_mem;

    sgas_obj_t *obj; // -c のとき
    int ext_sym;     // 直前に解いた EK_EXT の記号
    uint32_t align;
} ctx_t;

static void m6502_err(ctx_t *c, int line, const char *fmt, ...) {
    if (c->has_error) return;
    c->has_error = true;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    char full[640];
    if (c->filename && line > 0) {
        snprintf(full, sizeof full, "sgas: %s:%d: error: %s\n", c->filename, line, msg);
    } else if (c->filename) {
        snprintf(full, sizeof full, "sgas: %s: error: %s\n", c->filename, msg);
    } else {
        snprintf(full, sizeof full, "sgas: error: %s\n", msg);
    }
    if (c->errfn) c->errfn(full);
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
static bool ci_eq(const char *a, const char *b) {
    return ci_cmp(a, b) == 0;
}
static const char *skip_ws(const char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    return s;
}
static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}
static bool is_ident_start(int ch) {
    return isalpha(ch) || ch == '_';
}
static bool is_ident_char(int ch) {
    return isalnum(ch) || ch == '_';
}
static bool str_is_ident(const char *s) {
    if (!*s || !is_ident_start((unsigned char)*s)) return false;
    for (const char *p = s + 1; *p; p++) {
        if (!is_ident_char((unsigned char)*p)) return false;
    }
    return true;
}

// ---- 命令表の検索 ----
static bool mnem_exists(const char *mnem) {
    for (size_t i = 0; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) {
        if (ci_eq(k_ops[i].mnem, mnem)) return true;
    }
    return false;
}

static bool mode_exists_any(const char *mnem, uint8_t mode) {
    for (size_t i = 0; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) {
        if (k_ops[i].mode == mode && ci_eq(k_ops[i].mnem, mnem)) return true;
    }
    return false;
}

// モードの命令を探す。CPU に合わないときは needs65 を立てる。
static bool find_opcode(const char *mnem, uint8_t mode, int cpu, uint8_t *op,
                        bool *needs65) {
    bool found_any = false;
    bool found_cmos = false;
    uint8_t cmos_op = 0;
    *needs65 = false;
    for (size_t i = 0; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) {
        const op_entry_t *e = &k_ops[i];
        if (e->mode != mode || !ci_eq(e->mnem, mnem)) continue;
        found_any = true;
        if (e->cpu == CPU_ANY) {
            *op = e->opcode;
            return true;
        }
        found_cmos = true;
        cmos_op = e->opcode;
    }
    if (!found_any) return false;
    if (found_cmos && cpu >= M6502_CPU_65C02) {
        *op = cmos_op;
        return true;
    }
    if (found_cmos) *needs65 = true;
    return false;
}

// ---- シンボル表 ----
static int sym_find(const ctx_t *c, const char *name) {
    for (int i = 0; i < c->n_syms; i++) {
        if (strcmp(c->syms[i].name, name) == 0) return i;
    }
    return -1;
}

static int sym_get_or_add(ctx_t *c, const char *name, int line, bool is_ref) {
    int id = sym_find(c, name);
    if (id >= 0) {
        if (is_ref && c->syms[id].line == 0) c->syms[id].line = line;
        return id;
    }
    if (c->n_syms >= c->cap_syms) {
        int nc = c->cap_syms ? c->cap_syms * 2 : 128;
        sym_t *ns = (sym_t *)realloc(c->syms, (size_t)nc * sizeof(sym_t));
        if (!ns) {
            m6502_err(c, line, "out of memory");
            return -1;
        }
        c->syms = ns;
        c->cap_syms = nc;
    }
    char *nm = xstrdup(name);
    if (!nm) {
        m6502_err(c, line, "out of memory");
        return -1;
    }
    int nid = c->n_syms++;
    memset(&c->syms[nid], 0, sizeof(sym_t));
    c->syms[nid].name = nm;
    c->syms[nid].kind = SYM_UNDEF;
    c->syms[nid].line = is_ref ? line : 0;
    return nid;
}

static bool sym_resolve_base(ctx_t *c, int sid, int line, ekind_t *kind,
                             int64_t *val) {
    int cur = sid;
    int64_t acc = 0;
    for (int depth = 0; depth < 64; depth++) {
        if (cur < 0 || cur >= c->n_syms) {
            m6502_err(c, line, "invalid symbol reference");
            return false;
        }
        sym_t *s = &c->syms[cur];
        if (!s->defined) {
            m6502_err(c, line ? line : s->line, "undefined symbol '%s'", s->name);
            return false;
        }
        if (s->kind == SYM_EQU && s->alias) {
            acc += s->value;
            if (s->alias_sym < 0 || s->alias_sym >= c->n_syms) {
                m6502_err(c, line, "invalid symbol alias '%s'", s->name);
                return false;
            }
            cur = s->alias_sym;
            continue;
        }
        if (s->kind == SYM_EQU) {
            *kind = EK_CONST;
            *val = acc + s->value;
            return true;
        }
        if (s->kind == SYM_ZP) {
            *kind = EK_ZP;
            *val = acc + s->value;
            return true;
        }
        if (s->kind == SYM_BSS) {
            *kind = EK_BSS;
            *val = acc + s->value;
            return true;
        }
        if (s->kind == SYM_EXT) { // -c: よそで定義される名前
            *kind = EK_EXT;
            *val = acc;
            c->ext_sym = cur;
            return true;
        }
        if (s->kind == SYM_TEXT) {
            *kind = EK_TEXT;
            *val = acc + s->value;
            return true;
        }
        m6502_err(c, line, "symbol '%s' is not defined", s->name);
        return false;
    }
    m6502_err(c, line, "symbol alias chain is too deep");
    return false;
}

static uint32_t expr_apply_pp(uint8_t pp, int64_t v) {
    uint32_t u = (uint32_t)v;
    if (pp == PP_LO) return u & 0xFFu;
    if (pp == PP_HI) return (u >> 8) & 0xFFu;
    return u & 0xFFFFu;
}

// pc は * の値（項目の先頭番地）。BSS は bss_base を足した番地を返す。
static bool expr_resolve(ctx_t *c, const expr_t *e, uint32_t pc, int line,
                         ekind_t *kind, int64_t *val) {
    if (e->sym == -1) {
        *kind = EK_CONST;
        *val = e->addend;
        return true;
    }
    if (e->sym == -2) {
        *kind = EK_TEXT;
        *val = (int64_t)pc + e->addend;
        return true;
    }
    ekind_t k = EK_CONST;
    int64_t v = 0;
    if (!sym_resolve_base(c, e->sym, line, &k, &v)) return false;
    v += e->addend;
    if (k == EK_BSS) v += (int64_t)c->bss_base;
    *kind = k;
    *val = v;
    return true;
}

// ---- 式の解析 ----
typedef struct {
    ctx_t *c;
    const char *p;
    int line;
} ep_t;

static expr_t ep_expr_or(ep_t *ep);
static expr_t ep_unary(ep_t *ep);
static expr_t ep_mul(ep_t *ep);

static void ep_skip(ep_t *ep) {
    ep->p = skip_ws(ep->p);
}
static expr_t expr_const(int64_t v) {
    expr_t e;
    e.sym = -1;
    e.addend = v;
    e.pp = PP_NONE;
    return e;
}
static int ep_escape(ep_t *ep) {
    if (*ep->p != '\\') return (unsigned char)*ep->p++;
    ep->p++;
    char ch = *ep->p++;
    switch (ch) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case '0': return '\0';
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case 'x': {
        int v = 0, nd = 0;
        while (nd < 2 && isxdigit((unsigned char)*ep->p)) {
            char h = *ep->p++;
            int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
            v = v * 16 + d;
            nd++;
        }
        return nd ? v : 'x';
    }
    default: return (unsigned char)ch;
    }
}

static expr_t ep_primary(ep_t *ep) {
    ctx_t *c = ep->c;
    ep_skip(ep);
    if (c->has_error) return expr_const(0);
    const char *p = ep->p;

    if (*p == '(') {
        ep->p++;
        expr_t v = ep_expr_or(ep);
        ep_skip(ep);
        if (*ep->p == ')') ep->p++;
        else {
            m6502_err(c, ep->line, "expected ')' in expression");
            return expr_const(0);
        }
        return v;
    }

    if (*p == '\'') {
        ep->p++;
        int ch = ep_escape(ep);
        if (*ep->p == '\'') {
            ep->p++;
            return expr_const(ch);
        }
        m6502_err(c, ep->line, "invalid character literal");
        return expr_const(0);
    }

    if (*p == '*') {
        ep->p++;
        expr_t e;
        e.sym = -2;
        e.addend = 0;
        e.pp = PP_NONE;
        return e;
    }

    if (*p == '$') {
        p++;
        if (!isxdigit((unsigned char)*p)) {
            m6502_err(c, ep->line, "invalid hexadecimal number");
            return expr_const(0);
        }
        uint64_t v = 0;
        while (isxdigit((unsigned char)*p)) {
            char h = *p++;
            int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
            v = v * 16u + (uint64_t)d;
        }
        if (is_ident_char((unsigned char)*p)) {
            m6502_err(c, ep->line, "invalid hexadecimal number");
            return expr_const(0);
        }
        ep->p = p;
        return expr_const((int64_t)v);
    }

    if (*p == '%' && (p[1] == '0' || p[1] == '1')) {
        p++;
        uint64_t v = 0;
        while (*p == '0' || *p == '1') {
            v = v * 2u + (uint64_t)(*p - '0');
            p++;
        }
        if (is_ident_char((unsigned char)*p)) {
            m6502_err(c, ep->line, "invalid binary number");
            return expr_const(0);
        }
        ep->p = p;
        return expr_const((int64_t)v);
    }

    if (isdigit((unsigned char)*p)) {
        uint64_t v = 0;
        bool ok = true;
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
            if (!isxdigit((unsigned char)*p)) ok = false;
            while (isxdigit((unsigned char)*p)) {
                char h = *p++;
                int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
                v = v * 16u + (uint64_t)d;
            }
        } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
            p += 2;
            if (*p != '0' && *p != '1') ok = false;
            while (*p == '0' || *p == '1') {
                v = v * 2u + (uint64_t)(*p - '0');
                p++;
            }
        } else if (p[0] == '0' && (p[1] == 'o' || p[1] == 'O')) {
            p += 2;
            if (*p < '0' || *p > '7') ok = false;
            while (*p >= '0' && *p <= '7') {
                v = v * 8u + (uint64_t)(*p - '0');
                p++;
            }
        } else {
            while (isdigit((unsigned char)*p)) {
                v = v * 10u + (uint64_t)(*p - '0');
                p++;
            }
        }
        if (is_ident_char((unsigned char)*p)) ok = false;
        if (!ok) {
            m6502_err(c, ep->line, "invalid number");
            return expr_const(0);
        }
        ep->p = p;
        return expr_const((int64_t)v);
    }

    if (is_ident_start((unsigned char)*p)) {
        const char *start = p;
        p++;
        while (is_ident_char((unsigned char)*p)) p++;
        size_t len = (size_t)(p - start);
        if (len >= M6502_NAME_MAX) {
            m6502_err(c, ep->line, "symbol name is too long");
            return expr_const(0);
        }
        char tok[M6502_NAME_MAX];
        memcpy(tok, start, len);
        tok[len] = '\0';
        ep->p = p;
        int id = sym_get_or_add(c, tok, ep->line, true);
        if (id < 0) return expr_const(0);
        expr_t e;
        e.sym = id;
        e.addend = 0;
        e.pp = PP_NONE;
        return e;
    }

    if (*p) {
        m6502_err(c, ep->line, "unexpected character '%c' in expression", *p);
        ep->p++;
    } else {
        m6502_err(c, ep->line, "missing expression");
    }
    return expr_const(0);
}

static bool expr_is_const(const expr_t *e) {
    return e->sym == -1;
}

static expr_t ep_bin_const(ep_t *ep, expr_t a, expr_t b, char op) {
    ctx_t *c = ep->c;
    if (!expr_is_const(&a) || !expr_is_const(&b)) {
        m6502_err(c, ep->line, "operator '%c' needs constant operands", op);
        return expr_const(0);
    }
    int64_t x = a.addend, y = b.addend;
    int64_t r = 0;
    switch (op) {
    case '*': r = x * y; break;
    case '/':
        if (y == 0) {
            m6502_err(c, ep->line, "division by zero in expression");
            return expr_const(0);
        }
        r = x / y;
        break;
    case '%':
        if (y == 0) {
            m6502_err(c, ep->line, "division by zero in expression");
            return expr_const(0);
        }
        r = x % y;
        break;
    case '|': r = x | y; break;
    case '^': r = x ^ y; break;
    case '&': r = x & y; break;
    case '<':
        if (y < 0 || y >= 64) {
            m6502_err(c, ep->line, "shift count out of range");
            return expr_const(0);
        }
        r = (int64_t)((uint64_t)x << (unsigned)y);
        break;
    case '>':
        if (y < 0 || y >= 64) {
            m6502_err(c, ep->line, "shift count out of range");
            return expr_const(0);
        }
        r = (int64_t)((uint64_t)x >> (unsigned)y);
        break;
    default: break;
    }
    return expr_const(r);
}

static expr_t ep_addsub(ep_t *ep, expr_t a, expr_t b, bool sub) {
    ctx_t *c = ep->c;
    if (a.pp != PP_NONE || b.pp != PP_NONE) {
        m6502_err(c, ep->line, "cannot combine a postprocessed expression");
        return expr_const(0);
    }
    if (expr_is_const(&a) && expr_is_const(&b)) {
        return expr_const(sub ? a.addend - b.addend : a.addend + b.addend);
    }
    if (!sub) {
        if (expr_is_const(&a) && !expr_is_const(&b)) {
            b.addend += a.addend;
            return b;
        }
        if (!expr_is_const(&a) && expr_is_const(&b)) {
            a.addend += b.addend;
            return a;
        }
    } else {
        if (!expr_is_const(&a) && expr_is_const(&b)) {
            a.addend -= b.addend;
            return a;
        }
        if (!expr_is_const(&a) && !expr_is_const(&b) &&
            a.sym == b.sym) {
            return expr_const(a.addend - b.addend);
        }
    }
    m6502_err(c, ep->line, "unsupported symbol arithmetic in expression");
    return expr_const(0);
}

static expr_t ep_add(ep_t *ep) {
    expr_t v = ep_mul(ep);
    for (;;) {
        ep_skip(ep);
        char ch = *ep->p;
        if (ch != '+' && ch != '-') break;
        ep->p++;
        expr_t r = ep_mul(ep);
        v = ep_addsub(ep, v, r, ch == '-');
        if (ep->c->has_error) break;
    }
    return v;
}

static expr_t ep_mul(ep_t *ep) {
    expr_t v = ep_unary(ep);
    for (;;) {
        ep_skip(ep);
        char ch = *ep->p;
        if (ch != '*' && ch != '/' && ch != '%') break;
        if (ch == '*' && ep->p[1] == '*') break;
        ep->p++;
        expr_t r = ep_unary(ep);
        v = ep_bin_const(ep, v, r, ch);
        if (ep->c->has_error) break;
    }
    return v;
}

static expr_t ep_shift(ep_t *ep) {
    expr_t v = ep_add(ep);
    for (;;) {
        ep_skip(ep);
        int op = 0;
        if (ep->p[0] == '<' && ep->p[1] == '<') op = '<';
        else if (ep->p[0] == '>' && ep->p[1] == '>') op = '>';
        else break;
        ep->p += 2;
        expr_t r = ep_add(ep);
        v = ep_bin_const(ep, v, r, (char)op);
        if (ep->c->has_error) break;
    }
    return v;
}

static expr_t ep_and(ep_t *ep) {
    expr_t v = ep_shift(ep);
    for (;;) {
        ep_skip(ep);
        if (ep->p[0] != '&' || ep->p[1] == '&') break;
        ep->p++;
        expr_t r = ep_shift(ep);
        v = ep_bin_const(ep, v, r, '&');
        if (ep->c->has_error) break;
    }
    return v;
}

static expr_t ep_xor(ep_t *ep) {
    expr_t v = ep_and(ep);
    for (;;) {
        ep_skip(ep);
        if (ep->p[0] != '^') break;
        ep->p++;
        expr_t r = ep_and(ep);
        v = ep_bin_const(ep, v, r, '^');
        if (ep->c->has_error) break;
    }
    return v;
}

static expr_t ep_expr_or(ep_t *ep) {
    expr_t v = ep_xor(ep);
    for (;;) {
        ep_skip(ep);
        if (ep->p[0] != '|' || ep->p[1] == '|') break;
        ep->p++;
        expr_t r = ep_xor(ep);
        v = ep_bin_const(ep, v, r, '|');
        if (ep->c->has_error) break;
    }
    return v;
}

static expr_t ep_unary(ep_t *ep) {
    ctx_t *c = ep->c;
    ep_skip(ep);
    char ch = *ep->p;
    if (ch == '+') {
        ep->p++;
        return ep_unary(ep);
    }
    if (ch == '-') {
        ep->p++;
        expr_t v = ep_unary(ep);
        if (!expr_is_const(&v) || v.pp != PP_NONE) {
            m6502_err(c, ep->line, "unary '-' needs a constant");
            return expr_const(0);
        }
        v.addend = -v.addend;
        return v;
    }
    if (ch == '~') {
        ep->p++;
        expr_t v = ep_unary(ep);
        if (!expr_is_const(&v) || v.pp != PP_NONE) {
            m6502_err(c, ep->line, "unary '~' needs a constant");
            return expr_const(0);
        }
        // CP/M-65 のアセンブラと同じく下位 8 ビットの反転（~$1234 = $12CB）
        v.addend = (v.addend ^ 0xFF) & 0xFFFF;
        return v;
    }
    return ep_primary(ep);
}

// 式全体。先頭の < / > は式全体の下位・上位バイト指定。
static expr_t parse_expr(ctx_t *c, const char *s, int line) {
    ep_t ep;
    ep.c = c;
    ep.p = skip_ws(s);
    ep.line = line;
    uint8_t pp = PP_NONE;
    if ((*ep.p == '<' || *ep.p == '>') && ep.p[1] != ep.p[0]) {
        pp = (*ep.p == '<') ? PP_LO : PP_HI;
        ep.p++;
    }
    expr_t v = ep_expr_or(&ep);
    ep_skip(&ep);
    if (!c->has_error && *ep.p != '\0') {
        m6502_err(c, line, "unexpected text '%s' in expression", ep.p);
    }
    if (!c->has_error) {
        if (pp != PP_NONE) {
            if (v.pp != PP_NONE) {
                m6502_err(c, line, "nested < or > is not allowed");
            } else {
                v.pp = pp;
            }
        }
    }
    return v;
}

static bool eval_const_expr(ctx_t *c, const char *s, int line, int64_t *out) {
    expr_t e = parse_expr(c, s, line);
    if (c->has_error) return false;
    ekind_t kind = EK_CONST;
    int64_t v = 0;
    if (!expr_resolve(c, &e, 0, line, &kind, &v)) return false;
    if (kind != EK_CONST) {
        m6502_err(c, line, "constant expression required");
        return false;
    }
    if (e.pp == PP_LO) v = (int64_t)((uint32_t)v & 0xFFu);
    else if (e.pp == PP_HI) v = (int64_t)(((uint32_t)v >> 8) & 0xFFu);
    *out = v;
    return true;
}

// 式がゼロページ番地として使えるか（定数 < 256 または .zp シンボル）。
static bool expr_is_zp_candidate(ctx_t *c, const expr_t *e, int line,
                                 bool *is_zp, bool *is_const, int64_t *cval) {
    ekind_t kind = EK_CONST;
    int64_t v = 0;
    if (!expr_resolve(c, e, 0, line, &kind, &v)) return false;
    *is_zp = false;
    *is_const = (kind == EK_CONST);
    *cval = v;
    if (kind == EK_ZP) {
        *is_zp = true;
        return true;
    }
    if (kind == EK_CONST) {
        int64_t cv = v;
        if (e->pp == PP_LO) cv = (int64_t)((uint32_t)v & 0xFFu);
        else if (e->pp == PP_HI) cv = (int64_t)(((uint32_t)v >> 8) & 0xFFu);
        *cval = cv;
        if (cv >= 0 && cv <= 255) *is_zp = true;
    }
    return true;
}

// ---- オペランドの解析 ----
static int find_matching_paren(const char *s) {
    int depth = 0;
    bool in_q = false;
    char q = 0;
    for (int i = 0; s[i]; i++) {
        char ch = s[i];
        if (in_q) {
            if (ch == '\\' && s[i + 1]) { i++; continue; }
            if (ch == q) in_q = false;
            continue;
        }
        if (ch == '"' || ch == '\'') { in_q = true; q = ch; continue; }
        if (ch == '(') depth++;
        else if (ch == ')') {
            depth--;
            if (depth == 0) return i;
        }
    }
    return -1;
}

static int find_toplevel_comma(const char *s) {
    int depth = 0;
    bool in_q = false;
    char q = 0;
    for (int i = 0; s[i]; i++) {
        char ch = s[i];
        if (in_q) {
            if (ch == '\\' && s[i + 1]) { i++; continue; }
            if (ch == q) in_q = false;
            continue;
        }
        if (ch == '"' || ch == '\'') { in_q = true; q = ch; continue; }
        if (ch == '(') depth++;
        else if (ch == ')') { if (depth > 0) depth--; }
        else if (ch == ',' && depth == 0) return i;
    }
    return -1;
}

static bool parse_operand(ctx_t *c, const char *s, int line, op_form_t *form,
                          expr_t *expr) {
    char *raw = xstrdup(s ? s : "");
    if (!raw) {
        m6502_err(c, line, "out of memory");
        return false;
    }
    char *buf = trim_ws(raw);
    *form = FORM_NONE;
    expr->sym = -1;
    expr->addend = 0;
    expr->pp = PP_NONE;
    if (!*buf) {
        free(raw);
        return true;
    }
    if (ci_eq(buf, "A")) {
        *form = FORM_ACC;
        free(raw);
        return true;
    }
    if (buf[0] == '#') {
        const char *es = skip_ws(buf + 1);
        if (!*es) {
            m6502_err(c, line, "missing immediate expression");
            free(raw);
            return false;
        }
        *expr = parse_expr(c, es, line);
        *form = FORM_IMM;
        free(raw);
        return !c->has_error;
    }

    if (buf[0] == '(') {
        int close = find_matching_paren(buf);
        if (close > 0) {
            char *after = (char *)skip_ws(buf + close + 1);
            if (*after == '\0' || *after == ',') {
                char saved = buf[close];
                buf[close] = '\0';
                const char *inside = trim_ws(buf + 1);
                char *inside_copy = xstrdup(inside);
                buf[close] = saved;
                if (!inside_copy) {
                    m6502_err(c, line, "out of memory");
                    free(raw);
                    return false;
                }
                if (*after == '\0') {
                    int comma = find_toplevel_comma(inside_copy);
                    if (comma >= 0) {
                        inside_copy[comma] = '\0';
                        const char *left = trim_ws(inside_copy);
                        const char *right = trim_ws(inside_copy + comma + 1);
                        // right にさらにカンマが無いこと
                        if (find_toplevel_comma(right) >= 0 || !ci_eq(right, "X")) {
                            m6502_err(c, line, "expected X in indirect indexed address");
                            free(inside_copy);
                            free(raw);
                            return false;
                        }
                        *expr = parse_expr(c, left, line);
                        *form = FORM_PAREN_X;
                    } else {
                        *expr = parse_expr(c, inside_copy, line);
                        *form = FORM_PAREN;
                    }
                } else {
                    const char *idx = trim_ws(after + 1);
                    if (find_toplevel_comma(inside_copy) >= 0) {
                        m6502_err(c, line, "invalid indirect address");
                        free(inside_copy);
                        free(raw);
                        return false;
                    }
                    if (!ci_eq(idx, "Y")) {
                        m6502_err(c, line, "expected Y after (address)");
                        free(inside_copy);
                        free(raw);
                        return false;
                    }
                    *expr = parse_expr(c, inside_copy, line);
                    *form = FORM_PAREN_Y;
                }
                free(inside_copy);
                free(raw);
                return !c->has_error;
            }
        }
    }

    int comma = find_toplevel_comma(buf);
    if (comma >= 0) {
        char *left = buf;
        buf[comma] = '\0';
        left = trim_ws(left);
        const char *right = trim_ws(buf + comma + 1);
        if (find_toplevel_comma(right) >= 0) {
            m6502_err(c, line, "too many commas in operand");
            free(raw);
            return false;
        }
        if (!*left) {
            m6502_err(c, line, "missing address expression");
            free(raw);
            return false;
        }
        if (ci_eq(right, "X")) *form = FORM_X;
        else if (ci_eq(right, "Y")) *form = FORM_Y;
        else {
            m6502_err(c, line, "expected X or Y after comma");
            free(raw);
            return false;
        }
        *expr = parse_expr(c, left, line);
        free(raw);
        return !c->has_error;
    }

    *expr = parse_expr(c, buf, line);
    *form = FORM_EXPR;
    free(raw);
    return !c->has_error;
}

// ---- 項目の追加 ----
static item_t *item_add(ctx_t *c, item_kind_t kind, int line) {
    if (c->n_items >= c->cap_items) {
        int nc = c->cap_items ? c->cap_items * 2 : 256;
        item_t *ni = (item_t *)realloc(c->items, (size_t)nc * sizeof(item_t));
        if (!ni) {
            m6502_err(c, line, "out of memory");
            return NULL;
        }
        c->items = ni;
        c->cap_items = nc;
    }
    item_t *it = &c->items[c->n_items++];
    memset(it, 0, sizeof(*it));
    it->kind = kind;
    it->line = line;
    return it;
}

static void add_bytes_item(ctx_t *c, const uint8_t *p, uint32_t n, int line) {
    if (c->has_error) return;
    item_t *it = item_add(c, IT_BYTES, line);
    if (!it) return;
    if (n == 0) {
        it->u.bytes.data = NULL;
        it->u.bytes.len = 0;
        return;
    }
    uint8_t *d = (uint8_t *)malloc(n);
    if (!d) {
        m6502_err(c, line, "out of memory");
        it->kind = IT_SPACE;
        it->u.space.count = 0;
        it->u.space.fill = 0;
        return;
    }
    memcpy(d, p, n);
    it->u.bytes.data = d;
    it->u.bytes.len = n;
}

static void add_data_item(ctx_t *c, expr_t e, uint8_t width, int line) {
    if (c->has_error) return;
    item_t *it = item_add(c, IT_DATA, line);
    if (!it) return;
    it->u.data.expr = e;
    it->u.data.width = width;
}

// ---- 文字列・ディレクティブ ----
static bool parse_string_literal(ctx_t *c, const char *s, int line, buf_t *out,
                                 bool nul) {
    const char *p = skip_ws(s);
    if (*p != '"' && *p != '\'') {
        m6502_err(c, line, "expected string literal");
        return false;
    }
    char q = *p++;
    bool closed = false;
    while (*p) {
        if (*p == q) {
            p++;
            closed = true;
            break;
        }
        if (*p == '\\' && p[1]) {
            p++;
            char ch = *p++;
            switch (ch) {
            case 'n': buf8(out, '\n'); break;
            case 'r': buf8(out, '\r'); break;
            case 't': buf8(out, '\t'); break;
            case '0': buf8(out, 0); break;
            case '\\': buf8(out, '\\'); break;
            case '"': buf8(out, '"'); break;
            case '\'': buf8(out, '\''); break;
            case 'x': {
                int v = 0, nd = 0;
                while (nd < 2 && isxdigit((unsigned char)*p)) {
                    char h = *p++;
                    int d = isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10);
                    v = v * 16 + d;
                    nd++;
                }
                buf8(out, (uint8_t)(nd ? v : 'x'));
                break;
            }
            default: buf8(out, (uint8_t)ch); break;
            }
        } else {
            buf8(out, (uint8_t)*p++);
        }
    }
    if (!closed) {
        m6502_err(c, line, "unterminated string literal");
        return false;
    }
    p = skip_ws(p);
    if (*p) {
        m6502_err(c, line, "unexpected text after string literal");
        return false;
    }
    if (nul) buf8(out, 0);
    return true;
}

static char **split_commas_dup(ctx_t *c, const char *s, int line, int *n_out) {
    *n_out = 0;
    char **list = NULL;
    int cap = 0;
    const char *p = s;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        const char *start = p;
        int depth = 0;
        bool in_q = false;
        char q = 0;
        while (*p) {
            char ch = *p;
            if (in_q) {
                if (ch == '\\' && p[1]) { p += 2; continue; }
                if (ch == q) in_q = false;
                p++;
                continue;
            }
            if (ch == '"' || ch == '\'') { in_q = true; q = ch; p++; continue; }
            if (ch == '(') depth++;
            else if (ch == ')' && depth > 0) depth--;
            else if (ch == ',' && depth == 0) break;
            p++;
        }
        size_t len = (size_t)(p - start);
        while (len > 0 && isspace((unsigned char)start[len - 1])) len--;
        char *tok = xstrdup_n(start, len);
        if (!tok) {
            m6502_err(c, line, "out of memory");
            for (int i = 0; i < *n_out; i++) free(list[i]);
            free(list);
            return NULL;
        }
        if (*n_out >= cap) {
            int nc = cap ? cap * 2 : 8;
            char **nl = (char **)realloc(list, (size_t)nc * sizeof(char *));
            if (!nl) {
                free(tok);
                m6502_err(c, line, "out of memory");
                for (int i = 0; i < *n_out; i++) free(list[i]);
                free(list);
                return NULL;
            }
            list = nl;
            cap = nc;
        }
        list[(*n_out)++] = tok;
        if (*p == ',') p++;
        else break;
    }
    if (*n_out == 0) {
        m6502_err(c, line, "missing operand");
        free(list);
        return NULL;
    }
    return list;
}

static void free_list(char **list, int n) {
    if (!list) return;
    for (int i = 0; i < n; i++) free(list[i]);
    free(list);
}

static void define_label(ctx_t *c, const char *name, int line) {
    if (!str_is_ident(name) || strlen(name) >= M6502_NAME_MAX) {
        m6502_err(c, line, "invalid label '%s'", name);
        return;
    }
    int id = sym_get_or_add(c, name, line, false);
    if (id < 0) return;
    if (c->syms[id].defined) {
        m6502_err(c, line, "symbol '%s' is already defined", name);
        return;
    }
    c->syms[id].kind = SYM_TEXT;
    c->syms[id].defined = true;
    c->syms[id].value = 0;
    item_t *it = item_add(c, IT_LABEL, line);
    if (!it) return;
    it->u.label.sym = id;
    c->seen_content = true;
}

static void define_equ(ctx_t *c, const char *name, const char *expr_s, int line) {
    if (!str_is_ident(name)) {
        m6502_err(c, line, "invalid symbol '%s'", name);
        return;
    }
    expr_t e = parse_expr(c, expr_s, line);
    if (c->has_error) return;
    int id = sym_get_or_add(c, name, line, false);
    if (id < 0) return;
    if (c->syms[id].defined) {
        m6502_err(c, line, "symbol '%s' is already defined", name);
        return;
    }
    sym_t *s = &c->syms[id];
    s->defined = true;
    if (e.sym == -1) {
        s->kind = SYM_EQU;
        s->alias = false;
        if (e.pp == PP_LO) s->value = (int64_t)((uint32_t)e.addend & 0xFFu);
        else if (e.pp == PP_HI) s->value = (int64_t)(((uint32_t)e.addend >> 8) & 0xFFu);
        else s->value = e.addend;
    } else if (e.sym >= 0 && e.pp == PP_NONE) {
        s->kind = SYM_EQU;
        s->alias = true;
        s->alias_sym = e.sym;
        s->value = e.addend;
    } else {
        m6502_err(c, line, "invalid expression in symbol definition");
    }
}

static bool is_bare_directive(const char *w) {
    static const char *const dirs[] = {
        "byte", "db", "word", "dw", "ascii", "asciiz", "asciz", "string",
        "fill", "space", "skip", "zero", "resb", "org", "align",
        "balign", "p2align", "equ", "set", "zp", "bss", "expand",
        "label", "text", "data", "rodata", "code", "global", "globl",
        "section", NULL
    };
    for (int i = 0; dirs[i]; i++) {
        if (ci_eq(w, dirs[i])) return true;
    }
    return false;
}

static void handle_directive(ctx_t *c, const char *name, char *rest, int line) {
    const char *d = name;
    if (*d == '.') d++;
    const char *args = trim_ws(rest);

    if (ci_eq(d, "byte") || ci_eq(d, "db")) {
        int n = 0;
        char **list = split_commas_dup(c, args, line, &n);
        if (!list) return;
        for (int i = 0; i < n && !c->has_error; i++) {
            const char *tok = list[i];
            if (tok[0] == '"') {
                buf_t b = {0};
                if (parse_string_literal(c, tok, line, &b, false)) {
                    add_bytes_item(c, b.data, b.len, line);
                }
                free(b.data);
            } else {
                expr_t e = parse_expr(c, tok, line);
                if (!c->has_error) add_data_item(c, e, 1, line);
            }
        }
        free_list(list, n);
        return;
    }
    if (ci_eq(d, "word") || ci_eq(d, "dw")) {
        int n = 0;
        char **list = split_commas_dup(c, args, line, &n);
        if (!list) return;
        for (int i = 0; i < n && !c->has_error; i++) {
            expr_t e = parse_expr(c, list[i], line);
            if (!c->has_error) add_data_item(c, e, 2, line);
        }
        free_list(list, n);
        return;
    }
    if (ci_eq(d, "ascii") || ci_eq(d, "asciiz") || ci_eq(d, "asciz") ||
        ci_eq(d, "string")) {
        bool nul = !ci_eq(d, "ascii");
        buf_t b = {0};
        // カンマ区切りの文字列を続けられるようにする
        int n = 0;
        char **list = split_commas_dup(c, args, line, &n);
        if (!list) return;
        for (int i = 0; i < n && !c->has_error; i++) {
            // .asciz/.string は引数の文字列ごとに NUL を終端する
            if (!parse_string_literal(c, list[i], line, &b, nul)) break;
        }
        if (!c->has_error) add_bytes_item(c, b.data, b.len, line);
        free(b.data);
        free_list(list, n);
        return;
    }
    if (ci_eq(d, "fill") || ci_eq(d, "space") || ci_eq(d, "skip") ||
        ci_eq(d, "zero") || ci_eq(d, "resb")) {
        int n = 0;
        char **list = split_commas_dup(c, args, line, &n);
        if (!list) return;
        if (n > 2) {
            m6502_err(c, line, "too many arguments for .%s", d);
            free_list(list, n);
            return;
        }
        int64_t count = 0;
        uint8_t fill = 0;
        if (!eval_const_expr(c, list[0], line, &count)) {
            free_list(list, n);
            return;
        }
        if (n == 2) {
            int64_t fv = 0;
            if (!eval_const_expr(c, list[1], line, &fv)) {
                free_list(list, n);
                return;
            }
            if (fv < -128 || fv > 255) {
                m6502_err(c, line, "fill value %lld is out of 8-bit range",
                          (long long)fv);
                free_list(list, n);
                return;
            }
            fill = (uint8_t)fv;
        }
        free_list(list, n);
        if (count < 0 || count > 0xFFFF) {
            m6502_err(c, line, "fill count %lld is out of range", (long long)count);
            return;
        }
        item_t *it = item_add(c, IT_SPACE, line);
        if (!it) return;
        it->u.space.count = (uint32_t)count;
        it->u.space.fill = fill;
        if (count) c->seen_content = true;
        return;
    }
    if (ci_eq(d, "align") || ci_eq(d, "balign") || ci_eq(d, "p2align")) {
        int64_t av = 0;
        if (!eval_const_expr(c, args, line, &av)) return;
        if (ci_eq(d, "p2align")) {
            if (av < 0 || av > 16) {
                m6502_err(c, line, "p2align exponent %lld is out of range",
                          (long long)av);
                return;
            }
            av = (int64_t)1 << (unsigned)av;
        }
        if (av <= 0 || av > 0x10000 || (av & (av - 1)) != 0) {
            m6502_err(c, line, "alignment must be a power of two");
            return;
        }
        item_t *it = item_add(c, IT_ALIGN, line);
        if (!it) return;
        it->u.align.align = (uint32_t)av;
        c->seen_content = true;
        return;
    }
    if (ci_eq(d, "org")) {
        int64_t val = 0;
        if (!eval_const_expr(c, args, line, &val)) return;
        if (c->raw && !c->seen_content && !c->seen_org) {
            if (val < 0 || val > 0xFFFF) {
                m6502_err(c, line, ".org address is out of range");
                return;
            }
            c->base_origin = (uint32_t)val;
            c->seen_org = true;
            return;
        }
        uint32_t target;
        if (c->raw) {
            if (val < 0 || val > 0xFFFF) {
                m6502_err(c, line, ".org address is out of range");
                return;
            }
            target = (uint32_t)val;
        } else {
            // CP/M-65 では読み込み先 0x0200 を 0 とするオフセットで数える
            if (val < (int64_t)CPM_LOAD_BASE + (int64_t)CPM_ENTRY_OFF ||
                val > 0xFFFF) {
                m6502_err(c, line, ".org must be >= 0x0207 in CP/M-65 mode");
                return;
            }
            target = (uint32_t)(val - CPM_LOAD_BASE);
        }
        item_t *it = item_add(c, IT_ORG, line);
        if (!it) return;
        it->u.org.target = target;
        c->seen_org = true;
        return;
    }
    if (ci_eq(d, "zp") || ci_eq(d, "bss")) {
        bool is_zp = ci_eq(d, "zp");
        int n = 0;
        char **list = split_commas_dup(c, args, line, &n);
        if (!list) return;
        if (n != 1 && n != 2) {
            m6502_err(c, line, ".%s needs a name and a size", d);
            free_list(list, n);
            return;
        }
        char *nm = list[0];
        int64_t sz = 1;
        if (n == 2) {
            if (!eval_const_expr(c, list[1], line, &sz)) {
                free_list(list, n);
                return;
            }
        }
        if (!str_is_ident(nm) || strlen(nm) >= M6502_NAME_MAX) {
            m6502_err(c, line, "invalid symbol '%s'", nm);
            free_list(list, n);
            return;
        }
        if (sz <= 0 || sz > 65535) {
            m6502_err(c, line, ".%s size %lld is out of range", d, (long long)sz);
            free_list(list, n);
            return;
        }
        int id = sym_get_or_add(c, nm, line, false);
        if (id < 0) {
            free_list(list, n);
            return;
        }
        if (c->syms[id].defined) {
            m6502_err(c, line, "symbol '%s' is already defined", nm);
            free_list(list, n);
            return;
        }
        if (is_zp && c->obj) {
            m6502_err(c, line, ".zp cannot be used with -c (use __zp_tmp, __zp_tmp2, __zp_ptr)");
            free_list(list, n);
            return;
        }
        if (is_zp) {
            if (c->zp_usage + (uint32_t)sz > 255u) {
                m6502_err(c, line, "zero-page usage exceeds 255 bytes");
                free_list(list, n);
                return;
            }
            c->syms[id].kind = SYM_ZP;
            c->syms[id].defined = true;
            c->syms[id].value = (int64_t)c->zp_usage;
            c->zp_usage += (uint32_t)sz;
        } else {
            if (c->bss_usage + (uint32_t)sz > 65535u) {
                m6502_err(c, line, "BSS usage is too large");
                free_list(list, n);
                return;
            }
            c->syms[id].kind = SYM_BSS;
            c->syms[id].defined = true;
            c->syms[id].value = (int64_t)c->bss_usage;
            c->bss_usage += (uint32_t)sz;
        }
        free_list(list, n);
        return;
    }
    if (ci_eq(d, "expand")) {
        int64_t v = 0;
        if (!eval_const_expr(c, args, line, &v)) return;
        c->default_expand_long = (v != 0);
        return;
    }
    if (ci_eq(d, "label")) {
        (void)parse_expr(c, args, line);
        return;
    }
    if (ci_eq(d, "equ") || ci_eq(d, "set")) {
        // .equ NAME, value または .equ NAME = value
        int n = 0;
        char **list = split_commas_dup(c, args, line, &n);
        if (!list) return;
        if (n == 2) {
            define_equ(c, trim_ws(list[0]), trim_ws(list[1]), line);
            free_list(list, n);
            return;
        }
        free_list(list, n);
        char *buf = xstrdup(args);
        if (!buf) {
            m6502_err(c, line, "out of memory");
            return;
        }
        char *s = trim_ws(buf);
        char *sp = s;
        while (*sp && !isspace((unsigned char)*sp) && *sp != '=') sp++;
        char *eq = sp;
        while (*eq && *eq != '=') eq++;
        if (*eq != '=') {
            m6502_err(c, line, ".%s needs NAME, value", d);
            free(buf);
            return;
        }
        *sp = '\0';
        *eq = '\0';
        define_equ(c, trim_ws(s), trim_ws(eq + 1), line);
        free(buf);
        return;
    }
    if (ci_eq(d, "text") || ci_eq(d, "data") || ci_eq(d, "rodata") ||
        ci_eq(d, "code") || ci_eq(d, "global") || ci_eq(d, "globl") ||
        ci_eq(d, "extern") || ci_eq(d, "section")) {
        if (c->obj && (ci_eq(d, "global") || ci_eq(d, "globl"))) sgas_obj_global(c->obj, rest);
        // 単一のフラットなイメージなので印だけ（何もしない）
        return;
    }
    m6502_err(c, line, "unknown directive '.%s'", d);
}

static void assemble_insn_line(ctx_t *c, const char *mnem, const char *rest, int line) {
    if (!mnem_exists(mnem)) {
        m6502_err(c, line, "unknown instruction '%s'", mnem);
        return;
    }
    op_form_t form = FORM_NONE;
    expr_t expr = { -1, 0, PP_NONE };
    if (!parse_operand(c, rest, line, &form, &expr)) return;
    item_t *it = item_add(c, IT_INSN, line);
    if (!it) return;
    snprintf(it->u.insn.mnem, sizeof it->u.insn.mnem, "%s", mnem);
    it->u.insn.form = form;
    it->u.insn.expr = expr;
    it->u.insn.allow_long = c->default_expand_long;
    it->u.insn.long_form = c->default_expand_long;
    c->seen_content = true;
}

// ---- 行の解析 ----
static void strip_comment(char *line) {
    bool in_q = false;
    char q = 0;
    for (char *p = line; *p; p++) {
        if (in_q) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) in_q = false;
            continue;
        }
        if (*p == '"' || *p == '\'') {
            in_q = true;
            q = *p;
            continue;
        }
        if (*p == ';') {
            *p = '\0';
            return;
        }
    }
}

static bool word_is_followed(const char *s, const char *word, char **after) {
    size_t n = strlen(word);
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)word[i]))
            return false;
    }
    char ch = s[n];
    if (ch && !isspace((unsigned char)ch)) return false;
    *after = (char *)skip_ws(s + n);
    return true;
}

static void parse_line(ctx_t *c, char *line, int line_no) {
    strip_comment(line);
    char *s = trim_ws(line);
    if (!*s) return;

    // 行頭のラベル（複数可）
    for (;;) {
        s = trim_ws(s);
        if (!is_ident_start((unsigned char)*s)) break;
        char *p = s;
        while (is_ident_char((unsigned char)*p)) p++;
        char *q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != ':') break;
        char saved = *p;
        *p = '\0';
        define_label(c, s, line_no);
        *p = saved;
        if (c->has_error) return;
        s = trim_ws(q + 1);
        if (!*s) return;
    }

    // NAME=expr（空白なし）
    if (is_ident_start((unsigned char)*s)) {
        char *p0 = s;
        while (is_ident_char((unsigned char)*p0)) p0++;
        char *q0 = p0;
        while (*q0 == ' ' || *q0 == '\t') q0++;
        if (*q0 == '=' && q0[1] != '=') {
            char saved = *p0;
            *p0 = '\0';
            define_equ(c, s, trim_ws(q0 + 1), line_no);
            *p0 = saved;
            return;
        }
    }

    // 最初の語
    const char *name = s;
    char *p = s;
    while (*p && !isspace((unsigned char)*p)) p++;
    if (*p) {
        *p = '\0';
        p++;
    }
    char *rest = trim_ws(p);

    // * = address（古典的な起点指定。.org と同じ）
    if (strcmp(name, "*") == 0 && *rest == '=') {
        handle_directive(c, ".org", trim_ws(rest + 1), line_no);
        return;
    }
    // NAME = expr
    if (*rest == '=' && rest[1] != '=') {
        define_equ(c, name, trim_ws(rest + 1), line_no);
        return;
    }
    // NAME equ expr
    char *after = NULL;
    if (str_is_ident(name) && word_is_followed(rest, "equ", &after)) {
        define_equ(c, name, after, line_no);
        return;
    }

    if (name[0] == '.' || is_bare_directive(name)) {
        handle_directive(c, name, rest, line_no);
        return;
    }
    assemble_insn_line(c, name, rest, line_no);
}

// ---- 項目のモード決定 ----
static uint8_t mode_size(uint8_t mode) {
    switch (mode) {
    case MODE_IMP:
    case MODE_ACC:
        return 1;
    case MODE_IMM:
    case MODE_ZP:
    case MODE_ZPX:
    case MODE_ZPY:
    case MODE_INDX:
    case MODE_INDY:
    case MODE_ZPIND:
        return 2;
    case MODE_ABS:
    case MODE_ABSX:
    case MODE_ABSY:
    case MODE_IND:
    case MODE_ABSINDX:
        return 3;
    case MODE_REL:
        return 2;
    default:
        return 0;
    }
}

static bool choose_mode(ctx_t *c, item_t *it, uint8_t *out_mode) {
    insn_item_t *in = &it->u.insn;
    int line = it->line;
    const char *mnem = in->mnem;
    uint8_t mode = MODE_IMP;

    if (mode_exists_any(mnem, MODE_REL)) {
        if (in->form != FORM_EXPR) {
            m6502_err(c, line, "branch needs a label target");
            return false;
        }
        *out_mode = MODE_REL;
        return true;
    }

    switch (in->form) {
    case FORM_NONE:
        if (mode_exists_any(mnem, MODE_IMP)) mode = MODE_IMP;
        else if (mode_exists_any(mnem, MODE_ACC)) mode = MODE_ACC;
        else {
            m6502_err(c, line, "'%s' needs an operand", mnem);
            return false;
        }
        break;
    case FORM_ACC:
        mode = MODE_ACC;
        break;
    case FORM_IMM:
        mode = MODE_IMM;
        break;
    case FORM_PAREN:
        if (mode_exists_any(mnem, MODE_IND)) mode = MODE_IND;
        else if (mode_exists_any(mnem, MODE_ZPIND)) mode = MODE_ZPIND;
        else {
            m6502_err(c, line, "invalid addressing mode for '%s'", mnem);
            return false;
        }
        break;
    case FORM_PAREN_X:
        if (mode_exists_any(mnem, MODE_ABSINDX) &&
            !mode_exists_any(mnem, MODE_INDX)) mode = MODE_ABSINDX;
        else mode = MODE_INDX;
        break;
    case FORM_PAREN_Y:
        mode = MODE_INDY;
        break;
    case FORM_EXPR:
    case FORM_X:
    case FORM_Y: {
        bool is_zp = false, is_const = false;
        int64_t cval = 0;
        if (!expr_is_zp_candidate(c, &in->expr, line, &is_zp, &is_const, &cval))
            return false;
        (void)is_const;
        (void)cval;
        if (in->form == FORM_EXPR) {
            if (is_zp && mode_exists_any(mnem, MODE_ZP)) mode = MODE_ZP;
            else if (mode_exists_any(mnem, MODE_ABS)) mode = MODE_ABS;
            else if (mode_exists_any(mnem, MODE_ZP)) mode = MODE_ZP;
            else {
                m6502_err(c, line, "invalid addressing mode for '%s'", mnem);
                return false;
            }
        } else if (in->form == FORM_X) {
            if (is_zp && mode_exists_any(mnem, MODE_ZPX)) mode = MODE_ZPX;
            else if (mode_exists_any(mnem, MODE_ABSX)) mode = MODE_ABSX;
            else if (mode_exists_any(mnem, MODE_ZPX)) mode = MODE_ZPX;
            else {
                m6502_err(c, line, "invalid addressing mode for '%s'", mnem);
                return false;
            }
        } else {
            if (is_zp && mode_exists_any(mnem, MODE_ZPY)) mode = MODE_ZPY;
            else if (mode_exists_any(mnem, MODE_ABSY)) mode = MODE_ABSY;
            else if (mode_exists_any(mnem, MODE_ZPY)) mode = MODE_ZPY;
            else {
                m6502_err(c, line, "invalid addressing mode for '%s'", mnem);
                return false;
            }
        }
        break;
    }
    default:
        m6502_err(c, line, "invalid operand for '%s'", mnem);
        return false;
    }
    *out_mode = mode;
    return true;
}

static void finalize_items(ctx_t *c) {
    for (int i = 0; i < c->n_items && !c->has_error; i++) {
        item_t *it = &c->items[i];
        if (it->kind != IT_INSN) continue;
        insn_item_t *in = &it->u.insn;
        uint8_t mode = MODE_IMP;
        if (!choose_mode(c, it, &mode)) return;
        uint8_t op = 0;
        bool needs65 = false;
        bool ok = find_opcode(in->mnem, mode, c->cpu, &op, &needs65);
        if (!ok) {
            if (needs65) {
                m6502_err(c, it->line, "'%s' requires --cpu=65c02", in->mnem);
            } else {
                m6502_err(c, it->line, "invalid addressing mode for '%s'", in->mnem);
            }
            return;
        }
        in->mode = mode;
        in->opcode = op;
        if (mode == MODE_REL) {
            ekind_t kind = EK_CONST;
            int64_t v = 0;
            if (in->expr.pp != PP_NONE) {
                m6502_err(c, it->line, "branch target cannot be < or >");
                return;
            }
            if (!expr_resolve(c, &in->expr, 0, it->line, &kind, &v)) return;
            if (kind != EK_TEXT && kind != EK_EXT) {
                m6502_err(c, it->line, "branch target must be a text label");
                return;
            }
            in->long_form = in->allow_long;
            it->size = in->long_form ? (op == 0x80 ? 3u : 5u) : 2u;
        } else {
            it->size = mode_size(mode);
        }
    }
}

// ---- 配置（複数パス） ----
static int64_t branch_delta(ctx_t *c, item_t *it) {
    insn_item_t *in = &it->u.insn;
    ekind_t kind = EK_CONST;
    int64_t target = 0;
    if (!expr_resolve(c, &in->expr, it->addr, it->line, &kind, &target)) return 0;
    if (kind == EK_EXT) return 0x10000; // 長い形のまま
    if (kind != EK_TEXT) {
        m6502_err(c, it->line, "branch target must be a text label");
        return 0;
    }
    return target - (int64_t)(it->addr + 2u);
}

static bool layout_once(ctx_t *c, bool allow_shrink, bool *changed_out) {
    uint32_t pc = c->base_origin;
    bool changed = false;
    for (int i = 0; i < c->n_items && !c->has_error; i++) {
        item_t *it = &c->items[i];
        it->addr = pc;
        switch (it->kind) {
        case IT_LABEL:
            c->syms[it->u.label.sym].value = (int64_t)pc;
            it->size = 0;
            break;
        case IT_BYTES:
            it->size = it->u.bytes.len;
            pc += it->size;
            break;
        case IT_SPACE:
            it->size = it->u.space.count;
            pc += it->size;
            break;
        case IT_ALIGN: {
            uint32_t al = it->u.align.align;
            uint32_t pad = (al - (pc % al)) % al;
            it->size = pad;
            pc += pad;
            break;
        }
        case IT_ORG:
            if (it->u.org.target < pc) {
                m6502_err(c, it->line, ".org moves backwards");
                return false;
            }
            it->size = it->u.org.target - pc;
            pc = it->u.org.target;
            break;
        case IT_DATA:
            it->size = it->u.data.width;
            pc += it->size;
            break;
        case IT_INSN: {
            insn_item_t *in = &it->u.insn;
            if (in->mode == MODE_REL) {
                if (in->allow_long && in->long_form && allow_shrink) {
                    int64_t d = branch_delta(c, it);
                    if (c->has_error) return false;
                    if (d >= -128 && d <= 127) {
                        in->long_form = false;
                        changed = true;
                    }
                }
                it->size = in->long_form
                               ? (in->opcode == 0x80 ? 3u : 5u)
                               : 2u;
            } else {
                it->size = mode_size(in->mode);
            }
            pc += it->size;
            break;
        }
        }
        if (pc > 0x10000u) {
            m6502_err(c, it->line, "image address exceeds 64KB");
            return false;
        }
    }
    if (c->has_error) return false;
    if (changed) *changed_out = true;
    return true;
}

static bool layout(ctx_t *c) {
    bool converged = false;
    for (int pass = 0; pass < 64; pass++) {
        bool changed = false;
        if (!layout_once(c, pass > 0, &changed)) return false;
        // 最初のパスでは短い分岐への縮小を試さないので、必ず次も配置する
        if (pass > 0 && !changed) {
            converged = true;
            break;
        }
    }
    if (!converged) {
        m6502_err(c, 0, "assembly did not converge while expanding branches");
        return false;
    }
    // 短い分岐の範囲を最終配置で確かめる
    for (int i = 0; i < c->n_items; i++) {
        item_t *it = &c->items[i];
        if (it->kind != IT_INSN) continue;
        const insn_item_t *in = &it->u.insn;
        if (in->mode == MODE_REL && !in->long_form) {
            int64_t d = branch_delta(c, it);
            if (c->has_error) return false;
            if (d < -128 || d > 127) {
                m6502_err(c, it->line, "branch target is out of range (%lld bytes)",
                          (long long)d);
                return false;
            }
        }
    }
    uint32_t text_end = 0;
    if (c->n_items > 0) {
        const item_t *last = &c->items[c->n_items - 1];
        text_end = last->addr + last->size;
    } else {
        text_end = c->base_origin;
    }
    if (c->obj) c->bss_base = 0u; // 別の節
    else if (c->raw) c->bss_base = text_end;
    else c->bss_base = text_end + CPM_PBLOCK_SIZE;
    return true;
}

// ---- 再配置サイト・出力 ----
static void site_add(uint32_t **arr, int *n, int *cap, uint32_t off, int line,
                     ctx_t *c) {
    if (!c->raw) {
        if (*n >= *cap) {
            int nc = *cap ? *cap * 2 : 64;
            uint32_t *na = (uint32_t *)realloc(*arr, (size_t)nc * sizeof(uint32_t));
            if (!na) {
                m6502_err(c, line, "out of memory");
                return;
            }
            *arr = na;
            *cap = nc;
        }
        (*arr)[(*n)++] = off;
    }
}

// -c: 今の位置 off の欄に、番地（kind と値）の再配置を 1 つ足す
static void obj_ref(ctx_t *c, uint32_t off, uint32_t type, ekind_t kind, int64_t val) {
    const char *nm = (kind == EK_EXT) ? c->syms[c->ext_sym].name
                                      : ((kind == EK_BSS) ? "$bss" : "$text");
    sgas_obj_reloc(c->obj, off, type, nm, (int32_t)val);
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a;
    uint32_t y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}
static void sort_unique_u32(uint32_t *a, int *n) {
    if (*n <= 1) return;
    qsort(a, (size_t)*n, sizeof(uint32_t), cmp_u32);
    int w = 1;
    for (int i = 1; i < *n; i++) {
        if (a[i] != a[w - 1]) a[w++] = a[i];
    }
    *n = w;
}

static uint32_t emit_expr8(ctx_t *c, buf_t *b, const expr_t *e, uint32_t pc,
                           int line, bool is_zp_context) {
    ekind_t kind = EK_CONST;
    int64_t val = 0;
    if (!expr_resolve(c, e, pc, line, &kind, &val)) return 0;
    uint32_t outv = 0;
    bool add_zp = false, add_text = false;
    if (kind == EK_CONST) {
        if (e->pp == PP_LO) val = (int64_t)((uint32_t)val & 0xFFu);
        else if (e->pp == PP_HI) val = (int64_t)(((uint32_t)val >> 8) & 0xFFu);
        if (val < -128 || val > 255) {
            m6502_err(c, line, "8-bit value %lld is out of range", (long long)val);
            return 0;
        }
        if (is_zp_context && val < 0) {
            m6502_err(c, line, "zero-page address is out of range");
            return 0;
        }
        outv = (uint32_t)val & 0xFFu;
    } else if (kind == EK_ZP) {
        if (e->pp == PP_HI) {
            outv = ((uint32_t)val >> 8) & 0xFFu;
        } else {
            if (val < 0 || val > 255) {
                m6502_err(c, line, "zero-page address is out of range");
                return 0;
            }
            outv = (uint32_t)val & 0xFFu;
            add_zp = true;
        }
    } else if (c->obj) {
        if (e->pp == PP_NONE) {
            m6502_err(c, line, "address symbol needs < or > in an 8-bit value");
            return 0;
        }
        obj_ref(c, b->len, (e->pp == PP_HI) ? SGAS_R_6502_HI : SGAS_R_6502_LO, kind, val);
    } else if (kind == EK_TEXT || kind == EK_BSS) {
        if (e->pp == PP_HI) {
            outv = ((uint32_t)val >> 8) & 0xFFu;
            add_text = true;
        } else if (e->pp == PP_LO) {
            outv = (uint32_t)val & 0xFFu;
        } else {
            m6502_err(c, line, "address symbol needs < or > in an 8-bit value");
            return 0;
        }
    }
    uint32_t off = b->len;
    buf8(b, (uint8_t)outv);
    if (add_zp) site_add(&c->zp_sites, &c->n_zp, &c->cap_zp, off, line, c);
    if (add_text) site_add(&c->mem_sites, &c->n_mem, &c->cap_mem, off, line, c);
    return off + 1u;
}

static uint32_t emit_expr16(ctx_t *c, buf_t *b, const expr_t *e, uint32_t pc,
                            int line) {
    ekind_t kind = EK_CONST;
    int64_t val = 0;
    if (!expr_resolve(c, e, pc, line, &kind, &val)) return 0;
    uint32_t outv = 0;
    bool add_zp = false, add_text = false;
    if (c->obj && (kind == EK_TEXT || kind == EK_BSS || kind == EK_EXT)) {
        obj_ref(c, b->len, (e->pp == PP_NONE) ? SGAS_R_6502_ABS16
                           : ((e->pp == PP_HI) ? SGAS_R_6502_HI : SGAS_R_6502_LO), kind, val);
        buf8(b, 0);
        buf8(b, 0);
        return b->len;
    }
    if (e->pp != PP_NONE) {
        uint32_t v8 = expr_apply_pp(e->pp, val);
        if (kind == EK_TEXT || kind == EK_BSS) {
            if (e->pp == PP_LO) {
                // 下位バイトだけを 16 ビットの値として置く（再配置しない）
            } else {
                // > は上位バイト。テキストの上位バイトなら再配置が要る
                add_text = true;
            }
        } else if (kind == EK_ZP && e->pp == PP_LO) {
            add_zp = true;
        }
        outv = v8;
    } else if (kind == EK_CONST) {
        if (val < -32768 || val > 65535) {
            m6502_err(c, line, "16-bit value %lld is out of range", (long long)val);
            return 0;
        }
        outv = (uint32_t)val & 0xFFFFu;
    } else if (kind == EK_ZP) {
        if (val < 0 || val > 0xFFFF) {
            m6502_err(c, line, "address is out of 16-bit range");
            return 0;
        }
        outv = (uint32_t)val & 0xFFFFu;
        add_zp = true;
    } else if (kind == EK_TEXT || kind == EK_BSS) {
        if (val < 0 || val > 0xFFFF) {
            m6502_err(c, line, "address is out of 16-bit range");
            return 0;
        }
        outv = (uint32_t)val & 0xFFFFu;
        add_text = true;
    }
    uint32_t off = b->len;
    buf8(b, (uint8_t)(outv & 0xFFu));
    buf8(b, (uint8_t)((outv >> 8) & 0xFFu));
    if (e->pp != PP_NONE) {
        if (add_zp) site_add(&c->zp_sites, &c->n_zp, &c->cap_zp, off, line, c);
        if (add_text) site_add(&c->mem_sites, &c->n_mem, &c->cap_mem, off, line, c);
    } else {
        if (add_zp) site_add(&c->zp_sites, &c->n_zp, &c->cap_zp, off, line, c);
        if (add_text) site_add(&c->mem_sites, &c->n_mem, &c->cap_mem, off + 1u, line, c);
    }
    return off + 2u;
}

static bool emit_item(ctx_t *c, buf_t *b, item_t *it, uint32_t *pc_io) {
    uint32_t pc = *pc_io;
    switch (it->kind) {
    case IT_LABEL:
        return true;
    case IT_BYTES:
        buf_copy(b, it->u.bytes.data, it->u.bytes.len);
        pc += it->u.bytes.len;
        break;
    case IT_SPACE:
        buf_fill(b, it->u.space.count, it->u.space.fill);
        pc += it->u.space.count;
        break;
    case IT_ALIGN: {
        uint32_t al = it->u.align.align;
        uint32_t pad = (al - (pc % al)) % al;
        buf_zeros(b, pad);
        pc += pad;
        break;
    }
    case IT_ORG:
        if (it->u.org.target > pc) {
            buf_zeros(b, it->u.org.target - pc);
            pc = it->u.org.target;
        }
        break;
    case IT_DATA: {
        uint32_t next;
        if (it->u.data.width == 1) {
            next = emit_expr8(c, b, &it->u.data.expr, it->addr, it->line, false);
        } else {
            next = emit_expr16(c, b, &it->u.data.expr, it->addr, it->line);
        }
        if (c->has_error) return false;
        (void)next;
        pc += it->u.data.width;
        break;
    }
    case IT_INSN: {
        const insn_item_t *in = &it->u.insn;
        if (in->mode == MODE_IMP || in->mode == MODE_ACC) {
            buf8(b, in->opcode);
            pc += 1;
            break;
        }
        if (in->mode == MODE_REL) {
            ekind_t kind = EK_CONST;
            int64_t target = 0;
            if (!expr_resolve(c, &in->expr, it->addr, it->line, &kind, &target))
                return false;
            if (kind != EK_TEXT && kind != EK_EXT) {
                m6502_err(c, it->line, "branch target must be a text label");
                return false;
            }
            if (c->obj && in->long_form) { // 番地は再配置で入れる
                if (in->opcode != 0x80) {
                    buf8(b, (uint8_t)(in->opcode ^ 0x20u));
                    buf8(b, 0x03);
                }
                buf8(b, 0x4C);
                obj_ref(c, b->len, SGAS_R_6502_ABS16, kind, target);
                buf8(b, 0);
                buf8(b, 0);
                pc += (in->opcode == 0x80) ? 3u : 5u;
                break;
            }
            if (kind == EK_EXT) {
                obj_ref(c, b->len + 1u, SGAS_R_6502_BR8, kind, target);
                buf8(b, in->opcode);
                buf8(b, 0);
                pc += 2;
                break;
            }
            if (in->long_form) {
                if (in->opcode == 0x80) {
                    buf8(b, 0x4C);
                    buf8(b, (uint8_t)(target & 0xFF));
                    uint32_t offhi = b->len;
                    buf8(b, (uint8_t)((target >> 8) & 0xFF));
                    site_add(&c->mem_sites, &c->n_mem, &c->cap_mem, offhi,
                             it->line, c);
                    pc += 3;
                } else {
                    buf8(b, (uint8_t)(in->opcode ^ 0x20u));
                    buf8(b, 0x03);
                    buf8(b, 0x4C);
                    buf8(b, (uint8_t)(target & 0xFF));
                    uint32_t offhi = b->len;
                    buf8(b, (uint8_t)((target >> 8) & 0xFF));
                    site_add(&c->mem_sites, &c->n_mem, &c->cap_mem, offhi,
                             it->line, c);
                    pc += 5;
                }
            } else {
                int64_t delta = target - (int64_t)(it->addr + 2u);
                if (delta < -128 || delta > 127) {
                    m6502_err(c, it->line,
                              "branch target is out of range (%lld bytes)",
                              (long long)delta);
                    return false;
                }
                buf8(b, in->opcode);
                buf8(b, (uint8_t)(delta & 0xFF));
                pc += 2;
            }
            break;
        }
        buf8(b, in->opcode);
        pc += 1;
        uint8_t mode = in->mode;
        if (mode == MODE_IMM) {
            uint32_t next = emit_expr8(c, b, &in->expr, it->addr, it->line, false);
            if (c->has_error) return false;
            (void)next;
            pc += 1;
        } else if (mode == MODE_ZP || mode == MODE_ZPX || mode == MODE_ZPY ||
                   mode == MODE_INDX || mode == MODE_INDY || mode == MODE_ZPIND) {
            ekind_t kind = EK_CONST;
            int64_t val = 0;
            if (!expr_resolve(c, &in->expr, it->addr, it->line, &kind, &val))
                return false;
            if (kind == EK_TEXT || kind == EK_BSS || kind == EK_EXT) {
                m6502_err(c, it->line, "zero-page operand must be a zero-page address");
                return false;
            }
            emit_expr8(c, b, &in->expr, it->addr, it->line, true);
            if (c->has_error) return false;
            pc += 1;
        } else if (mode == MODE_ABS || mode == MODE_ABSX || mode == MODE_ABSY ||
                   mode == MODE_IND || mode == MODE_ABSINDX) {
            emit_expr16(c, b, &in->expr, it->addr, it->line);
            if (c->has_error) return false;
            pc += 2;
        } else {
            m6502_err(c, it->line, "internal error: bad addressing mode");
            return false;
        }
        break;
    }
    }
    *pc_io = pc;
    return true;
}

static void append_reloc_stream(buf_t *b, const uint32_t *sites, int n) {
    uint8_t *nib = NULL;
    size_t nn = 0, ncap = 0;
    uint32_t prev = 0;
    for (int i = 0; i < n; i++) {
        uint32_t diff = sites[i] - prev;
        while (diff >= 14u) {
            if (nn >= ncap) {
                ncap = ncap ? ncap * 2 : 64;
                uint8_t *nnp = (uint8_t *)realloc(nib, ncap);
                if (!nnp) { free(nib); return; }
                nib = nnp;
            }
            nib[nn++] = 0x0E;
            diff -= 14u;
        }
        if (nn >= ncap) {
            ncap = ncap ? ncap * 2 : 64;
            uint8_t *nnp = (uint8_t *)realloc(nib, ncap);
            if (!nnp) { free(nib); return; }
            nib = nnp;
        }
        nib[nn++] = (uint8_t)diff;
        prev = sites[i];
    }
    if (nn >= ncap) {
        ncap = ncap ? ncap * 2 : 64;
        uint8_t *nnp = (uint8_t *)realloc(nib, ncap);
        if (!nnp) { free(nib); return; }
        nib = nnp;
    }
    nib[nn++] = 0x0F;
    for (size_t i = 0; i < nn; i += 2) {
        uint8_t hi = nib[i];
        uint8_t lo = (i + 1 < nn) ? nib[i + 1] : 0;
        buf8(b, (uint8_t)((hi << 4) | (lo & 0x0Fu)));
    }
    free(nib);
}

static bool emit_and_write(ctx_t *c, const char *out_path) {
    buf_t img = {0};
    if (!c->raw && !c->obj) buf_zeros(&img, CPM_ENTRY_OFF);
    uint32_t pc = c->base_origin;
    for (int i = 0; i < c->n_items && !c->has_error; i++) {
        item_t *it = &c->items[i];
        if (it->kind != IT_LABEL && it->addr != pc) {
            // 配置と出力のずれは内部の誤り
            m6502_err(c, it->line, "internal layout mismatch");
            free(img.data);
            return false;
        }
        if (!emit_item(c, &img, it, &pc)) break;
    }
    if (!c->has_error && c->obj) {
        sgas_obj_t *o = c->obj;
        sgas_obj_define(o, "$text", SGAS_SEC_TEXT, 0u, false);
        sgas_obj_define(o, "$bss", SGAS_SEC_BSS, 0u, false);
        for (int i = 0; i < c->n_zp; i++) // ゼロページの番地。値はそのまま、場所だけを知らせる
            sgas_obj_reloc(o, c->zp_sites[i], SGAS_R_6502_ZP, "$text", 0);
        for (int i = 0; i < c->n_syms; i++) {
            const sym_t *s = &c->syms[i];
            if (s->kind == SYM_EXT || s->kind == SYM_ZP) continue;
            ekind_t k = EK_CONST;
            int64_t v = 0;
            if (!sym_resolve_base(c, i, s->line, &k, &v)) break;
            if (k == EK_EXT || k == EK_ZP) continue; // よその名前の別名は出せない
            sgas_obj_define(o, s->name,
                            (k == EK_TEXT) ? SGAS_SEC_TEXT
                                           : ((k == EK_BSS) ? SGAS_SEC_BSS : SGAS_SEC_ABS),
                            (uint32_t)v, false);
        }
        bool done = !c->has_error && sgas_obj_write(o, img.data, img.len, c->align, c->bss_usage,
                                                    out_path, c->errfn);
        free(img.data);
        return done;
    }
    if (!c->has_error) {
        if (!c->raw) {
            uint32_t rel_offset = pc;
            site_add(&c->mem_sites, &c->n_mem, &c->cap_mem, 3u, 0, c);
            sort_unique_u32(c->zp_sites, &c->n_zp);
            sort_unique_u32(c->mem_sites, &c->n_mem);
            append_reloc_stream(&img, c->zp_sites, c->n_zp);
            append_reloc_stream(&img, c->mem_sites, c->n_mem);
            uint32_t file_len = img.len;
            uint32_t need_end = rel_offset + CPM_PBLOCK_SIZE + c->bss_usage;
            if (file_len > need_end) need_end = file_len;
            uint32_t pages = (need_end + 255u) / 256u;
            if (pages == 0) pages = 1;
            if (rel_offset > 0xFFFFu || file_len > CPM_MAX_IMAGE ||
                pages > CPM_MAX_PAGES) {
                m6502_err(c, 0, "CP/M-65 image is too large (%u bytes, %u pages)",
                          file_len, pages);
            } else {
                img.data[0] = (uint8_t)c->zp_usage;
                img.data[1] = (uint8_t)pages;
                img.data[2] = (uint8_t)(rel_offset & 0xFFu);
                img.data[3] = (uint8_t)((rel_offset >> 8) & 0xFFu);
                img.data[4] = 0x4Cu;
                img.data[5] = 0;
                img.data[6] = 0;
            }
        } else {
            if (img.len > 0x10000u) {
                m6502_err(c, 0, "raw image is too large (%u bytes)", img.len);
            }
        }
    }
    bool ok = !c->has_error;
    if (ok) {
        FILE *fp = fopen(out_path, "wb");
        if (!fp) {
            char msg[512];
            snprintf(msg, sizeof msg, "sgas: cannot open '%s' for writing\n", out_path);
            if (c->errfn) c->errfn(msg);
            ok = false;
        } else {
            if (img.len > 0 && fwrite(img.data, 1, img.len, fp) != img.len) {
                char msg[512];
                snprintf(msg, sizeof msg, "sgas: cannot write '%s'\n", out_path);
                if (c->errfn) c->errfn(msg);
                ok = false;
            }
            fclose(fp);
        }
    }
    free(img.data);
    return ok;
}


static void parse_source(ctx_t *c, const char *src) {
    const char *p = src;
    int line_no = 0;
    while (*p && !c->has_error) {
        line_no++;
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        if (l > 0 && p[l - 1] == '\r') l--;
        char *line = xstrdup_n(p, l);
        if (!line) {
            m6502_err(c, line_no, "out of memory");
            break;
        }
        p = nl ? nl + 1 : p + l;
        parse_line(c, line, line_no);
        free(line);
    }
}

static void free_ctx(ctx_t *c) {
    for (int i = 0; i < c->n_syms; i++) free(c->syms[i].name);
    free(c->syms);
    for (int i = 0; i < c->n_items; i++) {
        item_t *it = &c->items[i];
        if (it->kind == IT_BYTES) free(it->u.bytes.data);
    }
    free(c->items);
    free(c->zp_sites);
    free(c->mem_sites);
}

bool m6502asm_assemble_file(const char *in_path, const char *out_path,
                            int cpu, bool raw, bool obj, m6502asm_error_fn errfn) {
    if (cpu < M6502_CPU_6502 || cpu > M6502_CPU_65C02) {
        if (errfn) errfn("sgas: error: invalid 6502 CPU selection\n");
        return false;
    }
    bool pp_reported = false;
    char *src = sgas_pp_load(in_path, errfn, &pp_reported);
    if (!src && pp_reported) return false;
    if (!src) {
        char msg[512];
        snprintf(msg, sizeof msg, "sgas: cannot open '%s'\n", in_path);
        if (errfn) errfn(msg);
        return false;
    }
    ctx_t c;
    memset(&c, 0, sizeof c);
    c.filename = in_path;
    c.errfn = errfn;
    c.cpu = cpu;
    c.raw = raw;
    c.default_expand_long = true;
    c.base_origin = (raw || obj) ? 0u : CPM_ENTRY_OFF;
    c.align = 1u;
    if (obj) {
        c.raw = raw = false;
        c.obj = sgas_obj_new(SGAS_EM_6502, (cpu == M6502_CPU_65C02) ? 1u : 0u, false);
        if (!c.obj) m6502_err(&c, 0, "out of memory");
        // ゼロページは sgcc の実行時が割り当て済みなので、関数の中で壊してよい作業場と
        // 戻り値の場所を名前で渡す（target_6502.c の ZP_*）
        static const struct { const char *name; int at; } k_zp[] = {
            {"__zp_sp", 0}, {"__zp_fp", 2}, {"__zp_ptr", 4}, {"__zp_res", 6},
            {"__zp_op", 10}, {"__zp_tmp", 14}, {"__zp_tmp2", 18}};
        for (size_t i = 0; i < sizeof k_zp / sizeof k_zp[0]; i++) {
            int id = sym_get_or_add(&c, k_zp[i].name, 0, false);
            if (id < 0) break;
            c.syms[id].kind = SYM_ZP;
            c.syms[id].defined = true;
            c.syms[id].value = k_zp[i].at;
        }
    }

    // CP/M-65 の頭の 4 番地（BDOS への JMP）は呼び出せるラベルとして預ける
    if (!raw && !obj) {
        int id = sym_get_or_add(&c, "__bdos", 0, false);
        if (id >= 0) {
            c.syms[id].kind = SYM_TEXT;
            c.syms[id].defined = true;
            c.syms[id].value = 4;
        }
    }

    parse_source(&c, src);
    if (!c.has_error) {
        // 参照したまま定義されていないシンボルを報告する
        for (int i = 0; i < c.n_syms; i++) {
            if (!c.syms[i].defined && c.obj) {
                c.syms[i].defined = true;
                c.syms[i].kind = SYM_EXT;
            } else if (!c.syms[i].defined) {
                m6502_err(&c, c.syms[i].line, "undefined symbol '%s'",
                          c.syms[i].name);
                break;
            }
        }
    }
    if (!c.has_error) finalize_items(&c);
    if (!c.has_error) layout(&c);
    bool ok = false;
    if (!c.has_error) ok = emit_and_write(&c, out_path);
    sgas_obj_free(c.obj);
    free_ctx(&c);
    free(src);
    return ok;
}
