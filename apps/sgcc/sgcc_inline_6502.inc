// sgcc_inline_6502.inc — 6502 / 65C02 の C ソース内インラインアセンブラ
#include <ctype.h>
// 2026-12-16 (MIT License)
// target_6502.c から include する。asm("...") / __asm__("...") の文字列を
// sgas の 6502 記法（ラベル・命令・.byte/.word/.ascii/.fill/.align など）で
// 解釈し、コンパイル中のイメージへ直接 6502 命令を書き出す。
// 命令表は apps/sgas/m6502asm.c と同じ公式 6502 151 命令 + 65C02 追加 27 命令。

enum {
    IA_MODE_IMP = 0, IA_MODE_ACC, IA_MODE_IMM, IA_MODE_ZP, IA_MODE_ZPX,
    IA_MODE_ZPY, IA_MODE_ABS, IA_MODE_ABSX, IA_MODE_ABSY, IA_MODE_IND,
    IA_MODE_INDX, IA_MODE_INDY, IA_MODE_ZPIND, IA_MODE_ABSINDX, IA_MODE_REL
};
enum { IA_CPU_ANY = 0, IA_CPU_65C02 = 1 };

typedef struct {
    const char *mnem;
    uint8_t mode;
    uint8_t opcode;
    uint8_t cpu;
} ia6502_op_t;

static const ia6502_op_t k_ia6502_ops[] = {
    // ADC
    {"ADC", IA_MODE_INDX, 0x61, IA_CPU_ANY}, {"ADC", IA_MODE_ZP, 0x65, IA_CPU_ANY},
    {"ADC", IA_MODE_IMM, 0x69, IA_CPU_ANY}, {"ADC", IA_MODE_ABS, 0x6D, IA_CPU_ANY},
    {"ADC", IA_MODE_INDY, 0x71, IA_CPU_ANY}, {"ADC", IA_MODE_ZPX, 0x75, IA_CPU_ANY},
    {"ADC", IA_MODE_ABSY, 0x79, IA_CPU_ANY}, {"ADC", IA_MODE_ABSX, 0x7D, IA_CPU_ANY},
    {"ADC", IA_MODE_ZPIND, 0x72, IA_CPU_65C02},
    // AND
    {"AND", IA_MODE_INDX, 0x21, IA_CPU_ANY}, {"AND", IA_MODE_ZP, 0x25, IA_CPU_ANY},
    {"AND", IA_MODE_IMM, 0x29, IA_CPU_ANY}, {"AND", IA_MODE_ABS, 0x2D, IA_CPU_ANY},
    {"AND", IA_MODE_INDY, 0x31, IA_CPU_ANY}, {"AND", IA_MODE_ZPX, 0x35, IA_CPU_ANY},
    {"AND", IA_MODE_ABSY, 0x39, IA_CPU_ANY}, {"AND", IA_MODE_ABSX, 0x3D, IA_CPU_ANY},
    {"AND", IA_MODE_ZPIND, 0x32, IA_CPU_65C02},
    // ASL
    {"ASL", IA_MODE_ACC, 0x0A, IA_CPU_ANY}, {"ASL", IA_MODE_ZP, 0x06, IA_CPU_ANY},
    {"ASL", IA_MODE_ZPX, 0x16, IA_CPU_ANY}, {"ASL", IA_MODE_ABS, 0x0E, IA_CPU_ANY},
    {"ASL", IA_MODE_ABSX, 0x1E, IA_CPU_ANY},
    // Bcc
    {"BCC", IA_MODE_REL, 0x90, IA_CPU_ANY}, {"BCS", IA_MODE_REL, 0xB0, IA_CPU_ANY},
    {"BEQ", IA_MODE_REL, 0xF0, IA_CPU_ANY}, {"BMI", IA_MODE_REL, 0x30, IA_CPU_ANY},
    {"BNE", IA_MODE_REL, 0xD0, IA_CPU_ANY}, {"BPL", IA_MODE_REL, 0x10, IA_CPU_ANY},
    {"BVC", IA_MODE_REL, 0x50, IA_CPU_ANY}, {"BVS", IA_MODE_REL, 0x70, IA_CPU_ANY},
    {"BRA", IA_MODE_REL, 0x80, IA_CPU_65C02},
    // BIT
    {"BIT", IA_MODE_ZP, 0x24, IA_CPU_ANY}, {"BIT", IA_MODE_ABS, 0x2C, IA_CPU_ANY},
    {"BIT", IA_MODE_IMM, 0x89, IA_CPU_65C02}, {"BIT", IA_MODE_ZPX, 0x34, IA_CPU_65C02},
    {"BIT", IA_MODE_ABSX, 0x3C, IA_CPU_65C02},
    // BRK, flags
    {"BRK", IA_MODE_IMP, 0x00, IA_CPU_ANY},
    {"CLC", IA_MODE_IMP, 0x18, IA_CPU_ANY}, {"CLD", IA_MODE_IMP, 0xD8, IA_CPU_ANY},
    {"CLI", IA_MODE_IMP, 0x58, IA_CPU_ANY}, {"CLV", IA_MODE_IMP, 0xB8, IA_CPU_ANY},
    {"SEC", IA_MODE_IMP, 0x38, IA_CPU_ANY}, {"SED", IA_MODE_IMP, 0xF8, IA_CPU_ANY},
    {"SEI", IA_MODE_IMP, 0x78, IA_CPU_ANY},
    // CMP
    {"CMP", IA_MODE_INDX, 0xC1, IA_CPU_ANY}, {"CMP", IA_MODE_ZP, 0xC5, IA_CPU_ANY},
    {"CMP", IA_MODE_IMM, 0xC9, IA_CPU_ANY}, {"CMP", IA_MODE_ABS, 0xCD, IA_CPU_ANY},
    {"CMP", IA_MODE_INDY, 0xD1, IA_CPU_ANY}, {"CMP", IA_MODE_ZPX, 0xD5, IA_CPU_ANY},
    {"CMP", IA_MODE_ABSY, 0xD9, IA_CPU_ANY}, {"CMP", IA_MODE_ABSX, 0xDD, IA_CPU_ANY},
    {"CMP", IA_MODE_ZPIND, 0xD2, IA_CPU_65C02},
    // CPX, CPY
    {"CPX", IA_MODE_IMM, 0xE0, IA_CPU_ANY}, {"CPX", IA_MODE_ZP, 0xE4, IA_CPU_ANY},
    {"CPX", IA_MODE_ABS, 0xEC, IA_CPU_ANY},
    {"CPY", IA_MODE_IMM, 0xC0, IA_CPU_ANY}, {"CPY", IA_MODE_ZP, 0xC4, IA_CPU_ANY},
    {"CPY", IA_MODE_ABS, 0xCC, IA_CPU_ANY},
    // DEC, DEX, DEY
    {"DEC", IA_MODE_ZP, 0xC6, IA_CPU_ANY}, {"DEC", IA_MODE_ZPX, 0xD6, IA_CPU_ANY},
    {"DEC", IA_MODE_ABS, 0xCE, IA_CPU_ANY}, {"DEC", IA_MODE_ABSX, 0xDE, IA_CPU_ANY},
    {"DEC", IA_MODE_ACC, 0x3A, IA_CPU_65C02},
    {"DEX", IA_MODE_IMP, 0xCA, IA_CPU_ANY}, {"DEY", IA_MODE_IMP, 0x88, IA_CPU_ANY},
    // EOR
    {"EOR", IA_MODE_INDX, 0x41, IA_CPU_ANY}, {"EOR", IA_MODE_ZP, 0x45, IA_CPU_ANY},
    {"EOR", IA_MODE_IMM, 0x49, IA_CPU_ANY}, {"EOR", IA_MODE_ABS, 0x4D, IA_CPU_ANY},
    {"EOR", IA_MODE_INDY, 0x51, IA_CPU_ANY}, {"EOR", IA_MODE_ZPX, 0x55, IA_CPU_ANY},
    {"EOR", IA_MODE_ABSY, 0x59, IA_CPU_ANY}, {"EOR", IA_MODE_ABSX, 0x5D, IA_CPU_ANY},
    {"EOR", IA_MODE_ZPIND, 0x52, IA_CPU_65C02},
    // INC, INX, INY
    {"INC", IA_MODE_ZP, 0xE6, IA_CPU_ANY}, {"INC", IA_MODE_ZPX, 0xF6, IA_CPU_ANY},
    {"INC", IA_MODE_ABS, 0xEE, IA_CPU_ANY}, {"INC", IA_MODE_ABSX, 0xFE, IA_CPU_ANY},
    {"INC", IA_MODE_ACC, 0x1A, IA_CPU_65C02},
    {"INX", IA_MODE_IMP, 0xE8, IA_CPU_ANY}, {"INY", IA_MODE_IMP, 0xC8, IA_CPU_ANY},
    // JMP, JSR
    {"JMP", IA_MODE_ABS, 0x4C, IA_CPU_ANY}, {"JMP", IA_MODE_IND, 0x6C, IA_CPU_ANY},
    {"JMP", IA_MODE_ABSINDX, 0x7C, IA_CPU_65C02},
    {"JSR", IA_MODE_ABS, 0x20, IA_CPU_ANY},
    // LDA
    {"LDA", IA_MODE_INDX, 0xA1, IA_CPU_ANY}, {"LDA", IA_MODE_ZP, 0xA5, IA_CPU_ANY},
    {"LDA", IA_MODE_IMM, 0xA9, IA_CPU_ANY}, {"LDA", IA_MODE_ABS, 0xAD, IA_CPU_ANY},
    {"LDA", IA_MODE_INDY, 0xB1, IA_CPU_ANY}, {"LDA", IA_MODE_ZPX, 0xB5, IA_CPU_ANY},
    {"LDA", IA_MODE_ABSY, 0xB9, IA_CPU_ANY}, {"LDA", IA_MODE_ABSX, 0xBD, IA_CPU_ANY},
    {"LDA", IA_MODE_ZPIND, 0xB2, IA_CPU_65C02},
    // LDX, LDY
    {"LDX", IA_MODE_IMM, 0xA2, IA_CPU_ANY}, {"LDX", IA_MODE_ZP, 0xA6, IA_CPU_ANY},
    {"LDX", IA_MODE_ZPY, 0xB6, IA_CPU_ANY}, {"LDX", IA_MODE_ABS, 0xAE, IA_CPU_ANY},
    {"LDX", IA_MODE_ABSY, 0xBE, IA_CPU_ANY},
    {"LDY", IA_MODE_IMM, 0xA0, IA_CPU_ANY}, {"LDY", IA_MODE_ZP, 0xA4, IA_CPU_ANY},
    {"LDY", IA_MODE_ZPX, 0xB4, IA_CPU_ANY}, {"LDY", IA_MODE_ABS, 0xAC, IA_CPU_ANY},
    {"LDY", IA_MODE_ABSX, 0xBC, IA_CPU_ANY},
    // LSR
    {"LSR", IA_MODE_ACC, 0x4A, IA_CPU_ANY}, {"LSR", IA_MODE_ZP, 0x46, IA_CPU_ANY},
    {"LSR", IA_MODE_ZPX, 0x56, IA_CPU_ANY}, {"LSR", IA_MODE_ABS, 0x4E, IA_CPU_ANY},
    {"LSR", IA_MODE_ABSX, 0x5E, IA_CPU_ANY},
    // NOP
    {"NOP", IA_MODE_IMP, 0xEA, IA_CPU_ANY},
    // ORA
    {"ORA", IA_MODE_INDX, 0x01, IA_CPU_ANY}, {"ORA", IA_MODE_ZP, 0x05, IA_CPU_ANY},
    {"ORA", IA_MODE_IMM, 0x09, IA_CPU_ANY}, {"ORA", IA_MODE_ABS, 0x0D, IA_CPU_ANY},
    {"ORA", IA_MODE_INDY, 0x11, IA_CPU_ANY}, {"ORA", IA_MODE_ZPX, 0x15, IA_CPU_ANY},
    {"ORA", IA_MODE_ABSY, 0x19, IA_CPU_ANY}, {"ORA", IA_MODE_ABSX, 0x1D, IA_CPU_ANY},
    {"ORA", IA_MODE_ZPIND, 0x12, IA_CPU_65C02},
    // Stack, PHX/PLX/PHY/PLY
    {"PHA", IA_MODE_IMP, 0x48, IA_CPU_ANY}, {"PHP", IA_MODE_IMP, 0x08, IA_CPU_ANY},
    {"PLA", IA_MODE_IMP, 0x68, IA_CPU_ANY}, {"PLP", IA_MODE_IMP, 0x28, IA_CPU_ANY},
    {"PHX", IA_MODE_IMP, 0xDA, IA_CPU_65C02}, {"PLX", IA_MODE_IMP, 0xFA, IA_CPU_65C02},
    {"PHY", IA_MODE_IMP, 0x5A, IA_CPU_65C02}, {"PLY", IA_MODE_IMP, 0x7A, IA_CPU_65C02},
    // ROL, ROR, RTI, RTS
    {"ROL", IA_MODE_ACC, 0x2A, IA_CPU_ANY}, {"ROL", IA_MODE_ZP, 0x26, IA_CPU_ANY},
    {"ROL", IA_MODE_ZPX, 0x36, IA_CPU_ANY}, {"ROL", IA_MODE_ABS, 0x2E, IA_CPU_ANY},
    {"ROL", IA_MODE_ABSX, 0x3E, IA_CPU_ANY},
    {"ROR", IA_MODE_ACC, 0x6A, IA_CPU_ANY}, {"ROR", IA_MODE_ZP, 0x66, IA_CPU_ANY},
    {"ROR", IA_MODE_ZPX, 0x76, IA_CPU_ANY}, {"ROR", IA_MODE_ABS, 0x6E, IA_CPU_ANY},
    {"ROR", IA_MODE_ABSX, 0x7E, IA_CPU_ANY},
    {"RTI", IA_MODE_IMP, 0x40, IA_CPU_ANY}, {"RTS", IA_MODE_IMP, 0x60, IA_CPU_ANY},
    // SBC
    {"SBC", IA_MODE_INDX, 0xE1, IA_CPU_ANY}, {"SBC", IA_MODE_ZP, 0xE5, IA_CPU_ANY},
    {"SBC", IA_MODE_IMM, 0xE9, IA_CPU_ANY}, {"SBC", IA_MODE_ABS, 0xED, IA_CPU_ANY},
    {"SBC", IA_MODE_INDY, 0xF1, IA_CPU_ANY}, {"SBC", IA_MODE_ZPX, 0xF5, IA_CPU_ANY},
    {"SBC", IA_MODE_ABSY, 0xF9, IA_CPU_ANY}, {"SBC", IA_MODE_ABSX, 0xFD, IA_CPU_ANY},
    {"SBC", IA_MODE_ZPIND, 0xF2, IA_CPU_65C02},
    // STA
    {"STA", IA_MODE_INDX, 0x81, IA_CPU_ANY}, {"STA", IA_MODE_ZP, 0x85, IA_CPU_ANY},
    {"STA", IA_MODE_ABS, 0x8D, IA_CPU_ANY}, {"STA", IA_MODE_INDY, 0x91, IA_CPU_ANY},
    {"STA", IA_MODE_ZPX, 0x95, IA_CPU_ANY}, {"STA", IA_MODE_ABSY, 0x99, IA_CPU_ANY},
    {"STA", IA_MODE_ABSX, 0x9D, IA_CPU_ANY}, {"STA", IA_MODE_ZPIND, 0x92, IA_CPU_65C02},
    // STX, STY, STZ
    {"STX", IA_MODE_ZP, 0x86, IA_CPU_ANY}, {"STX", IA_MODE_ZPY, 0x96, IA_CPU_ANY},
    {"STX", IA_MODE_ABS, 0x8E, IA_CPU_ANY},
    {"STY", IA_MODE_ZP, 0x84, IA_CPU_ANY}, {"STY", IA_MODE_ZPX, 0x94, IA_CPU_ANY},
    {"STY", IA_MODE_ABS, 0x8C, IA_CPU_ANY},
    {"STZ", IA_MODE_ZP, 0x64, IA_CPU_65C02}, {"STZ", IA_MODE_ZPX, 0x74, IA_CPU_65C02},
    {"STZ", IA_MODE_ABS, 0x9C, IA_CPU_65C02}, {"STZ", IA_MODE_ABSX, 0x9E, IA_CPU_65C02},
    // Transfers
    {"TAX", IA_MODE_IMP, 0xAA, IA_CPU_ANY}, {"TAY", IA_MODE_IMP, 0xA8, IA_CPU_ANY},
    {"TSX", IA_MODE_IMP, 0xBA, IA_CPU_ANY}, {"TXA", IA_MODE_IMP, 0x8A, IA_CPU_ANY},
    {"TXS", IA_MODE_IMP, 0x9A, IA_CPU_ANY}, {"TYA", IA_MODE_IMP, 0x98, IA_CPU_ANY},
    // TSB, TRB
    {"TSB", IA_MODE_ZP, 0x04, IA_CPU_65C02}, {"TSB", IA_MODE_ABS, 0x0C, IA_CPU_65C02},
    {"TRB", IA_MODE_ZP, 0x14, IA_CPU_65C02}, {"TRB", IA_MODE_ABS, 0x1C, IA_CPU_65C02},
};


typedef struct {
    char name[64];
    char full[140];
    int64_t val;
    bool is_equ;
    bool defined;
} ia6502_loc_t;

typedef struct {
    t6502_ctx_t *c;
    int block_id;
    char prefix[64];
    ia6502_loc_t *locs;
    int nloc, cap_loc;
} ia6502_t;

typedef struct {
    ia6502_t *ia;
    const char *p;
    int line;
} ia6502_ep_t;

typedef struct {
    bool has_sym;
    char sym[140];
    int64_t val;
    int pp; // 0=なし, 1=< (下位), 2=> (上位)
} ia6502_expr_t;

static bool ia6502_is_ident_start(int ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
           ch == '_' || ch == '.' || ch == '@' || ch == '?';
}
static bool ia6502_is_ident_char(int ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
           (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '@' ||
           ch == '?' || ch == '$';
}
static const char *ia6502_skip_ws(const char *p) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
    return p;
}
static char *ia6502_trim(char *s) {
    while (*s && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
        s[--n] = '\0';
    return s;
}
static bool ia6502_ci_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        unsigned char x = (unsigned char)*a++, y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}

static ia6502_loc_t *ia6502_loc_find(ia6502_t *ia, const char *name) {
    for (int i = 0; i < ia->nloc; i++)
        if (strcmp(ia->locs[i].name, name) == 0) return &ia->locs[i];
    return NULL;
}
static ia6502_loc_t *ia6502_loc_add(ia6502_t *ia, const char *name) {
    ia6502_loc_t *e = ia6502_loc_find(ia, name);
    if (e) return e;
    if (ia->nloc >= ia->cap_loc) {
        int nc = ia->cap_loc ? ia->cap_loc * 2 : 16;
        ia6502_loc_t *nl = (ia6502_loc_t *)realloc(ia->locs, (size_t)nc * sizeof(*nl));
        if (!nl) return NULL;
        ia->locs = nl;
        ia->cap_loc = nc;
    }
    e = &ia->locs[ia->nloc++];
    memset(e, 0, sizeof *e);
    snprintf(e->name, sizeof e->name, "%.63s", name);
    snprintf(e->full, sizeof e->full, "%s%s", ia->prefix, e->name);
    return e;
}

// その行がアセンブリの文として始まりそうか（; を命令区切りにするかコメントにするかの判定）
static bool ia6502_word_is_directive(const char *w) {
    static const char *const ds[] = {
        "byte", "db", "word", "dw", "ascii", "asciiz", "asciz", "string",
        "fill", "space", "skip", "zero", "resb", "align", "balign", "p2align",
        "equ", "set", "bss", "zp", "org", "section", "text", "data", "code",
        "global", "globl", NULL
    };
    for (int i = 0; ds[i]; i++) if (ia6502_ci_eq(w, ds[i])) return true;
    return false;
}
static bool ia6502_word_is_mnem(const char *w) {
    for (unsigned i = 0; i < sizeof k_ia6502_ops / sizeof k_ia6502_ops[0]; i++)
        if (ia6502_ci_eq(w, k_ia6502_ops[i].mnem)) return true;
    return false;
}
static bool ia6502_looks_like_line(const char *s) {
    s = ia6502_skip_ws(s);
    if (!*s) return false;
    if (*s == '.') return true;
    if (!ia6502_is_ident_start((unsigned char)*s)) return false;
    char w[32];
    int n = 0;
    const char *p = s;
    while (ia6502_is_ident_char((unsigned char)*p) && n < 31) w[n++] = *p++;
    w[n] = '\0';
    const char *q = ia6502_skip_ws(p);
    if (*q == ':') return true;
    if (*q == '=' && q[1] != '=') return true;
    if (ia6502_ci_eq(q, "equ") || ia6502_ci_eq(q, "equ ") ||
        ia6502_ci_eq(q, "set"))
        return true;
    if ((ia6502_word_is_directive(w) && !ia6502_ci_eq(w, "set") &&
         !ia6502_ci_eq(w, "equ")) || ia6502_word_is_mnem(w)) return true;
    // NAME equ expr の形
    if (q > p) {
        char w2[32];
        int m = 0;
        const char *r = q;
        while (ia6502_is_ident_char((unsigned char)*r) && m < 31) w2[m++] = *r++;
        w2[m] = '\0';
        if (ia6502_ci_eq(w2, "equ")) return true;
    }
    return false;
}

// 同じ asm 文字列の中で定義されるラベルを先に集める（前方参照のため）
static void ia6502_prescan_labels(ia6502_t *ia, const char *text) {
    const char *p = text;
    bool line_start = true;
    while (*p) {
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (*p) {
                if (*p == '\\' && p[1]) { p += 2; continue; }
                if (*p == q) { p++; break; }
                p++;
            }
            line_start = false;
            continue;
        }
        if (*p == '\\' && p[1]) { p += 2; line_start = false; continue; }
        if (*p == '\n' || *p == ';') { p++; line_start = true; continue; }
        if (*p == '/' && p[1] == '/') {
            while (*p && *p != '\n') p++;
            continue;
        }
        if (line_start) {
            p = ia6502_skip_ws(p);
            if (!*p) break;
            if (ia6502_is_ident_start((unsigned char)*p)) {
                const char *st = p;
                while (ia6502_is_ident_char((unsigned char)*p)) p++;
                int len = (int)(p - st);
                const char *q = ia6502_skip_ws(p);
                if (*q == ':' && len > 0 && len < 64) {
                    char nm[64];
                    memcpy(nm, st, (size_t)len);
                    nm[len] = '\0';
                    ia6502_loc_add(ia, nm);
                    p = q + 1;
                    // 同じ行に続くラベルも見る
                    continue;
                }
                // ラベルではなかった: 語の後ろから外側のループで続きを読む
                p = q;
                line_start = false;
                if (!*p) break;
                continue;
            }
            line_start = false;
        }
        p++;
    }
}

// ---- 式（定数・シンボル + 加数・< / > のバイト指定）----
static ia6502_expr_t ia6502_expr_const(int64_t v) {
    ia6502_expr_t e;
    memset(&e, 0, sizeof e);
    e.val = v;
    return e;
}
static ia6502_expr_t ia6502_expr_sym(const char *sym, int64_t add) {
    ia6502_expr_t e;
    memset(&e, 0, sizeof e);
    e.has_sym = true;
    snprintf(e.sym, sizeof e.sym, "%s", sym);
    e.val = add;
    return e;
}
static ia6502_expr_t ia6502_ep_or(ia6502_ep_t *ep);

static int ia6502_ep_escape(ia6502_ep_t *ep) {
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
            int d = isdigit((unsigned char)h) ? h - '0' :
                    (tolower((unsigned char)h) - 'a' + 10);
            v = v * 16 + d;
            nd++;
        }
        return nd ? v : 'x';
    }
    default: return (unsigned char)ch;
    }
}

static ia6502_expr_t ia6502_ep_primary(ia6502_ep_t *ep) {
    ep->p = ia6502_skip_ws(ep->p);
    const char *p = ep->p;
    if (*p == '(') {
        ep->p++;
        ia6502_expr_t v = ia6502_ep_or(ep);
        ep->p = ia6502_skip_ws(ep->p);
        if (*ep->p == ')') ep->p++;
        return v;
    }
    if (*p == '\'') {
        ep->p++;
        int ch = ia6502_ep_escape(ep);
        if (*ep->p == '\'') ep->p++;
        return ia6502_expr_const(ch);
    }
    if (*p == '*') {
        ep->p++;
        return ia6502_expr_const((int64_t)ep->ia->c->img.len);
    }
    if (*p == '$') {
        const char *q = p + 1;
        if (!isxdigit((unsigned char)*q)) return ia6502_expr_const(0);
        uint64_t v = 0;
        while (isxdigit((unsigned char)*q)) {
            char h = *q++;
            int d = isdigit((unsigned char)h) ? h - '0' :
                    (tolower((unsigned char)h) - 'a' + 10);
            v = v * 16u + (uint64_t)d;
        }
        ep->p = q;
        return ia6502_expr_const((int64_t)v);
    }
    if (*p == '%' && (p[1] == '0' || p[1] == '1')) {
        const char *q = p + 1;
        uint64_t v = 0;
        while (*q == '0' || *q == '1') {
            v = v * 2u + (uint64_t)(*q - '0');
            q++;
        }
        ep->p = q;
        return ia6502_expr_const((int64_t)v);
    }
    if (isdigit((unsigned char)*p)) {
        const char *q = p;
        uint64_t v = 0;
        if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
            q += 2;
            while (isxdigit((unsigned char)*q)) {
                char h = *q++;
                int d = isdigit((unsigned char)h) ? h - '0' :
                        (tolower((unsigned char)h) - 'a' + 10);
                v = v * 16u + (uint64_t)d;
            }
        } else if (q[0] == '0' && (q[1] == 'b' || q[1] == 'B')) {
            q += 2;
            while (*q == '0' || *q == '1') v = v * 2u + (uint64_t)(*q++ - '0');
        } else if (q[0] == '0' && (q[1] == 'o' || q[1] == 'O')) {
            q += 2;
            while (*q >= '0' && *q <= '7') v = v * 8u + (uint64_t)(*q++ - '0');
        } else {
            while (isdigit((unsigned char)*q)) v = v * 10u + (uint64_t)(*q++ - '0');
        }
        ep->p = q;
        return ia6502_expr_const((int64_t)v);
    }
    if (ia6502_is_ident_start((unsigned char)*p)) {
        const char *st = p;
        while (ia6502_is_ident_char((unsigned char)*p)) p++;
        int len = (int)(p - st);
        char nm[128];
        if (len >= (int)sizeof nm) len = (int)sizeof nm - 1;
        memcpy(nm, st, (size_t)len);
        nm[len] = '\0';
        ep->p = p;
        return ia6502_expr_sym(nm, 0);
    }
    // 解析できない文字は進めずに 0（呼び出し側でエラーにする）
    if (*p) ep->p++;
    return ia6502_expr_const(0);
}

static ia6502_expr_t ia6502_ep_unary(ia6502_ep_t *ep) {
    ep->p = ia6502_skip_ws(ep->p);
    if (*ep->p == '+') { ep->p++; return ia6502_ep_unary(ep); }
    if (*ep->p == '-') {
        ep->p++;
        ia6502_expr_t v = ia6502_ep_unary(ep);
        if (!v.has_sym) v.val = -v.val;
        return v;
    }
    if (*ep->p == '~') {
        ep->p++;
        ia6502_expr_t v = ia6502_ep_unary(ep);
        if (!v.has_sym) v.val = (v.val ^ 0xFF) & 0xFFFF;
        return v;
    }
    return ia6502_ep_primary(ep);
}
static bool ia6502_const2(const ia6502_expr_t *a, const ia6502_expr_t *b,
                          int64_t *out) {
    if (a->has_sym || b->has_sym) return false;
    *out = 0;
    return true;
}
static ia6502_expr_t ia6502_ep_mul(ia6502_ep_t *ep) {
    ia6502_expr_t v = ia6502_ep_unary(ep);
    for (;;) {
        ep->p = ia6502_skip_ws(ep->p);
        char op = *ep->p;
        if (op != '*' && op != '/' && op != '%') break;
        if (op == '*' && ep->p[1] == '*') break;
        ep->p++;
        ia6502_expr_t r = ia6502_ep_unary(ep);
        int64_t x = 0, y = 0;
        if (ia6502_const2(&v, &r, &x)) {
            y = r.val;
            if ((op == '/' || op == '%') && y == 0) { v = ia6502_expr_const(0); continue; }
            if (op == '*') v = ia6502_expr_const(v.val * r.val);
            else if (op == '/') v = ia6502_expr_const(v.val / r.val);
            else v = ia6502_expr_const(v.val % r.val);
        } else {
            v = ia6502_expr_const(0);
        }
    }
    return v;
}
static ia6502_expr_t ia6502_ep_add(ia6502_ep_t *ep) {
    ia6502_expr_t v = ia6502_ep_mul(ep);
    for (;;) {
        ep->p = ia6502_skip_ws(ep->p);
        char op = *ep->p;
        if (op != '+' && op != '-') break;
        ep->p++;
        ia6502_expr_t r = ia6502_ep_mul(ep);
        if (!v.has_sym && !r.has_sym) {
            v.val = (op == '+') ? v.val + r.val : v.val - r.val;
        } else if (op == '+' && !v.has_sym && r.has_sym) {
            r.val += v.val; v = r;
        } else if (op == '+' && v.has_sym && !r.has_sym) {
            v.val += r.val;
        } else if (op == '-' && v.has_sym && !r.has_sym) {
            v.val -= r.val;
        } else if (op == '-' && v.has_sym && r.has_sym &&
                   strcmp(v.sym, r.sym) == 0) {
            v = ia6502_expr_const(v.val - r.val);
        } else {
            v = ia6502_expr_const(0);
        }
    }
    return v;
}
static ia6502_expr_t ia6502_ep_shift(ia6502_ep_t *ep) {
    ia6502_expr_t v = ia6502_ep_add(ep);
    for (;;) {
        ep->p = ia6502_skip_ws(ep->p);
        int op = 0;
        if (ep->p[0] == '<' && ep->p[1] == '<') op = 1;
        else if (ep->p[0] == '>' && ep->p[1] == '>') op = 2;
        else break;
        ep->p += 2;
        ia6502_expr_t r = ia6502_ep_add(ep);
        if (!v.has_sym && !r.has_sym) {
            unsigned sh = (unsigned)(r.val & 63);
            if (op == 1) v.val = (int64_t)((uint64_t)v.val << sh);
            else v.val = (int64_t)((uint64_t)v.val >> sh);
        } else v = ia6502_expr_const(0);
    }
    return v;
}
static ia6502_expr_t ia6502_ep_and(ia6502_ep_t *ep) {
    ia6502_expr_t v = ia6502_ep_shift(ep);
    for (;;) {
        ep->p = ia6502_skip_ws(ep->p);
        if (ep->p[0] != '&' || ep->p[1] == '&') break;
        ep->p++;
        ia6502_expr_t r = ia6502_ep_shift(ep);
        if (!v.has_sym && !r.has_sym) v.val &= r.val;
        else v = ia6502_expr_const(0);
    }
    return v;
}
static ia6502_expr_t ia6502_ep_xor(ia6502_ep_t *ep) {
    ia6502_expr_t v = ia6502_ep_and(ep);
    for (;;) {
        ep->p = ia6502_skip_ws(ep->p);
        if (*ep->p != '^') break;
        ep->p++;
        ia6502_expr_t r = ia6502_ep_and(ep);
        if (!v.has_sym && !r.has_sym) v.val ^= r.val;
        else v = ia6502_expr_const(0);
    }
    return v;
}
static ia6502_expr_t ia6502_ep_or(ia6502_ep_t *ep) {
    ia6502_expr_t v = ia6502_ep_xor(ep);
    for (;;) {
        ep->p = ia6502_skip_ws(ep->p);
        if (ep->p[0] != '|' || ep->p[1] == '|') break;
        ep->p++;
        ia6502_expr_t r = ia6502_ep_xor(ep);
        if (!v.has_sym && !r.has_sym) v.val |= r.val;
        else v = ia6502_expr_const(0);
    }
    return v;
}

static bool ia6502_parse_expr(ia6502_t *ia, const char *s, int line,
                              ia6502_expr_t *out) {
    const char *p = ia6502_skip_ws(s);
    int pp = 0;
    if ((*p == '<' || *p == '>') && p[1] != *p) {
        pp = (*p == '<') ? 1 : 2;
        p++;
    }
    ia6502_ep_t ep;
    ep.ia = ia;
    ep.p = p;
    ep.line = line;
    ia6502_expr_t v = ia6502_ep_or(&ep);
    ep.p = ia6502_skip_ws(ep.p);
    if (*ep.p != '\0') {
        t6502_err(ia->c->diag, line, "6502 inline asm: unexpected text '%s' in expression", ep.p);
        return false;
    }
    v.pp = pp;
    *out = v;
    return true;
}

static int64_t ia6502_apply_pp(const ia6502_expr_t *e, int64_t v) {
    if (e->pp == 1) return (int64_t)((uint32_t)v & 0xFFu);
    if (e->pp == 2) return (int64_t)(((uint32_t)v >> 8) & 0xFFu);
    return v;
}

// 式に現れる名前を、この asm ブロックのラベル／equ に解決する。
// 外部シンボルはそのまま返す。
static bool ia6502_resolve_expr_names(ia6502_t *ia, ia6502_expr_t *e) {
    if (!e->has_sym) return true;
    ia6502_loc_t *l = ia6502_loc_find(ia, e->sym);
    if (!l) {
        // 既知の組み込み関数を asm から呼んだ場合に実行時関数を出す
        if (e->sym[0]) mark_builtin(ia->c, e->sym);
        return true;
    }
    if (l->is_equ) {
        e->has_sym = false;
        e->val = l->val + e->val;
        return true;
    }
    snprintf(e->sym, sizeof e->sym, "%s", l->full);
    return true;
}

static const ia6502_op_t *ia6502_find_op(const char *mnem, int mode, int cpu,
                                         bool *needs65) {
    if (needs65) *needs65 = false;
    for (unsigned i = 0; i < sizeof k_ia6502_ops / sizeof k_ia6502_ops[0]; i++) {
        const ia6502_op_t *o = &k_ia6502_ops[i];
        if (!ia6502_ci_eq(o->mnem, mnem) || o->mode != mode) continue;
        if (o->cpu == IA_CPU_65C02 && cpu != CPU_65C02) {
            if (needs65) *needs65 = true;
            continue;
        }
        return o;
    }
    return NULL;
}
static bool ia6502_mode_exists(const char *mnem, int mode) {
    for (unsigned i = 0; i < sizeof k_ia6502_ops / sizeof k_ia6502_ops[0]; i++)
        if (k_ia6502_ops[i].mode == mode && ia6502_ci_eq(k_ia6502_ops[i].mnem, mnem))
            return true;
    return false;
}
static bool ia6502_mnem_exists(const char *mnem) {
    for (unsigned i = 0; i < sizeof k_ia6502_ops / sizeof k_ia6502_ops[0]; i++)
        if (ia6502_ci_eq(k_ia6502_ops[i].mnem, mnem)) return true;
    return false;
}

// ---- オペランド ---- 
typedef enum {
    IA_FORM_NONE = 0, IA_FORM_ACC, IA_FORM_IMM, IA_FORM_EXPR, IA_FORM_X,
    IA_FORM_Y, IA_FORM_PAREN, IA_FORM_PAREN_X, IA_FORM_PAREN_Y
} ia6502_form_t;

static int ia6502_find_matching_paren(const char *s) {
    int depth = 0;
    bool inq = false; char q = 0;
    for (int i = 0; s[i]; i++) {
        char ch = s[i];
        if (inq) {
            if (ch == '\\' && s[i + 1]) { i++; continue; }
            if (ch == q) inq = false;
            continue;
        }
        if (ch == '"' || ch == '\'') { inq = true; q = ch; continue; }
        if (ch == '(') depth++;
        else if (ch == ')') {
            depth--;
            if (depth == 0) return i;
        }
    }
    return -1;
}
static int ia6502_find_comma(const char *s) {
    int depth = 0;
    bool inq = false; char q = 0;
    for (int i = 0; s[i]; i++) {
        char ch = s[i];
        if (inq) {
            if (ch == '\\' && s[i + 1]) { i++; continue; }
            if (ch == q) inq = false;
            continue;
        }
        if (ch == '"' || ch == '\'') { inq = true; q = ch; continue; }
        if (ch == '(') depth++;
        else if (ch == ')') { if (depth > 0) depth--; }
        else if (ch == ',' && depth == 0) return i;
    }
    return -1;
}

static bool ia6502_parse_operand(ia6502_t *ia, const char *rest, int line,
                                 ia6502_form_t *form, ia6502_expr_t *expr) {
    *form = IA_FORM_NONE;
    memset(expr, 0, sizeof *expr);
    char *raw = (char *)malloc(strlen(rest) + 1);
    if (!raw) return false;
    strcpy(raw, rest);
    char *buf = ia6502_trim(raw);
    if (!*buf) { free(raw); return true; }
    if (ia6502_ci_eq(buf, "A")) { *form = IA_FORM_ACC; free(raw); return true; }
    if (buf[0] == '#') {
        const char *es = ia6502_skip_ws(buf + 1);
        *form = IA_FORM_IMM;
        bool ok = ia6502_parse_expr(ia, es, line, expr);
        free(raw);
        return ok;
    }
    if (buf[0] == '(') {
        int close = ia6502_find_matching_paren(buf);
        if (close > 0) {
            char *after = (char *)ia6502_skip_ws(buf + close + 1);
            if (*after == '\0' || *after == ',') {
                char saved = buf[close];
                buf[close] = '\0';
                const char *inside = ia6502_skip_ws(buf + 1);
                char *ic = (char *)malloc(strlen(inside) + 1);
                if (!ic) { free(raw); return false; }
                strcpy(ic, inside);
                buf[close] = saved;
                bool ok = true;
                if (*after == '\0') {
                    int comma = ia6502_find_comma(ic);
                    if (comma >= 0) {
                        ic[comma] = '\0';
                        const char *left = ia6502_skip_ws(ic);
                        const char *right = ia6502_skip_ws(ic + comma + 1);
                        if (ia6502_find_comma(right) >= 0 || !ia6502_ci_eq(right, "X")) {
                            t6502_err(ia->c->diag, line, "6502 inline asm: expected X in indirect indexed address");
                            ok = false;
                        } else {
                            *form = IA_FORM_PAREN_X;
                            ok = ia6502_parse_expr(ia, left, line, expr);
                        }
                    } else {
                        *form = IA_FORM_PAREN;
                        ok = ia6502_parse_expr(ia, ic, line, expr);
                    }
                } else {
                    const char *idx = ia6502_skip_ws(after + 1);
                    if (ia6502_find_comma(ic) >= 0) {
                        t6502_err(ia->c->diag, line, "6502 inline asm: invalid indirect address");
                        ok = false;
                    } else if (!ia6502_ci_eq(idx, "Y")) {
                        t6502_err(ia->c->diag, line, "6502 inline asm: expected Y after (address)");
                        ok = false;
                    } else {
                        *form = IA_FORM_PAREN_Y;
                        ok = ia6502_parse_expr(ia, ic, line, expr);
                    }
                }
                free(ic);
                free(raw);
                return ok;
            }
        }
    }
    int comma = ia6502_find_comma(buf);
    if (comma >= 0) {
        buf[comma] = '\0';
        char *left = ia6502_trim(buf);
        const char *right = ia6502_skip_ws(buf + comma + 1);
        if (ia6502_find_comma(right) >= 0 || !*left) {
            t6502_err(ia->c->diag, line, "6502 inline asm: invalid indexed operand");
            free(raw); return false;
        }
        if (ia6502_ci_eq(right, "X")) *form = IA_FORM_X;
        else if (ia6502_ci_eq(right, "Y")) *form = IA_FORM_Y;
        else {
            t6502_err(ia->c->diag, line, "6502 inline asm: expected X or Y after comma");
            free(raw); return false;
        }
        bool ok = ia6502_parse_expr(ia, left, line, expr);
        free(raw);
        return ok;
    }
    *form = IA_FORM_EXPR;
    bool ok = ia6502_parse_expr(ia, buf, line, expr);
    free(raw);
    return ok;
}

// ---- 書き出し ----
static bool ia6502_emit8(ia6502_t *ia, ia6502_expr_t *e, bool zp_context, int line) {
    t6502_ctx_t *c = ia->c;
    if (!ia6502_resolve_expr_names(ia, e)) return false;
    if (!e->has_sym) {
        int64_t v = ia6502_apply_pp(e, e->val);
        if (e->pp == 0 && (v < -128 || v > 255)) {
            t6502_err(c->diag, line, "6502 inline asm: 8-bit value %lld is out of range", (long long)v);
            return false;
        }
        if (zp_context && v < 0) {
            t6502_err(c->diag, line, "6502 inline asm: zero-page address is out of range");
            return false;
        }
        // 補助ルーチンの文では、ゼロページの番地もローダーにずらしてもらう
        if (zp_context && c->asm_zp) emit_zp_operand(c, (uint8_t)(v & 0xFF));
        else b8(&c->img, (uint8_t)(v & 0xFF));
        return true;
    }
    if (e->pp == 1) { emit_imm_lo(c, e->sym, (int32_t)e->val); return true; }
    if (e->pp == 2) { emit_imm_hi(c, e->sym, (int32_t)e->val); return true; }
    t6502_err(c->diag, line,
              "6502 inline asm: address symbol '%s' needs < or > in an 8-bit value",
              e->sym);
    return false;
}
static bool ia6502_emit16(ia6502_t *ia, ia6502_expr_t *e, int line) {
    t6502_ctx_t *c = ia->c;
    if (!ia6502_resolve_expr_names(ia, e)) return false;
    if (!e->has_sym) {
        int64_t v = ia6502_apply_pp(e, e->val);
        if (v < -32768 || v > 65535) {
            t6502_err(c->diag, line, "6502 inline asm: 16-bit value %lld is out of range", (long long)v);
            return false;
        }
        if (c->asm_zp && (v >= 0) && (v <= 255)) emit_zp_operand(c, (uint8_t)v); // JMP (zp)
        else b8(&c->img, (uint8_t)(v & 0xFF));
        b8(&c->img, (uint8_t)((v >> 8) & 0xFF));
        return true;
    }
    if (e->pp == 1) { emit_imm_lo(c, e->sym, (int32_t)e->val); b8(&c->img, 0); return true; }
    if (e->pp == 2) { b8(&c->img, 0); emit_imm_hi(c, e->sym, (int32_t)e->val); return true; }
    emit_abs16(c, e->sym, (int32_t)e->val);
    return true;
}

static bool ia6502_emit_insn(t6502_ctx_t *c, ia6502_t *ia, const char *mnem,
                             const char *rest, int line) {
    ia6502_form_t form;
    ia6502_expr_t expr;
    if (!ia6502_parse_operand(ia, rest, line, &form, &expr)) return false;
    if (!ia6502_resolve_expr_names(ia, &expr)) return false;
    if (!ia6502_mnem_exists(mnem)) {
        t6502_err(c->diag, line, "6502 inline asm: unknown instruction '%s'", mnem);
        return false;
    }
    int mode = IA_MODE_IMP;
    if (ia6502_mode_exists(mnem, IA_MODE_REL)) {
        if (form != IA_FORM_EXPR) {
            t6502_err(c->diag, line, "6502 inline asm: branch needs a label target");
            return false;
        }
        if (expr.pp != 0) {
            t6502_err(c->diag, line, "6502 inline asm: branch target cannot be < or >");
            return false;
        }
        mode = IA_MODE_REL;
    } else {
        bool is_zp = false;
        if (!expr.has_sym) {
            int64_t cv = ia6502_apply_pp(&expr, expr.val);
            if (cv >= 0 && cv <= 255) is_zp = true;
        }
        switch (form) {
        case IA_FORM_NONE:
            if (ia6502_mode_exists(mnem, IA_MODE_IMP)) mode = IA_MODE_IMP;
            else if (ia6502_mode_exists(mnem, IA_MODE_ACC)) mode = IA_MODE_ACC;
            else {
                t6502_err(c->diag, line, "6502 inline asm: '%s' needs an operand", mnem);
                return false;
            }
            break;
        case IA_FORM_ACC: mode = IA_MODE_ACC; break;
        case IA_FORM_IMM: mode = IA_MODE_IMM; break;
        case IA_FORM_PAREN:
            if (ia6502_mode_exists(mnem, IA_MODE_IND)) mode = IA_MODE_IND;
            else if (ia6502_mode_exists(mnem, IA_MODE_ZPIND)) mode = IA_MODE_ZPIND;
            else {
                t6502_err(c->diag, line, "6502 inline asm: invalid addressing mode for '%s'", mnem);
                return false;
            }
            break;
        case IA_FORM_PAREN_X:
            if (ia6502_mode_exists(mnem, IA_MODE_ABSINDX) &&
                !ia6502_mode_exists(mnem, IA_MODE_INDX))
                mode = IA_MODE_ABSINDX;
            else mode = IA_MODE_INDX;
            break;
        case IA_FORM_PAREN_Y: mode = IA_MODE_INDY; break;
        case IA_FORM_EXPR:
            if (is_zp && ia6502_mode_exists(mnem, IA_MODE_ZP)) mode = IA_MODE_ZP;
            else if (ia6502_mode_exists(mnem, IA_MODE_ABS)) mode = IA_MODE_ABS;
            else if (ia6502_mode_exists(mnem, IA_MODE_ZP)) mode = IA_MODE_ZP;
            else {
                t6502_err(c->diag, line, "6502 inline asm: invalid addressing mode for '%s'", mnem);
                return false;
            }
            break;
        case IA_FORM_X:
            if (is_zp && ia6502_mode_exists(mnem, IA_MODE_ZPX)) mode = IA_MODE_ZPX;
            else if (ia6502_mode_exists(mnem, IA_MODE_ABSX)) mode = IA_MODE_ABSX;
            else if (ia6502_mode_exists(mnem, IA_MODE_ZPX)) mode = IA_MODE_ZPX;
            else {
                t6502_err(c->diag, line, "6502 inline asm: invalid addressing mode for '%s'", mnem);
                return false;
            }
            break;
        case IA_FORM_Y:
            if (is_zp && ia6502_mode_exists(mnem, IA_MODE_ZPY)) mode = IA_MODE_ZPY;
            else if (ia6502_mode_exists(mnem, IA_MODE_ABSY)) mode = IA_MODE_ABSY;
            else if (ia6502_mode_exists(mnem, IA_MODE_ZPY)) mode = IA_MODE_ZPY;
            else {
                t6502_err(c->diag, line, "6502 inline asm: invalid addressing mode for '%s'", mnem);
                return false;
            }
            break;
        }
    }
    bool needs65 = false;
    const ia6502_op_t *op = ia6502_find_op(mnem, mode, (int)c->cpu, &needs65);
    if (!op) {
        if (needs65)
            t6502_err(c->diag, line, "6502 inline asm: '%s' requires --cpu=65c02", mnem);
        else
            t6502_err(c->diag, line, "6502 inline asm: invalid addressing mode for '%s'", mnem);
        return false;
    }
    if (mode == IA_MODE_IMP || mode == IA_MODE_ACC) {
        b8(&c->img, op->opcode);
        return true;
    }
    if (mode == IA_MODE_REL) {
        b8(&c->img, op->opcode);
        if (expr.has_sym) {
            uint32_t off = c->img.len;
            b8(&c->img, 0);
            fix_add(c, FIX_BR8, off, expr.sym, (int32_t)expr.val);
        } else {
            int64_t delta = expr.val - (int64_t)(c->img.len + 1u);
            if (delta < -128 || delta > 127) {
                t6502_err(c->diag, line, "6502 inline asm: branch target is out of range (%lld bytes)", (long long)delta);
                return false;
            }
            b8(&c->img, (uint8_t)delta);
        }
        return true;
    }
    if (mode == IA_MODE_IMM) {
        b8(&c->img, op->opcode);
        if (!ia6502_emit8(ia, &expr, false, line)) return false;
        return true;
    }
    if (mode == IA_MODE_ZP || mode == IA_MODE_ZPX || mode == IA_MODE_ZPY ||
        mode == IA_MODE_INDX || mode == IA_MODE_INDY || mode == IA_MODE_ZPIND) {
        b8(&c->img, op->opcode);
        if (!ia6502_emit8(ia, &expr, true, line)) return false;
        return true;
    }
    // ABS / ABSX / ABSY / IND / ABSINDX
    b8(&c->img, op->opcode);
    return ia6502_emit16(ia, &expr, line);
}

// ---- 文字列・ディレクティブ ----
static bool ia6502_parse_string(const char *s, buf_t *out, bool nul) {
    const char *p = ia6502_skip_ws(s);
    if (*p != '"' && *p != '\'') return false;
    char q = *p++;
    for (;;) {
        if (!*p) return false;
        if (*p == q) { p++; break; }
        if (*p == '\\' && p[1]) {
            p++;
            char ch = *p++;
            switch (ch) {
            case 'n': b8(out, '\n'); break;
            case 'r': b8(out, '\r'); break;
            case 't': b8(out, '\t'); break;
            case '0': b8(out, '\0'); break;
            case '\\': b8(out, '\\'); break;
            case '"': b8(out, '"'); break;
            case '\'': b8(out, '\''); break;
            case 'x': {
                int v = 0, nd = 0;
                while (nd < 2 && isxdigit((unsigned char)*p)) {
                    char h = *p++;
                    int d = isdigit((unsigned char)h) ? h - '0' :
                            (tolower((unsigned char)h) - 'a' + 10);
                    v = v * 16 + d; nd++;
                }
                b8(out, (uint8_t)(nd ? v : 'x'));
                break;
            }
            default: b8(out, (uint8_t)ch); break;
            }
        } else {
            b8(out, (uint8_t)*p++);
        }
    }
    if (nul) b8(out, 0);
    return true;
}

static char **ia6502_split_commas(const char *s, int *nout) {
    *nout = 0;
    char **list = NULL;
    int cap = 0;
    const char *p = s;
    while (*p) {
        while (*p && (*p == ' ' || *p == '\t')) p++;
        if (!*p) break;
        const char *st = p;
        int depth = 0;
        bool inq = false; char q = 0;
        while (*p) {
            char ch = *p;
            if (inq) {
                if (ch == '\\' && p[1]) { p += 2; continue; }
                if (ch == q) inq = false;
                p++;
                continue;
            }
            if (ch == '"' || ch == '\'') { inq = true; q = ch; p++; continue; }
            if (ch == '(') depth++;
            else if (ch == ')' && depth > 0) depth--;
            else if (ch == ',' && depth == 0) break;
            p++;
        }
        size_t len = (size_t)(p - st);
        while (len > 0 && (st[len - 1] == ' ' || st[len - 1] == '\t')) len--;
        char *tok = (char *)malloc(len + 1);
        if (!tok) break;
        memcpy(tok, st, len); tok[len] = '\0';
        if (*nout >= cap) {
            int nc = cap ? cap * 2 : 8;
            char **nl = (char **)realloc(list, (size_t)nc * sizeof(char *));
            if (!nl) { free(tok); break; }
            list = nl; cap = nc;
        }
        list[(*nout)++] = tok;
        if (*p == ',') p++;
        else break;
    }
    return list;
}
static void ia6502_free_list(char **l, int n) {
    for (int i = 0; i < n; i++) free(l[i]);
    free(l);
}

static bool ia6502_define_equ(ia6502_t *ia, const char *name, const char *expr_s, int line) {
    ia6502_expr_t e;
    if (!ia6502_parse_expr(ia, expr_s, line, &e)) return false;
    if (!ia6502_resolve_expr_names(ia, &e) || e.has_sym) {
        t6502_err(ia->c->diag, line, "6502 inline asm: constant expression required");
        return false;
    }
    ia6502_loc_t *l = ia6502_loc_add(ia, name);
    if (!l) return false;
    if (l->defined) {
        t6502_err(ia->c->diag, line, "6502 inline asm: symbol '%s' is already defined", name);
        return false;
    }
    l->is_equ = true;
    l->defined = true;
    l->val = e.val;
    return true;
}

static bool ia6502_emit_directive(t6502_ctx_t *c, ia6502_t *ia, const char *name,
                                  const char *args, int line) {
    const char *d = name;
    if (*d == '.') d++;
    if (ia6502_ci_eq(d, "byte") || ia6502_ci_eq(d, "db")) {
        int n = 0; char **l = ia6502_split_commas(args, &n);
        bool ok = n > 0;
        if (!ok) t6502_err(c->diag, line, "6502 inline asm: .%s needs data", d);
        for (int i = 0; i < n && ok; i++) {
            const char *s = ia6502_skip_ws(l[i]);
            if (*s == '"' || *s == '\'') {
                buf_t b = {0};
                if (!ia6502_parse_string(s, &b, false)) {
                    t6502_err(c->diag, line, "6502 inline asm: invalid string in .byte");
                    ok = false;
                } else {
                    for (uint32_t k = 0; k < b.len; k++) b8(&c->img, b.data[k]);
                }
                free(b.data);
            } else {
                ia6502_expr_t e;
                ok = ia6502_parse_expr(ia, s, line, &e) &&
                     ia6502_emit8(ia, &e, false, line);
            }
        }
        ia6502_free_list(l, n);
        return ok;
    }
    if (ia6502_ci_eq(d, "word") || ia6502_ci_eq(d, "dw")) {
        int n = 0; char **l = ia6502_split_commas(args, &n);
        bool ok = n > 0;
        if (!ok) t6502_err(c->diag, line, "6502 inline asm: .%s needs data", d);
        for (int i = 0; i < n && ok; i++) {
            ia6502_expr_t e;
            ok = ia6502_parse_expr(ia, l[i], line, &e) &&
                 ia6502_emit16(ia, &e, line);
        }
        ia6502_free_list(l, n);
        return ok;
    }
    if (ia6502_ci_eq(d, "ascii") || ia6502_ci_eq(d, "asciiz") ||
        ia6502_ci_eq(d, "asciz") || ia6502_ci_eq(d, "string")) {
        bool nul = !ia6502_ci_eq(d, "ascii");
        int n = 0; char **l = ia6502_split_commas(args, &n);
        bool ok = n > 0;
        for (int i = 0; i < n && ok; i++) {
            buf_t b = {0};
            if (!ia6502_parse_string(l[i], &b, nul)) {
                t6502_err(c->diag, line, "6502 inline asm: .%s needs a string literal", d);
                ok = false;
            }
            for (uint32_t k = 0; ok && k < b.len; k++) b8(&c->img, b.data[k]);
            free(b.data);
        }
        ia6502_free_list(l, n);
        return ok;
    }
    if (ia6502_ci_eq(d, "fill") || ia6502_ci_eq(d, "space") ||
        ia6502_ci_eq(d, "skip") || ia6502_ci_eq(d, "zero") ||
        ia6502_ci_eq(d, "resb")) {
        int n = 0; char **l = ia6502_split_commas(args, &n);
        bool ok = n >= 1 && n <= 2;
        int64_t cnt = 0, fill = 0;
        if (ok) {
            ia6502_expr_t e1;
            ok = ia6502_parse_expr(ia, l[0], line, &e1) && !e1.has_sym;
            if (ok) cnt = e1.val;
            if (ok && n == 2) {
                ia6502_expr_t e2;
                ok = ia6502_parse_expr(ia, l[1], line, &e2) && !e2.has_sym;
                if (ok) fill = e2.val;
            }
        }
        if (!ok || cnt < 0 || cnt > 0xFFFF || fill < -128 || fill > 255) {
            t6502_err(c->diag, line, "6502 inline asm: invalid .%s arguments", d);
            ok = false;
        } else {
            for (int64_t i = 0; i < cnt; i++) b8(&c->img, (uint8_t)fill);
        }
        ia6502_free_list(l, n);
        return ok;
    }
    if (ia6502_ci_eq(d, "align") || ia6502_ci_eq(d, "balign") ||
        ia6502_ci_eq(d, "p2align")) {
        ia6502_expr_t e;
        if (!ia6502_parse_expr(ia, args, line, &e) || e.has_sym) {
            t6502_err(c->diag, line, "6502 inline asm: .%s needs a constant", d);
            return false;
        }
        int64_t av = e.val;
        if (ia6502_ci_eq(d, "p2align")) {
            if (av < 0 || av > 16) {
                t6502_err(c->diag, line, "6502 inline asm: p2align exponent out of range");
                return false;
            }
            av = (int64_t)1 << (unsigned)av;
        }
        if (av <= 0 || av > 0x10000 || (av & (av - 1)) != 0) {
            t6502_err(c->diag, line, "6502 inline asm: alignment must be a power of two");
            return false;
        }
        uint32_t pad = (uint32_t)((av - ((int64_t)c->img.len % av)) % av);
        for (uint32_t i = 0; i < pad; i++) b8(&c->img, 0);
        return true;
    }
    if (ia6502_ci_eq(d, "equ") || ia6502_ci_eq(d, "set")) {
        // NAME, value または NAME = value
        char *buf = (char *)malloc(strlen(args) + 1);
        if (!buf) return false;
        strcpy(buf, args);
        char *s = ia6502_trim(buf);
        char *eq = strchr(s, '=');
        char *comma = strchr(s, ',');
        char *sep = (eq && (!comma || eq < comma)) ? eq : comma;
        if (!sep) {
            // NAME value
            char *sp = s;
            while (*sp && !isspace((unsigned char)*sp)) sp++;
            if (*sp) { *sp++ = '\0'; sep = sp; }
        }
        if (!sep) {
            t6502_err(c->diag, line, "6502 inline asm: .%s needs NAME, value", d);
            free(buf); return false;
        }
        char *nm = s;
        char *rhs = sep + 1;
        if (sep == eq) *sep = '\0';
        else *sep = '\0';
        nm = ia6502_trim(nm);
        rhs = ia6502_trim(rhs);
        bool ok = ia6502_define_equ(ia, nm, rhs, line);
        free(buf);
        return ok;
    }
    if (ia6502_ci_eq(d, "text") || ia6502_ci_eq(d, "data") ||
        ia6502_ci_eq(d, "code") || ia6502_ci_eq(d, "section")) {
        t6502_err(c->diag, line, "6502 inline asm: section directive '.%s' is not supported in inline asm", d);
        return false;
    }
    if (ia6502_ci_eq(d, "org")) {
        t6502_err(c->diag, line, "6502 inline asm: .org is not supported in inline asm");
        return false;
    }
    t6502_err(c->diag, line, "6502 inline asm: unknown directive '.%s'", d);
    return false;
}

static bool ia6502_emit_line(t6502_ctx_t *c, ia6502_t *ia, char *line, int line_no) {
    // // コメントを落とす
    bool inq = false; char q = 0;
    for (char *p = line; *p; p++) {
        if (inq) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == q) inq = false;
            continue;
        }
        if (*p == '"' || *p == '\'') { inq = true; q = *p; continue; }
        if (*p == '/' && p[1] == '/') { *p = '\0'; break; }
    }
    char *s = ia6502_trim(line);
    if (!*s) return true;
    for (;;) {
        if (!ia6502_is_ident_start((unsigned char)*s)) break;
        char *st = s;
        while (ia6502_is_ident_char((unsigned char)*s)) s++;
        char *p = s;
        char *q2 = (char *)ia6502_skip_ws(s);
        if (*q2 != ':') { s = st; break; }
        char saved = *s;
        if (s - st >= 63) {
            t6502_err(c->diag, line_no, "6502 inline asm: label name is too long");
            return false;
        }
        char nm[64];
        memcpy(nm, st, (size_t)(s - st)); nm[s - st] = '\0';
        (void)saved; (void)p;
        ia6502_loc_t *l = ia6502_loc_add(ia, nm);
        if (!l) return false;
        if (l->defined) {
            t6502_err(c->diag, line_no, "6502 inline asm: label '%s' is already defined", nm);
            return false;
        }
        l->is_equ = false;
        l->defined = true;
        sym_define(c, l->full, c->img.len);
        s = ia6502_trim((char *)q2 + 1);
        if (!*s) return true;
    }
    // NAME = expr / NAME equ expr
    if (ia6502_is_ident_start((unsigned char)*s)) {
        char *p = s;
        while (ia6502_is_ident_char((unsigned char)*p)) p++;
        char *q = (char *)ia6502_skip_ws(p);
        if (*q == '=' && q[1] != '=') {
            *p = '\0';
            char *nm = s;
            char *rhs = ia6502_trim(q + 1);
            return ia6502_define_equ(ia, nm, rhs, line_no);
        }
        // NAME equ expr
        if (q > p) {
            char saved = *q;
            (void)saved;
            if ((q[0] == 'e' || q[0] == 'E') && (q[1] == 'q' || q[1] == 'Q') &&
                (q[2] == 'u' || q[2] == 'U') &&
                (q[3] == '\0' || isspace((unsigned char)q[3]))) {
                *p = '\0';
                char *nm = s;
                char *rhs = ia6502_trim(q + 3);
                return ia6502_define_equ(ia, nm, rhs, line_no);
            }
            if (ia6502_ci_eq(q, "set") || (q[0] == 's' && q[1] == 'e' &&
                q[2] == 't' && (q[3] == '\0' || isspace((unsigned char)q[3])))) {
                *p = '\0';
                char *nm = s;
                char *rhs = ia6502_trim(q + 3);
                return ia6502_define_equ(ia, nm, rhs, line_no);
            }
        }
    }
    // 最初の語（ニーモニック／ディレクティブ）
    char *p = s;
    while (*p && !isspace((unsigned char)*p)) p++;
    char saved = *p;
    *p = '\0';
    char *mnem = s;
    char *rest = (saved) ? ia6502_trim(p + 1) : p;
    if (mnem[0] == '.' || ia6502_word_is_directive(mnem)) {
        bool ok = ia6502_emit_directive(c, ia, mnem, rest, line_no);
        *p = saved;
        return ok;
    }
    bool ok = ia6502_emit_insn(c, ia, mnem, rest, line_no);
    *p = saved;
    return ok;
}

static void emit_inline_asm_6502(t6502_ctx_t *c, const char *text, int line) {
    if (!text || !*text || c->diag->has_error) return;
    ia6502_t ia;
    memset(&ia, 0, sizeof ia);
    ia.c = c;
    ia.block_id = c->label_seq++;
    snprintf(ia.prefix, sizeof ia.prefix, ".__sgcc_ia6502_%d_", ia.block_id);
    ia6502_prescan_labels(&ia, text);

    char *copy = (char *)malloc(strlen(text) + 1);
    if (!copy) return;
    strcpy(copy, text);
    char *ln = copy;
    while (*ln && !c->diag->has_error) {
        char *nl = strchr(ln, '\n');
        if (nl) *nl = '\0';
        char *cur = ln;
        while (*cur && !c->diag->has_error) {
            // ; を「次の文」にするかコメントにするか決める
            bool inq = false; char q = 0;
            char *semi = NULL;
            for (char *p = cur; *p; p++) {
                if (inq) {
                    if (*p == '\\' && p[1]) { p++; continue; }
                    if (*p == q) inq = false;
                    continue;
                }
                if (*p == '"' || *p == '\'') { inq = true; q = *p; continue; }
                if (*p == ';') { semi = p; break; }
            }
            if (!semi) {
                ia6502_emit_line(c, &ia, cur, line);
                break;
            }
            *semi = '\0';
            char *after = (char *)ia6502_skip_ws(semi + 1);
            ia6502_emit_line(c, &ia, cur, line);
            if (c->diag->has_error) break;
            if (*after && ia6502_looks_like_line(after)) {
                cur = after;
                continue;
            }
            break;
        }
        if (!nl) break;
        ln = nl + 1;
    }
    free(copy);
    free(ia.locs);
}
