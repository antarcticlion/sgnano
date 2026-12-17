// Z80 の実行（共通の CPU の部品、2026-12-15、パッチ 2）。
//
// 既定は Zilog NMOS。基本命令・CB・DD/FD・ED・DDCB/FDCB を扱い、
// SCF/CCF の Q モデル、WZ（MEMPTR）、R の M1 増加、EI の遅延、
// 非公式の IXH/IXL/IYH/IYL・SLL・DDCB のレジスタ写しも入れる。
#include "cpu_z80.h"

#include <string.h>

#define S CPU_Z80_S
#define Z CPU_Z80_Z
#define Y CPU_Z80_Y
#define H CPU_Z80_H
#define X CPU_Z80_X
#define PV CPU_Z80_PV
#define N CPU_Z80_N
#define C CPU_Z80_C

static inline uint8_t parity_flag(uint8_t v) {
    v ^= (uint8_t)(v >> 4);
    v &= 0x0Fu;
    return (((0x6996u >> v) & 1u) ? 0u : PV);
}

static inline uint8_t szxy(uint8_t v) {
    return (uint8_t)((v & (S | Y | X)) | ((v == 0u) ? Z : 0u));
}

static inline uint8_t szxy_p(uint8_t v) {
    return (uint8_t)(szxy(v) | parity_flag(v));
}

static inline bool is_z180(const cpu_z80_t *c) {
    return c->model == CPU_Z80_MODEL_Z180;
}
static inline bool is_r800(const cpu_z80_t *c) {
    return c->model == CPU_Z80_MODEL_R800;
}
static inline bool is_upd9002(const cpu_z80_t *c) {
    return c->model == CPU_Z80_MODEL_UPD9002;
}
static inline uint8_t model_f(const cpu_z80_t *c, uint8_t f) {
    // μPD9002 の互換モードは F のビット 5/3 を保持しない（常に 0）。
    if (is_upd9002(c))
        f &= (uint8_t)~(Y | X);
    return f;
}
static inline void set_f_bus(cpu_z80_t *c, uint8_t f) {
    // POP AF / EX AF,AF' など、バスから F をそのまま入れる経路。
    c->f = model_f(c, f);
}
static inline void set_flags(cpu_z80_t *c, uint8_t f) {
    f = model_f(c, f);
    c->f = f;
    c->q = f;
}

static inline uint16_t get_bc(const cpu_z80_t *c) {
    return (uint16_t)(((uint16_t)c->b << 8) | c->c);
}
static inline uint16_t get_de(const cpu_z80_t *c) {
    return (uint16_t)(((uint16_t)c->d << 8) | c->e);
}
static inline uint16_t get_hl(const cpu_z80_t *c) {
    return (uint16_t)(((uint16_t)c->h << 8) | c->l);
}
static inline void set_bc(cpu_z80_t *c, uint16_t v) {
    c->b = (uint8_t)(v >> 8);
    c->c = (uint8_t)v;
}
static inline void set_de(cpu_z80_t *c, uint16_t v) {
    c->d = (uint8_t)(v >> 8);
    c->e = (uint8_t)v;
}
static inline void set_hl(cpu_z80_t *c, uint16_t v) {
    c->h = (uint8_t)(v >> 8);
    c->l = (uint8_t)v;
}
static inline uint16_t get_hl_idx(const cpu_z80_t *c, int idx) {
    return (idx == 1) ? c->ix : ((idx == 2) ? c->iy : get_hl(c));
}
static inline void set_hl_idx(cpu_z80_t *c, int idx, uint16_t v) {
    if (idx == 1)
        c->ix = v;
    else if (idx == 2)
        c->iy = v;
    else
        set_hl(c, v);
}
static inline uint16_t get_rp(const cpu_z80_t *c, int idx, unsigned p) {
    switch (p & 3u) {
    case 0u: return get_bc(c);
    case 1u: return get_de(c);
    case 2u: return get_hl_idx(c, idx);
    default: return c->sp;
    }
}
static inline void set_rp(cpu_z80_t *c, int idx, unsigned p, uint16_t v) {
    switch (p & 3u) {
    case 0u: set_bc(c, v); break;
    case 1u: set_de(c, v); break;
    case 2u: set_hl_idx(c, idx, v); break;
    default: c->sp = v; break;
    }
}
static inline uint16_t get_qq(const cpu_z80_t *c, int idx, unsigned p) {
    switch (p & 3u) {
    case 0u: return get_bc(c);
    case 1u: return get_de(c);
    case 2u: return get_hl_idx(c, idx);
    default: return (uint16_t)(((uint16_t)c->a << 8) | c->f);
    }
}
static inline void set_qq(cpu_z80_t *c, int idx, unsigned p, uint16_t v) {
    switch (p & 3u) {
    case 0u: set_bc(c, v); break;
    case 1u: set_de(c, v); break;
    case 2u: set_hl_idx(c, idx, v); break;
    default:
        c->a = (uint8_t)(v >> 8);
        set_f_bus(c, (uint8_t)v);
        break;
    }
}

static inline uint8_t get_r8(const cpu_z80_t *c, int idx, unsigned r,
                             bool plain_hl) {
    switch (r & 7u) {
    case 0u: return c->b;
    case 1u: return c->c;
    case 2u: return c->d;
    case 3u: return c->e;
    case 4u:
        if (idx != 0 && !plain_hl)
            return (uint8_t)(get_hl_idx(c, idx) >> 8);
        return c->h;
    case 5u:
        if (idx != 0 && !plain_hl)
            return (uint8_t)get_hl_idx(c, idx);
        return c->l;
    default: return c->a;
    }
}
static inline void set_r8(cpu_z80_t *c, int idx, unsigned r, uint8_t v,
                          bool plain_hl) {
    switch (r & 7u) {
    case 0u: c->b = v; break;
    case 1u: c->c = v; break;
    case 2u: c->d = v; break;
    case 3u: c->e = v; break;
    case 4u:
        if (idx != 0 && !plain_hl) {
            uint16_t h = get_hl_idx(c, idx);
            set_hl_idx(c, idx, (uint16_t)((h & 0x00FFu) | ((uint16_t)v << 8)));
        } else
            c->h = v;
        break;
    case 5u:
        if (idx != 0 && !plain_hl) {
            uint16_t h = get_hl_idx(c, idx);
            set_hl_idx(c, idx, (uint16_t)((h & 0xFF00u) | v));
        } else
            c->l = v;
        break;
    default: c->a = v; break;
    }
}

static inline uint8_t fetch8(cpu_z80_t *c) {
    c->cycles += 3u;
    return cpu_z80_rd(c, c->pc++);
}
static inline uint16_t fetch16(cpu_z80_t *c) {
    uint8_t lo = fetch8(c);
    uint8_t hi = fetch8(c);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}
static inline uint8_t fetch_op(cpu_z80_t *c) {
    c->r = (uint8_t)((c->r & 0x80u) | ((c->r + 1u) & 0x7Fu));
    c->cycles += 4u;
    return cpu_z80_rd(c, c->pc++);
}
static inline uint8_t mem_rd(cpu_z80_t *c, uint16_t a) {
    c->cycles += 3u;
    return cpu_z80_rd(c, a);
}
static inline void mem_wr(cpu_z80_t *c, uint16_t a, uint8_t v) {
    c->cycles += 3u;
    cpu_z80_wr(c, a, v);
}
static void push16(cpu_z80_t *c, uint16_t v) {
    c->sp--;
    mem_wr(c, c->sp, (uint8_t)(v >> 8));
    c->sp--;
    mem_wr(c, c->sp, (uint8_t)v);
}
static uint16_t pop16(cpu_z80_t *c) {
    uint8_t lo = mem_rd(c, c->sp++);
    uint8_t hi = mem_rd(c, c->sp++);
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

// (HL) / (IX+d) / (IY+d)。idx のときは +5 T ステート（呼び手が例外を足す）
static inline uint16_t ea_hl(cpu_z80_t *c, int idx, bool add5) {
    if (idx == 0)
        return get_hl(c);
    int8_t d = (int8_t)fetch8(c);
    if (add5)
        c->cycles += 5u;
    uint16_t ea = (uint16_t)(get_hl_idx(c, idx) + (int16_t)d);
    c->wz = ea;
    return ea;
}

// ---- 8 / 16 ビット ALU ----
static uint8_t alu_add8(cpu_z80_t *c, uint8_t a, uint8_t b, uint8_t carry) {
    unsigned sum = (unsigned)a + b + carry;
    uint8_t r = (uint8_t)sum;
    uint8_t f = szxy(r);
    if (((a & 0x0Fu) + (b & 0x0Fu) + carry) > 0x0Fu)
        f |= H;
    if ((~(a ^ b) & (a ^ r) & 0x80u) != 0u)
        f |= PV;
    if (sum > 0xFFu)
        f |= C;
    set_flags(c, f);
    return r;
}
static uint8_t alu_sub8(cpu_z80_t *c, uint8_t a, uint8_t b, uint8_t carry,
                        bool cp) {
    int diff = (int)a - (int)b - (int)carry;
    uint8_t r = (uint8_t)diff;
    uint8_t xy = cp ? b : r;
    uint8_t f = (uint8_t)((r & S) | ((r == 0u) ? Z : 0u) |
                          (xy & (Y | X)) | N);
    if (((int)(a & 0x0Fu) - (int)(b & 0x0Fu) - (int)carry) < 0)
        f |= H;
    if (((a ^ b) & (a ^ r) & 0x80u) != 0u)
        f |= PV;
    if (diff < 0)
        f |= C;
    set_flags(c, f);
    return r;
}
static uint8_t alu_inc8(cpu_z80_t *c, uint8_t v) {
    uint8_t r = (uint8_t)(v + 1u);
    uint8_t f = (uint8_t)((c->f & C) | szxy(r));
    if ((v & 0x0Fu) == 0x0Fu)
        f |= H;
    if (v == 0x7Fu)
        f |= PV;
    set_flags(c, f);
    return r;
}
static uint8_t alu_dec8(cpu_z80_t *c, uint8_t v) {
    uint8_t r = (uint8_t)(v - 1u);
    uint8_t f = (uint8_t)((c->f & C) | szxy(r) | N);
    if ((v & 0x0Fu) == 0x00u)
        f |= H;
    if (v == 0x80u)
        f |= PV;
    set_flags(c, f);
    return r;
}
static void alu_op(cpu_z80_t *c, unsigned which, uint8_t v) {
    switch (which & 7u) {
    case 0u: c->a = alu_add8(c, c->a, v, 0u); break;
    case 1u: c->a = alu_add8(c, c->a, v, (uint8_t)(c->f & C)); break;
    case 2u: c->a = alu_sub8(c, c->a, v, 0u, false); break;
    case 3u: c->a = alu_sub8(c, c->a, v, (uint8_t)(c->f & C), false); break;
    case 4u: {
        uint8_t r = (uint8_t)(c->a & v);
        c->a = r;
        set_flags(c, (uint8_t)(szxy_p(r) |
                               (c->model == CPU_Z80_MODEL_UPD9002 ? 0u : H)));
        break;
    }
    case 5u: {
        uint8_t r = (uint8_t)(c->a ^ v);
        c->a = r;
        set_flags(c, szxy_p(r));
        break;
    }
    case 6u: {
        uint8_t r = (uint8_t)(c->a | v);
        c->a = r;
        set_flags(c, szxy_p(r));
        break;
    }
    default: (void)alu_sub8(c, c->a, v, 0u, true); break;
    }
}

static uint16_t alu_add16(cpu_z80_t *c, uint16_t a, uint16_t b) {
    uint32_t sum = (uint32_t)a + b;
    uint16_t r = (uint16_t)sum;
    uint8_t f = (uint8_t)(c->f & (S | Z | PV));
    f |= (uint8_t)((r >> 8) & (Y | X));
    if (c->model == CPU_Z80_MODEL_UPD9002) {
        if (c->f & H) f |= H;
    } else if (((a & 0x0FFFu) + (b & 0x0FFFu)) > 0x0FFFu) {
        f |= H;
    }
    if (sum > 0xFFFFu)
        f |= C;
    set_flags(c, f);
    return r;
}
static uint16_t alu_adc16(cpu_z80_t *c, uint16_t a, uint16_t b,
                          bool sub, bool carry) {
    uint32_t bb = (uint32_t)b + carry;
    uint32_t res = sub ? ((uint32_t)a - bb) : ((uint32_t)a + bb);
    uint16_t r = (uint16_t)res;
    uint8_t f = (uint8_t)((r & 0x8000u) ? S : 0u);
    if (r == 0u)
        f |= Z;
    f |= (uint8_t)((r >> 8) & (Y | X));
    if (sub) {
        if (c->model == CPU_Z80_MODEL_UPD9002) {
            if (((int)(a & 0x0Fu) - (int)(b & 0x0Fu) - (int)carry) < 0)
                f |= H;
        } else if (((int)(a & 0x0FFFu) - (int)(b & 0x0FFFu) - (int)carry) < 0)
            f |= H;
        if (((a ^ b) & (a ^ r) & 0x8000u) != 0u)
            f |= PV;
        f |= N;
        if (res > 0xFFFFu)
            f |= C;
    } else {
        if (c->model == CPU_Z80_MODEL_UPD9002) {
            if (((a & 0x0Fu) + (b & 0x0Fu) + carry) > 0x0Fu)
                f |= H;
        } else if (((a & 0x0FFFu) + (b & 0x0FFFu) + carry) > 0x0FFFu)
            f |= H;
        if ((~(a ^ b) & (a ^ r) & 0x8000u) != 0u)
            f |= PV;
        if (res > 0xFFFFu)
            f |= C;
    }
    set_flags(c, f);
    return r;
}

static bool cond_met(const cpu_z80_t *c, unsigned cc) {
    switch (cc & 7u) {
    case 0u: return !(c->f & Z);
    case 1u: return (c->f & Z) != 0u;
    case 2u: return !(c->f & C);
    case 3u: return (c->f & C) != 0u;
    case 4u: return !(c->f & PV);
    case 5u: return (c->f & PV) != 0u;
    case 6u: return !(c->f & S);
    default: return (c->f & S) != 0u;
    }
}

static void take_daa(cpu_z80_t *c) {
    uint8_t a = c->a;
    uint8_t old = a;
    uint8_t f = c->f;
    if (is_upd9002(c)) {
        uint8_t corr = 0u;
        bool low_step = false;
        bool high_step = false;
        if ((f & H) != 0u || (a & 0x0Fu) > 0x09u) {
            corr |= 0x06u;
            low_step = true;
        }
        // R11: 上位補正は C=1、または H=0 で A>99h、H=1 で A>9Fh。
        if ((f & C) != 0u || (((f & H) == 0u) ? (a > 0x99u) : (a > 0x9Fu))) {
            corr |= 0x60u;
            high_step = true;
        }
        uint8_t delta = (f & N) ? (uint8_t)(0u - corr) : corr;
        uint8_t res = (uint8_t)(a + delta);
        uint8_t nf = (uint8_t)((res & S) | ((res == 0u) ? Z : 0u) |
                               (f & N));
        if (low_step)
            nf |= H;
        if (high_step)
            nf |= C;
        if (((old ^ res) & (old ^ delta) & 0x80u) != 0u)
            nf |= PV;
        c->a = res;
        set_flags(c, nf);
        return;
    }
    uint8_t corr = 0u;
    bool carry = (f & C) != 0u;
    if ((f & H) != 0u || (a & 0x0Fu) > 0x09u)
        corr |= 0x06u;
    // Z180 は減算時の上位補正を C だけで決める（DEC 00h のあと F9h）。
    // Z80 は A>99h でも上位補正する（99h）。
    if (carry || (((f & N) != 0u) ? (!is_z180(c) && a > 0x99u)
                                  : (a > 0x99u))) {
        corr |= 0x60u;
        carry = true;
    }
    if ((f & N) != 0u)
        a = (uint8_t)(a - corr);
    else
        a = (uint8_t)(a + corr);
    uint8_t nf = (uint8_t)(szxy_p(a) | (f & N));
    if (carry)
        nf |= C;
    if (((old ^ a) & 0x10u) != 0u)
        nf |= H;
    c->a = a;
    set_flags(c, nf);
}

static void take_cpl(cpu_z80_t *c) {
    c->a = (uint8_t)~c->a;
    if (c->model == CPU_Z80_MODEL_UPD9002) return;
    uint8_t f = (uint8_t)(c->f & (S | Z | PV | C));
    f |= (uint8_t)(H | N | (c->a & (Y | X)));
    set_flags(c, f);
}

static void take_scf_ccf(cpu_z80_t *c, bool ccf, uint8_t old_q) {
    if (c->model == CPU_Z80_MODEL_UPD9002) {
        uint8_t f = c->f;
        if (ccf) f = (uint8_t)(f ^ C);
        else f = (uint8_t)(f | C);
        set_flags(c, f);
        return;
    }
    uint8_t xy = (uint8_t)(((old_q != 0u) ? c->a : (c->a | c->f)) & (Y | X));
    uint8_t f = (uint8_t)((c->f & (S | Z | PV)) | xy);
    if (ccf) {
        bool oldc = (c->f & C) != 0u;
        if (oldc)
            f |= H;
        if (!oldc)
            f |= C;
    } else {
        f |= C;
    }
    set_flags(c, f);
}

static void take_rotate_a(cpu_z80_t *c, unsigned kind) {
    uint8_t a = c->a;
    uint8_t out;
    switch (kind & 3u) {
    case 0u: out = (uint8_t)(a >> 7); a = (uint8_t)((a << 1) | out); break;
    case 1u: out = (uint8_t)(a & 1u); a = (uint8_t)((a >> 1) | (out << 7)); break;
    case 2u: {
        uint8_t oldc = (uint8_t)(c->f & C);
        out = (uint8_t)(a >> 7);
        a = (uint8_t)((a << 1) | oldc);
        break;
    }
    default: {
        uint8_t oldc = (uint8_t)(c->f & C);
        out = (uint8_t)(a & 1u);
        a = (uint8_t)((a >> 1) | (oldc << 7));
        break;
    }
    }
    c->a = a;
    uint8_t keep = (c->model == CPU_Z80_MODEL_UPD9002) ? (S | Z | PV | H | N)
                                                       : (S | Z | PV);
    uint8_t f = (uint8_t)((c->f & keep) | (a & (Y | X)) |
                          (out ? C : 0u));
    set_flags(c, f);
}

// ---- CB / DDCB / FDCB ----
static void exec_cb(cpu_z80_t *c, uint8_t op, int idx, uint16_t ea,
                    bool indexed) {
    unsigned grp = (op >> 6) & 3u;
    unsigned y = (op >> 3) & 7u;
    unsigned z = op & 7u;
    (void)idx;
    if (indexed && is_r800(c) && z != 6u) {
        // R800: DD CB / FD CB のレジスタ写し形は 4 バイトの NOP。
        // 変位と命令は呼び手が読み終えている。
        return;
    }
    // μPD9002: DD CB / FD CB の BIT/RES/SET で z!=6 はレジスタだけを相手にする
    // （R12/R13）。変位は読むが使わない。回転・シフトは Z80 と同じ。
    bool upd_reg = indexed && is_upd9002(c) && (grp != 0u) && (z != 6u);
    bool target_mem = (indexed && !upd_reg) || (z == 6u);
    uint8_t val = 0u;
    uint16_t addr = ea;
    if (target_mem) {
        if (!indexed)
            addr = get_hl(c);
        val = mem_rd(c, addr);
        if (indexed)
            c->wz = addr;
    } else {
        val = get_r8(c, 0, z, true);
    }
    if (grp == 0u) {
        uint8_t out;
        uint8_t res;
        switch (y) {
        case 0u: out = (uint8_t)(val >> 7); res = (uint8_t)((val << 1) | out); break;
        case 1u: out = (uint8_t)(val & 1u); res = (uint8_t)((val >> 1) | (out << 7)); break;
        case 2u: {
            uint8_t oldc = (uint8_t)(c->f & C);
            out = (uint8_t)(val >> 7);
            res = (uint8_t)((val << 1) | oldc);
            break;
        }
        case 3u: {
            uint8_t oldc = (uint8_t)(c->f & C);
            out = (uint8_t)(val & 1u);
            res = (uint8_t)((val >> 1) | (oldc << 7));
            break;
        }
        case 4u: out = (uint8_t)(val >> 7); res = (uint8_t)(val << 1); break;
        case 5u: out = (uint8_t)(val & 1u); res = (uint8_t)((val >> 1) | (val & 0x80u)); break;
        case 6u:
            out = (uint8_t)(val >> 7);
            // R800 の SLL は SLA と同じ（ビット 0 に 0 が入る）。
            res = (uint8_t)((val << 1) | (is_r800(c) ? 0u : 1u));
            break;
        default: out = (uint8_t)(val & 1u); res = (uint8_t)(val >> 1); break;
        }
        set_flags(c, (uint8_t)(szxy_p(res) | (out ? C : 0u)));
        if (target_mem) {
            mem_wr(c, addr, res);
            if (indexed && z != 6u)
                set_r8(c, 0, z, res, true);
        } else {
            set_r8(c, 0, z, res, true);
        }
        return;
    }
    if (grp == 1u) { // BIT
        bool bit = ((val >> y) & 1u) != 0u;
        uint8_t xy = target_mem ? (uint8_t)(c->wz >> 8) : val;
        uint8_t hbit = is_upd9002(c) ? 0u : H; // R3
        uint8_t f = (uint8_t)((c->f & C) | hbit | (xy & (Y | X)));
        if (!bit)
            f |= (uint8_t)(Z | PV);
        if (y == 7u && bit)
            f |= S;
        set_flags(c, f);
        return;
    }
    {
        uint8_t res = (grp == 2u) ? (uint8_t)(val & (uint8_t)~(1u << y))
                                  : (uint8_t)(val | (1u << y));
        if (target_mem) {
            mem_wr(c, addr, res);
            if (indexed && z != 6u)
                set_r8(c, 0, z, res, true);
        } else {
            set_r8(c, 0, z, res, true);
        }
    }
}

// ---- ブロック命令 ----
static void take_ldi(cpu_z80_t *c, bool dir, bool repeat) {
    uint16_t hl = get_hl(c);
    uint16_t de = get_de(c);
    uint16_t bc = get_bc(c);
    uint8_t val = mem_rd(c, hl);
    mem_wr(c, de, val);
    hl = (uint16_t)(hl + (dir ? -1 : 1));
    de = (uint16_t)(de + (dir ? -1 : 1));
    bc = (uint16_t)(bc - 1u);
    set_hl(c, hl);
    set_de(c, de);
    set_bc(c, bc);
    uint8_t keep = is_upd9002(c) ? (uint8_t)(S | Z | C | H | N)
                                 : (uint8_t)(S | Z | C);
    uint8_t f = (uint8_t)((c->f & keep) | ((bc != 0u) ? PV : 0u));
    // LDI/LDD の非公式ビット
    uint16_t sum = (uint16_t)(c->a + val);
    f |= (uint8_t)((sum & 0x02u) ? Y : 0u);
    f |= (uint8_t)((sum & 0x08u) ? X : 0u);
    c->cycles += 2u;
    if (repeat && bc != 0u) {
        c->pc = (uint16_t)(c->pc - 2u);
        c->cycles += 5u;
        c->wz = (uint16_t)(c->pc + 1u);
        uint8_t keep_rep = is_upd9002(c) ? (uint8_t)(S | Z | C | H | N)
                                         : (uint8_t)(S | Z | C);
        f = (uint8_t)((c->f & keep_rep) | PV |
                      (is_upd9002(c) ? 0u : ((c->pc >> 8) & (Y | X))));
    }
    // LDI/LDD と最後の LDIR/LDDR は WZ を変えない
    set_flags(c, f);
}
static void take_cpi(cpu_z80_t *c, bool dir, bool repeat) {
    uint16_t hl = get_hl(c);
    uint16_t bc = get_bc(c);
    uint8_t val = mem_rd(c, hl);
    uint8_t oldc = (uint8_t)(c->f & C);
    uint8_t a = c->a;
    uint8_t r = (uint8_t)(a - val);
    bool hflag = ((a & 0x0Fu) < (val & 0x0Fu));
    uint8_t dh = (uint8_t)(a - val - (hflag ? 1u : 0u));
    uint8_t f = (uint8_t)((r & S) | ((r == 0u) ? Z : 0u) | N);
    if (hflag)
        f |= H;
    if (r > a)
        f |= C;
    if (((a ^ val) & (a ^ r) & 0x80u) != 0u)
        f |= PV;
    f = (uint8_t)((f & ~C) | oldc);
    if (bc != 1u)
        f |= PV;
    f |= (uint8_t)((dh & X) | ((dh & 0x02u) ? Y : 0u));
    hl = (uint16_t)(hl + (dir ? -1 : 1));
    bc = (uint16_t)(bc - 1u);
    set_hl(c, hl);
    set_bc(c, bc);
    c->cycles += 5u;
    if (repeat && bc != 0u && (f & Z) == 0u) {
        c->pc = (uint16_t)(c->pc - 2u);
        c->cycles += 5u;
        c->wz = (uint16_t)(c->pc + 1u);
        f = (uint8_t)((f & ~(Y | X)) | ((c->pc >> 8) & (Y | X)));
    } else {
        c->wz = (uint16_t)(c->wz + (dir ? -1 : 1));
    }
    set_flags(c, f);
}
static uint8_t repeated_io_flags(const cpu_z80_t *c, uint8_t b, uint8_t val,
                                 uint16_t sum) {
    uint8_t p = (uint8_t)(((sum & 7u) ^ b));
    uint8_t nf = (val & 0x80u) ? N : 0u;
    uint8_t f = (uint8_t)((b & S) | ((c->pc >> 8) & (Y | X)) | nf);
    if (sum > 0xFFu) {
        f |= C;
        if (nf) {
            if ((b & 0x0Fu) == 0u)
                f |= H;
            f |= parity_flag((uint8_t)(p ^ ((b - 1u) & 7u)));
        } else {
            if ((b & 0x0Fu) == 0x0Fu)
                f |= H;
            f |= parity_flag((uint8_t)(p ^ ((b + 1u) & 7u)));
        }
    } else {
        f |= parity_flag((uint8_t)(p ^ (b & 7u)));
    }
    return f;
}
static void take_ini(cpu_z80_t *c, bool dir, bool repeat) {
    uint16_t bc = get_bc(c);
    uint16_t hl = get_hl(c);
    uint8_t val = cpu_z80_io_rd(c, bc);
    c->cycles += 5u;
    mem_wr(c, hl, val);
    uint8_t b = (uint8_t)(c->b - 1u);
    c->b = b;
    hl = (uint16_t)(hl + (dir ? -1 : 1));
    set_hl(c, hl);
    uint16_t sum = (uint16_t)val + (uint8_t)(c->c + (dir ? -1 : 1));
    uint8_t f;
    uint8_t old_c = (uint8_t)(c->f & C);
    if (repeat && b != 0u) {
        f = repeated_io_flags(c, b, val, sum);
        c->pc = (uint16_t)(c->pc - 2u);
        c->cycles += 5u;
        c->wz = (uint16_t)(c->pc + 1u);
    } else {
        f = (uint8_t)(szxy(b) & (S | Z | Y | X));
        if (sum > 0xFFu)
            f |= (uint8_t)(H | C);
        if (val & 0x80u)
            f |= N;
        f |= parity_flag((uint8_t)(((sum & 7u) ^ b)));
        c->wz = (uint16_t)(bc + (dir ? -1 : 1));
    }
    if (c->model == CPU_Z80_MODEL_U880)
        f = (uint8_t)((f & ~C) | old_c);
    set_flags(c, f);
}
static void take_outi(cpu_z80_t *c, bool dir, bool repeat) {
    uint16_t hl = get_hl(c);
    uint8_t val = mem_rd(c, hl);
    uint8_t b = (uint8_t)(c->b - 1u);
    c->b = b;
    uint16_t bc = (uint16_t)(((uint16_t)b << 8) | c->c);
    cpu_z80_io_wr(c, bc, val);
    c->cycles += 5u;
    hl = (uint16_t)(hl + (dir ? -1 : 1));
    set_hl(c, hl);
    uint16_t sum = (uint16_t)val + c->l;
    uint8_t f;
    uint8_t old_c = (uint8_t)(c->f & C);
    if (repeat && b != 0u) {
        f = repeated_io_flags(c, b, val, sum);
        c->pc = (uint16_t)(c->pc - 2u);
        c->cycles += 5u;
        c->wz = (uint16_t)(c->pc + 1u);
    } else {
        f = (uint8_t)(szxy(b) & (S | Z | Y | X));
        if (sum > 0xFFu)
            f |= (uint8_t)(H | C);
        if (val & 0x80u)
            f |= N;
        f |= parity_flag((uint8_t)(((sum & 7u) ^ b)));
        c->wz = (uint16_t)(bc + (dir ? -1 : 1));
    }
    if (c->model == CPU_Z80_MODEL_U880)
        f = (uint8_t)((f & ~C) | old_c);
    set_flags(c, f);
}


// ---- Z180 ----
// 不正命令トラップ: 命令を読み終えた PC を積んで 0 番地へ飛ぶ。
// Y90-180 の説明では、積んだ PC から命令の長さを引いた所が命令の先頭。
static void z180_trap(cpu_z80_t *c, uint8_t len) {
    c->trapped = true;
    c->trap_len = len;
    c->sleeping = false;
    c->halted = false;
    c->ei_pending = false;
    // 積む値は「命令の先頭 + 長さ - 1」（Y90-180: 積んだ PC から長さを引くと先頭）。
    push16(c, (uint16_t)(c->pc - 1u));
    c->pc = 0u;
    c->cycles += 13u;
    c->q = 0u;
    c->p = 0u;
}

static void z180_tst(cpu_z80_t *c, uint8_t v) {
    // TST: A & v の S/Z/P、H=1、N=0、C=0。
    set_flags(c, (uint8_t)(szxy_p((uint8_t)(c->a & v)) | H));
}

static bool z180_dd_valid(uint8_t op) {
    // Z180 が DD/FD 付きで認める公式の命令（IXH/IXL などの非公式形は含めない）。
    switch (op) {
    case 0x09u: case 0x19u: case 0x21u: case 0x22u: case 0x23u:
    case 0x29u: case 0x2Au: case 0x2Bu: case 0x34u: case 0x35u:
    case 0x36u: case 0x39u:
    case 0x46u: case 0x4Eu: case 0x56u: case 0x5Eu:
    case 0x66u: case 0x6Eu:
    case 0x70u: case 0x71u: case 0x72u: case 0x73u:
    case 0x74u: case 0x75u: case 0x77u: case 0x7Eu:
    case 0x86u: case 0x8Eu: case 0x96u: case 0x9Eu:
    case 0xA6u: case 0xAEu: case 0xB6u: case 0xBEu:
    case 0xCBu: case 0xE1u: case 0xE3u: case 0xE5u:
    case 0xE9u: case 0xF9u:
        return true;
    default:
        return false;
    }
}

static bool r800_dd_valid(uint8_t op) {
    // R800 が DD/FD 付きで認める命令（IXH/IXL/IYH/IYL も公式）。
    switch (op) {
    case 0x09u: case 0x19u: case 0x21u: case 0x22u: case 0x23u:
    case 0x24u: case 0x25u: case 0x26u:
    case 0x29u: case 0x2Au: case 0x2Bu: case 0x2Cu: case 0x2Du:
    case 0x2Eu: case 0x34u: case 0x35u: case 0x36u: case 0x39u:
    case 0x44u: case 0x45u: case 0x46u:
    case 0x4Cu: case 0x4Du: case 0x4Eu:
    case 0x54u: case 0x55u: case 0x56u:
    case 0x5Cu: case 0x5Du: case 0x5Eu:
    case 0x60u: case 0x61u: case 0x62u: case 0x63u: case 0x64u:
    case 0x65u: case 0x66u: case 0x67u:
    case 0x68u: case 0x69u: case 0x6Au: case 0x6Bu: case 0x6Cu:
    case 0x6Du: case 0x6Eu: case 0x6Fu:
    case 0x70u: case 0x71u: case 0x72u: case 0x73u: case 0x74u:
    case 0x75u: case 0x77u: case 0x7Cu: case 0x7Du: case 0x7Eu:
    case 0x84u: case 0x85u: case 0x86u:
    case 0x8Cu: case 0x8Du: case 0x8Eu:
    case 0x94u: case 0x95u: case 0x96u:
    case 0x9Cu: case 0x9Du: case 0x9Eu:
    case 0xA4u: case 0xA5u: case 0xA6u:
    case 0xACu: case 0xADu: case 0xAEu:
    case 0xB4u: case 0xB5u: case 0xB6u:
    case 0xBCu: case 0xBDu: case 0xBEu:
    case 0xCBu: case 0xE1u: case 0xE3u: case 0xE5u:
    case 0xE9u: case 0xF9u:
        return true;
    default:
        return false;
    }
}

static void z180_slp(cpu_z80_t *c) {
    c->sleeping = true;
    c->halted = true;
}

static void z180_mlt(cpu_z80_t *c, unsigned p) {
    uint16_t v = get_rp(c, 0, p);
    uint16_t r = (uint16_t)((uint8_t)v * (uint8_t)(v >> 8));
    set_rp(c, 0, p, r);
    c->cycles += 9u;
}

static void z180_in0(cpu_z80_t *c, unsigned r, uint8_t n) {
    uint8_t v = cpu_z80_io_rd(c, n);
    c->cycles += 1u;
    if (r != 6u)
        set_r8(c, 0, r, v, true);
    set_flags(c, (uint8_t)((c->f & C) | szxy_p(v)));
}

static void z180_out0(cpu_z80_t *c, unsigned r, uint8_t n) {
    uint8_t v = (r == 6u) ? 0u : get_r8(c, 0, r, true);
    cpu_z80_io_wr(c, n, v);
    c->cycles += 2u;
}

static void z180_otim(cpu_z80_t *c, bool dir, bool repeat) {
    uint16_t hl = get_hl(c);
    uint8_t val = mem_rd(c, hl);
    uint8_t old_b = c->b;
    uint8_t b = (uint8_t)(old_b - 1u);
    c->b = b;
    uint16_t port = (uint16_t)(((uint16_t)b << 8) | c->c);
    cpu_z80_io_wr(c, port, val);
    c->cycles += 3u;
    hl = (uint16_t)(hl + (dir ? -1 : 1));
    set_hl(c, hl);
    c->c = (uint8_t)(c->c + (dir ? -1 : 1));
    uint8_t f = (uint8_t)((c->f & C) | (b & S) | ((b == 0u) ? Z : 0u) |
                          (((old_b & 0x0Fu) == 0u) ? H : 0u) |
                          parity_flag(b) | ((val & 0x80u) ? N : 0u));
    if (repeat && b != 0u) {
        c->pc = (uint16_t)(c->pc - 2u);
        c->cycles += 2u;
    }
    set_flags(c, f);
}

// ---- μPD9002 ----
static void upd_ivt_load(cpu_z80_t *c, unsigned p) {
    uint8_t lo = c->native_rd ? c->native_rd(c->ctx, c->c) : 0xFFu;
    uint8_t hi = c->native_rd
                     ? c->native_rd(c->ctx, (uint16_t)((c->c + 1u) & 0xFFu))
                     : 0xFFu;
    uint16_t v = (uint16_t)(lo | ((uint16_t)hi << 8));
    set_rp(c, 0, p, v);
    uint8_t f = (uint8_t)((hi & S) | ((v == 0u) ? Z : 0u) | parity_flag(lo));
    set_flags(c, f);
}

static void upd_rrd_rld(cpu_z80_t *c, bool rld) {
    uint16_t hl = get_hl(c);
    uint8_t m = mem_rd(c, hl);
    uint8_t a = c->a;
    uint8_t new_m;
    uint8_t new_a;
    if (rld) {
        new_m = (uint8_t)((uint8_t)(m << 4) | (a & 0x0Fu));
        new_a = (uint8_t)((a & 0xF0u) | (m >> 4));
    } else {
        new_m = (uint8_t)(((uint8_t)(a & 0x0Fu) << 4) | (m >> 4));
        new_a = (uint8_t)((a & 0xF0u) | (m & 0x0Fu));
    }
    mem_wr(c, hl, new_m);
    // ED 64/65: (HL+1) の下位ニブルだけを (HL) の旧下位ニブルに。
    // ED 6C/6D: (HL+1) を旧 A 下位 : 旧 (HL) 上位に。
    uint8_t next = mem_rd(c, (uint16_t)(hl + 1u));
    if (rld)
        next = (uint8_t)(((uint8_t)(a & 0x0Fu) << 4) | (m >> 4));
    else
        next = (uint8_t)((next & 0xF0u) | (m & 0x0Fu));
    mem_wr(c, (uint16_t)(hl + 1u), next);
    c->a = new_a;
    set_flags(c, parity_flag(new_a));
    c->cycles += 4u;
    c->wz = (uint16_t)(hl + 1u);
}

static void upd_word_move(cpu_z80_t *c, bool repeat) {
    uint16_t hl = get_hl(c);
    uint16_t de = get_de(c);
    uint16_t bc = get_bc(c);
    uint8_t lo = mem_rd(c, hl);
    uint8_t hi = mem_rd(c, (uint16_t)(hl + 1u));
    mem_wr(c, de, lo);
    mem_wr(c, (uint16_t)(de + 1u), hi);
    set_hl(c, (uint16_t)(hl + 2u));
    set_de(c, (uint16_t)(de + 2u));
    set_bc(c, (uint16_t)(bc - 1u));
    if (repeat && bc != 1u) {
        c->pc = (uint16_t)(c->pc - 2u);
        c->cycles += 5u;
    }
}

static void r800_mulub(cpu_z80_t *c, uint8_t v) {
    uint16_t res = (uint16_t)((uint16_t)c->a * v);
    set_hl(c, res);
    uint8_t f = (uint8_t)((c->f & (H | N)) | ((res == 0u) ? Z : 0u) |
                          ((res > 0xFFu) ? C : 0u));
    set_flags(c, f);
    c->cycles += 6u;
}

static void r800_muluw(cpu_z80_t *c, uint16_t v) {
    uint32_t res = (uint32_t)get_hl(c) * v;
    set_de(c, (uint16_t)(res >> 16));
    set_hl(c, (uint16_t)res);
    uint8_t f = (uint8_t)((c->f & (H | N)) | ((res == 0u) ? Z : 0u) |
                          (((res >> 16) != 0u) ? C : 0u));
    set_flags(c, f);
    c->cycles += 28u;
}

static void exec_ed(cpu_z80_t *c, uint8_t op) {
    if (is_z180(c)) {
        switch (op) {
        case 0x00u: case 0x08u: case 0x10u: case 0x18u:
        case 0x20u: case 0x28u: case 0x30u: case 0x38u: {
            uint8_t n = fetch8(c);
            z180_in0(c, (op >> 3) & 7u, n);
            return;
        }
        case 0x01u: case 0x09u: case 0x11u: case 0x19u:
        case 0x21u: case 0x29u: case 0x31u: case 0x39u: {
            uint8_t n = fetch8(c);
            z180_out0(c, (op >> 3) & 7u, n);
            return;
        }
        case 0x04u: case 0x0Cu: case 0x14u: case 0x1Cu:
        case 0x24u: case 0x2Cu: case 0x34u: case 0x3Cu: {
            unsigned r = (op >> 3) & 7u;
            uint8_t v = (r == 6u) ? mem_rd(c, get_hl(c))
                                  : get_r8(c, 0, r, true);
            if (r != 6u)
                c->cycles += 2u;
            z180_tst(c, v);
            return;
        }
        case 0x4Cu: case 0x5Cu: case 0x6Cu: case 0x7Cu:
            z180_mlt(c, (op >> 4) & 3u);
            return;
        case 0x64u: {
            uint8_t n = fetch8(c);
            z180_tst(c, n);
            return;
        }
        case 0x74u: {
            uint8_t n = fetch8(c);
            uint8_t v = cpu_z80_io_rd(c, c->c);
            c->cycles += 1u;
            set_flags(c, (uint8_t)(szxy_p((uint8_t)(v & n)) | H));
            return;
        }
        case 0x76u:
            z180_slp(c);
            return;
        case 0x83u: z180_otim(c, false, false); return;
        case 0x8Bu: z180_otim(c, true, false); return;
        case 0x93u: z180_otim(c, false, true); return;
        case 0x9Bu: z180_otim(c, true, true); return;
        case 0x70u: case 0x71u:
            // Z180 は IN (C) / OUT (C),0 という非公式形をトラップする。
            z180_trap(c, 2u);
            return;
        default:
            break;
        }
    } else if (is_r800(c)) {
        switch (op) {
        case 0x4Cu: case 0x4Eu: case 0x54u: case 0x55u:
        case 0x5Cu: case 0x5Du: case 0x64u: case 0x65u:
        case 0x66u: case 0x6Cu: case 0x71u: case 0x74u:
        case 0x75u: case 0x76u: case 0x7Cu: case 0x7Du:
        case 0x7Eu: case 0x7Fu:
            // R800 は NEG / RETN / IM の別名の多くと OUT (C),0 を NOP にする。
            return;
        case 0xC1u: r800_mulub(c, c->b); return;
        case 0xC9u: r800_mulub(c, c->c); return;
        case 0xD1u: r800_mulub(c, c->d); return;
        case 0xD9u: r800_mulub(c, c->e); return;
        case 0xE1u: r800_mulub(c, c->h); return;
        case 0xE9u: r800_mulub(c, c->l); return;
        case 0xF1u: case 0xF9u: r800_mulub(c, c->a); return;
        case 0xC3u: r800_muluw(c, get_bc(c)); return;
        case 0xF3u: r800_muluw(c, c->sp); return;
        default:
            break;
        }
    } else if (is_upd9002(c)) {
        if (op <= 0x3Fu) {
            upd_ivt_load(c, (op >> 4) & 3u);
            return;
        }
        if (op == 0x74u || op == 0x75u || op == 0x77u) {
            upd_ivt_load(c, 3u);
            return;
        }
        if (op == 0x4Cu) { // R15: RETN の重複
            c->pc = pop16(c);
            c->wz = c->pc;
            c->iff1 = c->iff2;
            return;
        }
        if (op == 0x64u || op == 0x65u) {
            upd_rrd_rld(c, false);
            return;
        }
        if (op == 0x6Cu || op == 0x6Du) {
            upd_rrd_rld(c, true);
            return;
        }
        if (op == 0x7Cu || op == 0x7Du || op == 0x7Fu ||
            (op >= 0x80u && op <= 0x9Fu) ||
            (op >= 0xA4u && op <= 0xA7u)) {
            upd_word_move(c, false);
            return;
        }
        if ((op >= 0xADu && op <= 0xAFu) ||
            (op >= 0xB4u && op <= 0xB7u)) {
            upd_word_move(c, true);
            return;
        }
        if (op >= 0xBCu && op <= 0xECu) {
            (void)fetch8(c);
            return;
        }
        if (op == 0xFEu || op == 0xFFu)
            return;
        if (op == 0x54u || op == 0x55u || op == 0x5Cu || op == 0x5Du ||
            op == 0xACu || (op >= 0xEEu && op <= 0xFCu)) {
            // 実機では互換モードを抜ける / 停止する。ネイティブ側の状態が無いので
            // ここでは NOP として扱う（docs/notes/cpu_z80.md の制限を参照）。
            return;
        }
    }
    switch (op) {
    case 0x40: case 0x48: case 0x50: case 0x58:
    case 0x60: case 0x68: case 0x78: {
        unsigned r = (op >> 3) & 7u;
        uint16_t port = get_bc(c);
        uint8_t v = cpu_z80_io_rd(c, port);
        c->cycles += 4u;
        uint8_t f = (uint8_t)((c->f & C) | szxy_p(v));
        set_flags(c, f);
        if (r != 6u)
            set_r8(c, 0, r, v, true);
        c->wz = (uint16_t)(port + 1u);
        return;
    }
    case 0x70: {
        uint16_t port = get_bc(c);
        uint8_t v = cpu_z80_io_rd(c, port);
        c->cycles += 4u;
        uint8_t f = (uint8_t)((c->f & C) | szxy_p(v));
        set_flags(c, f);
        c->wz = (uint16_t)(port + 1u);
        return;
    }
    case 0x41: case 0x49: case 0x51: case 0x59:
    case 0x61: case 0x69: case 0x71: case 0x79: {
        unsigned r = (op >> 3) & 7u;
        uint16_t port = get_bc(c);
        uint8_t v = (r == 6u)
                        ? ((c->model == CPU_Z80_MODEL_CMOS) ? 0xFFu : 0u)
                        : get_r8(c, 0, r, true);
        cpu_z80_io_wr(c, port, v);
        c->cycles += 4u;
        c->wz = (uint16_t)(port + 1u);
        return;
    }
    case 0x47: c->i = c->a; c->cycles += 1u; return;
    case 0x4F: c->r = c->a; c->cycles += 1u; return;
    case 0x57:
    case 0x5F: {
        uint8_t v = (op == 0x57) ? c->i : c->r;
        c->a = v;
        uint8_t f = (uint8_t)((c->f & C) | (v & (S | Y | X)) |
                              ((v == 0u) ? Z : 0u) |
                              ((c->iff2) ? PV : 0u));
        set_flags(c, f);
        c->p = 1u;
        c->cycles += 1u;
        return;
    }
    case 0x42: case 0x52: case 0x62: case 0x72:
    case 0x4A: case 0x5A: case 0x6A: case 0x7A: {
        unsigned p = ((op >> 4) & 3u);
        // 42/52/62/72 = rr 0..3 (BC,DE,HL,SP) for SBC; 4A..7A = ADC
        uint16_t rr = get_rp(c, 0, p);
        uint16_t old = get_hl(c);
        bool sub = ((op & 0x08u) == 0u);
        uint16_t r = alu_adc16(c, old, rr, sub,
                               (uint8_t)(c->f & C));
        set_hl(c, r);
        c->wz = (uint16_t)(old + 1u);
        c->cycles += 7u;
        return;
    }
    case 0x43: case 0x53: case 0x63: case 0x73: {
        uint16_t nn = fetch16(c);
        unsigned p = (op >> 4) & 3u;
        uint16_t v = get_rp(c, 0, (p == 3u) ? 3u : p);
        // ED 43 BC, 53 DE, 63 HL, 73 SP
        mem_wr(c, nn, (uint8_t)v);
        mem_wr(c, (uint16_t)(nn + 1u), (uint8_t)(v >> 8));
        c->wz = (uint16_t)(nn + 1u);
        return;
    }
    case 0x4B: case 0x5B: case 0x6B: case 0x7B: {
        uint16_t nn = fetch16(c);
        unsigned p = (op >> 4) & 3u;
        uint8_t lo = mem_rd(c, nn);
        uint8_t hi = mem_rd(c, (uint16_t)(nn + 1u));
        set_rp(c, 0, p, (uint16_t)(lo | ((uint16_t)hi << 8)));
        c->wz = (uint16_t)(nn + 1u);
        return;
    }
    case 0x44: case 0x4C: case 0x54: case 0x5C:
    case 0x64: case 0x6C: case 0x74: case 0x7C: {
        uint8_t a = c->a;
        uint8_t r = (uint8_t)((a ^ 0xFFu) + 1u);
        uint8_t f = (uint8_t)((r & (S | Y | X)) | ((a == 0u) ? Z : 0u) | N);
        if ((a & 0x0Fu) != 0u)
            f |= H;
        if (a == 0x80u)
            f |= PV;
        if (a != 0u)
            f |= C;
        c->a = r;
        set_flags(c, f);
        return;
    }
    case 0x45: case 0x4D: case 0x55: case 0x5D:
    case 0x65: case 0x6D: case 0x75: case 0x7D: {
        c->pc = pop16(c);
        c->wz = c->pc;
        c->iff1 = c->iff2;
        return;
    }
    case 0x46: case 0x4E: case 0x66: case 0x6E: c->im = 0u; return;
    case 0x56: case 0x76: c->im = 1u; return;
    case 0x5E: case 0x7E: c->im = 2u; return;
    case 0x67: { // RRD
        uint16_t hl = get_hl(c);
        uint8_t m = mem_rd(c, hl);
        uint8_t a = c->a;
        uint8_t new_m = (uint8_t)(((uint8_t)(a & 0x0Fu) << 4) | (m >> 4));
        uint8_t new_a = (uint8_t)((a & 0xF0u) | (m & 0x0Fu));
        mem_wr(c, hl, new_m);
        c->a = new_a;
        set_flags(c, (uint8_t)((c->f & C) | szxy_p(new_a)));
        c->cycles += 4u;
        c->wz = (uint16_t)(hl + 1u);
        return;
    }
    case 0x6F: { // RLD
        uint16_t hl = get_hl(c);
        uint8_t m = mem_rd(c, hl);
        uint8_t a = c->a;
        uint8_t new_m = (uint8_t)((uint8_t)(m << 4) | (a & 0x0Fu));
        uint8_t new_a = (uint8_t)((a & 0xF0u) | (m >> 4));
        mem_wr(c, hl, new_m);
        c->a = new_a;
        set_flags(c, (uint8_t)((c->f & C) | szxy_p(new_a)));
        c->cycles += 4u;
        c->wz = (uint16_t)(hl + 1u);
        return;
    }
    case 0xA0u: take_ldi(c, false, false); return;
    case 0xA8u: take_ldi(c, true, false); return;
    case 0xB0u: take_ldi(c, false, true); return;
    case 0xB8u: take_ldi(c, true, true); return;
    case 0xA1u: take_cpi(c, false, false); return;
    case 0xA9u: take_cpi(c, true, false); return;
    case 0xB1u: take_cpi(c, false, true); return;
    case 0xB9u: take_cpi(c, true, true); return;
    case 0xA2u: take_ini(c, false, false); return;
    case 0xAAu: take_ini(c, true, false); return;
    case 0xB2u: take_ini(c, false, true); return;
    case 0xBAu: take_ini(c, true, true); return;
    case 0xA3u: take_outi(c, false, false); return;
    case 0xABu: take_outi(c, true, false); return;
    case 0xB3u: take_outi(c, false, true); return;
    case 0xBBu: take_outi(c, true, true); return;
    default:
        // 未定義 ED は 2 バイトの NOP。Z180 は不正命令トラップ。
        if (is_z180(c))
            z180_trap(c, 2u);
        return;
    }
}

static uint32_t step_main(cpu_z80_t *c) {
    uint64_t start = c->cycles;
    uint8_t old_q = c->q;
    c->q = 0u;
    c->p = 0u;
    bool next_ei = false;

    uint8_t op = fetch_op(c);
    int idx = 0;
    if (op == 0xDDu || op == 0xFDu) {
        idx = (op == 0xDDu) ? 1 : 2;
        op = fetch_op(c);
        if (is_z180(c)) {
            // Z180 は 1 つの DD/FD だけを認め、意味の無い組み合わせをトラップする。
            if (op == 0xDDu || op == 0xFDu) {
                z180_trap(c, 2u);
                return (uint32_t)(c->cycles - start);
            }
            if (op == 0xCBu) {
                uint8_t d = fetch8(c);
                uint16_t ea = (uint16_t)(get_hl_idx(c, idx) + (int16_t)(int8_t)d);
                uint8_t op2 = fetch8(c);
                if ((op2 & 7u) != 6u ||
                    (((op2 >> 6) & 3u) == 0u && ((op2 >> 3) & 7u) == 6u)) {
                    // DD CB / FD CB のレジスタ写し形と SLL は Z180 では不正命令。
                    z180_trap(c, 4u);
                    return (uint32_t)(c->cycles - start);
                }
                exec_cb(c, op2, idx, ea, true);
                c->cycles += 3u;
                c->ei_pending = false;
                return (uint32_t)(c->cycles - start);
            }
            if (!z180_dd_valid(op)) {
                z180_trap(c, 2u);
                return (uint32_t)(c->cycles - start);
            }
        } else if (is_r800(c)) {
            // R800 は 1 つの DD/FD だけを認め、意味の無い組み合わせは 2 バイト NOP。
            if (op == 0xDDu || op == 0xFDu || !r800_dd_valid(op)) {
                c->ei_pending = false;
                return (uint32_t)(c->cycles - start);
            }
        } else {
            while (op == 0xDDu || op == 0xFDu) {
                idx = (op == 0xDDu) ? 1 : 2;
                op = fetch_op(c);
            }
        }
    }

    if (op == 0xCBu) {
        if (idx != 0) {
            uint8_t d = fetch8(c);
            uint16_t ea = (uint16_t)(get_hl_idx(c, idx) + (int16_t)(int8_t)d);
            uint8_t op2 = fetch8(c);
            exec_cb(c, op2, idx, ea, true);
            c->cycles += 3u;
            c->ei_pending = false;
            return (uint32_t)(c->cycles - start);
        }
        uint8_t op2 = fetch_op(c);
        if (is_z180(c) && ((op2 >> 6) & 3u) == 0u &&
            ((op2 >> 3) & 7u) == 6u) {
            // Z180 は SLL（CB 30-37）を不正命令としてトラップする。
            z180_trap(c, 2u);
            return (uint32_t)(c->cycles - start);
        }
        exec_cb(c, op2, 0, 0, false);
        if ((op2 & 7u) == 6u)
            c->cycles += 1u;
        c->ei_pending = false;
        return (uint32_t)(c->cycles - start);
    }
    if (op == 0xEDu) {
        uint8_t op2 = fetch_op(c);
        exec_ed(c, op2);
        c->ei_pending = false;
        c->p = (op2 == 0x57u || op2 == 0x5Fu) ? c->p : 0u;
        return (uint32_t)(c->cycles - start);
    }

    unsigned z = op & 7u;
    unsigned y = (op >> 3) & 7u;
    unsigned x = (op >> 6) & 3u;

    if (x == 1u) { // 0x40..0x7F LD r,r' / HALT
        if (op == 0x76u) {
            c->halted = true;
        } else if (z == 6u || y == 6u) {
            uint16_t ea = ea_hl(c, idx, true);
            if (z == 6u) {
                uint8_t v = mem_rd(c, ea);
                set_r8(c, 0, y, v, true);
            } else {
                uint8_t v = get_r8(c, 0, z, true);
                mem_wr(c, ea, v);
            }
        } else {
            uint8_t v = get_r8(c, idx, z, false);
            set_r8(c, idx, y, v, false);
        }
        c->ei_pending = false;
        return (uint32_t)(c->cycles - start);
    }
    if (x == 2u) { // 0x80..0xBF ALU A,r
        uint8_t v;
        if (z == 6u) {
            uint16_t ea = ea_hl(c, idx, true);
            v = mem_rd(c, ea);
        } else {
            v = get_r8(c, idx, z, false);
        }
        alu_op(c, y, v);
        c->ei_pending = false;
        return (uint32_t)(c->cycles - start);
    }
    // OP の主な振り分け（上で拾わなかったもの）
    switch (op) {
    case 0x00u:
        break;
    case 0x08u: { // EX AF,AF'
        uint8_t t = c->a; c->a = c->a2; c->a2 = t;
        t = c->f; c->f = c->f2; c->f2 = t;
        if (is_upd9002(c)) {
            c->f = model_f(c, c->f);
            c->f2 = model_f(c, c->f2);
        }
        break;
    }
    case 0x10u: { // DJNZ
        int8_t d = (int8_t)fetch8(c);
        c->b--;
        c->cycles += 1u;
        if (c->b != 0u) {
            c->pc = (uint16_t)(c->pc + d);
            c->wz = c->pc;
            c->cycles += 5u;
        }
        break;
    }
    case 0x18u: { // JR d
        int8_t d = (int8_t)fetch8(c);
        c->pc = (uint16_t)(c->pc + d);
        c->wz = c->pc;
        c->cycles += 5u;
        break;
    }
    case 0x20u: case 0x28u: case 0x30u: case 0x38u: { // JR cc,d
        int8_t d = (int8_t)fetch8(c);
        unsigned cc = (op >> 3) & 3u;
        if (cond_met(c, cc)) {
            c->pc = (uint16_t)(c->pc + d);
            c->wz = c->pc;
            c->cycles += 5u;
        }
        break;
    }
    case 0x01u: case 0x11u: case 0x21u: case 0x31u: {
        uint16_t nn = fetch16(c);
        unsigned p = (op >> 4) & 3u;
        set_rp(c, idx, p, nn);
        break;
    }
    case 0x02u:
        mem_wr(c, get_bc(c), c->a);
        c->wz = (uint16_t)(((uint16_t)c->a << 8) | ((get_bc(c) + 1u) & 0xFFu));
        break;
    case 0x12u:
        mem_wr(c, get_de(c), c->a);
        c->wz = (uint16_t)(((uint16_t)c->a << 8) | ((get_de(c) + 1u) & 0xFFu));
        break;
    case 0x22u: {
        uint16_t nn = fetch16(c);
        uint16_t v = get_hl_idx(c, idx);
        mem_wr(c, nn, (uint8_t)v);
        mem_wr(c, (uint16_t)(nn + 1u), (uint8_t)(v >> 8));
        c->wz = (uint16_t)(nn + 1u);
        break;
    }
    case 0x32u: {
        uint16_t nn = fetch16(c);
        mem_wr(c, nn, c->a);
        c->wz = (uint16_t)(((uint16_t)c->a << 8) | ((nn + 1u) & 0xFFu));
        break;
    }
    case 0x0Au:
        c->a = mem_rd(c, get_bc(c));
        c->wz = (uint16_t)(get_bc(c) + 1u);
        break;
    case 0x1Au:
        c->a = mem_rd(c, get_de(c));
        c->wz = (uint16_t)(get_de(c) + 1u);
        break;
    case 0x2Au: {
        uint16_t nn = fetch16(c);
        uint8_t lo = mem_rd(c, nn);
        uint8_t hi = mem_rd(c, (uint16_t)(nn + 1u));
        set_hl_idx(c, idx, (uint16_t)(lo | ((uint16_t)hi << 8)));
        c->wz = (uint16_t)(nn + 1u);
        break;
    }
    case 0x3Au: {
        uint16_t nn = fetch16(c);
        c->a = mem_rd(c, nn);
        c->wz = (uint16_t)(nn + 1u);
        break;
    }
    case 0x03u: case 0x13u: case 0x23u: case 0x33u: {
        unsigned p = (op >> 4) & 3u;
        set_rp(c, idx, p, (uint16_t)(get_rp(c, idx, p) + 1u));
        c->cycles += 2u;
        break;
    }
    case 0x0Bu: case 0x1Bu: case 0x2Bu: case 0x3Bu: {
        unsigned p = (op >> 4) & 3u;
        set_rp(c, idx, p, (uint16_t)(get_rp(c, idx, p) - 1u));
        c->cycles += 2u;
        break;
    }
    case 0x04u: case 0x0Cu: case 0x14u: case 0x1Cu:
    case 0x24u: case 0x2Cu: case 0x34u: case 0x3Cu: { // INC r / INC (HL)
        if (y == 6u) {
            uint16_t ea = ea_hl(c, idx, true);
            uint8_t v = mem_rd(c, ea);
            uint8_t r = alu_inc8(c, v);
            mem_wr(c, ea, r);
            c->cycles += 1u;
        } else {
            uint8_t v = get_r8(c, idx, y, false);
            set_r8(c, idx, y, alu_inc8(c, v), false);
        }
        break;
    }
    case 0x05u: case 0x0Du: case 0x15u: case 0x1Du:
    case 0x25u: case 0x2Du: case 0x35u: case 0x3Du: { // DEC r / DEC (HL)
        if (y == 6u) {
            uint16_t ea = ea_hl(c, idx, true);
            uint8_t v = mem_rd(c, ea);
            uint8_t r = alu_dec8(c, v);
            mem_wr(c, ea, r);
            c->cycles += 1u;
        } else {
            uint8_t v = get_r8(c, idx, y, false);
            set_r8(c, idx, y, alu_dec8(c, v), false);
        }
        break;
    }
    case 0x06u: case 0x0Eu: case 0x16u: case 0x1Eu:
    case 0x26u: case 0x2Eu: case 0x3Eu: { // LD r,n
        uint8_t v = fetch8(c);
        set_r8(c, idx, y, v, false);
        break;
    }
    case 0x36u: { // LD (HL)/(IX+d),n
        if (idx != 0) {
            uint16_t ea = ea_hl(c, idx, false);
            uint8_t v = fetch8(c);
            mem_wr(c, ea, v);
            c->cycles += 2u;
        } else {
            uint8_t v = fetch8(c);
            mem_wr(c, get_hl(c), v);
        }
        break;
    }
    case 0x07u: take_rotate_a(c, 0); break;
    case 0x0Fu: take_rotate_a(c, 1); break;
    case 0x17u: take_rotate_a(c, 2); break;
    case 0x1Fu: take_rotate_a(c, 3); break;
    case 0x27u: take_daa(c); break;
    case 0x2Fu: take_cpl(c); break;
    case 0x37u: take_scf_ccf(c, false, old_q); break;
    case 0x3Fu: take_scf_ccf(c, true, old_q); break;
    case 0x09u: case 0x19u: case 0x29u: case 0x39u: {
        unsigned p = (op >> 4) & 3u;
        uint16_t rr = get_rp(c, idx, p);
        uint16_t old = get_hl_idx(c, idx);
        uint16_t r = alu_add16(c, old, rr);
        set_hl_idx(c, idx, r);
        c->wz = (uint16_t)(old + 1u);
        c->cycles += 7u;
        break;
    }
    case 0xC0u: case 0xC8u: case 0xD0u: case 0xD8u:
    case 0xE0u: case 0xE8u: case 0xF0u: case 0xF8u: { // RET cc
        unsigned cc = (op >> 3) & 7u;
        c->cycles += 1u;
        if (cond_met(c, cc)) {
            c->pc = pop16(c);
            c->wz = c->pc;
        }
        break;
    }
    case 0xC9u: c->pc = pop16(c); c->wz = c->pc; break;
    case 0xC1u: case 0xD1u: case 0xE1u: case 0xF1u: {
        unsigned p = (op >> 4) & 3u;
        uint16_t v = pop16(c);
        if (p == 3u) {
            c->a = (uint8_t)(v >> 8);
            set_f_bus(c, (uint8_t)v);
        } else {
            set_rp(c, idx, p, v);
        }
        break;
    }
    case 0xC5u: case 0xD5u: case 0xE5u: case 0xF5u: {
        unsigned p = (op >> 4) & 3u;
        uint16_t v = get_qq(c, idx, p);
        push16(c, v);
        c->cycles += 1u;
        break;
    }
    case 0xC2u: case 0xCAu: case 0xD2u: case 0xDAu:
    case 0xE2u: case 0xEAu: case 0xF2u: case 0xFAu: { // JP cc,nn
        uint16_t nn = fetch16(c);
        unsigned cc = (op >> 3) & 7u;
        c->wz = nn;
        if (cond_met(c, cc))
            c->pc = nn;
        break;
    }
    case 0xC3u: {
        uint16_t nn = fetch16(c);
        c->pc = nn;
        c->wz = nn;
        break;
    }
    case 0xE9u: c->pc = get_hl_idx(c, idx); break;
    case 0xCDu: {
        uint16_t nn = fetch16(c);
        push16(c, c->pc);
        c->pc = nn;
        c->wz = nn;
        c->cycles += 1u;
        break;
    }
    case 0xC4u: case 0xCCu: case 0xD4u: case 0xDCu:
    case 0xE4u: case 0xECu: case 0xF4u: case 0xFCu: { // CALL cc,nn
        uint16_t nn = fetch16(c);
        unsigned cc = (op >> 3) & 7u;
        c->wz = nn;
        if (cond_met(c, cc)) {
            push16(c, c->pc);
            c->pc = nn;
            c->cycles += 1u;
        }
        break;
    }
    case 0xC7u: case 0xCFu: case 0xD7u: case 0xDFu:
    case 0xE7u: case 0xEFu: case 0xF7u: case 0xFFu: {
        uint16_t v = (uint16_t)(op & 0x38u);
        push16(c, c->pc);
        c->pc = v;
        c->wz = v;
        c->cycles += 1u;
        break;
    }
    case 0xC6u: case 0xCEu: case 0xD6u: case 0xDEu:
    case 0xE6u: case 0xEEu: case 0xF6u: case 0xFEu: {
        uint8_t v = fetch8(c);
        alu_op(c, y, v);
        break;
    }
    case 0xD3u: {
        uint8_t n = fetch8(c);
        uint16_t port = (uint16_t)(((uint16_t)c->a << 8) | n);
        cpu_z80_io_wr(c, port, c->a);
        c->cycles += 4u;
        c->wz = (uint16_t)(port + 1u);
        break;
    }
    case 0xDBu: {
        uint8_t n = fetch8(c);
        uint16_t port = (uint16_t)(((uint16_t)c->a << 8) | n);
        c->a = cpu_z80_io_rd(c, port);
        c->cycles += 4u;
        c->wz = (uint16_t)(port + 1u);
        break;
    }
    case 0xE3u: {
        uint16_t hl = get_hl_idx(c, idx);
        uint8_t lo = mem_rd(c, c->sp);
        uint8_t hi = mem_rd(c, (uint16_t)(c->sp + 1u));
        mem_wr(c, c->sp, (uint8_t)hl);
        mem_wr(c, (uint16_t)(c->sp + 1u), (uint8_t)(hl >> 8));
        uint16_t v = (uint16_t)(lo | ((uint16_t)hi << 8));
        set_hl_idx(c, idx, v);
        c->wz = v;
        c->cycles += 3u;
        break;
    }
    case 0xEBu: {
        uint16_t de = get_de(c);
        set_de(c, get_hl(c));
        set_hl(c, de);
        break;
    }
    case 0xD9u: {
        uint8_t t;
        t = c->b; c->b = c->b2; c->b2 = t;
        t = c->c; c->c = c->c2; c->c2 = t;
        t = c->d; c->d = c->d2; c->d2 = t;
        t = c->e; c->e = c->e2; c->e2 = t;
        t = c->h; c->h = c->h2; c->h2 = t;
        t = c->l; c->l = c->l2; c->l2 = t;
        break;
    }
    case 0xF9u: c->sp = get_hl_idx(c, idx); c->cycles += 2u; break;
    case 0xF3u: c->iff1 = 0u; c->iff2 = 0u; break;
    case 0xFBu: c->iff1 = 1u; c->iff2 = 1u; next_ei = true; break;
    default:
        break;
    }
    c->ei_pending = next_ei;
    return (uint32_t)(c->cycles - start);
}

// ---- 割り込み ----
static uint32_t take_interrupt(cpu_z80_t *c, bool nmi) {
    uint64_t start = c->cycles;
    if (nmi) {
        c->iff2 = c->iff1;
        c->iff1 = 0u;
        c->halted = false;
        c->sleeping = false;
        push16(c, c->pc);
        c->pc = 0x0066u;
        c->cycles += 5u;
        c->q = 0u;
        c->p = 0u;
        return (uint32_t)(c->cycles - start);
    }
    c->iff1 = 0u;
    c->iff2 = 0u;
    c->halted = false;
    c->sleeping = false;
    uint8_t data = c->int_ack ? c->int_ack(c->ctx) : 0xFFu;
    switch (c->im) {
    case 0u: {
        // IM 0: バスの命令を実行する。RST 系が普通（既定は RST 38h）
        push16(c, c->pc);
        c->cycles += 7u;
        if (data == 0xFFu || data == 0xCDu || data == 0xEDu)
            c->pc = 0x0038u;
        else {
            unsigned vec = (data & 0x38u);
            if ((data & 0xC7u) == 0xC7u)
                c->pc = vec;
            else
                c->pc = 0x0038u;
        }
        c->q = 0u;
        c->p = 0u;
        break;
    }
    case 1u:
        push16(c, c->pc);
        c->pc = 0x0038u;
        c->cycles += 7u;
        c->q = 0u;
        c->p = 0u;
        break;
    default: {
        push16(c, c->pc);
        uint16_t vec = (uint16_t)(((uint16_t)c->i << 8) | data);
        uint8_t lo = mem_rd(c, vec);
        uint8_t hi = mem_rd(c, (uint16_t)(vec + 1u));
        c->pc = (uint16_t)(lo | ((uint16_t)hi << 8));
        c->cycles += 7u;
        c->q = 0u;
        c->p = 0u;
        break;
    }
    }
    return (uint32_t)(c->cycles - start);
}

void cpu_z80_init_model(cpu_z80_t *c, cpu_z80_model_t model,
                        uint8_t (*rd)(void *, uint16_t),
                        void (*wr)(void *, uint16_t, uint8_t), void *ctx) {
    memset(c, 0, sizeof *c);
    c->model = (uint8_t)model;
    c->ctx = ctx;
    c->read = rd;
    c->write = wr;
    c->io_read = NULL;
    c->io_write = NULL;
    c->int_ack = NULL;
    c->native_rd = NULL;
    c->sp = 0xFFFFu;
    c->a2 = c->f2 = 0xFFu;
    c->b2 = c->c2 = 0xFFu;
    c->d2 = c->e2 = 0xFFu;
    c->h2 = c->l2 = 0xFFu;
}
void cpu_z80_init(cpu_z80_t *c, uint8_t (*rd)(void *, uint16_t),
                  void (*wr)(void *, uint16_t, uint8_t), void *ctx) {
    cpu_z80_init_model(c, CPU_Z80_MODEL_NMOS, rd, wr, ctx);
}
void cpu_z80_set_io(cpu_z80_t *c, uint8_t (*io_rd)(void *, uint16_t),
                    void (*io_wr)(void *, uint16_t, uint8_t)) {
    c->io_read = io_rd;
    c->io_write = io_wr;
}
void cpu_z80_set_int_ack(cpu_z80_t *c, uint8_t (*ack)(void *)) {
    c->int_ack = ack;
}
void cpu_z80_set_native_rd(cpu_z80_t *c, uint8_t (*rd)(void *, uint16_t)) {
    c->native_rd = rd;
}
void cpu_z80_reset(cpu_z80_t *c) {
    c->pc = 0u;
    c->sp = 0xFFFFu;
    c->i = 0u;
    c->r = 0u;
    c->iff1 = 0u;
    c->iff2 = 0u;
    c->im = 0u;
    c->halted = false;
    c->sleeping = false;
    c->trapped = false;
    c->trap_len = 0u;
    c->ei_pending = false;
    c->wz = 0u;
    c->q = 0u;
    c->p = 0u;
    c->irq_level = false;
    c->nmi_pending = false;
    c->stop_pc_en = false;
}
void cpu_z80_set_irq(cpu_z80_t *c, bool level) {
    c->irq_level = level;
}
void cpu_z80_nmi(cpu_z80_t *c) {
    c->nmi_pending = true;
}
uint32_t cpu_z80_step(cpu_z80_t *c) {
    if (is_upd9002(c)) {
        c->f = model_f(c, c->f);
        c->f2 = model_f(c, c->f2);
    }
    if (c->nmi_pending) {
        c->nmi_pending = false;
        return take_interrupt(c, true);
    }
    if (c->irq_level && c->iff1 && !c->ei_pending)
        return take_interrupt(c, false);
    if (c->sleeping) {
        // Z180 の SLP: 割り込み禁止でも INT で次の命令から再開する。
        if (c->irq_level) {
            c->sleeping = false;
            c->halted = false;
            c->q = 0u;
            c->p = 0u;
            return 4u;
        }
        c->cycles += 4u;
        c->q = 0u;
        c->p = 0u;
        return 4u;
    }
    if (c->halted) {
        c->cycles += 4u;
        c->q = 0u;
        c->p = 0u;
        return 4u;
    }
    return step_main(c);
}
uint32_t cpu_z80_run(cpu_z80_t *c, uint32_t max_cycles) {
    uint32_t done = 0u;
    while (done < max_cycles) {
        if (c->stop_pc_en && c->pc == c->stop_pc)
            break;
        done += cpu_z80_step(c);
    }
    return done;
}
