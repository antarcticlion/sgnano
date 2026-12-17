// fdisasm.c — バイナリビュアーの逆アセンブラ（M33 Thumb-2 / x86 16-bit / 6502・65C02 / Z80 / 68000）
// 2026-12-15 (MIT License)
#include "filer/fdisasm.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void set_text(char *dst, size_t cap, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void set_text(char *dst, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(dst, cap, fmt, ap);
    va_end(ap);
}

static const char *ext_of(const char *name) {
    if (!name) return "";
    const char *dot = strrchr(name, '.');
    return dot ? dot + 1 : "";
}

static bool ci_eq_str(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char x = *a++, y = *b++;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}

// ---- 6502 / 65C02 ----
enum {
    D6502_IMP = 0,
    D6502_ACC,
    D6502_IMM,
    D6502_ZP,
    D6502_ZPX,
    D6502_ZPY,
    D6502_ABS,
    D6502_ABSX,
    D6502_ABSY,
    D6502_IND,
    D6502_INDX,
    D6502_INDY,
    D6502_ZPIND,
    D6502_ABSINDX,
    D6502_REL
};

typedef struct {
    uint8_t opcode;
    const char *mnem;
    uint8_t mode;
    uint8_t len;
} d6502_entry_t;

static const d6502_entry_t k6502[] = {
    {0, "BRK", D6502_IMP, 1},
    {1, "ORA", D6502_INDX, 2},
    {4, "TSB", D6502_ZP, 2},
    {5, "ORA", D6502_ZP, 2},
    {6, "ASL", D6502_ZP, 2},
    {8, "PHP", D6502_IMP, 1},
    {9, "ORA", D6502_IMM, 2},
    {10, "ASL", D6502_ACC, 1},
    {12, "TSB", D6502_ABS, 3},
    {13, "ORA", D6502_ABS, 3},
    {14, "ASL", D6502_ABS, 3},
    {16, "BPL", D6502_REL, 2},
    {17, "ORA", D6502_INDY, 2},
    {18, "ORA", D6502_ZPIND, 2},
    {20, "TRB", D6502_ZP, 2},
    {21, "ORA", D6502_ZPX, 2},
    {22, "ASL", D6502_ZPX, 2},
    {24, "CLC", D6502_IMP, 1},
    {25, "ORA", D6502_ABSY, 3},
    {26, "INC", D6502_ACC, 1},
    {28, "TRB", D6502_ABS, 3},
    {29, "ORA", D6502_ABSX, 3},
    {30, "ASL", D6502_ABSX, 3},
    {32, "JSR", D6502_ABS, 3},
    {33, "AND", D6502_INDX, 2},
    {36, "BIT", D6502_ZP, 2},
    {37, "AND", D6502_ZP, 2},
    {38, "ROL", D6502_ZP, 2},
    {40, "PLP", D6502_IMP, 1},
    {41, "AND", D6502_IMM, 2},
    {42, "ROL", D6502_ACC, 1},
    {44, "BIT", D6502_ABS, 3},
    {45, "AND", D6502_ABS, 3},
    {46, "ROL", D6502_ABS, 3},
    {48, "BMI", D6502_REL, 2},
    {49, "AND", D6502_INDY, 2},
    {50, "AND", D6502_ZPIND, 2},
    {52, "BIT", D6502_ZPX, 2},
    {53, "AND", D6502_ZPX, 2},
    {54, "ROL", D6502_ZPX, 2},
    {56, "SEC", D6502_IMP, 1},
    {57, "AND", D6502_ABSY, 3},
    {58, "DEC", D6502_ACC, 1},
    {60, "BIT", D6502_ABSX, 3},
    {61, "AND", D6502_ABSX, 3},
    {62, "ROL", D6502_ABSX, 3},
    {64, "RTI", D6502_IMP, 1},
    {65, "EOR", D6502_INDX, 2},
    {69, "EOR", D6502_ZP, 2},
    {70, "LSR", D6502_ZP, 2},
    {72, "PHA", D6502_IMP, 1},
    {73, "EOR", D6502_IMM, 2},
    {74, "LSR", D6502_ACC, 1},
    {76, "JMP", D6502_ABS, 3},
    {77, "EOR", D6502_ABS, 3},
    {78, "LSR", D6502_ABS, 3},
    {80, "BVC", D6502_REL, 2},
    {81, "EOR", D6502_INDY, 2},
    {82, "EOR", D6502_ZPIND, 2},
    {85, "EOR", D6502_ZPX, 2},
    {86, "LSR", D6502_ZPX, 2},
    {88, "CLI", D6502_IMP, 1},
    {89, "EOR", D6502_ABSY, 3},
    {90, "PHY", D6502_IMP, 1},
    {93, "EOR", D6502_ABSX, 3},
    {94, "LSR", D6502_ABSX, 3},
    {96, "RTS", D6502_IMP, 1},
    {97, "ADC", D6502_INDX, 2},
    {100, "STZ", D6502_ZP, 2},
    {101, "ADC", D6502_ZP, 2},
    {102, "ROR", D6502_ZP, 2},
    {104, "PLA", D6502_IMP, 1},
    {105, "ADC", D6502_IMM, 2},
    {106, "ROR", D6502_ACC, 1},
    {108, "JMP", D6502_IND, 3},
    {109, "ADC", D6502_ABS, 3},
    {110, "ROR", D6502_ABS, 3},
    {112, "BVS", D6502_REL, 2},
    {113, "ADC", D6502_INDY, 2},
    {114, "ADC", D6502_ZPIND, 2},
    {116, "STZ", D6502_ZPX, 2},
    {117, "ADC", D6502_ZPX, 2},
    {118, "ROR", D6502_ZPX, 2},
    {120, "SEI", D6502_IMP, 1},
    {121, "ADC", D6502_ABSY, 3},
    {122, "PLY", D6502_IMP, 1},
    {124, "JMP", D6502_ABSINDX, 3},
    {125, "ADC", D6502_ABSX, 3},
    {126, "ROR", D6502_ABSX, 3},
    {128, "BRA", D6502_REL, 2},
    {129, "STA", D6502_INDX, 2},
    {132, "STY", D6502_ZP, 2},
    {133, "STA", D6502_ZP, 2},
    {134, "STX", D6502_ZP, 2},
    {136, "DEY", D6502_IMP, 1},
    {137, "BIT", D6502_IMM, 2},
    {138, "TXA", D6502_IMP, 1},
    {140, "STY", D6502_ABS, 3},
    {141, "STA", D6502_ABS, 3},
    {142, "STX", D6502_ABS, 3},
    {144, "BCC", D6502_REL, 2},
    {145, "STA", D6502_INDY, 2},
    {146, "STA", D6502_ZPIND, 2},
    {148, "STY", D6502_ZPX, 2},
    {149, "STA", D6502_ZPX, 2},
    {150, "STX", D6502_ZPY, 2},
    {152, "TYA", D6502_IMP, 1},
    {153, "STA", D6502_ABSY, 3},
    {154, "TXS", D6502_IMP, 1},
    {156, "STZ", D6502_ABS, 3},
    {157, "STA", D6502_ABSX, 3},
    {158, "STZ", D6502_ABSX, 3},
    {160, "LDY", D6502_IMM, 2},
    {161, "LDA", D6502_INDX, 2},
    {162, "LDX", D6502_IMM, 2},
    {164, "LDY", D6502_ZP, 2},
    {165, "LDA", D6502_ZP, 2},
    {166, "LDX", D6502_ZP, 2},
    {168, "TAY", D6502_IMP, 1},
    {169, "LDA", D6502_IMM, 2},
    {170, "TAX", D6502_IMP, 1},
    {172, "LDY", D6502_ABS, 3},
    {173, "LDA", D6502_ABS, 3},
    {174, "LDX", D6502_ABS, 3},
    {176, "BCS", D6502_REL, 2},
    {177, "LDA", D6502_INDY, 2},
    {178, "LDA", D6502_ZPIND, 2},
    {180, "LDY", D6502_ZPX, 2},
    {181, "LDA", D6502_ZPX, 2},
    {182, "LDX", D6502_ZPY, 2},
    {184, "CLV", D6502_IMP, 1},
    {185, "LDA", D6502_ABSY, 3},
    {186, "TSX", D6502_IMP, 1},
    {188, "LDY", D6502_ABSX, 3},
    {189, "LDA", D6502_ABSX, 3},
    {190, "LDX", D6502_ABSY, 3},
    {192, "CPY", D6502_IMM, 2},
    {193, "CMP", D6502_INDX, 2},
    {196, "CPY", D6502_ZP, 2},
    {197, "CMP", D6502_ZP, 2},
    {198, "DEC", D6502_ZP, 2},
    {200, "INY", D6502_IMP, 1},
    {201, "CMP", D6502_IMM, 2},
    {202, "DEX", D6502_IMP, 1},
    {204, "CPY", D6502_ABS, 3},
    {205, "CMP", D6502_ABS, 3},
    {206, "DEC", D6502_ABS, 3},
    {208, "BNE", D6502_REL, 2},
    {209, "CMP", D6502_INDY, 2},
    {210, "CMP", D6502_ZPIND, 2},
    {213, "CMP", D6502_ZPX, 2},
    {214, "DEC", D6502_ZPX, 2},
    {216, "CLD", D6502_IMP, 1},
    {217, "CMP", D6502_ABSY, 3},
    {218, "PHX", D6502_IMP, 1},
    {221, "CMP", D6502_ABSX, 3},
    {222, "DEC", D6502_ABSX, 3},
    {224, "CPX", D6502_IMM, 2},
    {225, "SBC", D6502_INDX, 2},
    {228, "CPX", D6502_ZP, 2},
    {229, "SBC", D6502_ZP, 2},
    {230, "INC", D6502_ZP, 2},
    {232, "INX", D6502_IMP, 1},
    {233, "SBC", D6502_IMM, 2},
    {234, "NOP", D6502_IMP, 1},
    {236, "CPX", D6502_ABS, 3},
    {237, "SBC", D6502_ABS, 3},
    {238, "INC", D6502_ABS, 3},
    {240, "BEQ", D6502_REL, 2},
    {241, "SBC", D6502_INDY, 2},
    {242, "SBC", D6502_ZPIND, 2},
    {245, "SBC", D6502_ZPX, 2},
    {246, "INC", D6502_ZPX, 2},
    {248, "SED", D6502_IMP, 1},
    {249, "SBC", D6502_ABSY, 3},
    {250, "PLX", D6502_IMP, 1},
    {253, "SBC", D6502_ABSX, 3},
    {254, "INC", D6502_ABSX, 3},
};

static const d6502_entry_t *d6502_find(uint8_t op) {
    unsigned lo = 0, hi = (unsigned)(sizeof k6502 / sizeof k6502[0]);
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2u;
        if (k6502[mid].opcode < op) lo = mid + 1u;
        else hi = mid;
    }
    if (lo < (sizeof k6502 / sizeof k6502[0]) && k6502[lo].opcode == op)
        return &k6502[lo];
    return NULL;
}

static bool dec6502(const uint8_t *p, uint32_t n, uint32_t addr,
                    fdis_insn_t *o) {
    const d6502_entry_t *e = d6502_find(p[0]);
    if (!e || e->len > n) {
        o->len = 1;
        set_text(o->text, sizeof o->text, ".byte $%02X", p[0]);
        return true;
    }
    o->len = e->len;
    const char *m = e->mnem;
    unsigned b1 = (e->len > 1) ? p[1] : 0;
    unsigned b2 = (e->len > 2) ? p[2] : 0;
    unsigned w = b1 | (b2 << 8);
    switch (e->mode) {
    case D6502_IMP:
        set_text(o->text, sizeof o->text, "%s", m);
        break;
    case D6502_ACC:
        set_text(o->text, sizeof o->text, "%s a", m);
        break;
    case D6502_IMM:
        set_text(o->text, sizeof o->text, "%s #$%02X", m, b1);
        break;
    case D6502_ZP:
        set_text(o->text, sizeof o->text, "%s $%02X", m, b1);
        break;
    case D6502_ZPX:
        set_text(o->text, sizeof o->text, "%s $%02X,x", m, b1);
        break;
    case D6502_ZPY:
        set_text(o->text, sizeof o->text, "%s $%02X,y", m, b1);
        break;
    case D6502_ABS:
        set_text(o->text, sizeof o->text, "%s $%04X", m, w);
        break;
    case D6502_ABSX:
        set_text(o->text, sizeof o->text, "%s $%04X,x", m, w);
        break;
    case D6502_ABSY:
        set_text(o->text, sizeof o->text, "%s $%04X,y", m, w);
        break;
    case D6502_IND:
        set_text(o->text, sizeof o->text, "%s ($%04X)", m, w);
        break;
    case D6502_INDX:
        set_text(o->text, sizeof o->text, "%s ($%02X,x)", m, b1);
        break;
    case D6502_INDY:
        set_text(o->text, sizeof o->text, "%s ($%02X),y", m, b1);
        break;
    case D6502_ZPIND:
        set_text(o->text, sizeof o->text, "%s ($%02X)", m, b1);
        break;
    case D6502_ABSINDX:
        set_text(o->text, sizeof o->text, "%s ($%04X,x)", m, w);
        break;
    case D6502_REL: {
        int8_t r = (int8_t)b1;
        uint32_t t = (uint32_t)((int32_t)addr + 2 + r);
        set_text(o->text, sizeof o->text, "%s $%04X", m, (unsigned)(t & 0xFFFFu));
        break;
    }
    default:
        set_text(o->text, sizeof o->text, ".byte $%02X", p[0]);
        break;
    }
    return true;
}

// ---- x86 16-bit（8086/186/286 + 8087/287 のよく使うもの）----
static const char *const xr8n[8] = {
    "al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"
};
static const char *const xr16n[8] = {
    "ax", "cx", "dx", "bx", "sp", "bp", "si", "di"
};
static const char *const xsregn[4] = {"es", "cs", "ss", "ds"};
static const char *const xalu[8] = {
    "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"
};
static const char *const xsh[8] = {
    "rol", "ror", "rcl", "rcr", "shl", "shr", "shl", "sar"
};
static const char *const xjcc[16] = {
    "jo", "jno", "jb", "jae", "je", "jne", "jbe", "ja",
    "js", "jns", "jp", "jnp", "jl", "jge", "jle", "jg"
};
static const char *const xrm_base[8] = {
    "bx+si", "bx+di", "bp+si", "bp+di", "si", "di", "", "bx"
};

typedef struct {
    const uint8_t *p;
    uint32_t n;
    uint32_t addr;
    uint32_t pos;
    bool err;
    char seg[4];
    char prefix[16];
} xc_t;

typedef struct {
    uint8_t mod, reg, rm;
    bool is_mem;
    char mem[32];
} xmr_t;

static uint8_t xr8(xc_t *x) {
    if (x->pos >= x->n) {
        x->err = true;
        return 0;
    }
    return x->p[x->pos++];
}
static uint16_t xr16(xc_t *x) {
    uint16_t lo = xr8(x);
    uint16_t hi = xr8(x);
    return (uint16_t)(lo | (hi << 8));
}
static void xpre(xc_t *x, const char *s) {
    size_t l = strlen(x->prefix);
    size_t k = strlen(s);
    if (l + k < sizeof x->prefix) memcpy(x->prefix + l, s, k + 1);
}
static void xout(fdis_insn_t *o, xc_t *x, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void xout(fdis_insn_t *o, xc_t *x, const char *fmt, ...) {
    char body[80];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);
    set_text(o->text, sizeof o->text, "%.15s%.40s", x->prefix, body);
}

static void xmr_read(xc_t *x, xmr_t *m) {
    uint8_t b = xr8(x);
    m->mod = (uint8_t)(b >> 6);
    m->reg = (uint8_t)((b >> 3) & 7u);
    m->rm = (uint8_t)(b & 7u);
    m->is_mem = (m->mod != 3);
    m->mem[0] = '\0';
    if (!m->is_mem) return;
    if (m->mod == 0 && m->rm == 6) {
        uint16_t d = xr16(x);
        snprintf(m->mem, sizeof m->mem, "[%04Xh]", d);
        return;
    }
    const char *base = xrm_base[m->rm];
    if (m->rm == 6 && m->mod != 0) base = "bp";
    int32_t disp = 0;
    bool has = false;
    if (m->mod == 1) {
        disp = (int8_t)xr8(x);
        has = true;
    } else if (m->mod == 2) {
        disp = (int32_t)(int16_t)xr16(x);
        has = true;
    }
    if (!has || disp == 0)
        snprintf(m->mem, sizeof m->mem, "[%s]", base);
    else if (disp > 0)
        snprintf(m->mem, sizeof m->mem, "[%s+%Xh]", base, (unsigned)disp);
    else
        snprintf(m->mem, sizeof m->mem, "[%s-%Xh]", base,
                 (unsigned)(-disp));
}

static void xmr_str(xc_t *x, const xmr_t *m, bool byte, bool force_mem,
                    const char *tag, char *out, size_t cap) {
    if (m->is_mem || force_mem) {
        if (!m->is_mem) x->err = true;
        snprintf(out, cap, "%s%s%s", tag ? tag : "", x->seg, m->mem);
    } else {
        snprintf(out, cap, "%s", byte ? xr8n[m->rm] : xr16n[m->rm]);
    }
}
static const char *xreg(uint8_t n, bool byte) {
    return byte ? xr8n[n & 7u] : xr16n[n & 7u];
}
static uint32_t xrel(const xc_t *x, int32_t rel) {
    return (x->addr + x->pos + (uint32_t)rel) & 0xFFFFu;
}

static bool dec_x87(xc_t *x, fdis_insn_t *o, uint8_t op) {
    xmr_t m;
    xmr_read(x, &m);
    if (x->err) return false;
    static const char *const d8[8] = {
        "fadd", "fmul", "fcom", "fcomp", "fsub", "fsubr", "fdiv", "fdivr"
    };
    static const char *const da[8] = {
        "fiadd", "fimul", "ficom", "ficomp", "fisub", "fisubr", "fidiv", "fidivr"
    };
    static const char *const d9mem[8] = {
        "fld", NULL, "fst", "fstp", "fldenv", "fldcw", "fnstenv", "fnstcw"
    };
    static const char *const dbmem[8] = {
        "fild", NULL, "fist", "fistp", NULL, "fld", NULL, "fstp"
    };
    static const char *const ddm[8] = {
        "fld", NULL, "fst", "fstp", "frstor", NULL, "fnsave", "fnstsw"
    };
    static const char *const dfm[8] = {
        "fild", NULL, "fist", "fistp", "fbld", "fild", "fbstp", "fistp"
    };
    char rm[40];
    if (!m.is_mem) {
        if (op == 0xD8) {
            set_text(o->text, sizeof o->text, "%s st(0), st(%u)", d8[m.reg],
                     (unsigned)m.rm);
            return true;
        }
        if (op == 0xD9) {
            uint8_t sb = (uint8_t)(0xC0u | (m.reg << 3) | m.rm);
            if (sb == 0xD0) {
                set_text(o->text, sizeof o->text, "fnop");
                return true;
            }
            if (m.reg == 0) {
                set_text(o->text, sizeof o->text, "fld st(%u)", (unsigned)m.rm);
                return true;
            }
            if (m.reg == 1) {
                set_text(o->text, sizeof o->text, "fxch st(%u)", (unsigned)m.rm);
                return true;
            }
            if (m.reg == 2 || m.reg == 3) {
                set_text(o->text, sizeof o->text, "fpu $%02X,$%02X", op, sb);
                return true;
            }
            static const char *const spec[32] = {
                [0] = "fchs", [1] = "fabs", [4] = "ftst", [5] = "fxam",
                [8] = "fld1", [9] = "fldl2t", [10] = "fldl2e", [11] = "fldpi",
                [12] = "fldlg2", [13] = "fldln2", [14] = "fldz",
                [16] = "f2xm1", [17] = "fyl2x", [18] = "fptan", [19] = "fpatan",
                [20] = "fxtract", [21] = "fprem1", [22] = "fdecstp",
                [23] = "fincstp", [24] = "fprem", [25] = "fyl2xp1",
                [26] = "fsqrt", [27] = "fsincos", [28] = "frndint",
                [29] = "fscale", [30] = "fsin", [31] = "fcos"
            };
            unsigned idx = (unsigned)(sb & 31u);
            if (spec[idx]) {
                set_text(o->text, sizeof o->text, "%s", spec[idx]);
                return true;
            }
            set_text(o->text, sizeof o->text, "fpu $%02X", sb);
            return true;
        }
        if (op == 0xDB && m.mod == 3 && m.reg == 4) {
            const char *s = (m.rm == 2) ? "fnclex"
                            : (m.rm == 3) ? "fninit"
                            : (m.rm == 4) ? "fsetpm" : NULL;
            if (s) {
                set_text(o->text, sizeof o->text, "%s", s);
                return true;
            }
        }
        if (op == 0xDF && m.mod == 3 && m.reg == 4 && m.rm == 0) {
            set_text(o->text, sizeof o->text, "fnstsw ax");
            return true;
        }
        if (op == 0xDD) {
            const char *s = NULL;
            if (m.reg == 0) s = "ffree";
            else if (m.reg == 2) s = "fst";
            else if (m.reg == 3) s = "fstp";
            else if (m.reg == 4) s = "fucom";
            else if (m.reg == 5) s = "fucomp";
            if (s) {
                set_text(o->text, sizeof o->text, "%s st(%u)", s,
                         (unsigned)m.rm);
                return true;
            }
        }
        if (op == 0xDE) {
            static const char *const dep[8] = {
                "faddp", "fmulp", NULL, NULL, "fsubrp", "fsubp", "fdivrp", "fdivp"
            };
            if (m.reg == 3 && m.rm == 1) {
                set_text(o->text, sizeof o->text, "fcompp");
                return true;
            }
            if (dep[m.reg]) {
                set_text(o->text, sizeof o->text, "%s st(%u), st(0)",
                         dep[m.reg], (unsigned)m.rm);
                return true;
            }
        }
        if (op == 0xDC) {
            static const char *const dcp[8] = {
                "fadd", "fmul", NULL, NULL, "fsubr", "fsub", "fdivr", "fdiv"
            };
            if (dcp[m.reg]) {
                set_text(o->text, sizeof o->text, "%s st(%u), st(0)",
                         dcp[m.reg], (unsigned)m.rm);
                return true;
            }
        }
        set_text(o->text, sizeof o->text, "fpu $%02X,$%02X", op,
                 (unsigned)(0xC0u | (m.reg << 3) | m.rm));
        return true;
    }

    const char *mn = NULL;
    const char *tag = "dword ptr ";
    if (op == 0xD8 || op == 0xDC) {
        mn = d8[m.reg];
        tag = (op == 0xDC) ? "qword ptr " : "dword ptr ";
    } else if (op == 0xDA || op == 0xDE) {
        mn = da[m.reg];
        tag = (op == 0xDE) ? "word ptr " : "dword ptr ";
    } else if (op == 0xD9) {
        mn = d9mem[m.reg];
        tag = (m.reg == 5 || m.reg == 7) ? "word ptr " : "dword ptr ";
        if (m.reg == 4 || m.reg == 6) tag = "";
    } else if (op == 0xDB) {
        mn = dbmem[m.reg];
        tag = (m.reg == 5 || m.reg == 7) ? "tbyte ptr " : "dword ptr ";
    } else if (op == 0xDD) {
        mn = ddm[m.reg];
        tag = (m.reg == 4 || m.reg == 6) ? ""
              : (m.reg == 7) ? "word ptr " : "qword ptr ";
    } else if (op == 0xDF) {
        mn = dfm[m.reg];
        if (m.reg == 0 || m.reg == 2 || m.reg == 3) tag = "word ptr ";
        else if (m.reg == 4 || m.reg == 6) tag = "tbyte ptr ";
        else tag = "qword ptr ";
    }
    if (!mn) {
        set_text(o->text, sizeof o->text, "fpu $%02X,$%02X", op,
                 (unsigned)((m.mod << 6) | (m.reg << 3) | m.rm));
        return true;
    }
    xmr_str(x, &m, false, false, tag, rm, sizeof rm);
    set_text(o->text, sizeof o->text, "%s %s", mn, rm);
    return true;
}

static bool decx86(const uint8_t *p, uint32_t n, uint32_t addr,
                   fdis_insn_t *o) {
    xc_t x;
    memset(&x, 0, sizeof x);
    x.p = p;
    x.n = n;
    x.addr = addr;

    for (int i = 0; i < 4; i++) {
        if (x.pos >= n) return false;
        uint8_t c = p[x.pos];
        if (c == 0x26 || c == 0x2E || c == 0x36 || c == 0x3E) {
            snprintf(x.seg, sizeof x.seg, "%s:",
                     c == 0x26 ? "es" : c == 0x2E ? "cs" : c == 0x36 ? "ss" : "ds");
            x.pos++;
        } else if (c == 0xF0) {
            xpre(&x, "lock ");
            x.pos++;
        } else if (c == 0xF2) {
            xpre(&x, "repne ");
            x.pos++;
        } else if (c == 0xF3) {
            xpre(&x, "rep ");
            x.pos++;
        } else {
            break;
        }
    }
    if (x.pos >= n) return false;
    uint8_t op = xr8(&x);
    xmr_t m;
    char a[48], b[48];

    if (op <= 0x3D && (op & 7u) <= 5u) {
        unsigned grp = (op >> 3) & 7u;
        unsigned lo = op & 7u;
        bool byte = (lo == 0 || lo == 2 || lo == 4);
        const char *mn = xalu[grp];
        const char *tag = byte ? "byte ptr " : "word ptr ";
        if (lo <= 3) {
            xmr_read(&x, &m);
            if (lo == 0 || lo == 1) {
                xmr_str(&x, &m, byte, false, tag, a, sizeof a);
                snprintf(b, sizeof b, "%s", xreg(m.reg, byte));
            } else {
                snprintf(a, sizeof a, "%s", xreg(m.reg, byte));
                xmr_str(&x, &m, byte, false, tag, b, sizeof b);
            }
            xout(o, &x, "%s %s, %s", mn, a, b);
        } else if (lo == 4) {
            unsigned v = xr8(&x);
            xout(o, &x, "%s al, %02Xh", mn, v);
        } else {
            unsigned v = xr16(&x);
            xout(o, &x, "%s ax, %04Xh", mn, v);
        }
    } else if (op >= 0x40 && op <= 0x47) {
        xout(o, &x, "inc %s", xr16n[op & 7u]);
    } else if (op >= 0x48 && op <= 0x4F) {
        xout(o, &x, "dec %s", xr16n[op & 7u]);
    } else if (op >= 0x50 && op <= 0x57) {
        xout(o, &x, "push %s", xr16n[op & 7u]);
    } else if (op >= 0x58 && op <= 0x5F) {
        xout(o, &x, "pop %s", xr16n[op & 7u]);
    } else if (op >= 0x70 && op <= 0x7F) {
        int8_t r = (int8_t)xr8(&x);
        xout(o, &x, "%s %04Xh", xjcc[op & 15u], (unsigned)xrel(&x, r));
    } else if (op >= 0x90 && op <= 0x97) {
        if (op == 0x90) xout(o, &x, "nop");
        else xout(o, &x, "xchg ax, %s", xr16n[op & 7u]);
    } else if (op >= 0xA0 && op <= 0xA3) {
        unsigned v = xr16(&x);
        const char *tag = (op == 0xA0 || op == 0xA2) ? "byte ptr " : "word ptr ";
        if (op == 0xA0) xout(o, &x, "mov al, %s%s[%04Xh]", tag, x.seg, v);
        else if (op == 0xA1) xout(o, &x, "mov ax, %s%s[%04Xh]", tag, x.seg, v);
        else if (op == 0xA2) xout(o, &x, "mov %s%s[%04Xh], al", tag, x.seg, v);
        else xout(o, &x, "mov %s%s[%04Xh], ax", tag, x.seg, v);
    } else if (op >= 0xB0 && op <= 0xB7) {
        unsigned v = xr8(&x);
        xout(o, &x, "mov %s, %02Xh", xr8n[op & 7u], v);
    } else if (op >= 0xB8 && op <= 0xBF) {
        unsigned v = xr16(&x);
        xout(o, &x, "mov %s, %04Xh", xr16n[op & 7u], v);
    } else if (op >= 0xD8 && op <= 0xDF) {
        if (!dec_x87(&x, o, op)) return false;
        o->len = (uint8_t)x.pos;
        return true;
    } else if (op >= 0xE0 && op <= 0xE3) {
        int8_t r = (int8_t)xr8(&x);
        static const char *const lp[4] = {"loopne", "loope", "loop", "jcxz"};
        xout(o, &x, "%s %04Xh", lp[op & 3u], (unsigned)xrel(&x, r));
    } else {
        switch (op) {
        case 0x06: xout(o, &x, "push es"); break;
        case 0x07: xout(o, &x, "pop es"); break;
        case 0x0E: xout(o, &x, "push cs"); break;
        case 0x0F: {
            uint8_t op2 = xr8(&x);
            if (op2 == 0x00 || op2 == 0x01) {
                xmr_read(&x, &m);
                static const char *const g6[8] = {
                    "sldt", "str", "lldt", "ltr", "verr", "verw", NULL, NULL
                };
                static const char *const g7[8] = {
                    "sgdt", "sidt", "lgdt", "lidt", "smsw", NULL, "lmsw", NULL
                };
                const char *mn = (op2 == 0x00) ? g6[m.reg] : g7[m.reg];
                if (!mn) return false;
                xmr_str(&x, &m, false, false, "word ptr ", a, sizeof a);
                xout(o, &x, "%s %s", mn, a);
            } else if (op2 == 0x02 || op2 == 0x03) {
                xmr_read(&x, &m);
                xmr_str(&x, &m, false, false, "word ptr ", b, sizeof b);
                xout(o, &x, "%s %s, %s", (op2 == 0x02) ? "lar" : "lsl",
                     xr16n[m.reg], b);
            } else if (op2 == 0x06) {
                xout(o, &x, "clts");
            } else if (op2 >= 0x80 && op2 <= 0x8F) {
                uint16_t r = xr16(&x);
                xout(o, &x, "%s %04Xh", xjcc[op2 & 15u], (unsigned)xrel(&x, (int16_t)r));
            } else {
                return false;
            }
            break;
        }
        case 0x16: xout(o, &x, "push ss"); break;
        case 0x17: xout(o, &x, "pop ss"); break;
        case 0x1E: xout(o, &x, "push ds"); break;
        case 0x1F: xout(o, &x, "pop ds"); break;
        case 0x27: xout(o, &x, "daa"); break;
        case 0x2F: xout(o, &x, "das"); break;
        case 0x37: xout(o, &x, "aaa"); break;
        case 0x3F: xout(o, &x, "aas"); break;
        case 0x60: xout(o, &x, "pusha"); break;
        case 0x61: xout(o, &x, "popa"); break;
        case 0x62:
            xmr_read(&x, &m);
            xmr_str(&x, &m, false, true, "dword ptr ", b, sizeof b);
            xout(o, &x, "bound %s, %s", xr16n[m.reg], b);
            break;
        case 0x63:
            xmr_read(&x, &m);
            xmr_str(&x, &m, false, false, "word ptr ", a, sizeof a);
            xout(o, &x, "arpl %s, %s", a, xr16n[m.reg]);
            break;
        case 0x68: {
            unsigned v = xr16(&x);
            xout(o, &x, "push %04Xh", v);
            break;
        }
        case 0x69:
            xmr_read(&x, &m);
            xmr_str(&x, &m, false, false, "word ptr ", b, sizeof b);
            xout(o, &x, "imul %s, %s, %04Xh", xr16n[m.reg], b, xr16(&x));
            break;
        case 0x6A: {
            unsigned v = xr8(&x);
            xout(o, &x, "push %02Xh", v);
            break;
        }
        case 0x6B:
            xmr_read(&x, &m);
            xmr_str(&x, &m, false, false, "word ptr ", b, sizeof b);
            xout(o, &x, "imul %s, %s, %02Xh", xr16n[m.reg], b, xr8(&x));
            break;
        case 0x6C: xout(o, &x, "insb"); break;
        case 0x6D: xout(o, &x, "insw"); break;
        case 0x6E: xout(o, &x, "outsb"); break;
        case 0x6F: xout(o, &x, "outsw"); break;
        case 0x80:
        case 0x81:
        case 0x82:
        case 0x83: {
            xmr_read(&x, &m);
            bool byte = (op == 0x80 || op == 0x82);
            const char *tag = byte ? "byte ptr " : "word ptr ";
            xmr_str(&x, &m, byte, false, tag, a, sizeof a);
            unsigned v = byte ? xr8(&x) : (op == 0x81 ? xr16(&x) : xr8(&x));
            if (byte) xout(o, &x, "%s %s, %02Xh", xalu[m.reg], a, v);
            else if (op == 0x81) xout(o, &x, "%s %s, %04Xh", xalu[m.reg], a, v);
            else xout(o, &x, "%s %s, %02Xh", xalu[m.reg], a, v);
            break;
        }
        case 0x84:
        case 0x85:
        case 0x86:
        case 0x87:
        case 0x88:
        case 0x89:
        case 0x8A:
        case 0x8B: {
            bool byte = ((op & 1u) == 0);
            const char *tag = byte ? "byte ptr " : "word ptr ";
            xmr_read(&x, &m);
            xmr_str(&x, &m, byte, false, tag, a, sizeof a);
            if (op == 0x84 || op == 0x85)
                xout(o, &x, "test %s, %s", a, xreg(m.reg, byte));
            else if (op == 0x86 || op == 0x87)
                xout(o, &x, "xchg %s, %s", a, xreg(m.reg, byte));
            else if (op == 0x88 || op == 0x89)
                xout(o, &x, "mov %s, %s", a, xreg(m.reg, byte));
            else
                xout(o, &x, "mov %s, %s", xreg(m.reg, byte), a);
            break;
        }
        case 0x8C:
            xmr_read(&x, &m);
            if (m.reg >= 4u) return false;
            xmr_str(&x, &m, false, false, "word ptr ", a, sizeof a);
            xout(o, &x, "mov %s, %s", a, xsregn[m.reg]);
            break;
        case 0x8D:
            xmr_read(&x, &m);
            xmr_str(&x, &m, false, true, "word ptr ", a, sizeof a);
            xout(o, &x, "lea %s, %s", xr16n[m.reg], a);
            break;
        case 0x8E:
            xmr_read(&x, &m);
            if (m.reg >= 4u) return false;
            xmr_str(&x, &m, false, false, "word ptr ", a, sizeof a);
            xout(o, &x, "mov %s, %s", xsregn[m.reg], a);
            break;
        case 0x8F:
            xmr_read(&x, &m);
            if (m.reg != 0u) return false;
            xmr_str(&x, &m, false, false, "word ptr ", a, sizeof a);
            xout(o, &x, "pop %s", a);
            break;
        case 0x98: xout(o, &x, "cbw"); break;
        case 0x99: xout(o, &x, "cwd"); break;
        case 0x9A: {
            unsigned off = xr16(&x), seg = xr16(&x);
            xout(o, &x, "call %04Xh:%04Xh", seg, off);
            break;
        }
        case 0x9B: xout(o, &x, "wait"); break;
        case 0x9C: xout(o, &x, "pushf"); break;
        case 0x9D: xout(o, &x, "popf"); break;
        case 0x9E: xout(o, &x, "sahf"); break;
        case 0x9F: xout(o, &x, "lahf"); break;
        case 0xA4: xout(o, &x, "movsb"); break;
        case 0xA5: xout(o, &x, "movsw"); break;
        case 0xA6: xout(o, &x, "cmpsb"); break;
        case 0xA7: xout(o, &x, "cmpsw"); break;
        case 0xA8: {
            unsigned v = xr8(&x);
            xout(o, &x, "test al, %02Xh", v);
            break;
        }
        case 0xA9: {
            unsigned v = xr16(&x);
            xout(o, &x, "test ax, %04Xh", v);
            break;
        }
        case 0xAA: xout(o, &x, "stosb"); break;
        case 0xAB: xout(o, &x, "stosw"); break;
        case 0xAC: xout(o, &x, "lodsb"); break;
        case 0xAD: xout(o, &x, "lodsw"); break;
        case 0xAE: xout(o, &x, "scasb"); break;
        case 0xAF: xout(o, &x, "scasw"); break;
        case 0xC0:
        case 0xC1: {
            xmr_read(&x, &m);
            if (m.reg == 6u) return false;
            bool byte = (op == 0xC0);
            const char *tag = byte ? "byte ptr " : "word ptr ";
            xmr_str(&x, &m, byte, false, tag, a, sizeof a);
            unsigned v = xr8(&x);
            xout(o, &x, "%s %s, %02Xh", xsh[m.reg], a, v);
            break;
        }
        case 0xC2: {
            unsigned v = xr16(&x);
            xout(o, &x, "ret %04Xh", v);
            break;
        }
        case 0xC3: xout(o, &x, "ret"); break;
        case 0xC4:
        case 0xC5:
            xmr_read(&x, &m);
            xmr_str(&x, &m, false, true, "dword ptr ", a, sizeof a);
            xout(o, &x, "%s %s, %s", (op == 0xC4) ? "les" : "lds",
                 xr16n[m.reg], a);
            break;
        case 0xC6:
        case 0xC7: {
            xmr_read(&x, &m);
            if (m.reg != 0u) return false;
            bool byte = (op == 0xC6);
            const char *tag = byte ? "byte ptr " : "word ptr ";
            xmr_str(&x, &m, byte, false, tag, a, sizeof a);
            unsigned v = byte ? xr8(&x) : xr16(&x);
            if (byte) xout(o, &x, "mov %s, %02Xh", a, v);
            else xout(o, &x, "mov %s, %04Xh", a, v);
            break;
        }
        case 0xC8: {
            unsigned v = xr16(&x), lev = xr8(&x);
            xout(o, &x, "enter %04Xh, %02Xh", v, lev);
            break;
        }
        case 0xC9: xout(o, &x, "leave"); break;
        case 0xCA: {
            unsigned v = xr16(&x);
            xout(o, &x, "retf %04Xh", v);
            break;
        }
        case 0xCB: xout(o, &x, "retf"); break;
        case 0xCC: xout(o, &x, "int3"); break;
        case 0xCD: {
            unsigned v = xr8(&x);
            xout(o, &x, "int %02Xh", v);
            break;
        }
        case 0xCE: xout(o, &x, "into"); break;
        case 0xCF: xout(o, &x, "iret"); break;
        case 0xD0:
        case 0xD1:
        case 0xD2:
        case 0xD3: {
            xmr_read(&x, &m);
            if (m.reg == 6u) return false;
            bool byte = ((op & 1u) == 0);
            const char *tag = byte ? "byte ptr " : "word ptr ";
            xmr_str(&x, &m, byte, false, tag, a, sizeof a);
            if (op == 0xD0 || op == 0xD1)
                xout(o, &x, "%s %s, 1", xsh[m.reg], a);
            else
                xout(o, &x, "%s %s, cl", xsh[m.reg], a);
            break;
        }
        case 0xD4: {
            unsigned v = xr8(&x);
            if (v == 10) xout(o, &x, "aam");
            else xout(o, &x, "aam %02Xh", v);
            break;
        }
        case 0xD5: {
            unsigned v = xr8(&x);
            if (v == 10) xout(o, &x, "aad");
            else xout(o, &x, "aad %02Xh", v);
            break;
        }
        case 0xD7: xout(o, &x, "xlatb"); break;
        case 0xE4: {
            unsigned v = xr8(&x);
            xout(o, &x, "in al, %02Xh", v);
            break;
        }
        case 0xE5: {
            unsigned v = xr8(&x);
            xout(o, &x, "in ax, %02Xh", v);
            break;
        }
        case 0xE6: {
            unsigned v = xr8(&x);
            xout(o, &x, "out %02Xh, al", v);
            break;
        }
        case 0xE7: {
            unsigned v = xr8(&x);
            xout(o, &x, "out %02Xh, ax", v);
            break;
        }
        case 0xE8: {
            uint16_t r = xr16(&x);
            xout(o, &x, "call %04Xh", (unsigned)xrel(&x, (int16_t)r));
            break;
        }
        case 0xE9: {
            uint16_t r = xr16(&x);
            xout(o, &x, "jmp %04Xh", (unsigned)xrel(&x, (int16_t)r));
            break;
        }
        case 0xEA: {
            unsigned off = xr16(&x), sg = xr16(&x);
            xout(o, &x, "jmp %04Xh:%04Xh", sg, off);
            break;
        }
        case 0xEB: {
            int8_t r = (int8_t)xr8(&x);
            xout(o, &x, "jmp %04Xh", (unsigned)xrel(&x, r));
            break;
        }
        case 0xEC: xout(o, &x, "in al, dx"); break;
        case 0xED: xout(o, &x, "in ax, dx"); break;
        case 0xEE: xout(o, &x, "out dx, al"); break;
        case 0xEF: xout(o, &x, "out dx, ax"); break;
        case 0xF4: xout(o, &x, "hlt"); break;
        case 0xF5: xout(o, &x, "cmc"); break;
        case 0xF6:
        case 0xF7: {
            bool byte = (op == 0xF6);
            xmr_read(&x, &m);
            const char *tag = byte ? "byte ptr " : "word ptr ";
            if (m.reg == 1u) return false;
            xmr_str(&x, &m, byte, false, tag, a, sizeof a);
            if (m.reg == 0u) {
                unsigned v = byte ? xr8(&x) : xr16(&x);
                if (byte) xout(o, &x, "test %s, %02Xh", a, v);
                else xout(o, &x, "test %s, %04Xh", a, v);
            } else {
                static const char *const g3[8] = {
                    "test", "test", "not", "neg", "mul", "imul", "div", "idiv"
                };
                xout(o, &x, "%s %s", g3[m.reg], a);
            }
            break;
        }
        case 0xF8: xout(o, &x, "clc"); break;
        case 0xF9: xout(o, &x, "stc"); break;
        case 0xFA: xout(o, &x, "cli"); break;
        case 0xFB: xout(o, &x, "sti"); break;
        case 0xFC: xout(o, &x, "cld"); break;
        case 0xFD: xout(o, &x, "std"); break;
        case 0xFE:
        case 0xFF: {
            bool byte = (op == 0xFE);
            xmr_read(&x, &m);
            const char *tag =
                byte ? "byte ptr "
                     : ((m.reg == 3u || m.reg == 5u) ? "dword ptr " : "word ptr ");
            xmr_str(&x, &m, byte, false, tag, a, sizeof a);
            if (m.reg == 0) xout(o, &x, "inc %s", a);
            else if (m.reg == 1) xout(o, &x, "dec %s", a);
            else if (!byte && m.reg == 2) xout(o, &x, "call %s", a);
            else if (!byte && m.reg == 3) xout(o, &x, "call far %s", a);
            else if (!byte && m.reg == 4) xout(o, &x, "jmp %s", a);
            else if (!byte && m.reg == 5) xout(o, &x, "jmp far %s", a);
            else if (!byte && m.reg == 6) xout(o, &x, "push %s", a);
            else {
                xout(o, &x, "db %02Xh", op);
                x.err = true;
            }
            break;
        }
        default:
            return false;
        }
    }
    if (x.err) return false;
    o->len = (uint8_t)x.pos;
    return true;
}

// ---- ARMv8-M / Cortex-M33（Thumb / Thumb-2 の整数命令）----
static const char *const m33_cond[16] = {
    "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
    "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"
};

static void m33_rlist(char *out, size_t cap, uint32_t bits, unsigned nreg,
                      bool lr, bool pc) {
    if (cap < 3) {
        if (cap) out[0] = '\0';
        return;
    }
    size_t p = 0;
    out[p++] = '{';
    out[p] = '\0';
    bool first = true;
    for (unsigned i = 0; i < nreg; i++) {
        if (!(bits & (1u << i))) continue;
        unsigned j = i;
        while (j + 1u < nreg && (bits & (1u << (j + 1u)))) j++;
        char tmp[16];
        if (j == i) snprintf(tmp, sizeof tmp, "r%u", i);
        else snprintf(tmp, sizeof tmp, "r%u-r%u", i, j);
        p += (size_t)snprintf(out + p, cap - p, "%s%s", first ? "" : ", ", tmp);
        first = false;
        i = j;
    }
    if (lr && p < cap) {
        p += (size_t)snprintf(out + p, cap - p, "%slr", first ? "" : ", ");
        first = false;
    }
    if (pc && p < cap) {
        snprintf(out + p, cap - p, "%spc", first ? "" : ", ");
    }
    size_t len = strlen(out);
    if (len + 1u < cap) {
        out[len] = '}';
        out[len + 1u] = '\0';
    }
}

static uint32_t thumb_expand_imm(uint32_t imm12) {
    if ((imm12 & 0xC00u) == 0u) {
        uint32_t imm8 = imm12 & 0xFFu;
        switch ((imm12 >> 8) & 3u) {
        case 0: return imm8;
        case 1: return (imm8 << 16) | imm8;
        case 2: return (imm8 << 24) | (imm8 << 8);
        default: return (imm8 << 24) | (imm8 << 16) | (imm8 << 8) | imm8;
        }
    }
    uint32_t unrot = 0x80u | (imm12 & 0x7Fu);
    unsigned rot = (unsigned)((imm12 >> 7) & 0x1Fu);
    if (rot == 0u) return unrot;
    return (unrot >> rot) | (unrot << (32u - rot));
}

static void m33_imm_mem(char *out, size_t cap, const char *rn, bool neg,
                        uint32_t imm, bool wb, bool pre) {
    if (pre) {
        if (imm == 0u)
            snprintf(out, cap, "[%s]%s", rn, wb ? "!" : "");
        else
            snprintf(out, cap, "[%s, #%s0x%X]%s", rn, neg ? "-" : "", (unsigned)imm,
                     wb ? "!" : "");
    } else {
        snprintf(out, cap, "[%s], #%s0x%X", rn, neg ? "-" : "", (unsigned)imm);
    }
}

static void decm33_32(const uint16_t *h2p, uint32_t addr, fdis_insn_t *o,
                      uint16_t h1) {
    uint16_t h2 = *h2p;
    uint32_t w = ((uint32_t)h1 << 16) | h2;
    unsigned rn = h1 & 0xFu;
    char a[48];
    o->len = 4;

    // 11101: ロード/ストア複数・デュアル・排他
    if ((h1 & 0xFE00u) == 0xE800u) {
        if ((h1 & 0x0040u) == 0u) {
            // LDM/STM (T2): bit8/bit7 は DB/IA の組だけが有効
            const uint16_t pu = (uint16_t)(h1 & 0x0180u);
            if (pu != 0x0080u && pu != 0x0100u) {
                set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
                return;
            }
            if ((h2 & 0x2000u) != 0u || (h2 & 0xDFFFu) == 0u) {
                set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
                return;
            }
            bool db = (h1 & 0x0100u) != 0u;
            bool wb = (h1 & 0x0020u) != 0u;
            bool load = (h1 & 0x0010u) != 0u;
            char list[56];
            m33_rlist(list, sizeof list, h2 & 0x1FFFu, 13u,
                      (h2 & 0x4000u) != 0u, (h2 & 0x8000u) != 0u);
            if (rn == 13u && wb && load) {
                set_text(o->text, sizeof o->text, "pop %s", list);
            } else if (rn == 13u && wb && !load && db) {
                set_text(o->text, sizeof o->text, "push %s", list);
            } else {
                set_text(o->text, sizeof o->text, "%s%s r%u%s, %s",
                         load ? "ldm" : "stm", db ? "db" : "ia", rn,
                         wb ? "!" : "", list);
            }
            return;
        }
        if ((h1 & 0xFFF0u) == 0xE850u) {
            if ((h2 & 0x0F00u) != 0x0F00u) {
                set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
                return;
            }
            unsigned rt = (h2 >> 12) & 0xFu;
            unsigned imm = (h2 & 0xFFu) << 2;
            set_text(o->text, sizeof o->text, "ldrex r%u, [r%u, #0x%X]", rt, rn,
                     imm);
            return;
        }
        if ((h1 & 0xFFF0u) == 0xE840u) {
            unsigned rt = (h2 >> 12) & 0xFu;
            unsigned rd = (h2 >> 8) & 0xFu;
            unsigned imm = (h2 & 0xFFu) << 2;
            set_text(o->text, sizeof o->text,
                     "strex r%u, r%u, [r%u, #0x%X]", rd, rt, rn, imm);
            return;
        }
        if ((h1 & 0xFFF0u) == 0xE8D0u) {
            if ((h2 & 0xFFE0u) != 0xF000u) {
                set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
                return;
            }
            // TBB/TBH
            unsigned rm = h2 & 0xFu;
            set_text(o->text, sizeof o->text, "%s [r%u, r%u%s]",
                     (h2 & 0x10u) ? "tbh" : "tbb", rn, rm,
                     (h2 & 0x10u) ? ", lsl #1" : "");
            return;
        }
        // LDRD/STRD (immediate)
        bool P = (h1 & 0x0100u) != 0u;
        bool U = (h1 & 0x0080u) != 0u;
        bool W = (h1 & 0x0020u) != 0u;
        bool L = (h1 & 0x0010u) != 0u;
        unsigned rt = (h2 >> 12) & 0xFu;
        unsigned rt2 = (h2 >> 8) & 0xFu;
        unsigned imm = (h2 & 0xFFu) << 2;
        char rnb[8];
        snprintf(rnb, sizeof rnb, "r%u", rn);
        m33_imm_mem(a, sizeof a, rnb, !U, imm, W, P);
        set_text(o->text, sizeof o->text, "%s r%u, r%u, %s", L ? "ldrd" : "strd",
                 rt, rt2, a);
        return;
    }

    // 11101 1xx: データ処理（シフト付きレジスタ）
    if ((h1 & 0xFE00u) == 0xEA00u) {
        unsigned op = (h1 >> 5) & 0xFu;
        bool S = (h1 & 0x0010u) != 0u;
        unsigned rd = (h2 >> 8) & 0xFu;
        unsigned rm = h2 & 0xFu;
        unsigned type = (h2 >> 4) & 3u;
        unsigned imm3 = (h2 >> 12) & 7u;
        unsigned imm2 = (h2 >> 6) & 3u;
        unsigned sh = (imm3 << 2) | imm2;
        static const char *const tname[4] = {"lsl", "lsr", "asr", "ror"};
        static const char *const oname[16] = {
            "and", "bic", "orr", "orn", "eor", NULL, NULL, NULL,
            "add", NULL, "adc", "sbc", NULL, "sub", "rsb", NULL
        };
        if (!oname[op]) {
            set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
            return;
        }
        char rhs[32];
        if (type == 0u && sh == 0u)
            snprintf(rhs, sizeof rhs, "r%u", rm);
        else if (type != 0u && sh == 0u)
            snprintf(rhs, sizeof rhs, "r%u, %s #32", rm, tname[type]);
        else
            snprintf(rhs, sizeof rhs, "r%u, %s #%u", rm, tname[type], sh);
        if (op == 2u && rn == 15u) {
            set_text(o->text, sizeof o->text, "mov%s r%u, %s",
                     S ? "s" : "", rd, rhs);
        } else if (op == 3u && rn == 15u) {
            set_text(o->text, sizeof o->text, "mvn%s r%u, %s",
                     S ? "s" : "", rd, rhs);
        } else if (S && rd == 15u &&
                   (op == 0u || op == 4u || op == 8u || op == 13u)) {
            const char *tn = op == 0u ? "tst" : op == 4u ? "teq"
                            : op == 8u ? "cmn" : "cmp";
            set_text(o->text, sizeof o->text, "%s r%u, %s", tn, rn, rhs);
        } else {
            set_text(o->text, sizeof o->text, "%s%s r%u, r%u, %s", oname[op],
                     S ? "s" : "", rd, rn, rhs);
        }
        return;
    }

    // 11110: 分岐・システム、または即値（変更）データ処理 / 即値（平文）
    if ((h1 & 0xF800u) == 0xF000u) {
        if ((h2 & 0x8000u) == 0u) {
            if ((h1 & 0x0200u) == 0u) {
                bool i = (h1 & 0x0400u) != 0u;
                unsigned op = (h1 >> 5) & 0xFu;
                bool S = (h1 & 0x0010u) != 0u;
                unsigned rd = (h2 >> 8) & 0xFu;
                unsigned imm12 = ((uint32_t)i << 11) |
                                 (((uint32_t)(h2 >> 12) & 7u) << 8) |
                                 (h2 & 0xFFu);
                uint32_t imm = thumb_expand_imm(imm12);
                static const char *const oname[16] = {
                    "and", "bic", "orr", "orn", "eor", NULL, NULL, NULL,
                    "add", NULL, "adc", "sbc", NULL, "sub", "rsb", NULL
                };
                if (!oname[op]) {
                    set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
                    return;
                }
                if (op == 2u && rn == 15u) {
                    set_text(o->text, sizeof o->text, "mov%s r%u, #0x%X",
                             S ? "s" : "", rd, (unsigned)imm);
                } else if (op == 3u && rn == 15u) {
                    set_text(o->text, sizeof o->text, "mvn%s r%u, #0x%X",
                             S ? "s" : "", rd, (unsigned)imm);
                } else if (S && rd == 15u &&
                           (op == 0u || op == 4u || op == 8u || op == 13u)) {
                    const char *tn = op == 0u ? "tst" : op == 4u ? "teq"
                                    : op == 8u ? "cmn" : "cmp";
                    set_text(o->text, sizeof o->text, "%s r%u, #0x%X", tn, rn,
                             (unsigned)imm);
                } else {
                    set_text(o->text, sizeof o->text, "%s%s r%u, r%u, #0x%X",
                             oname[op], S ? "s" : "", rd, rn, (unsigned)imm);
                }
                return;
            }
            // 即値（平文）: MOVW/MOVT/ADDW/SUBW/ビットフィールド
            if ((h1 & 0xFFF0u) == 0xF360u) {
                unsigned lsb = (((h2 >> 12) & 7u) << 2) | ((h2 >> 6) & 3u);
                unsigned msb = h2 & 0x1Fu;
                unsigned width = msb - lsb + 1u;
                unsigned rd = (h2 >> 8) & 0xFu;
                if (rn == 15u)
                    set_text(o->text, sizeof o->text, "bfc r%u, #%u, #%u", rd,
                             lsb, width);
                else
                    set_text(o->text, sizeof o->text,
                             "bfi r%u, r%u, #%u, #%u", rd, rn, lsb, width);
                return;
            }
            if ((h1 & 0xFFF0u) == 0xF3C0u || (h1 & 0xFFF0u) == 0xF340u) {
                bool is_ubfx = (h1 & 0x0080u) != 0u;
                unsigned lsb = (((h2 >> 12) & 7u) << 2) | ((h2 >> 6) & 3u);
                unsigned width = (h2 & 0x1Fu) + 1u;
                unsigned rd = (h2 >> 8) & 0xFu;
                set_text(o->text, sizeof o->text, "%s r%u, r%u, #%u, #%u",
                         is_ubfx ? "ubfx" : "sbfx", rd, rn, lsb, width);
                return;
            }
            unsigned opf = h1 & 0x03F0u;
            if (opf == 0x0200u || opf == 0x0240u || opf == 0x02A0u ||
                opf == 0x02C0u) {
                unsigned i = (h1 >> 10) & 1u;
                unsigned imm12 = (i << 11) |
                                 (((unsigned)(h2 >> 12) & 7u) << 8) |
                                 (h2 & 0xFFu);
                unsigned rd = (h2 >> 8) & 0xFu;
                if (opf == 0x0240u || opf == 0x02C0u) {
                    uint32_t imm16 = ((uint32_t)(h1 & 0xFu) << 12) |
                                     ((uint32_t)i << 11) |
                                     (((uint32_t)(h2 >> 12) & 7u) << 8) |
                                     (h2 & 0xFFu);
                    set_text(o->text, sizeof o->text, "%s r%u, #0x%04X",
                             opf == 0x0240u ? "movw" : "movt", rd, (unsigned)imm16);
                } else {
                    set_text(o->text, sizeof o->text, "%s r%u, r%u, #0x%X",
                             opf == 0x0200u ? "addw" : "subw", rd, rn,
                             imm12);
                }
                return;
            }
            set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
            return;
        }
        // 分岐・システム制御
        if (h1 == 0xF3EFu) {
            static const char *const sysregs[32] = {
                [0] = "apsr", [1] = "iapsr", [2] = "eapsr", [3] = "xpsr",
                [5] = "ipsr", [6] = "epsr", [7] = "iepsr", [8] = "msp",
                [9] = "psp", [16] = "primask", [17] = "basepri",
                [18] = "basepri_max", [19] = "faultmask", [20] = "control"
            };
            unsigned rd = (h2 >> 8) & 0xFu;
            unsigned sysm = h2 & 0xFFu;
            const char *sr = sysm < 32u ? sysregs[sysm] : NULL;
            if (sr) set_text(o->text, sizeof o->text, "mrs r%u, %s", rd, sr);
            else set_text(o->text, sizeof o->text, "mrs r%u, #0x%X", rd, sysm);
            return;
        }
        if ((h1 & 0xFFF0u) == 0xF380u) {
            static const char *const sysregs[32] = {
                [0] = "apsr", [1] = "iapsr", [2] = "eapsr", [3] = "xpsr",
                [5] = "ipsr", [6] = "epsr", [7] = "iepsr", [8] = "msp",
                [9] = "psp", [16] = "primask", [17] = "basepri",
                [18] = "basepri_max", [19] = "faultmask", [20] = "control"
            };
            unsigned sysm = h2 & 0xFFu;
            const char *sr = sysm < 32u ? sysregs[sysm] : NULL;
            if (sr) set_text(o->text, sizeof o->text, "msr %s, r%u", sr, rn);
            else set_text(o->text, sizeof o->text, "msr #0x%X, r%u", sysm, rn);
            return;
        }
        if (h1 == 0xF3BFu) {
            static const char *const bar[12] = {
                [2] = "clrex", [4] = "dsb", [5] = "dmb", [6] = "isb"
            };
            unsigned op = (h2 >> 4) & 0xFu;
            if (op < 12u && bar[op]) {
                static const char *const opt[16] = {
                    [2] = "oshst", [3] = "osh", [6] = "ishst", [7] = "ish",
                    [10] = "nshst", [11] = "nsh", [14] = "st", [15] = "sy"
                };
                unsigned optv = h2 & 0xFu;
                if (op == 2u)
                    set_text(o->text, sizeof o->text, "clrex");
                else if (opt[optv])
                    set_text(o->text, sizeof o->text, "%s %s", bar[op],
                             opt[optv]);
                else
                    set_text(o->text, sizeof o->text, "%s #0x%X", bar[op],
                             optv);
                return;
            }
        }
        if (h1 == 0xF3AFu && (h2 & 0xFF00u) == 0x8000u) {
            static const char *const hint[5] = {
                "nop", "yield", "wfe", "wfi", "sev"
            };
            unsigned h = h2 & 0xFFu;
            if (h < 5u) set_text(o->text, sizeof o->text, "%s.w", hint[h]);
            else set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
            return;
        }
        // B.W / BL / Bcc.W
        unsigned S = (h1 >> 10) & 1u;
        unsigned J1 = (h2 >> 13) & 1u;
        unsigned J2 = (h2 >> 11) & 1u;
        unsigned I1 = !(J1 ^ S);
        unsigned I2 = !(J2 ^ S);
        if ((h2 & 0xC000u) == 0xC000u) {
            // BL (T1)
            unsigned imm10 = h1 & 0x3FFu;
            unsigned imm11 = h2 & 0x7FFu;
            uint32_t off = (S << 24) | (I1 << 23) | (I2 << 22) |
                           (imm10 << 12) | (imm11 << 1);
            if (S) off |= 0xFE000000u;
            uint32_t tgt = addr + 4u + off;
            set_text(o->text, sizeof o->text, "bl 0x%X", (unsigned)tgt);
            return;
        }
        if ((h2 & 0x1000u) != 0u) {
            // B.W (T4)
            unsigned imm10 = h1 & 0x3FFu;
            unsigned imm11 = h2 & 0x7FFu;
            uint32_t off = (S << 24) | (I1 << 23) | (I2 << 22) |
                           (imm10 << 12) | (imm11 << 1);
            if (S) off |= 0xFE000000u;
            uint32_t tgt = addr + 4u + off;
            set_text(o->text, sizeof o->text, "b.w 0x%X", (unsigned)tgt);
            return;
        }
        unsigned cond = (h1 >> 6) & 0xFu;
        if (cond < 14u) {
            unsigned imm6 = h1 & 0x3Fu;
            unsigned imm11 = h2 & 0x7FFu;
            uint32_t off = (S << 20) | (((h2 >> 11) & 1u) << 19) |
                           (((h2 >> 13) & 1u) << 18) |
                           (imm6 << 12) | (imm11 << 1);
            if (S) off |= 0xFFE00000u;
            uint32_t tgt = addr + 4u + off;
            set_text(o->text, sizeof o->text, "b%s.w 0x%X", m33_cond[cond],
                     (unsigned)tgt);
            return;
        }
        set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
        return;
    }

    // 11111: ロード/ストア単一・データ処理（即値/レジスタ）・乗除算
    if ((h1 & 0xFC00u) == 0xF800u) {
        unsigned base = h1 & 0xFFF0u;
        bool is_load = false, is_signed = false, is_byte = false, is_half = false;
        bool valid = true;
        // T3 (正の imm12)
        switch (base) {
        case 0xF880u: is_load = false; is_byte = true; break;
        case 0xF890u: is_load = true; is_byte = true; break;
        case 0xF8A0u: is_load = false; is_half = true; break;
        case 0xF8B0u: is_load = true; is_half = true; break;
        case 0xF8C0u: is_load = false; break;
        case 0xF8D0u: is_load = true; break;
        case 0xF990u: is_load = true; is_byte = true; is_signed = true; break;
        case 0xF9B0u: is_load = true; is_half = true; is_signed = true; break;
        default: valid = false; break;
        }
        if (valid) {
            unsigned rt = (h2 >> 12) & 0xFu;
            unsigned imm12 = h2 & 0xFFFu;
            const char *mn = is_signed ? (is_byte ? "ldrsb" : "ldrsh")
                            : is_byte ? (is_load ? "ldrb" : "strb")
                            : is_half ? (is_load ? "ldrh" : "strh")
                            : (is_load ? "ldr" : "str");
            if (rn == 15u) {
                set_text(o->text, sizeof o->text, "%s r%u, [pc, #0x%X]", mn,
                         rt, imm12);
            } else {
                char rnb[8];
                snprintf(rnb, sizeof rnb, "r%u", rn);
                m33_imm_mem(a, sizeof a, rnb, false, imm12, false, true);
                set_text(o->text, sizeof o->text, "%s r%u, %s", mn, rt, a);
            }
            return;
        }
        // T4 (負の imm8 / pre / post / レジスタオフセット)
        valid = true;
        switch (base) {
        case 0xF800u: is_load = false; is_byte = true; break;
        case 0xF810u: is_load = true; is_byte = true; break;
        case 0xF820u: is_load = false; is_half = true; break;
        case 0xF830u: is_load = true; is_half = true; break;
        case 0xF840u: is_load = false; break;
        case 0xF850u: is_load = true; break;
        case 0xF910u: is_load = true; is_byte = true; is_signed = true; break;
        case 0xF930u: is_load = true; is_half = true; is_signed = true; break;
        default: valid = false; break;
        }
        if (valid) {
            unsigned rt = (h2 >> 12) & 0xFu;
            const char *mn = is_signed ? (is_byte ? "ldrsb" : "ldrsh")
                            : is_byte ? (is_load ? "ldrb" : "strb")
                            : is_half ? (is_load ? "ldrh" : "strh")
                            : (is_load ? "ldr" : "str");
            if ((h2 & 0x0F00u) == 0u) {
                unsigned rm = h2 & 0xFu;
                unsigned sh = (h2 >> 4) & 3u;
                char rnb[8];
                snprintf(rnb, sizeof rnb, "r%u", rn);
                if (sh == 0u)
                    snprintf(a, sizeof a, "[%s, r%u]", rnb, rm);
                else
                    snprintf(a, sizeof a, "[%s, r%u, lsl #%u]", rnb, rm, sh);
                set_text(o->text, sizeof o->text, "%s r%u, %s", mn, rt, a);
            } else {
                bool P = (h2 & 0x0400u) != 0u;
                bool U = (h2 & 0x0200u) != 0u;
                bool W = (h2 & 0x0100u) != 0u;
                unsigned imm8 = h2 & 0xFFu;
                char rnb[8];
                snprintf(rnb, sizeof rnb, "r%u", rn);
                m33_imm_mem(a, sizeof a, rnb, !U, imm8, W, P);
                set_text(o->text, sizeof o->text, "%s r%u, %s", mn, rt, a);
            }
            return;
        }
        // 乘算・除算 (FBxx)
        if ((h1 & 0xFF00u) == 0xFB00u) {
            unsigned rd = (h2 >> 8) & 0xFu;
            unsigned rm = h2 & 0xFu;
            unsigned ra = (h2 >> 12) & 0xFu;
            if ((h1 & 0x00F0u) == 0x0000u) {
                unsigned kind = (h2 >> 4) & 0xFu;
                if (kind == 0u) {
                    if (ra == 15u)
                        set_text(o->text, sizeof o->text, "mul r%u, r%u, r%u",
                                 rd, rn, rm);
                    else
                        set_text(o->text, sizeof o->text,
                                 "mla r%u, r%u, r%u, r%u", rd, rn, rm, ra);
                } else if (kind == 1u) {
                    set_text(o->text, sizeof o->text,
                             "mls r%u, r%u, r%u, r%u", rd, rn, rm, ra);
                } else {
                    set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
                }
                return;
            }
            if ((h1 & 0xFFF0u) == 0xFB90u || (h1 & 0xFFF0u) == 0xFBB0u) {
                set_text(o->text, sizeof o->text, "%s r%u, r%u, r%u",
                         (h1 & 0x0020u) ? "udiv" : "sdiv", rd, rn, rm);
                return;
            }
            if ((h1 & 0xFFF0u) == 0xFBA0u || (h1 & 0xFFF0u) == 0xFB80u) {
                unsigned rdlo = (h2 >> 12) & 0xFu;
                unsigned rdhi = (h2 >> 8) & 0xFu;
                set_text(o->text, sizeof o->text, "%s r%u, r%u, r%u, r%u",
                         (h1 & 0x0020u) ? "umull" : "smull", rdlo, rdhi, rn,
                         rm);
                return;
            }
            set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
            return;
        }
        // データ処理（レジスタ）: FAxx/FBxx
        if ((h1 & 0xFF00u) == 0xFA00u) {
            unsigned op = (h1 >> 4) & 0xFu;
            unsigned rd = (h2 >> 8) & 0xFu;
            unsigned rm = h2 & 0xFu;
            // 拡張（SXTH/SXTB/UXTH/UXTB）
            if ((h1 & 0xFF0Fu) == 0xFA0Fu &&
                (op == 0u || op == 1u || op == 4u || op == 5u)) {
                const char *mn = op == 0u ? "sxth" : op == 1u ? "uxth"
                                : op == 4u ? "sxtb" : "uxtb";
                unsigned rot = (((unsigned)(h2 >> 4) & 3u) * 8u);
                if (rot == 0u)
                    set_text(o->text, sizeof o->text, "%s r%u, r%u", mn, rd,
                             rm);
                else
                    set_text(o->text, sizeof o->text,
                             "%s r%u, r%u, ror #%u", mn, rd, rm, rot);
                return;
            }
            // REV/REV16/REVSH/RBIT/CLZ
            if ((h1 & 0xFFF0u) == 0xFA90u || (h1 & 0xFFF0u) == 0xFAB0u) {
                unsigned kind = (h2 >> 4) & 0xFu;
                const char *mn = NULL;
                if ((h1 & 0xFFF0u) == 0xFAB0u && kind == 8u) mn = "clz";
                else if ((h1 & 0xFFF0u) == 0xFA90u && kind == 8u) mn = "rev";
                else if ((h1 & 0xFFF0u) == 0xFA90u && kind == 9u) mn = "rev16";
                else if ((h1 & 0xFFF0u) == 0xFA90u && kind == 0xBu) mn = "revsh";
                else if ((h1 & 0xFFF0u) == 0xFA90u && kind == 0xAu) mn = "rbit";
                if (mn) {
                    set_text(o->text, sizeof o->text, "%s r%u, r%u", mn, rd,
                             rm);
                    return;
                }
            }
            // レジスタシフト
            if (op == 0u || op == 2u || op == 4u || op == 6u) {
                static const char *const sn[4] = {"lsl", "lsr", "asr", "ror"};
                set_text(o->text, sizeof o->text, "%s r%u, r%u, r%u",
                         sn[op / 2u], rd, rn, rm);
                return;
            }
            set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
            return;
        }
    }
    set_text(o->text, sizeof o->text, ".word 0x%08X", (unsigned)w);
}

static bool decm33_raw(const uint8_t *p, uint32_t n, uint32_t addr,
                       fdis_insn_t *o) {
    if (n < 2) {
        o->len = 1;
        set_text(o->text, sizeof o->text, ".byte $%02X", p[0]);
        return true;
    }
    uint16_t h = (uint16_t)(p[0] | ((unsigned)p[1] << 8));
    if (h >= 0xE800u) {
        if (n < 4) {
            o->len = 2;
            set_text(o->text, sizeof o->text, ".short $%04X", h);
            return true;
        }
        uint16_t h2 = (uint16_t)(p[2] | ((unsigned)p[3] << 8));
        decm33_32(&h2, addr, o, h);
        return true;
    }
    o->len = 2;
    unsigned rd = h & 7u, rn = (h >> 3) & 7u, rm = (h >> 6) & 7u;
    if (h < 0x1800u) {
        unsigned op = h >> 11;
        unsigned imm5 = (h >> 6) & 0x1Fu;
        if (op == 0u && imm5 == 0u) {
            set_text(o->text, sizeof o->text, "movs r%u, r%u", rd,
                     (h >> 3) & 7u);
        } else {
            static const char *const sn[3] = {"lsls", "lsrs", "asrs"};
            unsigned sh = (op == 0u) ? imm5 : (imm5 ? imm5 : 32u);
            set_text(o->text, sizeof o->text, "%s r%u, r%u, #%u", sn[op], rd,
                     (h >> 3) & 7u, sh);
        }
        return true;
    }
    if (h < 0x2000u) {
        unsigned op = (h >> 9) & 3u;
        unsigned imm3 = (h >> 6) & 7u;
        unsigned rn3 = (h >> 3) & 7u;
        if (op == 0u)
            set_text(o->text, sizeof o->text, "adds r%u, r%u, r%u", rd, rn3,
                     imm3);
        else if (op == 1u)
            set_text(o->text, sizeof o->text, "subs r%u, r%u, r%u", rd, rn3,
                     imm3);
        else if (op == 2u)
            set_text(o->text, sizeof o->text, "adds r%u, r%u, #%u", rd, rn3,
                     imm3);
        else
            set_text(o->text, sizeof o->text, "subs r%u, r%u, #%u", rd, rn3,
                     imm3);
        return true;
    }
    if (h < 0x4000u) {
        unsigned op = h >> 11;
        unsigned r8 = (h >> 8) & 7u;
        unsigned imm8 = h & 0xFFu;
        if (op == 4u)
            set_text(o->text, sizeof o->text, "movs r%u, #%u", r8, imm8);
        else if (op == 5u)
            set_text(o->text, sizeof o->text, "cmp r%u, #%u", r8, imm8);
        else if (op == 6u)
            set_text(o->text, sizeof o->text, "adds r%u, #%u", r8, imm8);
        else
            set_text(o->text, sizeof o->text, "subs r%u, #%u", r8, imm8);
        return true;
    }
    if (h < 0x4400u) {
        unsigned op = (h >> 6) & 0xFu;
        static const char *const dn[16] = {
            "ands", "eors", "lsls", "lsrs", "asrs", "adcs", "sbcs", "rors",
            "tst", "rsbs", "cmp", "cmn", "orrs", "muls", "bics", "mvns"
        };
        if (op == 8u || op == 10u || op == 11u)
            set_text(o->text, sizeof o->text, "%s r%u, r%u", dn[op], rd,
                     (h >> 3) & 7u);
        else if (op == 9u)
            set_text(o->text, sizeof o->text, "rsbs r%u, r%u, #0", rd,
                     (h >> 3) & 7u);
        else
            set_text(o->text, sizeof o->text, "%s r%u, r%u", dn[op], rd,
                     (h >> 3) & 7u);
        (void)rm;
        return true;
    }
    if ((h & 0xFC00u) == 0x4400u) {
        unsigned op = (h >> 8) & 3u;
        unsigned bit7 = (h >> 7) & 1u;
        unsigned rm4 = (h >> 3) & 0xFu;
        unsigned rdl = rd | (bit7 << 3);
        if (op == 0u) {
            set_text(o->text, sizeof o->text, "add r%u, r%u", rdl, rm4);
        } else if (op == 1u) {
            set_text(o->text, sizeof o->text, "cmp r%u, r%u", rdl, rm4);
        } else if (op == 2u) {
            set_text(o->text, sizeof o->text, "mov r%u, r%u", rdl, rm4);
        } else if ((h & 7u) == 0u) {
            set_text(o->text, sizeof o->text, "%s r%u",
                     bit7 ? "blx" : "bx", rm4);
        } else {
            set_text(o->text, sizeof o->text, ".short $%04X", h);
        }
        return true;
    }
    if ((h & 0xF800u) == 0x4800u) {
        unsigned rt = (h >> 8) & 7u;
        unsigned imm8 = h & 0xFFu;
        uint32_t target = ((addr + 4u) & ~3u) + (imm8 << 2);
        set_text(o->text, sizeof o->text, "ldr r%u, [pc, #0x%X] ; 0x%X", rt,
                 (unsigned)(target - ((addr + 4u) & ~3u)),
                 (unsigned)target);
        return true;
    }
    if ((h & 0xF000u) == 0x5000u) {
        unsigned op = (h >> 9) & 7u;
        static const char *const mn[8] = {
            "str", "strh", "strb", "ldrsb", "ldr", "ldrh", "ldrb", "ldrsh"
        };
        unsigned rn3 = (h >> 3) & 7u;
        set_text(o->text, sizeof o->text, "%s r%u, [r%u, r%u]", mn[op], rd,
                 rn3, rm);
        return true;
    }
    if (h >= 0x6000u && h < 0xA000u) {
        unsigned top = h >> 11;
        unsigned imm5 = (h >> 6) & 0x1Fu;
        if (top == 0x12u || top == 0x13u) {
            unsigned rt = (h >> 8) & 7u;
            unsigned imm8 = h & 0xFFu;
            char mn[8];
            snprintf(mn, sizeof mn, "%s", (top == 0x12u) ? "str" : "ldr");
            if (imm8 == 0u)
                set_text(o->text, sizeof o->text, "%s r%u, [sp]", mn, rt);
            else
                set_text(o->text, sizeof o->text, "%s r%u, [sp, #0x%X]", mn,
                         rt, imm8 << 2);
            return true;
        }
        static const char *const mn[8] = {
            "str", "ldr", "strb", "ldrb", "strh", "ldrh", NULL, NULL
        };
        unsigned idx = top - 0xCu;
        if (idx < 6u && mn[idx]) {
            unsigned imm = (idx >= 4u) ? (imm5 << 1)
                           : (idx >= 2u) ? imm5 : (imm5 << 2);
            unsigned rn3 = (h >> 3) & 7u;
            if (imm == 0u)
                set_text(o->text, sizeof o->text, "%s r%u, [r%u]", mn[idx],
                         rd, rn3);
            else
                set_text(o->text, sizeof o->text, "%s r%u, [r%u, #0x%X]",
                         mn[idx], rd, rn3, imm);
            return true;
        }
    }
    if ((h & 0xF000u) == 0xA000u) {
        unsigned r8 = (h >> 8) & 7u;
        unsigned imm8 = h & 0xFFu;
        if ((h & 0x0800u) == 0u) {
            uint32_t target = ((addr + 4u) & ~3u) + (imm8 << 2);
            set_text(o->text, sizeof o->text, "adr r%u, 0x%X", r8, (unsigned)target);
        } else {
            if (imm8 == 0u)
                set_text(o->text, sizeof o->text, "add r%u, sp, #0", r8);
            else
                set_text(o->text, sizeof o->text, "add r%u, sp, #0x%X", r8,
                         imm8 << 2);
        }
        return true;
    }
    if ((h & 0xFF00u) == 0xBF00u) {
        unsigned mask = h & 0xFu;
        unsigned firstcond = (h >> 4) & 0xFu;
        if (mask == 0u) {
            static const char *const hn[5] = {
                "nop", "yield", "wfe", "wfi", "sev"
            };
            if (firstcond < 5u)
                set_text(o->text, sizeof o->text, "%s", hn[firstcond]);
            else
                set_text(o->text, sizeof o->text, ".short $%04X", h);
            return true;
        }
        unsigned first = 0u;
        while (first < 4u && !(mask & (1u << first))) first++;
        unsigned cnt = 4u - first;
        char suf[8];
        unsigned sp = 0;
        // 最初の命令は firstcond そのもの。2 つ目以降の T/E をニーモニックに付ける
        for (unsigned k = 1u; k < cnt; k++) {
            unsigned bit = (mask >> (4u - k)) & 1u;
            unsigned cond = (firstcond & ~1u) | bit;
            suf[sp++] = (cond == firstcond) ? 't' : 'e';
        }
        suf[sp] = '\0';
        if (firstcond < 14u)
            set_text(o->text, sizeof o->text, "it%s %s", suf,
                     m33_cond[firstcond]);
        else
            set_text(o->text, sizeof o->text, ".short $%04X", h);
        return true;
    }
    if ((h & 0xF500u) == 0xB100u) {
        bool nz = (h & 0x0800u) != 0u;
        unsigned i = (h >> 9) & 1u;
        unsigned imm5 = (h >> 3) & 0x1Fu;
        unsigned rn3 = h & 7u;
        unsigned imm = (i << 5) | imm5;
        uint32_t target = addr + 4u + (imm << 1);
        set_text(o->text, sizeof o->text, "%s r%u, 0x%X",
                 nz ? "cbnz" : "cbz", rn3, (unsigned)target);
        return true;
    }
    if ((h & 0xFF00u) == 0xB000u) {
        bool sub = (h & 0x0080u) != 0u;
        unsigned imm = (h & 0x7Fu) << 2;
        if (imm == 0u)
            set_text(o->text, sizeof o->text, "%s sp, #0", sub ? "sub" : "add");
        else
            set_text(o->text, sizeof o->text, "%s sp, #0x%X",
                     sub ? "sub" : "add", imm);
        return true;
    }
    if ((h & 0xFF00u) == 0xB200u) {
        unsigned kind = (h >> 6) & 3u;
        static const char *const exn[4] = {"sxth", "sxtb", "uxth", "uxtb"};
        set_text(o->text, sizeof o->text, "%s r%u, r%u", exn[kind], rd,
                 (h >> 3) & 7u);
        return true;
    }
    if ((h & 0xFF00u) == 0xBA00u) {
        unsigned kind = (h >> 6) & 3u;
        const char *mn = kind == 0u ? "rev" : kind == 1u ? "rev16"
                        : kind == 3u ? "revsh" : NULL;
        if (mn)
            set_text(o->text, sizeof o->text, "%s r%u, r%u", mn, rd,
                     (h >> 3) & 7u);
        else
            set_text(o->text, sizeof o->text, ".short $%04X", h);
        return true;
    }
    if ((h & 0xFF00u) == 0xBE00u) {
        set_text(o->text, sizeof o->text, "bkpt #%u", h & 0xFFu);
        return true;
    }
    if ((h & 0xFE00u) == 0xB400u) {
        char list[48];
        m33_rlist(list, sizeof list, h & 0xFFu, 8u, (h & 0x100u) != 0u, false);
        set_text(o->text, sizeof o->text, "push %s", list);
        return true;
    }
    if ((h & 0xFE00u) == 0xBC00u) {
        char list[48];
        m33_rlist(list, sizeof list, h & 0xFFu, 8u, false, (h & 0x100u) != 0u);
        set_text(o->text, sizeof o->text, "pop %s", list);
        return true;
    }
    if ((h & 0xFFE0u) == 0xB660u) {
        bool dis = (h & 0x0010u) != 0u;
        bool iflag = (h & 2u) != 0u;
        bool fflag = (h & 1u) != 0u;
        if (!iflag && !fflag) {
            set_text(o->text, sizeof o->text, ".short $%04X", h);
            return true;
        }
        set_text(o->text, sizeof o->text, "%s %s%s",
                 dis ? "cpsid" : "cpsie", iflag ? "i" : "",
                 fflag ? "f" : "");
        return true;
    }
    if ((h & 0xFFF7u) == 0xB650u) {
        set_text(o->text, sizeof o->text, "setend %s",
                 (h & 8u) ? "be" : "le");
        return true;
    }
    if ((h & 0xF000u) == 0xC000u) {
        bool load = (h & 0x0800u) != 0u;
        unsigned rn3 = (h >> 8) & 7u;
        char list[48];
        m33_rlist(list, sizeof list, h & 0xFFu, 8u, false, false);
        set_text(o->text, sizeof o->text, "%s r%u!, %s",
                 load ? "ldmia" : "stmia", rn3, list);
        return true;
    }
    if ((h & 0xF000u) == 0xD000u) {
        unsigned cond = (h >> 8) & 0xFu;
        if (cond < 14u) {
            int32_t off = (int32_t)(int8_t)(h & 0xFFu) * 2;
            uint32_t target = addr + 4u + (uint32_t)off;
            set_text(o->text, sizeof o->text, "b%s 0x%X", m33_cond[cond],
                     (unsigned)target);
        } else if (cond == 14u) {
            set_text(o->text, sizeof o->text, "udf #%u", h & 0xFFu);
        } else {
            set_text(o->text, sizeof o->text, "svc #%u", h & 0xFFu);
        }
        return true;
    }
    if ((h & 0xF800u) == 0xE000u) {
        uint32_t off = ((uint32_t)(h & 0x7FFu)) << 1;
        if (off & 0x800u) off |= 0xFFFFF000u;
        uint32_t target = addr + 4u + off;
        set_text(o->text, sizeof o->text, "b 0x%X", (unsigned)target);
        return true;
    }
    set_text(o->text, sizeof o->text, ".short $%04X", h);
    (void)rn;
    return true;
}

// M33 の r13/r14/r15 は sp/lr/pc と書く（objdump と同じ読みやすさ）
static bool decm33(const uint8_t *p, uint32_t n, uint32_t addr,
                   fdis_insn_t *o) {
    (void)decm33_raw(p, n, addr, o);
    char out[56];
    size_t j = 0;
    for (size_t i = 0; o->text[i] && j + 1u < sizeof out;) {
        if (o->text[i] == 'r' && o->text[i + 1] == '1' &&
            o->text[i + 2] >= '3' && o->text[i + 2] <= '5' &&
            !(o->text[i + 3] >= '0' && o->text[i + 3] <= '9')) {
            const char *r = (o->text[i + 2] == '3') ? "sp"
                            : (o->text[i + 2] == '4') ? "lr" : "pc";
            out[j++] = r[0];
            out[j++] = r[1];
            i += 3;
        } else {
            out[j++] = o->text[i++];
        }
    }
    out[j] = '\0';
    memcpy(o->text, out, j + 1u);
    return true;
}

// ---- Z80（公式命令と、よく使う非公式の IXH/IXL・SLL・DDCB の写し）----
static const char *const zr8n[8] = {
    "B", "C", "D", "E", "H", "L", "(HL)", "A"
};
static const char *const zrpn[4] = {"BC", "DE", "HL", "SP"};
static const char *const zrp2n[4] = {"BC", "DE", "HL", "AF"};
static const char *const zccn[8] = {"NZ", "Z", "NC", "C", "PO", "PE", "P", "M"};
static const char *const zshn[8] = {
    "RLC", "RRC", "RL", "RR", "SLA", "SRA", "SLL", "SRL"
};
static const char *const zidxnm[3] = {"HL", "IX", "IY"};

static const char *zr8_idx(int idx, unsigned r) {
    if (idx != 0 && r == 4) return (idx == 1) ? "IXH" : "IYH";
    if (idx != 0 && r == 5) return (idx == 1) ? "IXL" : "IYL";
    return zr8n[r & 7u];
}
static void zidx_mem(char *buf, size_t cap, int idx, int8_t d) {
    const char *nm = zidxnm[idx];
    if (d >= 0) snprintf(buf, cap, "(%s+$%02X)", nm, (unsigned)(uint8_t)d);
    else snprintf(buf, cap, "(%s-$%02X)", nm, (unsigned)(uint8_t)(-(int)d));
}
static const char *zrp_idx(int idx, unsigned p) {
    if ((p & 3u) == 2u && idx != 0) return zidxnm[idx];
    return zrpn[p & 3u];
}
static void zalu_text(char *dst, size_t cap, unsigned y, const char *opnd) {
    switch (y & 7u) {
    case 0: snprintf(dst, cap, "ADD A,%s", opnd); break;
    case 1: snprintf(dst, cap, "ADC A,%s", opnd); break;
    case 2: snprintf(dst, cap, "SUB %s", opnd); break;
    case 3: snprintf(dst, cap, "SBC A,%s", opnd); break;
    case 4: snprintf(dst, cap, "AND %s", opnd); break;
    case 5: snprintf(dst, cap, "XOR %s", opnd); break;
    case 6: snprintf(dst, cap, "OR %s", opnd); break;
    default: snprintf(dst, cap, "CP %s", opnd); break;
    }
}
static bool z80_trunc(const uint8_t *p, fdis_insn_t *o, uint32_t need,
                      uint32_t n) {
    if (need <= n) return false;
    o->len = 1;
    set_text(o->text, sizeof o->text, ".byte $%02X", p[0]);
    return true;
}
static bool decz80_cb(const uint8_t *p, uint32_t n, fdis_insn_t *o) {
    if (z80_trunc(p, o, 2, n)) return true;
    const uint8_t op = p[1];
    const unsigned grp = (op >> 6) & 3u;
    const unsigned y = (op >> 3) & 7u;
    const unsigned z = op & 7u;
    o->len = 2;
    if (grp == 0u)
        set_text(o->text, sizeof o->text, "%s %s", zshn[y], zr8n[z]);
    else if (grp == 1u)
        set_text(o->text, sizeof o->text, "BIT %u,%s", y, zr8n[z]);
    else if (grp == 2u)
        set_text(o->text, sizeof o->text, "RES %u,%s", y, zr8n[z]);
    else
        set_text(o->text, sizeof o->text, "SET %u,%s", y, zr8n[z]);
    return true;
}
static bool decz80_ed(const uint8_t *p, uint32_t n, fdis_insn_t *o) {
    if (z80_trunc(p, o, 2, n)) return true;
    const uint8_t op = p[1];
    // ED 40..7F: IN/OUT (C)、16 ビット加減、LD (nn),rr、NEG、RETN/RETI、IM、I/R
    if (op >= 0x40u && op <= 0x7Fu) {
        const unsigned r = (op >> 3) & 7u;
        const unsigned ph = (op >> 4) & 3u;
        if ((op & 0xC7u) == 0x40u) { // IN r,(C)
            o->len = 2;
            if (r == 6u) set_text(o->text, sizeof o->text, "IN (C)");
            else set_text(o->text, sizeof o->text, "IN %s,(C)", zr8n[r]);
            return true;
        }
        if ((op & 0xC7u) == 0x41u) { // OUT (C),r
            o->len = 2;
            if (r == 6u) set_text(o->text, sizeof o->text, "OUT (C),0");
            else set_text(o->text, sizeof o->text, "OUT (C),%s", zr8n[r]);
            return true;
        }
        if ((op & 0xCFu) == 0x42u) { // SBC HL,rr
            o->len = 2;
            set_text(o->text, sizeof o->text, "SBC HL,%s", zrpn[ph]);
            return true;
        }
        if ((op & 0xCFu) == 0x4Au) { // ADC HL,rr
            o->len = 2;
            set_text(o->text, sizeof o->text, "ADC HL,%s", zrpn[ph]);
            return true;
        }
        if ((op & 0xCFu) == 0x43u) { // LD (nn),rr
            if (z80_trunc(p, o, 4, n)) return true;
            const unsigned nn = (unsigned)p[2] | ((unsigned)p[3] << 8);
            o->len = 4;
            set_text(o->text, sizeof o->text, "LD ($%04X),%s", nn, zrpn[ph]);
            return true;
        }
        if ((op & 0xCFu) == 0x4Bu) { // LD rr,(nn)
            if (z80_trunc(p, o, 4, n)) return true;
            const unsigned nn = (unsigned)p[2] | ((unsigned)p[3] << 8);
            o->len = 4;
            set_text(o->text, sizeof o->text, "LD %s,($%04X)", zrpn[ph], nn);
            return true;
        }
        if ((op & 0xE7u) == 0x44u) { // NEG の別名
            o->len = 2;
            set_text(o->text, sizeof o->text, "NEG");
            return true;
        }
        if ((op & 0xE7u) == 0x45u) { // RETN / RETI
            o->len = 2;
            set_text(o->text, sizeof o->text, (op & 0x08u) ? "RETI" : "RETN");
            return true;
        }
        if ((op & 0xC7u) == 0x46u) { // IM 0/1/2
            unsigned im = 0u;
            if ((op & 0x38u) == 0x10u) im = 1u;
            else if ((op & 0x38u) == 0x18u) im = 2u;
            o->len = 2;
            set_text(o->text, sizeof o->text, "IM %u", im);
            return true;
        }
        switch (op) {
        case 0x47: o->len = 2; set_text(o->text, sizeof o->text, "LD I,A"); return true;
        case 0x4F: o->len = 2; set_text(o->text, sizeof o->text, "LD R,A"); return true;
        case 0x57: o->len = 2; set_text(o->text, sizeof o->text, "LD A,I"); return true;
        case 0x5F: o->len = 2; set_text(o->text, sizeof o->text, "LD A,R"); return true;
        case 0x67: o->len = 2; set_text(o->text, sizeof o->text, "RRD"); return true;
        case 0x6F: o->len = 2; set_text(o->text, sizeof o->text, "RLD"); return true;
        default: break;
        }
    }
    const char *blk = NULL;
    switch (op) {
    case 0xA0: blk = "LDI"; break;
    case 0xA8: blk = "LDD"; break;
    case 0xB0: blk = "LDIR"; break;
    case 0xB8: blk = "LDDR"; break;
    case 0xA1: blk = "CPI"; break;
    case 0xA9: blk = "CPD"; break;
    case 0xB1: blk = "CPIR"; break;
    case 0xB9: blk = "CPDR"; break;
    case 0xA2: blk = "INI"; break;
    case 0xAA: blk = "IND"; break;
    case 0xB2: blk = "INIR"; break;
    case 0xBA: blk = "INDR"; break;
    case 0xA3: blk = "OUTI"; break;
    case 0xAB: blk = "OUTD"; break;
    case 0xB3: blk = "OTIR"; break;
    case 0xBB: blk = "OTDR"; break;
    default: break;
    }
    if (blk) {
        o->len = 2;
        set_text(o->text, sizeof o->text, "%s", blk);
        return true;
    }
    o->len = 2;
    set_text(o->text, sizeof o->text, "DB $ED,$%02X", op);
    return true;
}
static bool decz80_idx(const uint8_t *p, uint32_t n, fdis_insn_t *o, int idx) {
    if (n < 2u) return z80_trunc(p, o, 2, n);
    const uint8_t op = p[1];
    const char *inm = zidxnm[idx];
    if (op == 0xCBu) {
        if (z80_trunc(p, o, 4, n)) return true;
        const int8_t d = (int8_t)p[2];
        const uint8_t op3 = p[3];
        const unsigned grp = (op3 >> 6) & 3u;
        const unsigned y = (op3 >> 3) & 7u;
        const unsigned z = op3 & 7u;
        char mem[16];
        zidx_mem(mem, sizeof mem, idx, d);
        o->len = 4;
        if (grp == 0u) {
            if (z == 6u) set_text(o->text, sizeof o->text, "%s %s", zshn[y], mem);
            else set_text(o->text, sizeof o->text, "%s %s,%s", zshn[y], mem, zr8n[z]);
        } else if (grp == 1u) {
            if (z == 6u) set_text(o->text, sizeof o->text, "BIT %u,%s", y, mem);
            else set_text(o->text, sizeof o->text, "BIT %u,%s,%s", y, mem, zr8n[z]);
        } else if (grp == 2u) {
            if (z == 6u) set_text(o->text, sizeof o->text, "RES %u,%s", y, mem);
            else set_text(o->text, sizeof o->text, "RES %u,%s,%s", y, mem, zr8n[z]);
        } else {
            if (z == 6u) set_text(o->text, sizeof o->text, "SET %u,%s", y, mem);
            else set_text(o->text, sizeof o->text, "SET %u,%s,%s", y, mem, zr8n[z]);
        }
        return true;
    }
    if (op == 0xDDu || op == 0xFDu || op == 0xEDu) {
        o->len = 1;
        set_text(o->text, sizeof o->text, ".byte $%02X", p[0]);
        return true;
    }
    const unsigned x = (op >> 6) & 3u;
    const unsigned y = (op >> 3) & 7u;
    const unsigned z = op & 7u;
    const unsigned ph = (op >> 4) & 3u;
    const unsigned q = (op >> 3) & 1u;
    if (x == 1u) {
        if (op == 0x76u) {
            o->len = 2;
            set_text(o->text, sizeof o->text, "HALT");
            return true;
        }
        if (z == 6u) {
            if (z80_trunc(p, o, 3, n)) return true;
            char mem[16];
            zidx_mem(mem, sizeof mem, idx, (int8_t)p[2]);
            o->len = 3;
            set_text(o->text, sizeof o->text, "LD %s,%s", zr8n[y], mem);
            return true;
        }
        if (y == 6u) {
            if (z80_trunc(p, o, 3, n)) return true;
            char mem[16];
            zidx_mem(mem, sizeof mem, idx, (int8_t)p[2]);
            o->len = 3;
            set_text(o->text, sizeof o->text, "LD %s,%s", mem, zr8n[z]);
            return true;
        }
        o->len = 2;
        set_text(o->text, sizeof o->text, "LD %s,%s", zr8_idx(idx, y),
                  zr8_idx(idx, z));
        return true;
    }
    if (x == 2u) {
        if (z == 6u) {
            if (z80_trunc(p, o, 3, n)) return true;
            char mem[16], alu[40];
            zidx_mem(mem, sizeof mem, idx, (int8_t)p[2]);
            zalu_text(alu, sizeof alu, y, mem);
            o->len = 3;
            set_text(o->text, sizeof o->text, "%s", alu);
            return true;
        }
        char alu[40];
        zalu_text(alu, sizeof alu, y, zr8_idx(idx, z));
        o->len = 2;
        set_text(o->text, sizeof o->text, "%s", alu);
        return true;
    }
    if (x == 0u) {
        if (z == 1u && q == 1u &&
            (op == 0x09u || op == 0x19u || op == 0x29u || op == 0x39u)) {
            o->len = 2;
            set_text(o->text, sizeof o->text, "ADD %s,%s",
                      inm, zrp_idx(idx, ph));
            return true;
        }
        if (op == 0x21u || op == 0x22u || op == 0x2Au) {
            if (z80_trunc(p, o, 4, n)) return true;
            const unsigned nn = (unsigned)p[2] | ((unsigned)p[3] << 8);
            o->len = 4;
            if (op == 0x21u)
                set_text(o->text, sizeof o->text, "LD %s,$%04X", inm, nn);
            else if (op == 0x22u)
                set_text(o->text, sizeof o->text, "LD ($%04X),%s", nn, inm);
            else
                set_text(o->text, sizeof o->text, "LD %s,($%04X)", inm, nn);
            return true;
        }
        if (op == 0x23u || op == 0x2Bu) {
            o->len = 2;
            set_text(o->text, sizeof o->text, "%s %s",
                      (op == 0x23u) ? "INC" : "DEC", inm);
            return true;
        }
        if (z == 4u || z == 5u) {
            if (y == 6u) {
                if (z80_trunc(p, o, 3, n)) return true;
                char mem[16];
                zidx_mem(mem, sizeof mem, idx, (int8_t)p[2]);
                o->len = 3;
                set_text(o->text, sizeof o->text, "%s %s",
                          (z == 4u) ? "INC" : "DEC", mem);
                return true;
            }
            o->len = 2;
            set_text(o->text, sizeof o->text, "%s %s",
                      (z == 4u) ? "INC" : "DEC", zr8_idx(idx, y));
            return true;
        }
        if (z == 6u) {
            if (y == 6u) {
                if (z80_trunc(p, o, 4, n)) return true;
                char mem[16];
                zidx_mem(mem, sizeof mem, idx, (int8_t)p[2]);
                o->len = 4;
                set_text(o->text, sizeof o->text, "LD %s,$%02X", mem, p[3]);
                return true;
            }
            if (z80_trunc(p, o, 3, n)) return true;
            o->len = 3;
            set_text(o->text, sizeof o->text, "LD %s,$%02X",
                      zr8_idx(idx, y), p[2]);
            return true;
        }
    }
    if (x == 3u) {
        const char *mn = NULL;
        switch (op) {
        case 0xE1u: mn = "POP"; break;
        case 0xE3u: mn = "EX (SP)%s"; break;
        case 0xE5u: mn = "PUSH"; break;
        case 0xE9u: mn = "JP"; break;
        case 0xF9u: mn = "LD SP"; break;
        default: break;
        }
        if (mn) {
            o->len = 2;
            if (op == 0xE3u)
                set_text(o->text, sizeof o->text, "EX (SP),%s", inm);
            else if (op == 0xE9u)
                set_text(o->text, sizeof o->text, "JP (%s)", inm);
            else if (op == 0xF9u)
                set_text(o->text, sizeof o->text, "LD SP,%s", inm);
            else
                set_text(o->text, sizeof o->text, "%s %s", mn, inm);
            return true;
        }
    }
    o->len = 1;
    set_text(o->text, sizeof o->text, ".byte $%02X", p[0]);
    (void)inm;
    return true;
}
static bool decz80_base(const uint8_t *p, uint32_t n, uint32_t addr,
                        fdis_insn_t *o) {
    const uint8_t op = p[0];
    const unsigned x = (op >> 6) & 3u;
    const unsigned y = (op >> 3) & 7u;
    const unsigned z = op & 7u;
    const unsigned ph = (op >> 4) & 3u;
    const unsigned q = (op >> 3) & 1u;
    if (x == 0u) {
        if (z == 0u) {
            o->len = 1;
            if (op == 0x00u) { set_text(o->text, sizeof o->text, "NOP"); return true; }
            if (op == 0x08u) { set_text(o->text, sizeof o->text, "EX AF,AF'"); return true; }
            if (op == 0x10u || op == 0x18u || op == 0x20u || op == 0x28u ||
                op == 0x30u || op == 0x38u) {
                if (z80_trunc(p, o, 2, n)) return true;
                const int8_t d = (int8_t)p[1];
                const uint32_t t = (uint32_t)((int32_t)addr + 2 + d) & 0xFFFFu;
                o->len = 2;
                if (op == 0x18u)
                    set_text(o->text, sizeof o->text, "JR $%04X", (unsigned)t);
                else if (op == 0x10u)
                    set_text(o->text, sizeof o->text, "DJNZ $%04X", (unsigned)t);
                else
                    set_text(o->text, sizeof o->text, "JR %s,$%04X",
                              zccn[y & 3u], (unsigned)t);
                return true;
            }
        } else if (z == 1u) {
            if (q == 0u) {
                if (z80_trunc(p, o, 3, n)) return true;
                const unsigned nn = (unsigned)p[1] | ((unsigned)p[2] << 8);
                o->len = 3;
                set_text(o->text, sizeof o->text, "LD %s,$%04X", zrpn[ph], nn);
            } else {
                o->len = 1;
                set_text(o->text, sizeof o->text, "ADD HL,%s", zrpn[ph]);
            }
            return true;
        } else if (z == 2u) {
            if (q == 0u) {
                if (ph == 0u) { o->len = 1; set_text(o->text, sizeof o->text, "LD (BC),A"); return true; }
                if (ph == 1u) { o->len = 1; set_text(o->text, sizeof o->text, "LD (DE),A"); return true; }
                if (z80_trunc(p, o, 3, n)) return true;
                const unsigned nn = (unsigned)p[1] | ((unsigned)p[2] << 8);
                o->len = 3;
                if (ph == 2u)
                    set_text(o->text, sizeof o->text, "LD ($%04X),HL", nn);
                else
                    set_text(o->text, sizeof o->text, "LD ($%04X),A", nn);
                return true;
            }
            if (ph == 0u) { o->len = 1; set_text(o->text, sizeof o->text, "LD A,(BC)"); return true; }
            if (ph == 1u) { o->len = 1; set_text(o->text, sizeof o->text, "LD A,(DE)"); return true; }
            if (z80_trunc(p, o, 3, n)) return true;
            const unsigned nn = (unsigned)p[1] | ((unsigned)p[2] << 8);
            o->len = 3;
            if (ph == 2u)
                set_text(o->text, sizeof o->text, "LD HL,($%04X)", nn);
            else
                set_text(o->text, sizeof o->text, "LD A,($%04X)", nn);
            return true;
        } else if (z == 3u) {
            o->len = 1;
            set_text(o->text, sizeof o->text, "%s %s",
                      (q == 0u) ? "INC" : "DEC", zrpn[ph]);
            return true;
        } else if (z == 4u || z == 5u) {
            o->len = 1;
            set_text(o->text, sizeof o->text, "%s %s",
                      (z == 4u) ? "INC" : "DEC", zr8n[y]);
            return true;
        } else if (z == 6u) {
            if (z80_trunc(p, o, 2, n)) return true;
            o->len = 2;
            set_text(o->text, sizeof o->text, "LD %s,$%02X", zr8n[y], p[1]);
            return true;
        } else {
            static const char *const r[8] = {
                "RLCA", "RRCA", "RLA", "RRA", "DAA", "CPL", "SCF", "CCF"
            };
            o->len = 1;
            set_text(o->text, sizeof o->text, "%s", r[y]);
            return true;
        }
    }
    if (x == 1u) {
        o->len = 1;
        if (op == 0x76u) set_text(o->text, sizeof o->text, "HALT");
        else set_text(o->text, sizeof o->text, "LD %s,%s", zr8n[y], zr8n[z]);
        return true;
    }
    if (x == 2u) {
        char alu[40];
        zalu_text(alu, sizeof alu, y, zr8n[z]);
        o->len = 1;
        set_text(o->text, sizeof o->text, "%s", alu);
        return true;
    }
    // x == 3
    if (z == 0u) {
        o->len = 1;
        set_text(o->text, sizeof o->text, "RET %s", zccn[y]);
        return true;
    }
    if (z == 1u) {
        o->len = 1;
        if (q == 0u) set_text(o->text, sizeof o->text, "POP %s", zrp2n[ph]);
        else if (ph == 0u) set_text(o->text, sizeof o->text, "RET");
        else if (ph == 1u) set_text(o->text, sizeof o->text, "EXX");
        else if (ph == 2u) set_text(o->text, sizeof o->text, "JP (HL)");
        else set_text(o->text, sizeof o->text, "LD SP,HL");
        return true;
    }
    if (z == 2u) {
        if (z80_trunc(p, o, 3, n)) return true;
        const unsigned nn = (unsigned)p[1] | ((unsigned)p[2] << 8);
        o->len = 3;
        set_text(o->text, sizeof o->text, "JP %s,$%04X", zccn[y], nn);
        return true;
    }
    if (z == 3u) {
        o->len = 1;
        if (op == 0xC3u) {
            if (z80_trunc(p, o, 3, n)) return true;
            const unsigned nn = (unsigned)p[1] | ((unsigned)p[2] << 8);
            o->len = 3;
            set_text(o->text, sizeof o->text, "JP $%04X", nn);
        } else if (op == 0xD3u) {
            if (z80_trunc(p, o, 2, n)) return true;
            o->len = 2;
            set_text(o->text, sizeof o->text, "OUT ($%02X),A", p[1]);
        } else if (op == 0xDBu) {
            if (z80_trunc(p, o, 2, n)) return true;
            o->len = 2;
            set_text(o->text, sizeof o->text, "IN A,($%02X)", p[1]);
        } else if (op == 0xE3u) set_text(o->text, sizeof o->text, "EX (SP),HL");
        else if (op == 0xEBu) set_text(o->text, sizeof o->text, "EX DE,HL");
        else if (op == 0xF3u) set_text(o->text, sizeof o->text, "DI");
        else if (op == 0xFBu) set_text(o->text, sizeof o->text, "EI");
        else set_text(o->text, sizeof o->text, ".byte $%02X", op);
        return true;
    }
    if (z == 4u) {
        if (z80_trunc(p, o, 3, n)) return true;
        const unsigned nn = (unsigned)p[1] | ((unsigned)p[2] << 8);
        o->len = 3;
        set_text(o->text, sizeof o->text, "CALL %s,$%04X", zccn[y], nn);
        return true;
    }
    if (z == 5u) {
        if (q == 0u) {
            o->len = 1;
            set_text(o->text, sizeof o->text, "PUSH %s", zrp2n[ph]);
        } else if (ph == 0u) {
            if (z80_trunc(p, o, 3, n)) return true;
            const unsigned nn = (unsigned)p[1] | ((unsigned)p[2] << 8);
            o->len = 3;
            set_text(o->text, sizeof o->text, "CALL $%04X", nn);
        } else {
            o->len = 1;
            set_text(o->text, sizeof o->text, ".byte $%02X", op);
        }
        return true;
    }
    if (z == 6u) {
        if (z80_trunc(p, o, 2, n)) return true;
        char alu[40];
        char imm[8];
        snprintf(imm, sizeof imm, "$%02X", p[1]);
        zalu_text(alu, sizeof alu, y, imm);
        o->len = 2;
        set_text(o->text, sizeof o->text, "%s", alu);
        return true;
    }
    o->len = 1;
    set_text(o->text, sizeof o->text, "RST $%02X", (y & 7u) * 8u);
    return true;
}
static bool decz80(const uint8_t *p, uint32_t n, uint32_t addr,
                   fdis_insn_t *o) {
    if (n == 0u) return false;
    if (p[0] == 0xCBu) return decz80_cb(p, n, o);
    if (p[0] == 0xEDu) return decz80_ed(p, n, o);
    if (p[0] == 0xDDu) return decz80_idx(p, n, o, 1);
    if (p[0] == 0xFDu) return decz80_idx(p, n, o, 2);
    return decz80_base(p, n, addr, o);
}

// ---- 68000 ----
typedef struct {
    const uint8_t *p;
    uint32_t n, addr, pos;
} d68_t;

typedef struct {
    unsigned mode, reg;
    bool is_dn, is_an, is_imm, is_mem, is_alt, is_control;
    char text[40];
} d68_ea_t;

static bool d68_w(d68_t *d, uint16_t *v) {
    if (d->pos + 2u > d->n) return false;
    *v = (uint16_t)(((uint16_t)d->p[d->pos] << 8) | d->p[d->pos + 1u]);
    d->pos += 2u;
    return true;
}
static bool d68_l(d68_t *d, uint32_t *v) {
    if (d->pos + 4u > d->n) return false;
    *v = ((uint32_t)d->p[d->pos] << 24) | ((uint32_t)d->p[d->pos + 1u] << 16) |
         ((uint32_t)d->p[d->pos + 2u] << 8) | (uint32_t)d->p[d->pos + 3u];
    d->pos += 4u;
    return true;
}
static char d68_szch(int size) {
    return size == 1 ? 'B' : (size == 2 ? 'W' : 'L');
}
static int d68_size_of_code(unsigned sc) {
    if (sc == 0u) return 1;
    if (sc == 1u) return 2;
    if (sc == 2u) return 4;
    return 0;
}

static bool d68_ea(d68_t *d, unsigned mode, unsigned reg, int size, d68_ea_t *ea) {
    memset(ea, 0, sizeof *ea);
    ea->mode = mode;
    ea->reg = reg;
    if (mode == 0u) {
        set_text(ea->text, sizeof ea->text, "D%u", reg);
    } else if (mode == 1u) {
        set_text(ea->text, sizeof ea->text, "A%u", reg);
    } else if (mode == 2u) {
        set_text(ea->text, sizeof ea->text, "(A%u)", reg);
    } else if (mode == 3u) {
        set_text(ea->text, sizeof ea->text, "(A%u)+", reg);
    } else if (mode == 4u) {
        set_text(ea->text, sizeof ea->text, "-(A%u)", reg);
    } else if (mode == 5u) {
        uint16_t w;
        if (!d68_w(d, &w)) return false;
        set_text(ea->text, sizeof ea->text, "($%04X,A%u)", w, reg);
    } else if (mode == 6u) {
        uint16_t w;
        if (!d68_w(d, &w)) return false;
        unsigned idx_reg = (w >> 12) & 7u;
        bool idx_a = (w & 0x8000u) != 0;
        bool idx_l = (w & 0x0800u) != 0;
        set_text(ea->text, sizeof ea->text, "($%02X,A%u,%c%u.%c)",
                  (unsigned)(w & 0xFFu), reg, idx_a ? 'A' : 'D', idx_reg,
                  idx_l ? 'L' : 'W');
    } else if (mode == 7u) {
        if (reg == 0u) {
            uint16_t w;
            if (!d68_w(d, &w)) return false;
            set_text(ea->text, sizeof ea->text, "($%04X).W", w);
        } else if (reg == 1u) {
            uint32_t l;
            if (!d68_l(d, &l)) return false;
            set_text(ea->text, sizeof ea->text, "($%08X).L", l);
        } else if (reg == 2u) {
            uint16_t w;
            if (!d68_w(d, &w)) return false;
            set_text(ea->text, sizeof ea->text, "($%04X,PC)", w);
        } else if (reg == 3u) {
            uint16_t w;
            if (!d68_w(d, &w)) return false;
            unsigned idx_reg = (w >> 12) & 7u;
            bool idx_a = (w & 0x8000u) != 0;
            bool idx_l = (w & 0x0800u) != 0;
            set_text(ea->text, sizeof ea->text, "($%02X,PC,%c%u.%c)",
                      (unsigned)(w & 0xFFu), idx_a ? 'A' : 'D', idx_reg,
                      idx_l ? 'L' : 'W');
        } else if (reg == 4u) {
            if (size == 1) {
                uint16_t w;
                if (!d68_w(d, &w)) return false;
                set_text(ea->text, sizeof ea->text, "#$%02X", (unsigned)(w & 0xFFu));
            } else if (size == 2) {
                uint16_t w;
                if (!d68_w(d, &w)) return false;
                set_text(ea->text, sizeof ea->text, "#$%04X", w);
            } else if (size == 4) {
                uint32_t l;
                if (!d68_l(d, &l)) return false;
                set_text(ea->text, sizeof ea->text, "#$%08X", l);
            } else {
                return false;
            }
        } else {
            return false;
        }
    } else {
        return false;
    }
    ea->is_dn = (mode == 0u);
    ea->is_an = (mode == 1u);
    ea->is_imm = (mode == 7u && reg == 4u);
    ea->is_mem = (mode >= 2u && mode <= 6u) || (mode == 7u && reg <= 3u);
    ea->is_alt = ea->is_dn || (mode >= 2u && mode <= 6u) ||
                 (mode == 7u && reg <= 1u);
    ea->is_control = (mode == 2u || mode == 5u || mode == 6u) ||
                     (mode == 7u && reg <= 3u);
    return true;
}

static const char *const d68_ccn[16] = {
    "T", "F", "HI", "LS", "CC", "CS", "NE", "EQ",
    "VC", "VS", "PL", "MI", "GE", "LT", "GT", "LE"
};

static uint16_t d68_mask_rev(uint16_t m) {
    uint16_t r = 0;
    for (unsigned i = 0; i < 16u; i++)
        if (m & (1u << i)) r |= (uint16_t)(1u << (15u - i));
    return r;
}

static void d68_reglist_text(char *out, size_t cap, uint16_t mask) {
    out[0] = 0;
    if (mask == 0) {
        set_text(out, cap, "(empty)");
        return;
    }
    size_t used = 0;
    for (unsigned i = 0; i < 16u;) {
        if (!(mask & (1u << i))) {
            i++;
            continue;
        }
        unsigned j = i;
        while (j + 1u < 16u && ((j + 1u) / 8u) == (i / 8u) &&
               (mask & (1u << (j + 1u))))
            j++;
        char one[16];
        unsigned ri = i & 7u, rj = j & 7u;
        char kind = (i < 8u) ? 'D' : 'A';
        if (j == i)
            snprintf(one, sizeof one, "%c%u", kind, ri);
        else
            snprintf(one, sizeof one, "%c%u-%c%u", kind, ri, kind, rj);
        if (used > 0 && used + 1u < cap) out[used++] = '/';
        size_t l = strlen(one);
        if (used + l >= cap) l = cap - used - 1u;
        memcpy(out + used, one, l);
        used += l;
        out[used] = 0;
        i = j + 1u;
    }
}

static bool d68_movem(d68_t *d, uint16_t op, char *out, size_t cap) {
    uint16_t mask;
    if (!d68_w(d, &mask)) return false;
    bool to_reg = (op & 0x0400u) != 0;
    bool lng = (op & 0x0040u) != 0;
    int size = lng ? 4 : 2;
    unsigned mode = (op >> 3) & 7u, reg = op & 7u;
    d68_ea_t ea;
    if (!d68_ea(d, mode, reg, size, &ea)) return false;
    char list[48];
    if (to_reg) {
        bool ok = (mode == 2u || mode == 3u || mode == 5u || mode == 6u) ||
                  (mode == 7u && reg <= 3u);
        if (!ok) return false;
        d68_reglist_text(list, sizeof list, mask);
        set_text(out, cap, "MOVEM.%c %s,%s", lng ? 'L' : 'W', ea.text, list);
    } else {
        bool ok = (mode == 2u || mode == 4u || mode == 5u || mode == 6u) ||
                  (mode == 7u && reg <= 1u);
        if (!ok) return false;
        if (mode == 4u) mask = d68_mask_rev(mask);
        d68_reglist_text(list, sizeof list, mask);
        set_text(out, cap, "MOVEM.%c %s,%s", lng ? 'L' : 'W', list, ea.text);
    }
    return true;
}

static bool d68_group0(d68_t *d, uint16_t op, char *out, size_t cap) {
    // CCR / SR の即値
    if (op == 0x003Cu || op == 0x007Cu || op == 0x023Cu || op == 0x027Cu ||
        op == 0x0A3Cu || op == 0x0A7Cu) {
        uint16_t imm;
        if (!d68_w(d, &imm)) return false;
        const char *mn = (op & 0x0200u) ? ((op & 0x0800u) ? "EORI" : "ANDI")
                                         : "ORI";
        bool sr = (op & 0x0040u) != 0;
        if (sr) set_text(out, cap, "%s #$%04X,SR", mn, imm);
        else set_text(out, cap, "%s #$%02X,CCR", mn, (unsigned)(imm & 0xFFu));
        return true;
    }
    if ((op & 0x0100u) != 0) { // 動的ビット命令 / MOVEP
        unsigned mode = (op >> 3) & 7u, reg = op & 7u;
        unsigned dn = (op >> 9) & 7u;
        if (mode == 1u) { // MOVEP
            uint16_t disp;
            if (!d68_w(d, &disp)) return false;
            bool to_mem = (op & 0x0080u) != 0;
            bool lng = (op & 0x0040u) != 0;
            if (to_mem)
                set_text(out, cap, "MOVEP.%c D%u,($%04X,A%u)",
                          lng ? 'L' : 'W', dn, disp, reg);
            else
                set_text(out, cap, "MOVEP.%c ($%04X,A%u),D%u",
                          lng ? 'L' : 'W', disp, reg, dn);
            return true;
        }
        unsigned bop = (op >> 6) & 3u;
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, 1, &ea)) return false;
        if (bop == 0u) {
            if (!(ea.is_dn || ea.is_mem || ea.is_imm)) return false;
        } else {
            if (!ea.is_alt) return false;
        }
        static const char *const bm[4] = { "BTST", "BCHG", "BCLR", "BSET" };
        set_text(out, cap, "%s D%u,%s", bm[bop], dn, ea.text);
        return true;
    }
    if ((op & 0x0F00u) == 0x0800u) { // 静的ビット命令
        uint16_t bit;
        if (!d68_w(d, &bit)) return false;
        unsigned bop = (op >> 6) & 3u;
        unsigned mode = (op >> 3) & 7u, reg = op & 7u;
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, 1, &ea)) return false;
        if (bop == 0u) {
            if (!(ea.is_dn || ea.is_mem || ea.is_imm)) return false;
        } else {
            if (!ea.is_alt) return false;
        }
        static const char *const bm[4] = { "BTST", "BCHG", "BCLR", "BSET" };
        set_text(out, cap, "%s #%u,%s", bm[bop], bit, ea.text);
        return true;
    }
    unsigned sub = (op >> 9) & 7u;
    if (sub == 4u || sub == 7u) return false;
    unsigned sc = (op >> 6) & 7u;
    int size = d68_size_of_code(sc);
    if (!size) return false;
    unsigned mode = (op >> 3) & 7u, reg = op & 7u;
    uint32_t imm;
    if (size == 1) {
        uint16_t w;
        if (!d68_w(d, &w)) return false;
        imm = w & 0xFFu;
    } else if (size == 2) {
        uint16_t w;
        if (!d68_w(d, &w)) return false;
        imm = w;
    } else {
        if (!d68_l(d, &imm)) return false;
    }
    d68_ea_t ea;
    if (!d68_ea(d, mode, reg, size, &ea)) return false;
    if (sub == 6u) {
        if (!(ea.is_dn || ea.is_mem)) return false;
    } else {
        if (!ea.is_alt) return false;
    }
    static const char *const inm[8] = {
        "ORI", "ANDI", "SUBI", "ADDI", NULL, "EORI", "CMPI", NULL
    };
    if (!inm[sub]) return false;
    if (size == 1)
        set_text(out, cap, "%s.B #$%02X,%s", inm[sub], (unsigned)imm, ea.text);
    else if (size == 2)
        set_text(out, cap, "%s.W #$%04X,%s", inm[sub], (unsigned)imm, ea.text);
    else
        set_text(out, cap, "%s.L #$%08X,%s", inm[sub], (unsigned)imm, ea.text);
    return true;
}

static bool d68_move_group(d68_t *d, uint16_t op, char *out, size_t cap) {
    unsigned code = (op >> 12) & 3u;
    int size = code == 1u ? 1 : (code == 2u ? 4 : (code == 3u ? 2 : 0));
    if (!size) return false;
    unsigned dreg = (op >> 9) & 7u, dmode = (op >> 6) & 7u;
    unsigned smode = (op >> 3) & 7u, sreg = op & 7u;
    d68_ea_t src, dst;
    if (!d68_ea(d, smode, sreg, size, &src)) return false;
    if (size == 1 && src.is_an) return false;
    if (!d68_ea(d, dmode, dreg, size, &dst)) return false;
    if (dmode == 1u) {
        if (size == 1) return false;
        set_text(out, cap, "MOVEA.%c %s,%s", d68_szch(size), src.text, dst.text);
    } else {
        if (!dst.is_alt) return false;
        set_text(out, cap, "MOVE.%c %s,%s", d68_szch(size), src.text, dst.text);
    }
    return true;
}

static bool d68_group4(d68_t *d, uint16_t op, char *out, size_t cap) {
    if (op == 0x4AFCu) {
        (void)d;
        set_text(out, cap, "ILLEGAL");
        return true;
    }
    int opmode = (int)((op >> 6) & 7u);
    int sub = (int)((op >> 9) & 7u);
    unsigned mode = (op >> 3) & 7u, reg = op & 7u;
    if (opmode == 6) { // CHK <ea>,Dn
        unsigned dn = (op >> 9) & 7u;
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, 2, &ea) || ea.is_an) return false;
        set_text(out, cap, "CHK.W %s,D%u", ea.text, dn);
        return true;
    }
    if (opmode == 7) { // LEA <ea>,An
        unsigned an = (op >> 9) & 7u;
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, 4, &ea) || !ea.is_control) return false;
        set_text(out, cap, "LEA %s,A%u", ea.text, an);
        return true;
    }
    if (sub <= 3 && opmode <= 2) {
        int size = opmode == 0 ? 1 : (opmode == 1 ? 2 : 4);
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, size, &ea) || !ea.is_alt) return false;
        static const char *const nm[4] = { "NEGX", "CLR", "NEG", "NOT" };
        set_text(out, cap, "%s.%c %s", nm[sub], d68_szch(size), ea.text);
        return true;
    }
    if (sub == 7) {
        if (op >= 0x4E40u && op <= 0x4E7Fu) {
            if (op <= 0x4E4Fu) {
                set_text(out, cap, "TRAP #%u", (unsigned)(op & 15u));
                return true;
            }
            if (op <= 0x4E57u) {
                uint16_t w;
                if (!d68_w(d, &w)) return false;
                set_text(out, cap, "LINK A%u,#$%04X", (unsigned)(op & 7u), w);
                return true;
            }
            if (op <= 0x4E5Fu) {
                set_text(out, cap, "UNLK A%u", (unsigned)(op & 7u));
                return true;
            }
            if (op <= 0x4E67u) {
                set_text(out, cap, "MOVE A%u,USP", (unsigned)(op & 7u));
                return true;
            }
            if (op <= 0x4E6Fu) {
                set_text(out, cap, "MOVE USP,A%u", (unsigned)(op & 7u));
                return true;
            }
            if (op == 0x4E70u) { set_text(out, cap, "RESET"); return true; }
            if (op == 0x4E71u) { set_text(out, cap, "NOP"); return true; }
            if (op == 0x4E72u) {
                uint16_t w;
                if (!d68_w(d, &w)) return false;
                set_text(out, cap, "STOP #$%04X", w);
                return true;
            }
            if (op == 0x4E73u) { set_text(out, cap, "RTE"); return true; }
            if (op == 0x4E75u) { set_text(out, cap, "RTS"); return true; }
            if (op == 0x4E76u) { set_text(out, cap, "TRAPV"); return true; }
            if (op == 0x4E77u) { set_text(out, cap, "RTR"); return true; }
            return false;
        }
        if ((op >= 0x4E80u && op <= 0x4EBFu) ||
            (op >= 0x4EC0u && op <= 0x4EFFu)) {
            bool jsr = (op <= 0x4EBFu);
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, 4, &ea) || !ea.is_control) return false;
            set_text(out, cap, "%s %s", jsr ? "JSR" : "JMP", ea.text);
            return true;
        }
        return false;
    }
    if (opmode == 3) {
        if (sub == 0) {
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, 2, &ea) || !ea.is_alt) return false;
            set_text(out, cap, "MOVE SR,%s", ea.text);
            return true;
        }
        if (sub == 2 || sub == 3) {
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, 2, &ea) || ea.is_an) return false;
            set_text(out, cap, "MOVE %s,%s", ea.text, sub == 2 ? "CCR" : "SR");
            return true;
        }
        if (sub == 4) {
            if (mode == 0u) {
                set_text(out, cap, "EXT.L D%u", reg);
                return true;
            }
            return d68_movem(d, op, out, cap);
        }
        if (sub == 5) {
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, 1, &ea) || !ea.is_alt) return false;
            set_text(out, cap, "TAS %s", ea.text);
            return true;
        }
        if (sub == 6) return d68_movem(d, op, out, cap);
        return false;
    }
    if (sub == 4) {
        if (opmode == 0) {
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, 1, &ea) || !ea.is_alt) return false;
            set_text(out, cap, "NBCD %s", ea.text);
            return true;
        }
        if (opmode == 1) {
            if (mode == 0u) {
                set_text(out, cap, "SWAP D%u", reg);
                return true;
            }
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, 4, &ea) || !ea.is_control) return false;
            set_text(out, cap, "PEA %s", ea.text);
            return true;
        }
        if (opmode == 2) {
            if (mode == 0u) {
                set_text(out, cap, "EXT.W D%u", reg);
                return true;
            }
            return d68_movem(d, op, out, cap);
        }
        if (opmode == 3) {
            if (mode == 0u) {
                set_text(out, cap, "EXT.L D%u", reg);
                return true;
            }
            return d68_movem(d, op, out, cap);
        }
        return false;
    }
    if (sub == 5 && opmode <= 2) {
        int size = opmode == 0 ? 1 : (opmode == 1 ? 2 : 4);
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, size, &ea)) return false;
        if (ea.is_an || ea.is_imm) return false;
        set_text(out, cap, "TST.%c %s", d68_szch(size), ea.text);
        return true;
    }
    if (sub == 6 && opmode == 2) return d68_movem(d, op, out, cap);
    return false;
}

static bool d68_group5(d68_t *d, uint16_t op, char *out, size_t cap) {
    if ((op & 0x00C0u) == 0x00C0u) {
        unsigned cc = (op >> 8) & 15u;
        if ((op & 0x0038u) == 0x0008u) { // DBcc
            uint16_t w;
            if (!d68_w(d, &w)) return false;
            unsigned dn = op & 7u;
            uint32_t target = d->addr + 2u + (uint32_t)(int32_t)(int16_t)w;
            char mn[16];
            if (cc == 0u) snprintf(mn, sizeof mn, "DBT");
            else if (cc == 1u) snprintf(mn, sizeof mn, "DBRA");
            else snprintf(mn, sizeof mn, "DB%s", d68_ccn[cc]);
            set_text(out, cap, "%s D%u,$%08X", mn, dn, target);
            return true;
        }
        d68_ea_t ea;
        if (!d68_ea(d, (op >> 3) & 7u, op & 7u, 1, &ea) || !ea.is_alt)
            return false;
        set_text(out, cap, "S%s %s", d68_ccn[cc], ea.text);
        return true;
    }
    bool is_sub = ((op >> 8) & 1u) != 0;
    unsigned sc = (op >> 6) & 3u;
    int size = d68_size_of_code(sc);
    if (!size) return false;
    unsigned val = (op >> 9) & 7u;
    if (val == 0u) val = 8u;
    unsigned mode = (op >> 3) & 7u, reg = op & 7u;
    d68_ea_t ea;
    if (!d68_ea(d, mode, reg, size, &ea)) return false;
    if (mode == 1u) {
        if (size == 1) return false;
    } else {
        if (!ea.is_alt) return false;
    }
    set_text(out, cap, "%s.%c #%u,%s", is_sub ? "SUBQ" : "ADDQ",
              d68_szch(size), val, ea.text);
    return true;
}

static bool d68_group6(d68_t *d, uint16_t op, char *out, size_t cap) {
    unsigned cc = (op >> 8) & 15u;
    int32_t disp;
    bool has_word = ((op & 0xFFu) == 0);
    if (has_word) {
        uint16_t w;
        if (!d68_w(d, &w)) return false;
        disp = (int16_t)w;
    } else {
        disp = (int8_t)(op & 0xFFu);
    }
    uint32_t target = d->addr + 2u + (uint32_t)disp;
    char mn[16];
    if (cc == 0u) snprintf(mn, sizeof mn, "BRA");
    else if (cc == 1u) snprintf(mn, sizeof mn, "BSR");
    else snprintf(mn, sizeof mn, "B%s", d68_ccn[cc]);
    set_text(out, cap, "%s.%c $%08X", mn, has_word ? 'W' : 'S', target);
    return true;
}

static bool d68_group7(d68_t *d, uint16_t op, char *out, size_t cap) {
    (void)d;
    if ((op & 0x0100u) != 0) return false;
    unsigned dn = (op >> 9) & 7u;
    set_text(out, cap, "MOVEQ #$%02X,D%u", (unsigned)(op & 0xFFu), dn);
    return true;
}

static bool d68_alu_group(d68_t *d, uint16_t op, char *out, size_t cap) {
    unsigned top = (op >> 12) & 15u;
    unsigned opmode = (op >> 6) & 7u;
    unsigned dn = (op >> 9) & 7u;
    unsigned mode = (op >> 3) & 7u, reg = op & 7u;
    static const char *const gnm[16] = {
        NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
        "OR", "SUB", NULL, "CMP", "AND", "ADD", NULL, NULL
    };
    if (opmode <= 2u) {
        int size = d68_size_of_code(opmode);
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, size, &ea)) return false;
        if (size == 1 && ea.is_an) return false;
        set_text(out, cap, "%s.%c %s,D%u", gnm[top], d68_szch(size),
                  ea.text, dn);
        return true;
    }
    if (opmode == 3u || opmode == 7u) {
        bool sign = (opmode == 7u);
        if (top == 8u || top == 12u) { // DIV / MUL
            bool is_div = (top == 8u);
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, 2, &ea) || ea.is_an) return false;
            const char *nm;
            if (is_div) nm = sign ? "DIVS" : "DIVU";
            else nm = sign ? "MULS" : "MULU";
            set_text(out, cap, "%s.W %s,D%u", nm, ea.text, dn);
            return true;
        }
        if (top == 9u || top == 13u) { // SUBA / ADDA
            int size = sign ? 4 : 2;
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, size, &ea)) return false;
            set_text(out, cap, "%s.%c %s,A%u", top == 9u ? "SUBA" : "ADDA",
                      sign ? 'L' : 'W', ea.text, dn);
            return true;
        }
        if (top == 11u) { // CMPA
            int size = sign ? 4 : 2;
            d68_ea_t ea;
            if (!d68_ea(d, mode, reg, size, &ea)) return false;
            set_text(out, cap, "CMPA.%c %s,A%u", sign ? 'L' : 'W',
                      ea.text, dn);
            return true;
        }
        return false;
    }
    int size = d68_size_of_code(opmode - 4u);
    if (!size) return false;
    if (top == 11u) { // CMPM / EOR
        if (mode == 1u) {
            set_text(out, cap, "CMPM.%c (A%u)+,(A%u)+", d68_szch(size),
                      reg, dn);
            return true;
        }
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, size, &ea) || !ea.is_alt) return false;
        set_text(out, cap, "EOR.%c D%u,%s", d68_szch(size), dn, ea.text);
        return true;
    }
    if (top == 8u && opmode == 4u && (mode == 0u || mode == 1u)) {
        if (mode == 0u)
            set_text(out, cap, "SBCD D%u,D%u", reg, dn);
        else
            set_text(out, cap, "SBCD -(A%u),-(A%u)", reg, dn);
        return true;
    }
    if (top == 12u && opmode == 4u && (mode == 0u || mode == 1u)) {
        if (mode == 0u)
            set_text(out, cap, "ABCD D%u,D%u", reg, dn);
        else
            set_text(out, cap, "ABCD -(A%u),-(A%u)", reg, dn);
        return true;
    }
    if (top == 12u &&
        ((opmode == 5u && (mode == 0u || mode == 1u)) ||
         (opmode == 6u && mode == 1u))) {
        if (opmode == 5u && mode == 0u)
            set_text(out, cap, "EXG D%u,D%u", dn, reg);
        else if (opmode == 5u)
            set_text(out, cap, "EXG A%u,A%u", dn, reg);
        else
            set_text(out, cap, "EXG D%u,A%u", dn, reg);
        return true;
    }
    if (top == 9u || top == 13u) {
        if (mode == 0u || mode == 1u) {
            if (mode == 0u)
                set_text(out, cap, "%s.%c D%u,D%u",
                          top == 9u ? "SUBX" : "ADDX", d68_szch(size),
                          reg, dn);
            else
                set_text(out, cap, "%s.%c -(A%u),-(A%u)",
                          top == 9u ? "SUBX" : "ADDX", d68_szch(size),
                          reg, dn);
            return true;
        }
    }
    d68_ea_t ea;
    if (!d68_ea(d, mode, reg, size, &ea) || !ea.is_alt) return false;
    set_text(out, cap, "%s.%c D%u,%s", gnm[top], d68_szch(size), dn, ea.text);
    return true;
}

static bool d68_shift(d68_t *d, uint16_t op, char *out, size_t cap) {
    static const char *const nm[4][2] = {
        { "ASR", "ASL" }, { "LSR", "LSL" }, { "ROXR", "ROXL" }, { "ROR", "ROL" }
    };
    if ((op & 0x00C0u) == 0x00C0u) { // メモリの語シフト
        if ((op & 0x0800u) != 0) return false;
        unsigned type = (op >> 9) & 3u;
        bool left = ((op >> 8) & 1u) != 0;
        unsigned mode = (op >> 3) & 7u, reg = op & 7u;
        d68_ea_t ea;
        if (!d68_ea(d, mode, reg, 2, &ea)) return false;
        bool ok = (mode >= 2u && mode <= 6u) || (mode == 7u && reg <= 1u);
        if (!ok) return false;
        set_text(out, cap, "%s.W %s", nm[type][left ? 1 : 0], ea.text);
        return true;
    }
    unsigned sc = (op >> 6) & 3u;
    int size = d68_size_of_code(sc);
    if (!size) return false;
    unsigned type = (op >> 3) & 3u;
    bool left = ((op >> 8) & 1u) != 0;
    const char *base = nm[type][left ? 1 : 0];
    unsigned dst = op & 7u;
    if ((op & 0x0020u) != 0) {
        unsigned cnt = (op >> 9) & 7u;
        set_text(out, cap, "%s.%c D%u,D%u", base, d68_szch(size), cnt, dst);
    } else {
        unsigned cnt = (op >> 9) & 7u;
        if (cnt == 0u) cnt = 8u;
        set_text(out, cap, "%s.%c #%u,D%u", base, d68_szch(size), cnt, dst);
    }
    return true;
}

static bool dec68_impl(d68_t *d, uint16_t op, char *out, size_t cap) {
    unsigned top = (op >> 12) & 15u;
    if (top == 0u) return d68_group0(d, op, out, cap);
    if (top >= 1u && top <= 3u) return d68_move_group(d, op, out, cap);
    if (top == 4u) return d68_group4(d, op, out, cap);
    if (top == 5u) return d68_group5(d, op, out, cap);
    if (top == 6u) return d68_group6(d, op, out, cap);
    if (top == 7u) return d68_group7(d, op, out, cap);
    if (top == 8u || top == 9u || top == 11u || top == 12u || top == 13u)
        return d68_alu_group(d, op, out, cap);
    if (top == 14u) return d68_shift(d, op, out, cap);
    return false;
}

static bool dec68(const uint8_t *p, uint32_t n, uint32_t addr,
                  fdis_insn_t *o) {
    if (n < 2u) {
        o->len = 1;
        set_text(o->text, sizeof o->text, ".byte $%02X", p[0]);
        return true;
    }
    uint16_t op = (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
    d68_t d;
    d.p = p;
    d.n = n;
    d.addr = addr;
    d.pos = 2u;
    char text[56];
    if (!dec68_impl(&d, op, text, sizeof text) || d.pos > n) {
        o->len = 2;
        set_text(o->text, sizeof o->text, ".word $%04X", op);
        return true;
    }
    o->len = (uint8_t)d.pos;
    set_text(o->text, sizeof o->text, "%s", text);
    return true;
}

// ---- 入口 ----
const char *fdis_cpu_label(fdis_cpu_t cpu) {
    switch (cpu) {
    case FDIS_M33: return "M33";
    case FDIS_X86: return "x86";
    case FDIS_6502: return "6502";
    case FDIS_Z80: return "Z80";
    case FDIS_68000: return "68000";
    default: return "?";
    }
}
fdis_cpu_t fdis_cpu_next(fdis_cpu_t cpu) {
    return (fdis_cpu_t)(((unsigned)cpu + 1u) % (unsigned)FDIS_CPU_COUNT);
}
fdis_cpu_t fdis_cpu_detect(const char *name, const uint8_t *p, uint32_t n) {
    const char *ext = ext_of(name);
    if (ci_eq_str(ext, "68k") || ci_eq_str(ext, "m68k") ||
        ci_eq_str(ext, "68000"))
        return FDIS_68000;
    if (ci_eq_str(ext, "sgx") || ci_eq_str(ext, "elf"))
        return FDIS_M33;
    if (n >= 4 && p[0] == 'S' && p[1] == 'G' && p[2] == 'X' && p[3] == '1')
        return FDIS_M33;
    if (n >= 7 && p[4] == 0x4Cu && p[5] == 0 && p[6] == 0) {
        uint32_t rel = (uint32_t)p[2] | ((uint32_t)p[3] << 8);
        if (rel >= 8u && rel < n && p[1] != 0 && rel <= (uint32_t)p[1] * 256u)
            return FDIS_6502;
    }
    if (ci_eq_str(ext, "com")) {
        // CP/M-80 の .COM は先頭が JP（C3）で、飛び先が 0x0100〜0x0100+長さにある。
        // DOS の .COM が C3 で始まるのは RET だけなので、これで Z80 と x86 を分ける。
        if (n >= 3u && p[0] == 0xC3u) {
            const uint32_t target = (uint32_t)p[1] | ((uint32_t)p[2] << 8);
            if (target >= 0x0100u && target < 0x0100u + n)
                return FDIS_Z80;
        }
        return FDIS_X86;
    }
    return FDIS_M33;
}
uint32_t fdis_entry_off(fdis_cpu_t cpu, const uint8_t *p, uint32_t n) {
    if (cpu == FDIS_68000 && n >= 8u) {
        uint32_t pc = ((uint32_t)p[4] << 24) | ((uint32_t)p[5] << 16) |
                      ((uint32_t)p[6] << 8) | (uint32_t)p[7];
        if (pc >= 0x100u && pc < n) return pc;
    }
    if (cpu == FDIS_M33 && n >= 12 && p[0] == 'S' && p[1] == 'G' &&
        p[2] == 'X' && p[3] == '1') {
        uint32_t hsz = (uint32_t)p[8] | ((uint32_t)p[9] << 8) |
                       ((uint32_t)p[10] << 16) | ((uint32_t)p[11] << 24);
        if (hsz >= 8u && hsz < n) return hsz;
    }
    if (cpu == FDIS_6502 && n >= 8 && p[4] == 0x4Cu && p[5] == 0 &&
        p[6] == 0) {
        uint32_t rel = (uint32_t)p[2] | ((uint32_t)p[3] << 8);
        if (rel >= 8u && rel < n) return 7u;
    }
    return 0;
}
uint32_t fdis_addr_base(fdis_cpu_t cpu, const char *name) {
    if ((cpu == FDIS_X86 || cpu == FDIS_Z80) &&
        ci_eq_str(ext_of(name), "com"))
        return 0x100u;
    return 0;
}
bool fdis_decode(fdis_cpu_t cpu, const uint8_t *p, uint32_t n, uint32_t addr,
                 fdis_insn_t *out) {
    if (!p || n == 0 || !out) return false;
    memset(out, 0, sizeof *out);
    if (cpu == FDIS_6502) return dec6502(p, n, addr, out);
    if (cpu == FDIS_Z80) return decz80(p, n, addr, out);
    if (cpu == FDIS_68000) return dec68(p, n, addr, out);
    if (cpu == FDIS_X86) {
        if (!decx86(p, n, addr, out)) {
            out->len = 1;
            snprintf(out->text, sizeof out->text, ".byte $%02X", p[0]);
        }
        return true;
    }
    return decm33(p, n, addr, out);
}
static void rev_u32(uint32_t *a, uint32_t n) {
    for (uint32_t i = 0; (i * 2u) + 1u < n; i++) {
        uint32_t t = a[i];
        a[i] = a[n - 1u - i];
        a[n - 1u - i] = t;
    }
}

uint32_t fdis_prev_list(fdis_cpu_t cpu, const uint8_t *p, uint32_t loaded,
                        uint32_t start, uint32_t off, uint32_t *out,
                        uint32_t max) {
    if (!p || !out || max == 0 || off == 0 || off > loaded || start >= off)
        return 0;
    if (cpu == FDIS_M33) {
        uint32_t cur = off & ~1u;
        uint32_t cnt = 0;
        while (cnt < max && cur > start) {
            uint32_t step = 2u;
            if (cur >= 4u) {
                unsigned h = p[cur - 4u] | ((unsigned)p[cur - 3u] << 8);
                if (h >= 0xE800u) step = 4u;
            }
            if (cur < step || cur - step < start) break;
            cur -= step;
            out[cnt++] = cur;
        }
        rev_u32(out, cnt);
        return cnt;
    }
    // x86 / 6502: 入口から命令をたどり、off の手前の境界を out へ（輪にして最後の max 個）
    uint32_t pos = start, total = 0, head = 0;
    while (pos < off) {
        fdis_insn_t t;
        fdis_decode(cpu, p + pos, loaded - pos, pos, &t);
        uint32_t ln = t.len ? t.len : 1u;
        if (pos + ln > off) break;
        out[head] = pos;
        head = (head + 1u) % max;
        total++;
        pos += ln;
    }
    if (pos == off) {
        if (total > max) {
            rev_u32(out, head);
            rev_u32(out + head, max - head);
            rev_u32(out, max);
        }
        return (total < max) ? total : max;
    }
    // 入口からの流れが off に届かない（途中の位置へ飛んだ・CPU を替えた）:
    // off にちょうど終わる命令のうち、いちばん長いものを直前とみなす
    uint32_t back = (off > 32u) ? (off - 32u) : 0u;
    if (back < start) back = start;
    bool found = false;
    uint32_t best = 0, best_len = 0;
    for (uint32_t st = off; st > back;) {
        st--;
        fdis_insn_t t;
        fdis_decode(cpu, p + st, loaded - st, st, &t);
        uint32_t ln = t.len ? t.len : 1u;
        if (st + ln == off && ln > best_len) {
            best = st;
            best_len = ln;
            found = true;
        }
    }
    if (!found) return 0;
    out[0] = best;
    return 1;
}

bool fdis_prev(fdis_cpu_t cpu, const uint8_t *p, uint32_t loaded,
               uint32_t start, uint32_t off, uint32_t *prev) {
    if (!prev) return false;
    uint32_t x = 0;
    if (fdis_prev_list(cpu, p, loaded, start, off, &x, 1u) == 0) return false;
    *prev = x;
    return true;
}
