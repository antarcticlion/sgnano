// 68000 の実行（共通の CPU の部品、2026-12-15、パッチ 2）。
//
// 24 ビットのアドレス、16 ビットのデータバス、ビッグエンディアン。
// 先取りの 2 語（pf[0] は pc、pf[1] は pc+2）を持ち、命令が語を読むたびに
// 次の語を pc+4 から先取る。pc は命令の間は次に読む語の番地、命令の境目では
// 次に実行する命令の番地。外部依存は cpu68000.h だけ。
#include "cpu68000.h"
#include <stddef.h>

#define SR_T CPU68000_SR_T
#define SR_S CPU68000_SR_S
#define SR_I CPU68000_SR_I
#define SR_X CPU68000_SR_X
#define SR_N CPU68000_SR_N
#define SR_Z CPU68000_SR_Z
#define SR_V CPU68000_SR_V
#define SR_C CPU68000_SR_C

#define SIZE_B 1
#define SIZE_W 2
#define SIZE_L 4

static inline uint32_t amask(uint32_t a) { return a & 0x00FFFFFFu; }

// ---- 生のメモリ読み書き（ビッグエンディアン、アドレスは 24 ビット） ----
static inline uint8_t r8_raw(cpu68000_t *c, uint32_t a) {
    return c->read(c->ctx, amask(a));
}
static inline void w8_raw(cpu68000_t *c, uint32_t a, uint8_t v) {
    c->write(c->ctx, amask(a), v);
}
static inline uint16_t r16_raw(cpu68000_t *c, uint32_t a) {
    return (uint16_t)(((uint16_t)r8_raw(c, a) << 8) | r8_raw(c, a + 1u));
}
static inline void w16_raw(cpu68000_t *c, uint32_t a, uint16_t v) {
    w8_raw(c, a, (uint8_t)(v >> 8));
    w8_raw(c, a + 1u, (uint8_t)v);
}
static inline uint32_t r32_raw(cpu68000_t *c, uint32_t a) {
    return ((uint32_t)r16_raw(c, a) << 16) | r16_raw(c, a + 2u);
}
static inline void w32_raw(cpu68000_t *c, uint32_t a, uint32_t v) {
    w16_raw(c, a, (uint16_t)(v >> 16));
    w16_raw(c, a + 2u, (uint16_t)v);
}

// ---- フラグ ----
static inline uint32_t size_mask(int size) {
    return size == SIZE_B ? 0xFFu : (size == SIZE_W ? 0xFFFFu : 0xFFFFFFFFu);
}
static inline unsigned size_bits(int size) {
    return size == SIZE_B ? 8u : (size == SIZE_W ? 16u : 32u);
}
static inline uint32_t sign_ext(uint32_t v, int size) {
    if (size == SIZE_B)
        return (uint32_t)(int32_t)(int8_t)(uint8_t)v;
    if (size == SIZE_W)
        return (uint32_t)(int32_t)(int16_t)(uint16_t)v;
    return v;
}
static inline void flag_set(cpu68000_t *c, uint16_t f, bool on) {
    if (on)
        c->sr |= f;
    else
        c->sr &= (uint16_t)~f;
}
static inline void set_nz(cpu68000_t *c, uint32_t v, int size) {
    uint32_t m = size_mask(size);
    unsigned b = size_bits(size);
    v &= m;
    c->sr &= (uint16_t)~(SR_N | SR_Z);
    if (v == 0u)
        c->sr |= SR_Z;
    if (v & (1u << (b - 1u)))
        c->sr |= SR_N;
}
static inline void set_logic_flags(cpu68000_t *c, uint32_t v, int size) {
    set_nz(c, v, size);
    c->sr &= (uint16_t)~(SR_V | SR_C);
}
// 足し算。xflag が真なら X も C に合わせる。
static inline uint32_t alu_add(cpu68000_t *c, uint32_t a, uint32_t b,
                               uint32_t cin, int size, bool xflag,
                               bool z_keep) {
    uint32_t m = size_mask(size);
    unsigned bits = size_bits(size);
    uint32_t aa = a & m, bb = b & m;
    uint64_t full = (uint64_t)aa + (uint64_t)bb + (uint64_t)cin;
    uint32_t r = (uint32_t)full & m;
    uint32_t sign = 1u << (bits - 1u);
    bool carry = (full > m);
    bool ov = (((~(aa ^ bb)) & (aa ^ r) & sign) != 0u);
    bool oldz = (c->sr & SR_Z) != 0u;
    c->sr &= (uint16_t)~(SR_N | SR_Z | SR_V | SR_C);
    if (r == 0u) {
        if (!z_keep || oldz)
            c->sr |= SR_Z;
    }
    if (r & sign)
        c->sr |= SR_N;
    if (ov)
        c->sr |= SR_V;
    if (carry)
        c->sr |= SR_C;
    if (xflag)
        flag_set(c, SR_X, carry);
    return r;
}
static inline uint32_t alu_sub(cpu68000_t *c, uint32_t a, uint32_t b,
                               uint32_t cin, int size, bool xflag,
                               bool z_keep) {
    uint32_t m = size_mask(size);
    unsigned bits = size_bits(size);
    uint32_t aa = a & m, bb = b & m;
    uint64_t sub = (uint64_t)bb + (uint64_t)cin;
    uint32_t r = (uint32_t)((uint64_t)aa - sub) & m;
    uint32_t sign = 1u << (bits - 1u);
    bool borrow = (uint64_t)aa < sub;
    bool ov = (((aa ^ bb) & (aa ^ r) & sign) != 0u);
    bool oldz = (c->sr & SR_Z) != 0u;
    c->sr &= (uint16_t)~(SR_N | SR_Z | SR_V | SR_C);
    if (r == 0u) {
        if (!z_keep || oldz)
            c->sr |= SR_Z;
    }
    if (r & sign)
        c->sr |= SR_N;
    if (ov)
        c->sr |= SR_V;
    if (borrow)
        c->sr |= SR_C;
    if (xflag)
        flag_set(c, SR_X, borrow);
    return r;
}
static inline bool cond_true(const cpu68000_t *c, unsigned cc) {
    uint16_t s = c->sr;
    bool C = (s & SR_C) != 0, V = (s & SR_V) != 0;
    bool Z = (s & SR_Z) != 0, N = (s & SR_N) != 0;
    switch (cc & 15u) {
    case 0: return true;               // T
    case 1: return false;              // F
    case 2: return !C && !Z;           // HI
    case 3: return C || Z;             // LS
    case 4: return !C;                 // CC/HS
    case 5: return C;                  // CS/LO
    case 6: return !Z;                 // NE
    case 7: return Z;                  // EQ
    case 8: return !V;                 // VC
    case 9: return V;                  // VS
    case 10: return !N;                // PL
    case 11: return N;                 // MI
    case 12: return N == V;            // GE
    case 13: return N != V;            // LT
    case 14: return !Z && (N == V);    // GT
    default: return Z || (N != V);     // LE
    }
}

// ---- 例外 ----
static void load_prefetch_raw(cpu68000_t *c, uint32_t target) {
    uint32_t w0 = r16_raw(c, target);
    uint32_t w1 = r16_raw(c, target + 2u);
    c->pc = target;
    c->pf[0] = (uint16_t)w0;
    c->pf[1] = (uint16_t)w1;
}
static void exception_3word(cpu68000_t *c, unsigned vector,
                            uint32_t saved_pc) {
    c->exception_taken = true;
    uint16_t old_sr = c->sr;
    c->sr = (uint16_t)((c->sr & (uint16_t)~SR_T) | SR_S);
    uint32_t sp = cpu68000_get_a(c, 7u) - 6u;
    cpu68000_set_a(c, 7u, sp);
    w16_raw(c, sp, old_sr);
    w16_raw(c, sp + 2u, (uint16_t)(saved_pc >> 16));
    w16_raw(c, sp + 4u, (uint16_t)saved_pc);
    load_prefetch_raw(c, r32_raw(c, vector * 4u));
}
static void address_error(cpu68000_t *c, uint32_t fault_addr, bool is_read,
                          bool is_program, uint32_t saved_pc) {
    uint8_t fc = (uint8_t)((c->sr & SR_S) ? 4u : 0u);
    fc |= is_program ? 2u : 1u;
    uint16_t ssw = (uint16_t)((c->frame_ir & 0xFFE0u) | (is_read ? 0x10u : 0u) | fc);
    uint16_t old_sr = c->sr;
    c->sr = (uint16_t)((c->sr & (uint16_t)~SR_T) | SR_S);
    uint32_t sp = cpu68000_get_a(c, 7u) - 14u;
    cpu68000_set_a(c, 7u, sp);
    w16_raw(c, sp, ssw);
    w32_raw(c, sp + 2u, fault_addr);
    w16_raw(c, sp + 6u, c->frame_ir);
    w16_raw(c, sp + 8u, old_sr);
    w32_raw(c, sp + 10u, saved_pc);
    load_prefetch_raw(c, r32_raw(c, 12u));
    c->faulted = true;
    c->exception_taken = true;
}
static void exception_illegal(cpu68000_t *c) {
    exception_3word(c, 4u, c->insn_pc);
}
static void exception_privilege(cpu68000_t *c) {
    exception_3word(c, 8u, c->insn_pc);
}
static bool check_priv(cpu68000_t *c) {
    if (c->sr & SR_S)
        return true;
    exception_privilege(c);
    return false;
}

// ---- 先取りの語を 1 つ読む ----
static uint16_t fetch16(cpu68000_t *c, uint32_t *word_addr) {
    if (word_addr)
        *word_addr = c->pc;
    uint16_t v = c->pf[0];
    uint16_t nw = r16_raw(c, c->pc + 4u);
    c->pf[0] = c->pf[1];
    c->pf[1] = nw;
    c->pc += 2u;
    return v;
}
static uint32_t fetch32(cpu68000_t *c) {
    uint32_t hi = fetch16(c, NULL);
    uint32_t lo = fetch16(c, NULL);
    return (hi << 16) | lo;
}

// ---- 実効アドレス ----
typedef struct {
    int mode, reg, size;
    bool is_dn;
    bool is_an;
    bool is_imm;
    bool is_mem;
    uint32_t addr;
    uint32_t imm;
    bool postinc_pending;
    unsigned postinc_reg;
    uint32_t postinc_delta;
    bool is_program; // PC 相対の読み書きは MAME の 68000 と同じくプログラム空間
    int frame_delta; // アドレスエラーで積む PC の、c->pc からのずれ（MAME の m_pc に合わせる）
    bool predec_pending;
    unsigned predec_reg;
    uint32_t predec_delta;
} ea_t;

static inline uint32_t read_byte_data(cpu68000_t *c, uint32_t addr) {
    return r8_raw(c, addr);
}
static inline uint32_t read_word_data(cpu68000_t *c, uint32_t addr) {
    return r16_raw(c, addr);
}
static inline uint32_t read_long_data(cpu68000_t *c, uint32_t addr) {
    return r32_raw(c, addr);
}

static uint32_t index_value(cpu68000_t *c, uint16_t ext) {
    uint32_t idx = ((ext >> 12) & 7u);
    bool is_a = (ext & 0x8000u) != 0;
    uint32_t v = is_a ? cpu68000_get_a(c, idx) : c->d[idx];
    if (!(ext & 0x0800u))
        v = (uint32_t)(int32_t)(int16_t)(uint16_t)v; // 語は符号つき
    return v;
}

static bool ea_resolve_ex(cpu68000_t *c, int mode, int reg, int size,
                          ea_t *ea, bool delay_postinc, bool delay_predec) {
    ea->mode = mode;
    ea->reg = reg;
    ea->size = size;
    ea->is_dn = ea->is_an = ea->is_imm = ea->is_mem = false;
    ea->addr = 0;
    ea->imm = 0;
    ea->postinc_pending = false;
    ea->postinc_reg = 0;
    ea->postinc_delta = 0;
    ea->predec_pending = false;
    ea->predec_reg = 0;
    ea->predec_delta = 0;
    ea->is_program = false;
    ea->frame_delta = 0;
    if (mode == 4)
        ea->frame_delta = (size == SIZE_L) ? 0 : 2;
    else if (mode == 5 || mode == 6 ||
             (mode == 7 && (reg == 2 || reg == 3)))
        ea->frame_delta = -2;
    switch (mode) {
    case 0:
        ea->is_dn = true;
        return true;
    case 1:
        ea->is_an = true;
        return true;
    case 2:
        ea->is_mem = true;
        ea->addr = cpu68000_get_a(c, (unsigned)reg);
        return true;
    case 3: {
        ea->is_mem = true;
        uint32_t a = cpu68000_get_a(c, (unsigned)reg);
        ea->addr = a;
        uint32_t inc = (uint32_t)size;
        if (size == SIZE_B && reg == 7)
            inc = 2u;
        if (delay_postinc || size == SIZE_L) {
            ea->postinc_pending = true;
            ea->postinc_reg = (unsigned)reg;
            ea->postinc_delta = inc;
        } else {
            cpu68000_set_a(c, (unsigned)reg, a + inc);
        }
        return true;
    }
    case 4: {
        ea->is_mem = true;
        uint32_t dec = (uint32_t)size;
        if (size == SIZE_B && reg == 7)
            dec = 2u;
        uint32_t a = cpu68000_get_a(c, (unsigned)reg) - dec;
        ea->addr = a;
        if (delay_predec) {
            ea->predec_pending = true;
            ea->predec_reg = (unsigned)reg;
            ea->predec_delta = dec;
        } else {
            cpu68000_set_a(c, (unsigned)reg, a);
        }
        return true;
    }
    case 5: {
        uint32_t w = fetch16(c, NULL);
        ea->is_mem = true;
        ea->addr = cpu68000_get_a(c, (unsigned)reg) +
                  (uint32_t)(int32_t)(int16_t)w;
        return true;
    }
    case 6: {
        uint32_t ext = fetch16(c, NULL);
        int8_t d = (int8_t)(ext & 0xFFu);
        ea->is_mem = true;
        ea->addr = cpu68000_get_a(c, (unsigned)reg) +
                  (uint32_t)(int32_t)d + index_value(c, (uint16_t)ext);
        return true;
    }
    case 7:
        switch (reg) {
        case 0: {
            uint32_t w = fetch16(c, NULL);
            ea->is_mem = true;
            ea->addr = (uint32_t)(int32_t)(int16_t)w;
            return true;
        }
        case 1: {
            ea->is_mem = true;
            ea->addr = fetch32(c);
            return true;
        }
        case 2: {
            uint32_t addr;
            uint32_t w = fetch16(c, &addr);
            ea->is_mem = true;
            ea->is_program = true;
            ea->addr = addr + (uint32_t)(int32_t)(int16_t)w;
            return true;
        }
        case 3: {
            uint32_t addr;
            uint32_t ext = fetch16(c, &addr);
            int8_t d = (int8_t)(ext & 0xFFu);
            ea->is_mem = true;
            ea->is_program = true;
            ea->addr = addr + (uint32_t)(int32_t)d +
                      index_value(c, (uint16_t)ext);
            return true;
        }
        case 4:
            ea->is_imm = true;
            if (size == SIZE_B) {
                uint32_t w = fetch16(c, NULL);
                ea->imm = w & 0xFFu;
            } else if (size == SIZE_W) {
                ea->imm = fetch16(c, NULL);
            } else {
                ea->imm = fetch32(c);
            }
            return true;
        default:
            return false;
        }
    default:
        return false;
    }
}

static bool ea_resolve(cpu68000_t *c, int mode, int reg, int size, ea_t *ea) {
    return ea_resolve_ex(c, mode, reg, size, ea, false, false);
}
static void ea_apply_postinc(cpu68000_t *c, ea_t *ea) {
    if (ea->postinc_pending) {
        cpu68000_set_a(c, ea->postinc_reg,
                       cpu68000_get_a(c, ea->postinc_reg) + ea->postinc_delta);
        ea->postinc_pending = false;
    }
}

// メモリの読み書き（アドレスエラーを起こすと faulted になる）
static bool mem_read_fc(cpu68000_t *c, uint32_t addr, int size, uint32_t *out,
                        uint32_t saved_pc, bool is_program) {
    if (size != SIZE_B && (addr & 1u)) {
        address_error(c, addr, true, is_program, saved_pc);
        return false;
    }
    if (size == SIZE_B)
        *out = r8_raw(c, addr);
    else if (size == SIZE_W)
        *out = r16_raw(c, addr);
    else
        *out = r32_raw(c, addr);
    return true;
}
static bool mem_write_fc(cpu68000_t *c, uint32_t addr, int size, uint32_t v,
                         uint32_t saved_pc, bool is_program) {
    if (size != SIZE_B && (addr & 1u)) {
        address_error(c, addr, false, is_program, saved_pc);
        return false;
    }
    if (size == SIZE_B)
        w8_raw(c, addr, (uint8_t)v);
    else if (size == SIZE_W)
        w16_raw(c, addr, (uint16_t)v);
    else
        w32_raw(c, addr, v);
    return true;
}
static bool mem_read(cpu68000_t *c, uint32_t addr, int size, uint32_t *out,
                     uint32_t saved_pc) {
    return mem_read_fc(c, addr, size, out, saved_pc, false);
}
static bool mem_write(cpu68000_t *c, uint32_t addr, int size, uint32_t v,
                      uint32_t saved_pc) {
    return mem_write_fc(c, addr, size, v, saved_pc, false);
}

static bool ea_get(cpu68000_t *c, ea_t *ea, uint32_t *val) {
    uint32_t m = size_mask(ea->size);
    if (ea->is_dn) {
        *val = c->d[ea->reg & 7] & m;
        return true;
    }
    if (ea->is_an) {
        *val = cpu68000_get_a(c, (unsigned)(ea->reg & 7)) & m;
        return true;
    }
    if (ea->is_imm) {
        *val = ea->imm & m;
        return true;
    }
    if (ea->is_mem) {
        uint32_t v;
        if (!mem_read_fc(c, ea->addr, ea->size, &v,
                         c->pc + (uint32_t)(int32_t)ea->frame_delta,
                         ea->is_program))
            return false;
        *val = v & m;
        ea_apply_postinc(c, ea);
        return true;
    }
    return false;
}
static bool ea_put(cpu68000_t *c, ea_t *ea, uint32_t val) {
    uint32_t m = size_mask(ea->size);
    if (ea->is_dn) {
        uint32_t d = c->d[ea->reg & 7];
        if (ea->size == SIZE_B)
            d = (d & ~0xFFu) | (val & 0xFFu);
        else if (ea->size == SIZE_W)
            d = (d & ~0xFFFFu) | (val & 0xFFFFu);
        else
            d = val;
        c->d[ea->reg & 7] = d;
        return true;
    }
    if (ea->is_an) {
        cpu68000_set_a(c, (unsigned)(ea->reg & 7), val);
        return true;
    }
    if (ea->is_mem) {
        uint32_t saved_pc = c->pc + (uint32_t)(int32_t)ea->frame_delta;
        if (ea->mode == 4 && ea->size == SIZE_L) {
            // 長語の -(An) への書き込みは下位語（An-2）が先なので、エラー番地は addr+2
            uint32_t fa = ea->addr + 2u;
            if (fa & 1u) {
                address_error(c, fa, false, ea->is_program, saved_pc);
                return false;
            }
        }
        if (!mem_write_fc(c, ea->addr, ea->size, val & m, saved_pc,
                          ea->is_program))
            return false;
        if (ea->predec_pending) {
            cpu68000_set_a(c, ea->predec_reg,
                           cpu68000_get_a(c, ea->predec_reg) - ea->predec_delta);
            ea->predec_pending = false;
        }
        ea_apply_postinc(c, ea);
        return true;
    }
    return false;
}

static bool set_pc_checked(cpu68000_t *c, uint32_t target) {
    if (target & 1u) {
        address_error(c, target, true, true, c->pc);
        return false;
    }
    load_prefetch_raw(c, target);
    return true;
}

static bool push32(cpu68000_t *c, uint32_t v) {
    uint32_t sp = cpu68000_get_a(c, 7u) - 4u;
    cpu68000_set_a(c, 7u, sp);
    return mem_write(c, sp, SIZE_L, v, c->pc);
}
static bool pop16(cpu68000_t *c, uint32_t *v) {
    uint32_t sp = cpu68000_get_a(c, 7u);
    if (!mem_read(c, sp, SIZE_W, v, c->pc))
        return false;
    cpu68000_set_a(c, 7u, sp + 2u);
    return true;
}
static bool pop32(cpu68000_t *c, uint32_t *v) {
    uint32_t sp = cpu68000_get_a(c, 7u);
    if (!mem_read(c, sp, SIZE_L, v, c->pc))
        return false;
    cpu68000_set_a(c, 7u, sp + 4u);
    return true;
}

// ---- 命令の実装 ----

static void ill(cpu68000_t *c) { exception_illegal(c); }

static void do_move(cpu68000_t *c, int size, int smode, int sreg,
                    int dmode, int dreg) {
    ea_t src, dst;
    // MOVE の読み出しの長語 (An)+ は、読み終わってから An を進める
    bool delay_src = (size == SIZE_L && smode == 3);
    if (!ea_resolve_ex(c, smode, sreg, size, &src, delay_src, false)) {
        ill(c);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &src, &v))
        return;
    ea_apply_postinc(c, &src);
    // MOVE の書き込みの (An)+ は、書き終わってから An を進める
    bool delay_dst = (dmode == 3);
    bool delay_predec = (dmode == 4 && size == SIZE_L);
    if (!ea_resolve_ex(c, dmode, dreg, size, &dst, delay_dst, delay_predec)) {
        ill(c);
        return;
    }
    // MOVE の書き込み先: 拡張語を取る形 (mode 5/6/7) は読んだ後の PC、それ以外は +2。
    // (xxx).l へは、レジスタ直接の読み出し元だけ MAME の積む PC が 2 進む。
    if (dmode == 7 && dreg == 1)
        dst.frame_delta = (smode == 0 || smode == 1) ? 0 : -2;
    else
        dst.frame_delta = (dmode == 5 || dmode == 6 || dmode == 7) ? 0 : 2;
    if (size == SIZE_B && dmode == 1) {
        ill(c);
        return;
    }
    if (dmode == 1) {
        // MOVEA: 語は 32 ビットに符号拡張、フラグを変えない
        uint32_t av = (size == SIZE_W) ? (uint32_t)(int32_t)(int16_t)v : v;
        cpu68000_set_a(c, (unsigned)dreg, av);
        return;
    }
    if (size == SIZE_L) {
        // MOVE.L の書き込み先の途中でアドレスエラーになったときのフラグは、
        // MAME の 68000 のマイクロコードの順番（低い語→高い語→全体）に合わせる。
        bool src_mem = (smode >= 2 && !(smode == 7 && sreg == 4));
        bool src_direct = (smode == 0 || smode == 1 ||
                           (smode == 7 && sreg == 4));
        bool dst_ext = (dmode == 5 || dmode == 6 || dmode == 7);
        if (dmode == 7) {
            if (dreg == 0 || src_direct) {
                set_logic_flags(c, v, SIZE_L); // (xxx).w とレジスタ直接の (xxx).l
            } else {
                // メモリからの (xxx).l は、最初の書き込みまで下位語のフラグ
                set_logic_flags(c, v & 0xFFFFu, SIZE_W);
            }
        } else if (dmode == 4) {
            // -(An) は下位語→上位語の順にフラグを更新してから書き込む
            set_logic_flags(c, v, SIZE_L);
        } else {
            if (src_mem)
                set_logic_flags(c, v & 0xFFFFu, SIZE_W);
            if (dst_ext) {
                uint16_t hi = (uint16_t)(v >> 16);
                bool oldz = (c->sr & SR_Z) != 0;
                c->sr &= (uint16_t)~(SR_N | SR_Z);
                if (oldz && hi == 0u)
                    c->sr |= SR_Z;
                if (hi & 0x8000u)
                    c->sr |= SR_N;
            }
        }
        if (!ea_put(c, &dst, v))
            return;
        set_logic_flags(c, v, SIZE_L);
        ea_apply_postinc(c, &dst);
        return;
    }
    if (size == SIZE_W && dst.mode == 4)
        c->frame_ir = c->pf[0]; // MAME の 68000 のマイクロコードの m_ir に合わせる
    set_logic_flags(c, v, size);
    if (!ea_put(c, &dst, v))
        return;
    ea_apply_postinc(c, &dst);
}

static void do_moveq(cpu68000_t *c, uint16_t op) {
    if (op & 0x0100u) {
        ill(c);
        return;
    }
    unsigned dn = (op >> 9) & 7u;
    uint32_t v = (uint32_t)(int32_t)(int8_t)(op & 0xFFu);
    c->d[dn] = v;
    set_logic_flags(c, v, SIZE_L);
}

// MOVE のデコード（上位 2 ビット 00、bit13-12 がサイズ、bit14=0 の 0x1000..0x3FFF）
static void exec_move_group(cpu68000_t *c, uint16_t op) {
    int size;
    switch ((op >> 12) & 3u) {
    case 1: size = SIZE_B; break;
    case 2: size = SIZE_L; break;
    case 3: size = SIZE_W; break;
    default: ill(c); return;
    }
    unsigned dreg = (op >> 9) & 7u;
    unsigned dmode = (op >> 6) & 7u;
    unsigned smode = (op >> 3) & 7u;
    unsigned sreg = op & 7u;
    do_move(c, size, (int)smode, (int)sreg, (int)dmode, (int)dreg);
}

static void exec_lea(cpu68000_t *c, uint16_t op) {
    unsigned an = (op >> 9) & 7u;
    unsigned mode = (op >> 3) & 7u, reg = op & 7u;
    ea_t ea;
    if (!ea_resolve(c, (int)mode, (int)reg, SIZE_L, &ea) || !ea.is_mem) {
        ill(c);
        return;
    }
    cpu68000_set_a(c, an, ea.addr);
}

static void exec_pea(cpu68000_t *c, uint16_t op) {
    ea_t ea;
    if (!ea_resolve(c, (int)((op >> 3) & 7u), (int)(op & 7u), SIZE_L, &ea) ||
        !ea.is_mem) {
        ill(c);
        return;
    }
    if (!push32(c, ea.addr))
        return;
}

static void exec_link(cpu68000_t *c, uint16_t op) {
    unsigned an = op & 7u;
    uint32_t disp;
    uint16_t w = fetch16(c, NULL);
    disp = (uint32_t)(int32_t)(int16_t)w;
    uint32_t old = cpu68000_get_a(c, an);
    if (!push32(c, old))
        return;
    uint32_t sp = cpu68000_get_a(c, 7u);
    cpu68000_set_a(c, an, sp);
    // A7 自身が LINK の対象なら、An = SP のあとで SP を動かす
    if (an == 7u) {
        cpu68000_set_a(c, 7u, sp + disp);
    } else {
        cpu68000_set_a(c, 7u, sp + disp);
    }
}

static void exec_unlink(cpu68000_t *c, uint16_t op) {
    unsigned an = op & 7u;
    uint32_t addr = cpu68000_get_a(c, an);
    uint32_t v;
    if (!mem_read(c, addr, SIZE_L, &v, c->pc + 2u))
        return;
    if (an == 7u) {
        // UNLINK A7 は積まれた値を A7 に入れる
        cpu68000_set_a(c, 7u, v);
        return;
    }
    cpu68000_set_a(c, 7u, addr + 4u);
    cpu68000_set_a(c, an, v);
}

static void exec_bcc_bsr(cpu68000_t *c, uint16_t op) {
    unsigned cc = (op >> 8) & 15u;
    uint32_t base = c->pc; // 演算の基準は命令語の次の番地（= start+2）
    int32_t disp;
    if ((op & 0xFFu) != 0) {
        disp = (int32_t)(int8_t)(op & 0xFFu);
    } else {
        uint32_t w = fetch16(c, NULL);
        disp = (int32_t)(int16_t)w;
        // 語の変位の基準は、変位語の番地（start+2）
    }
    uint32_t target = base + (uint32_t)disp;
    if (cc == 0) { // BRA
        set_pc_checked(c, target);
        return;
    }
    if (cc == 1) { // BSR
        uint32_t ret = c->pc;
        if (!push32(c, ret))
            return;
        if (target & 1u) {
            address_error(c, target, true, true, target);
            return;
        }
        load_prefetch_raw(c, target);
        return;
    }
    if (cond_true(c, cc)) {
        if (target & 1u) {
            address_error(c, target, true, true, base);
            return;
        }
        load_prefetch_raw(c, target);
    }
}

static void exec_dbcc(cpu68000_t *c, uint16_t op) {
    unsigned cc = (op >> 8) & 15u;
    unsigned dn = op & 7u;
    uint32_t base = c->pc; // 変位語の番地 (start+2)
    uint32_t w = fetch16(c, NULL);
    if (cond_true(c, cc))
        return;
    uint16_t v = (uint16_t)(c->d[dn] - 1u);
    if (v == 0xFFFFu) {
        c->d[dn] = (c->d[dn] & 0xFFFF0000u) | v;
        return;
    }
    uint32_t target = base + (uint32_t)(int32_t)(int16_t)w;
    // 分岐先の取り出しに失敗したら Dn は書き換えない（MAME の 68000 と同じ）
    if (!set_pc_checked(c, target))
        return;
    c->d[dn] = (c->d[dn] & 0xFFFF0000u) | v;
}

static void exec_scc(cpu68000_t *c, uint16_t op) {
    unsigned cc = (op >> 8) & 15u;
    ea_t ea;
    if (!ea_resolve(c, (int)((op >> 3) & 7u), (int)(op & 7u), SIZE_B, &ea)) {
        ill(c);
        return;
    }
    if (ea.is_an || ea.is_imm || (ea.mode == 7 && !ea.is_mem)) {
        ill(c);
        return;
    }
    if (ea.mode == 7 && ea.reg == 4) {
        ill(c);
        return;
    }
    if (ea.is_mem) {
        uint32_t dummy;
        if (!ea_get(c, &ea, &dummy))
            return;
    }
    ea_put(c, &ea, cond_true(c, cc) ? 0xFFu : 0x00u);
}

static void exec_addq_subq(cpu68000_t *c, uint16_t op, bool is_sub) {
    int size;
    switch ((op >> 6) & 3u) {
    case 0: size = SIZE_B; break;
    case 1: size = SIZE_W; break;
    case 2: size = SIZE_L; break;
    default: exec_scc(c, op); return; // 実際は上位で振り分け済み
    }
    uint32_t val = (op >> 9) & 7u;
    if (val == 0u)
        val = 8u;
    unsigned mode = (op >> 3) & 7u, reg = op & 7u;
    ea_t ea;
    if (!ea_resolve(c, (int)mode, (int)reg, size, &ea)) {
        ill(c);
        return;
    }
    if (mode == 1) {
        if (size == SIZE_B) {
            ill(c);
            return;
        }
        uint32_t a = cpu68000_get_a(c, reg);
        if (is_sub)
            a -= val;
        else
            a += val;
        cpu68000_set_a(c, reg, a);
        return;
    }
    if (ea.is_imm || (mode == 7 && reg == 4)) {
        ill(c);
        return;
    }
    uint32_t x = 0;
    if (!ea_get(c, &ea, &x))
        return;
    uint32_t r = is_sub ? alu_sub(c, x, val, 0, size, true, false)
                        : alu_add(c, x, val, 0, size, true, false);
    if (!ea_put(c, &ea, r))
        return;
}

static void exec_trap(cpu68000_t *c, uint16_t op) {
    unsigned n = op & 15u;
    exception_3word(c, 32u + n, c->pc);
}

static void exec_jsr_jmp(cpu68000_t *c, uint16_t op, bool jsr) {
    ea_t ea;
    if (!ea_resolve(c, (int)((op >> 3) & 7u), (int)(op & 7u), SIZE_L, &ea) ||
        !ea.is_mem) {
        ill(c);
        return;
    }
    uint32_t target = ea.addr;
    if (target & 1u) {
        // 飛び先が奇数のときのアドレスエラーは、戻り番地を積む前
        uint32_t spc = jsr ? c->pc : (c->insn_pc + 2u);
        address_error(c, target, true, true, spc);
        return;
    }
    if (jsr) {
        uint32_t ret = c->pc;
        if (!push32(c, ret))
            return;
    }
    load_prefetch_raw(c, target);
}

static void exec_link_unlink_other(cpu68000_t *c, uint16_t op) {
    if (op >= 0x4E40u && op <= 0x4E4Fu) {
        exec_trap(c, op);
        return;
    }
    if (op >= 0x4E50u && op <= 0x4E57u) {
        exec_link(c, op);
        return;
    }
    if (op >= 0x4E58u && op <= 0x4E5Fu) {
        exec_unlink(c, op);
        return;
    }
    if (op >= 0x4E60u && op <= 0x4E67u) {
        if (!check_priv(c))
            return;
        unsigned an = op & 7u;
        c->usp = cpu68000_get_a(c, an);
        return;
    }
    if (op >= 0x4E68u && op <= 0x4E6Fu) {
        if (!check_priv(c))
            return;
        unsigned an = op & 7u;
        cpu68000_set_a(c, an, c->usp);
        return;
    }
    switch (op) {
    case 0x4E70u: // RESET
        if (!check_priv(c))
            return;
        return;
    case 0x4E71u: // NOP
        return;
    case 0x4E72u: { // STOP #imm
        if (!check_priv(c))
            return;
        // 命令語の次の語（先取りにあった即値）で SR を入れ替え、命令の先頭に戻して止まる。
        uint16_t imm = c->pf[0];
        c->pc = c->insn_pc;
        c->pf[0] = c->ir;
        c->pf[1] = imm;
        c->sr = (uint16_t)(imm & CPU68000_SR_MASK);
        c->stopped = true;
        return;
    }
    case 0x4E73u: { // RTE
        if (!check_priv(c))
            return;
        uint32_t srw, pcl;
        if (!pop16(c, &srw))
            return;
        if (!pop32(c, &pcl))
            return;
        c->sr = (uint16_t)(srw & CPU68000_SR_MASK);
        set_pc_checked(c, pcl);
        return;
    }
    case 0x4E75u: { // RTS
        uint32_t pcl;
        if (!pop32(c, &pcl))
            return;
        set_pc_checked(c, pcl);
        return;
    }
    case 0x4E76u: // TRAPV
        if (c->sr & SR_V)
            exception_3word(c, 7u, c->pc);
        return;
    case 0x4E77u: { // RTR
        uint32_t ccrw, pcl;
        if (!pop16(c, &ccrw))
            return;
        if (!pop32(c, &pcl))
            return;
        c->sr = (uint16_t)((c->sr & ~0x1Fu) | (ccrw & 0x1Fu));
        set_pc_checked(c, pcl);
        return;
    }
    default:
        ill(c);
        return;
    }
}

static void exec_exg(cpu68000_t *c, uint16_t op) {
    unsigned rx = (op >> 9) & 7u, ry = op & 7u;
    unsigned opmode = (op >> 6) & 7u;
    unsigned mode = (op >> 3) & 7u;
    if (opmode == 5 && mode == 0) { // Dx,Dy
        uint32_t t = c->d[rx]; c->d[rx] = c->d[ry]; c->d[ry] = t;
    } else if (opmode == 5 && mode == 1) { // Ax,Ay
        uint32_t ax = cpu68000_get_a(c, rx), ay = cpu68000_get_a(c, ry);
        cpu68000_set_a(c, rx, ay);
        cpu68000_set_a(c, ry, ax);
    } else if (opmode == 6 && mode == 1) { // Dx,Ay
        uint32_t t = c->d[rx]; c->d[rx] = cpu68000_get_a(c, ry);
        cpu68000_set_a(c, ry, t);
    } else {
        ill(c);
    }
}

static void exec_swap(cpu68000_t *c, uint16_t op) {
    unsigned dn = op & 7u;
    uint32_t v = (c->d[dn] << 16) | (c->d[dn] >> 16);
    c->d[dn] = v;
    set_logic_flags(c, v, SIZE_L);
}

static void exec_ext(cpu68000_t *c, uint16_t op) {
    bool is_long = (((op >> 6) & 1u) == 1u);
    unsigned dn = op & 7u;
    uint32_t v = c->d[dn];
    if (is_long) {
        uint32_t r = (uint32_t)(int32_t)(int16_t)((uint16_t)c->d[dn]);
        c->d[dn] = r;
        set_logic_flags(c, r, SIZE_L);
    } else {
        uint32_t w = (uint32_t)(int32_t)(int8_t)(uint8_t)v;
        c->d[dn] = (c->d[dn] & 0xFFFF0000u) | (w & 0xFFFFu);
        set_logic_flags(c, w, SIZE_W);
    }
}

static bool is_data_alterable_mode(int mode, int reg);
static void set_bcd_flags(cpu68000_t *c, uint16_t r, uint16_t r1, bool is_sub);
static uint32_t bcd_add_byte(uint8_t dst, uint8_t src, uint32_t x, uint16_t *r1_out);
static uint32_t bcd_sub_byte(uint8_t dst, uint8_t src, uint32_t x, uint16_t *r1_out);

static void exec_move_sr_ccr(cpu68000_t *c, uint16_t op, int which) {
    // which: 0 = MOVE <ea>,CCR, 1 = MOVE <ea>,SR, 2 = MOVE SR,<ea>
    if (which == 1) {
        if (!check_priv(c))
            return;
        ea_t ea;
        if (!ea_resolve(c, (int)((op >> 3) & 7u), (int)(op & 7u), SIZE_W, &ea) ||
            ea.is_an) {
            ill(c);
            return;
        }
        uint32_t v;
        if (!ea_get(c, &ea, &v))
            return;
        c->sr = (uint16_t)(v & CPU68000_SR_MASK);
        return;
    }
    if (which == 0) {
        ea_t ea;
        if (!ea_resolve(c, (int)((op >> 3) & 7u), (int)(op & 7u), SIZE_W, &ea) ||
            ea.is_an) {
            ill(c);
            return;
        }
        uint32_t v;
        if (!ea_get(c, &ea, &v))
            return;
        c->sr = (uint16_t)((c->sr & ~0x1Fu) | (v & 0x1Fu));
        return;
    }
    // MOVE SR,<ea>
    ea_t dst;
    if (!ea_resolve(c, (int)((op >> 3) & 7u), (int)(op & 7u), SIZE_W, &dst) ||
        !is_data_alterable_mode(dst.mode, dst.reg)) {
        ill(c);
        return;
    }
    if (dst.is_mem) {
        uint32_t dummy;
        if (!ea_get(c, &dst, &dummy))
            return;
    }
    ea_put(c, &dst, c->sr & 0xFFFFu);
}

// MOVE USP 用（0x4E60/0x4E68）は exec_link_unlink_other に含む

static bool is_data_alterable_mode(int mode, int reg) {
    if (mode == 0)
        return true;
    if (mode >= 2 && mode <= 6)
        return true;
    if (mode == 7 && (reg == 0 || reg == 1))
        return true;
    return false;
}

// 動的・静的なビット命令。op は 0=BTST, 1=BCHG, 2=BCLR, 3=BSET
static void exec_bitop(cpu68000_t *c, int op, uint32_t bitnum, int mode,
                       int reg, bool immediate_bitnum) {
    // immediate_bitnum は未使用（呼び出し側で語を読む順番を守る）
    (void)immediate_bitnum;
    if (mode == 0) {
        unsigned dn = (unsigned)(reg & 7);
        unsigned bit = (unsigned)(bitnum & 31u);
        uint32_t v = c->d[dn];
        bool was = ((v >> bit) & 1u) != 0;
        flag_set(c, SR_Z, !was);
        if (op == 1)
            v ^= (1u << bit);
        else if (op == 2)
            v &= ~(1u << bit);
        else if (op == 3)
            v |= (1u << bit);
        if (op != 0)
            c->d[dn] = v;
        return;
    }
    if (!(mode >= 2)) {
        ill(c);
        return;
    }
    if (op != 0 && !is_data_alterable_mode(mode, reg)) {
        ill(c);
        return;
    }
    ea_t ea;
    if (!ea_resolve(c, mode, reg, SIZE_B, &ea)) {
        ill(c);
        return;
    }
    if (!ea.is_mem && !(op == 0 && ea.is_imm)) {
        ill(c);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &ea, &v))
        return;
    unsigned bit = (unsigned)(bitnum & 7u);
    bool was = ((v >> bit) & 1u) != 0;
    flag_set(c, SR_Z, !was);
    if (op == 0)
        return;
    if (op == 1)
        v ^= (1u << bit);
    else if (op == 2)
        v &= ~(1u << bit);
    else
        v |= (1u << bit);
    ea_put(c, &ea, v);
}

static void exec_mem_bits_static_or_dynamic(cpu68000_t *c, uint16_t op,
                                            bool dynamic) {
    int bop = (int)((op >> 6) & 3u);
    uint32_t bitnum;
    if (dynamic) {
        unsigned dn = (op >> 9) & 7u;
        bitnum = c->d[dn];
    } else {
        bitnum = fetch16(c, NULL);
    }
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    exec_bitop(c, bop, bitnum, mode, reg, !dynamic);
}

void exec_movep(cpu68000_t *c, uint16_t op);

static void exec_immediate_group(cpu68000_t *c, uint16_t op) {
    // CCR / SR の特別な形
    if (op == 0x003Cu) { // ORI #imm,CCR
        uint16_t imm = fetch16(c, NULL);
        c->sr = (uint16_t)((c->sr & ~0x1Fu) | ((c->sr | imm) & 0x1Fu));
        return;
    }
    if (op == 0x007Cu) { // ORI #imm,SR
        if (!check_priv(c)) return;
        uint16_t imm = fetch16(c, NULL);
        c->sr = (uint16_t)((c->sr | imm) & CPU68000_SR_MASK);
        return;
    }
    if (op == 0x023Cu) { // ANDI #imm,CCR
        uint16_t imm = fetch16(c, NULL);
        c->sr = (uint16_t)((c->sr & ~0x1Fu) | ((c->sr & imm) & 0x1Fu));
        return;
    }
    if (op == 0x027Cu) { // ANDI #imm,SR
        if (!check_priv(c)) return;
        uint16_t imm = fetch16(c, NULL);
        c->sr = (uint16_t)((c->sr & imm) & CPU68000_SR_MASK);
        return;
    }
    if (op == 0x0A3Cu) { // EORI #imm,CCR
        uint16_t imm = fetch16(c, NULL);
        c->sr = (uint16_t)((c->sr & ~0x1Fu) | ((c->sr ^ imm) & 0x1Fu));
        return;
    }
    if (op == 0x0A7Cu) { // EORI #imm,SR
        if (!check_priv(c)) return;
        uint16_t imm = fetch16(c, NULL);
        c->sr = (uint16_t)((c->sr ^ imm) & CPU68000_SR_MASK);
        return;
    }
    // 静的なビット命令 (0x0800..0x08FF)
    if ((op & 0x0F00u) == 0x0800u && (op & 0x0100u) == 0) {
        exec_mem_bits_static_or_dynamic(c, op, false);
        return;
    }
    // 動的なビット命令 / MOVEP（bit8=1）
    if (op & 0x0100u) {
        int mode = (int)((op >> 3) & 7u);
        if (mode == 1) {
            exec_movep(c, op);
            return;
        }
        exec_mem_bits_static_or_dynamic(c, op, true);
        return;
    }
    unsigned sub = (op >> 9) & 7u;
    unsigned size_code = (op >> 6) & 7u;
    int size;
    if (size_code == 0u) size = SIZE_B;
    else if (size_code == 1u) size = SIZE_W;
    else if (size_code == 2u) size = SIZE_L;
    else { ill(c); return; }
    if (sub != 0u && sub != 1u && sub != 2u && sub != 3u &&
        sub != 5u && sub != 6u) {
        ill(c);
        return;
    }
    // 即値の語が先、実効アドレスの拡張語が後
    uint32_t imm;
    if (size == SIZE_B)
        imm = fetch16(c, NULL) & 0xFFu;
    else if (size == SIZE_W)
        imm = fetch16(c, NULL);
    else
        imm = fetch32(c);
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (!is_data_alterable_mode(mode, reg)) {
        // CMPI は PC 相対など読み出しも許す
        if (sub == 6u && mode >= 2) {
            // 続行（あとで is_mem を許す）
        } else {
            ill(c);
            return;
        }
    }
    ea_t ea;
    if (!ea_resolve(c, mode, reg, size, &ea) ||
        (sub != 6u && !is_data_alterable_mode(mode, reg)) ||
        (sub == 6u && (!ea.is_mem && !ea.is_dn))) {
        ill(c);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &ea, &v))
        return;
    switch (sub) {
    case 0u: // ORI
        v |= imm;
        if (!ea_put(c, &ea, v)) return;
        set_logic_flags(c, v, size);
        break;
    case 1u: // ANDI
        v &= imm;
        if (!ea_put(c, &ea, v)) return;
        set_logic_flags(c, v, size);
        break;
    case 2u: // SUBI
        v = alu_sub(c, v, imm, 0, size, true, false);
        ea_put(c, &ea, v);
        break;
    case 3u: // ADDI
        v = alu_add(c, v, imm, 0, size, true, false);
        ea_put(c, &ea, v);
        break;
    case 5u: // EORI
        v ^= imm;
        if (!ea_put(c, &ea, v)) return;
        set_logic_flags(c, v, size);
        break;
    default: // CMPI: EA - imm、X は変えない
        (void)alu_sub(c, v, imm, 0, size, false, false);
        break;
    }
}

// ---- 単一オペランドの演算 ----
static void exec_single_rmw(cpu68000_t *c, uint16_t op, int kind, int size) {
    // kind: 0=NEGX, 1=CLR, 2=NEG, 3=NOT, 5=TST
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (!is_data_alterable_mode(mode, reg) && !(kind == 5 && (mode >= 0))) {
        ill(c);
        return;
    }
    if (kind == 5 && mode == 1) {
        // TST <ea> は An を許さない（68000）
        ill(c);
        return;
    }
    ea_t ea;
    if (!ea_resolve(c, mode, reg, size, &ea)) {
        ill(c);
        return;
    }
    if (kind == 5) {
        uint32_t v;
        if (!ea_get(c, &ea, &v))
            return;
        set_logic_flags(c, v, size);
        return;
    }
    if (mode == 1 || ea.is_imm || (mode == 7 && reg >= 2)) {
        ill(c);
        return;
    }
    if (kind == 1) { // CLR
        if (ea.is_mem) {
            uint32_t dummy;
            if (!ea_get(c, &ea, &dummy))
                return;
        }
        if (!ea_put(c, &ea, 0))
            return;
        set_logic_flags(c, 0, size);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &ea, &v))
        return;
    uint32_t r;
    if (kind == 0) { // NEGX: 0 - v - X
        uint32_t x = (c->sr & SR_X) ? 1u : 0u;
        r = alu_sub(c, 0, v, x, size, true, true);
        // alu_sub の z_keep は元の Z を残す（NEGX は結果 0 で Z 保持）
    } else if (kind == 2) { // NEG: 0 - v
        r = alu_sub(c, 0, v, 0, size, true, false);
    } else { // NOT
        r = (~v) & size_mask(size);
        set_logic_flags(c, r, size);
        ea_put(c, &ea, r);
        return;
    }
    ea_put(c, &ea, r);
}

static void exec_nbcd(cpu68000_t *c, uint16_t op) {
    ea_t ea;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (!is_data_alterable_mode(mode, reg)) {
        ill(c);
        return;
    }
    if (!ea_resolve(c, mode, reg, SIZE_B, &ea)) {
        ill(c);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &ea, &v))
        return;
    uint32_t xin = (c->sr & SR_X) ? 1u : 0u;
    uint16_t r1;
    uint16_t r = (uint16_t)bcd_sub_byte(0u, (uint8_t)v, xin, &r1);
    set_bcd_flags(c, r, r1, true);
    ea_put(c, &ea, r & 0xFFu);
}

static void exec_tas(cpu68000_t *c, uint16_t op) {
    ea_t ea;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (!is_data_alterable_mode(mode, reg) && mode != 0) {
        ill(c);
        return;
    }
    if (!ea_resolve(c, mode, reg, SIZE_B, &ea)) {
        ill(c);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &ea, &v))
        return;
    set_logic_flags(c, v, SIZE_B);
    ea_put(c, &ea, v | 0x80u);
}

static void exec_chk(cpu68000_t *c, uint16_t op) {
    unsigned dn = (op >> 9) & 7u;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    ea_t ea;
    if (!ea_resolve(c, mode, reg, SIZE_W, &ea) || ea.is_an) {
        ill(c);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &ea, &v))
        return;
    uint16_t dlow = (uint16_t)(c->d[dn] & 0xFFFFu);
    int16_t bound = (int16_t)(v & 0xFFFFu);
    int16_t val = (int16_t)dlow;
    // CHK は結果に関係なく、Dn の下位語で N/Z を設定し V/C を消す（X は残す）
    set_nz(c, dlow, SIZE_W);
    flag_set(c, SR_V, false);
    flag_set(c, SR_C, false);
    if (val < 0 || val > bound)
        exception_3word(c, 6u, c->pc);
}

static void set_bcd_flags(cpu68000_t *c, uint16_t r, uint16_t r1,
                          bool is_sub) {
    bool oldz = (c->sr & SR_Z) != 0;
    c->sr &= (uint16_t)~(SR_X | SR_N | SR_Z | SR_V | SR_C);
    if ((r & 0xFFu) == 0u) {
        if (oldz)
            c->sr |= SR_Z;
    } else {
        c->sr &= (uint16_t)~SR_Z;
    }
    if (r & 0x80u)
        c->sr |= SR_N;
    if (r & 0x300u)
        c->sr |= SR_X | SR_C;
    bool v;
    if (!is_sub)
        v = ((r & 0x80u) != 0u) && ((r1 & 0x80u) == 0u);
    else
        v = ((r & 0x80u) == 0u) && ((r1 & 0x80u) != 0u);
    if (v)
        c->sr |= SR_V;
}
static uint32_t bcd_add_byte(uint8_t dst, uint8_t src, uint32_t x,
                             uint16_t *r1_out) {
    uint32_t hr = (uint32_t)(dst & 0x0Fu) + (uint32_t)(src & 0x0Fu) + x;
    bool lcor = hr > 9u;
    uint16_t r1 = (uint16_t)((uint16_t)dst + (uint16_t)src + (uint16_t)x);
    uint16_t r = (uint16_t)(r1 + (lcor ? 6u : 0u));
    if (r > 0x9Fu)
        r = (uint16_t)(r + 0x60u);
    *r1_out = r1;
    return r;
}
static uint32_t bcd_sub_byte(uint8_t dst, uint8_t src, uint32_t x,
                             uint16_t *r1_out) {
    uint32_t hr = (uint32_t)(dst & 0x0Fu) - (uint32_t)(src & 0x0Fu) - x;
    bool lcor = (hr & 0x10u) != 0u;
    uint16_t r1 = (uint16_t)((uint16_t)dst - (uint16_t)src - (uint16_t)x);
    uint16_t r = (uint16_t)(r1 - (lcor ? 6u : 0u));
    if (r1 & 0x100u)
        r = (uint16_t)(r - 0x60u);
    *r1_out = r1;
    return r;
}
static void exec_abcd_sbcd(cpu68000_t *c, uint16_t op, bool is_sub) {
    bool mem_form = (((op >> 3) & 7u) == 1u);
    unsigned ax = (op >> 9) & 7u;
    unsigned ay = op & 7u;
    uint8_t src, dst;
    if (mem_form) {
        uint32_t ystep = (ay == 7u) ? 2u : 1u;
        uint32_t xstep = (ax == 7u) ? 2u : 1u;
        uint32_t sa = cpu68000_get_a(c, ay) - ystep;
        cpu68000_set_a(c, ay, sa);
        uint32_t da = cpu68000_get_a(c, ax) - xstep;
        cpu68000_set_a(c, ax, da);
        uint32_t xv, yv;
        if (!mem_read(c, sa, SIZE_B, &xv, c->pc)) return;
        if (!mem_read(c, da, SIZE_B, &yv, c->pc)) return;
        src = (uint8_t)xv;
        dst = (uint8_t)yv;
        uint32_t xin = (c->sr & SR_X) ? 1u : 0u;
        uint16_t r1;
        uint16_t r = (uint16_t)(is_sub ? bcd_sub_byte(dst, src, xin, &r1)
                                      : bcd_add_byte(dst, src, xin, &r1));
        set_bcd_flags(c, r, r1, is_sub);
        if (!mem_write(c, da, SIZE_B, r, c->pc)) return;
    } else {
        src = (uint8_t)c->d[ay];
        dst = (uint8_t)c->d[ax];
        uint32_t xin = (c->sr & SR_X) ? 1u : 0u;
        uint16_t r1;
        uint16_t r = (uint16_t)(is_sub ? bcd_sub_byte(dst, src, xin, &r1)
                                      : bcd_add_byte(dst, src, xin, &r1));
        set_bcd_flags(c, r, r1, is_sub);
        c->d[ax] = (c->d[ax] & 0xFFFFFF00u) | (r & 0xFFu);
    }
}

static void exec_addx_subx(cpu68000_t *c, uint16_t op, bool is_sub, int size) {
    bool mem_form = (((op >> 3) & 7u) == 1u);
    unsigned dx = (op >> 9) & 7u;
    unsigned dy = op & 7u;
    uint32_t xin = (c->sr & SR_X) ? 1u : 0u;
    uint32_t a, b;
    if (mem_form) {
        uint32_t src, dst, da, sa;
        if (size == SIZE_L) {
            // 68000 の長語の -(An) は先に An-2（下位語）を読み、読めたら An-4 にする
            uint32_t spc = c->pc + 2u;
            sa = cpu68000_get_a(c, dy) - 2u;
            uint32_t lo_s;
            if (!mem_read(c, sa, SIZE_W, &lo_s, spc)) return;
            uint32_t hi_addr_s = sa - 2u;
            cpu68000_set_a(c, dy, hi_addr_s);
            uint32_t hi_s;
            if (!mem_read(c, hi_addr_s, SIZE_W, &hi_s, spc)) return;
            src = (hi_s << 16) | lo_s;
            da = cpu68000_get_a(c, dx) - 2u;
            uint32_t lo_d;
            if (!mem_read(c, da, SIZE_W, &lo_d, spc)) return;
            uint32_t hi_addr_d = da - 2u;
            cpu68000_set_a(c, dx, hi_addr_d);
            uint32_t hi_d;
            if (!mem_read(c, hi_addr_d, SIZE_W, &hi_d, spc)) return;
            dst = (hi_d << 16) | lo_d;
            da = hi_addr_d;
        } else {
            uint32_t spc = c->pc + 2u;
            uint32_t step = (uint32_t)size;
            if (size == SIZE_B && dy == 7) step = 2u;
            sa = cpu68000_get_a(c, dy) - step;
            cpu68000_set_a(c, dy, sa);
            if (!mem_read(c, sa, size, &src, spc)) return;
            uint32_t dstep = (uint32_t)size;
            if (size == SIZE_B && dx == 7) dstep = 2u;
            da = cpu68000_get_a(c, dx) - dstep;
            cpu68000_set_a(c, dx, da);
            if (!mem_read(c, da, size, &dst, spc)) return;
        }
        a = dst; b = src;
        uint32_t r = is_sub ? alu_sub(c, a, b, xin, size, true, true)
                            : alu_add(c, a, b, xin, size, true, true);
        {
            uint32_t spc = c->pc + 2u;
            if (!mem_write(c, da, size, r, spc)) return;
        }
    } else {
        a = c->d[dx] & size_mask(size);
        b = c->d[dy] & size_mask(size);
        uint32_t r = is_sub ? alu_sub(c, a, b, xin, size, true, true)
                            : alu_add(c, a, b, xin, size, true, true);
        uint32_t m = size_mask(size);
        if (size == SIZE_B)
            c->d[dx] = (c->d[dx] & ~0xFFu) | (r & 0xFFu);
        else if (size == SIZE_W)
            c->d[dx] = (c->d[dx] & ~0xFFFFu) | (r & 0xFFFFu);
        else
            c->d[dx] = r;
        (void)m;
    }
}

// kind: 0=ADD,1=SUB,2=AND,3=OR,4=EOR,5=CMP
static void exec_ea_to_dn(cpu68000_t *c, uint16_t op, int kind, int size) {
    unsigned dn = (op >> 9) & 7u;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (mode == 1 && size == SIZE_B) {
        ill(c);
        return;
    }
    ea_t ea;
    if (!ea_resolve(c, mode, reg, size, &ea)) {
        ill(c);
        return;
    }
    uint32_t s, d;
    if (!ea_get(c, &ea, &s))
        return;
    d = c->d[dn] & size_mask(size);
    uint32_t r;
    switch (kind) {
    case 0:
        r = alu_add(c, d, s, 0, size, true, false);
        break;
    case 1:
        r = alu_sub(c, d, s, 0, size, true, false);
        break;
    case 2:
        r = d & s;
        set_logic_flags(c, r, size);
        break;
    case 3:
        r = d | s;
        set_logic_flags(c, r, size);
        break;
    case 4:
        r = d ^ s;
        set_logic_flags(c, r, size);
        break;
    default:
        (void)alu_sub(c, d, s, 0, size, false, false);
        return;
    }
    if (size == SIZE_B)
        c->d[dn] = (c->d[dn] & ~0xFFu) | (r & 0xFFu);
    else if (size == SIZE_W)
        c->d[dn] = (c->d[dn] & ~0xFFFFu) | (r & 0xFFFFu);
    else
        c->d[dn] = r;
}

static void exec_dn_to_ea(cpu68000_t *c, uint16_t op, int kind, int size) {
    unsigned dn = (op >> 9) & 7u;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (!is_data_alterable_mode(mode, reg)) {
        ill(c);
        return;
    }
    ea_t ea;
    if (!ea_resolve(c, mode, reg, size, &ea)) {
        ill(c);
        return;
    }
    uint32_t d = c->d[dn] & size_mask(size), e;
    if (!ea_get(c, &ea, &e))
        return;
    uint32_t r;
    switch (kind) {
    case 0:
        r = alu_add(c, e, d, 0, size, true, false);
        break;
    case 1:
        r = alu_sub(c, e, d, 0, size, true, false);
        break;
    case 2:
        r = e & d;
        set_logic_flags(c, r, size);
        break;
    case 3:
        r = e | d;
        set_logic_flags(c, r, size);
        break;
    case 4:
        r = e ^ d;
        set_logic_flags(c, r, size);
        break;
    default:
        (void)alu_sub(c, e, d, 0, size, false, false);
        return;
    }
    ea_put(c, &ea, r);
}

static void exec_ea_to_an(cpu68000_t *c, uint16_t op, int kind, int size) {
    // kind 0=ADD,1=SUB,2=CMP,3=MOVEA
    unsigned an = (op >> 9) & 7u;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (mode == 1 && size == SIZE_B) {
        ill(c);
        return;
    }
    ea_t ea;
    if (!ea_resolve(c, mode, reg, size, &ea)) {
        ill(c);
        return;
    }
    uint32_t v;
    if (!ea_get(c, &ea, &v))
        return;
    uint32_t sv = (size == SIZE_W) ? (uint32_t)(int32_t)(int16_t)(uint16_t)v : v;
    uint32_t a = cpu68000_get_a(c, an);
    if (kind == 0)
        cpu68000_set_a(c, an, a + sv);
    else if (kind == 1)
        cpu68000_set_a(c, an, a - sv);
    else if (kind == 2) {
        (void)alu_sub(c, a, sv, 0, SIZE_L, false, false);
    } else {
        cpu68000_set_a(c, an, sv);
    }
}

static void exec_mul_div(cpu68000_t *c, uint16_t op, bool is_div) {
    unsigned dn = (op >> 9) & 7u;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    int opmode = (int)((op >> 6) & 7u);
    if (mode == 1) {
        ill(c);
        return;
    }
    ea_t ea;
    if (!ea_resolve(c, mode, reg, SIZE_W, &ea)) {
        ill(c);
        return;
    }
    uint32_t sv;
    if (!ea_get(c, &ea, &sv))
        return;
    uint16_t s16 = (uint16_t)sv;
    if (!is_div && (opmode == 3 || opmode == 7)) { // MULU / MULS
        bool sign = opmode == 7;
        uint32_t a = c->d[dn] & 0xFFFFu;
        uint32_t r;
        if (sign)
            r = (uint32_t)((int32_t)(int16_t)a * (int32_t)(int16_t)s16);
        else
            r = (uint32_t)(a * (uint32_t)s16);
        c->d[dn] = r;
        set_logic_flags(c, r, SIZE_L);
        return;
    }
    // DIVU / DIVS
    if (!is_div) {
        ill(c);
        return;
    }
    bool sign = opmode == 7;
    uint32_t dividend = c->d[dn];
    if ((!sign && s16 == 0u) || (sign && (int16_t)s16 == 0)) {
        exception_3word(c, 5u, c->pc);
        return;
    }
    if (!sign) {
        uint32_t q = dividend / (uint32_t)s16;
        uint32_t r = dividend % (uint32_t)s16;
        if (q > 0xFFFFu) {
            flag_set(c, SR_V, true);
            flag_set(c, SR_C, false);
            flag_set(c, SR_N, true);
            flag_set(c, SR_Z, false);
            return;
        }
        c->d[dn] = (r << 16) | (q & 0xFFFFu);
        flag_set(c, SR_V, false);
        flag_set(c, SR_C, false);
        set_nz(c, q & 0xFFFFu, SIZE_W);
        return;
    }
    int32_t dd = (int32_t)dividend;
    int32_t ds = (int32_t)(int16_t)s16;
    int64_t q = (int64_t)dd / (int64_t)ds;
    int64_t r = (int64_t)dd % (int64_t)ds;
    if (q < -32768 || q > 32767) {
        flag_set(c, SR_V, true);
        flag_set(c, SR_C, false);
        flag_set(c, SR_N, true);
        flag_set(c, SR_Z, false);
        return;
    }
    c->d[dn] = ((uint32_t)(r & 0xFFFF) << 16) | ((uint32_t)q & 0xFFFFu);
    flag_set(c, SR_V, false);
    flag_set(c, SR_C, false);
    set_nz(c, (uint32_t)q & 0xFFFFu, SIZE_W);
}

// ---- シフトと回転 ----
static uint32_t do_shift(cpu68000_t *c, int type, bool left, int size,
                         uint32_t count, uint32_t val) {
    unsigned bits = size_bits(size);
    uint32_t m = size_mask(size);
    uint32_t sign = 1u << (bits - 1u);
    uint32_t r = val & m;
    bool x = (c->sr & SR_X) != 0;
    bool carry = false;
    bool overflow = false;
    if (count == 0u) {
        // 回数 0: N/Z は結果から、V は 0。X はそのまま。
        // ROX だけは C に X を写す（68000 の決まり）
        set_nz(c, r, size);
        flag_set(c, SR_C, type == 2 ? x : false);
        flag_set(c, SR_V, false);
        return r;
    }
    if (type == 0) { // AS
        if (left) {
            for (uint32_t i = 0; i < count; i++) {
                bool msb0 = (r & sign) != 0;
                bool out = msb0;
                r = (r << 1) & m;
                bool msb1 = (r & sign) != 0;
                if (msb0 != msb1)
                    overflow = true;
                carry = out;
            }
        } else {
            for (uint32_t i = 0; i < count; i++) {
                bool out = (r & 1u) != 0;
                r = (r >> 1) | ((r & sign) ? sign : 0u);
                carry = out;
            }
        }
        x = carry;
    } else if (type == 1) { // LS
        if (left) {
            for (uint32_t i = 0; i < count; i++) {
                carry = (r & sign) != 0;
                r = (r << 1) & m;
            }
        } else {
            for (uint32_t i = 0; i < count; i++) {
                carry = (r & 1u) != 0;
                r >>= 1;
            }
        }
        x = carry;
    } else if (type == 2) { // ROX
        for (uint32_t i = 0; i < count; i++) {
            if (left) {
                bool out = (r & sign) != 0;
                r = ((r << 1) & m) | (x ? 1u : 0u);
                x = out;
            } else {
                bool out = (r & 1u) != 0;
                r = (r >> 1) | (x ? sign : 0u);
                x = out;
            }
        }
        carry = x;
    } else { // RO (X は変えない)
        for (uint32_t i = 0; i < count; i++) {
            if (left) {
                bool out = (r & sign) != 0;
                r = ((r << 1) & m) | (out ? 1u : 0u);
                carry = out;
            } else {
                bool out = (r & 1u) != 0;
                r = (r >> 1) | (out ? sign : 0u);
                carry = out;
            }
        }
    }
    set_nz(c, r, size);
    flag_set(c, SR_V, overflow);
    flag_set(c, SR_C, carry);
    if (type == 0 || type == 1 || type == 2)
        flag_set(c, SR_X, x);
    return r;
}

static void exec_shift_rotate(cpu68000_t *c, uint16_t op) {
    if ((op & 0x00C0u) == 0x00C0u) {
        // メモリの語シフト（bit11-9 は 0..3、bit8 は左）
        if ((op & 0x0800u) != 0) {
            ill(c);
            return;
        }
        int type = (int)((op >> 9) & 3u);
        bool left = ((op >> 8) & 1u) != 0;
        int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
        if (!is_data_alterable_mode(mode, reg)) {
            ill(c);
            return;
        }
        ea_t ea;
        if (!ea_resolve(c, mode, reg, SIZE_W, &ea)) {
            ill(c);
            return;
        }
        uint32_t v;
        if (!ea_get(c, &ea, &v))
            return;
        uint32_t r = do_shift(c, type, left, SIZE_W, 1, v);
        ea_put(c, &ea, r);
        return;
    }
    int size;
    switch ((op >> 6) & 3u) {
    case 0: size = SIZE_B; break;
    case 1: size = SIZE_W; break;
    case 2: size = SIZE_L; break;
    default: ill(c); return;
    }
    int type = (int)((op >> 3) & 3u);
    bool left = ((op >> 8) & 1u) != 0;
    unsigned count;
    if (op & 0x0020u) {
        unsigned src = (op >> 9) & 7u;
        count = c->d[src] & 63u;
    } else {
        count = (op >> 9) & 7u;
        if (count == 0u)
            count = 8u;
    }
    unsigned dn = op & 7u;
    uint32_t v = c->d[dn] & size_mask(size);
    uint32_t r = do_shift(c, type, left, size, count, v);
    if (size == SIZE_B)
        c->d[dn] = (c->d[dn] & ~0xFFu) | (r & 0xFFu);
    else if (size == SIZE_W)
        c->d[dn] = (c->d[dn] & ~0xFFFFu) | (r & 0xFFFFu);
    else
        c->d[dn] = r;
}

// ---- MOVEM ----
static void exec_movem(cpu68000_t *c, uint16_t op) {
    bool to_reg = (op & 0x0400u) != 0;
    int size = (op & 0x0040u) ? SIZE_L : SIZE_W;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    uint16_t mask = fetch16(c, NULL);
    if (!to_reg) {
        // レジスタ -> メモリ
        if (mode == 4) {
            uint32_t old_an = cpu68000_get_a(c, (unsigned)reg);
            uint32_t old_a7 = cpu68000_get_a(c, 7u);
            uint32_t cur = old_an;
            // 低いビットから A7..D0 の順（アドレスの高い方から書く）
            for (unsigned b = 0; b < 16; b++) {
                if (!(mask & (1u << b)))
                    continue;
                unsigned r = 15u - b;
                uint32_t v;
                if (r == 8u + (unsigned)reg)
                    v = old_an;
                else if (r == 15u)
                    v = old_a7;
                else
                    v = (r < 8) ? c->d[r] : cpu68000_get_a(c, r - 8u);
                if (size == SIZE_W)
                    v &= 0xFFFFu;
                uint32_t addr = cur - (uint32_t)size;
                if (size == SIZE_L && (addr & 1u)) {
                    // MOVEM の長語の -(An) は下位語を先に書くため、エラーの番地は addr+2
                    address_error(c, addr + 2u, false, false, c->pc + 2u);
                    return;
                }
                if (!mem_write(c, addr, size, v, c->pc + 2u))
                    return;
                cur = addr;
                cpu68000_set_a(c, (unsigned)reg, cur);
            }
            return;
        }
        ea_t ea;
        if (!ea_resolve(c, mode, reg, size, &ea) || !ea.is_mem) {
            ill(c);
            return;
        }
        uint32_t addr = ea.addr;
        for (unsigned r = 0; r < 16; r++) {
            if (!(mask & (1u << r)))
                continue;
            uint32_t v = (r < 8) ? c->d[r] : cpu68000_get_a(c, r - 8u);
            if (size == SIZE_W)
                v &= 0xFFFFu;
            if (!mem_write(c, addr, size, v, c->pc + 2u))
                return;
            addr += (uint32_t)size;
        }
        return;
    }
    // メモリ -> レジスタ
    if (mode == 1 || mode == 7) {
        if (mode == 1) {
            ill(c);
            return;
        }
        if (!(reg == 0 || reg == 1 || reg == 2 || reg == 3)) {
            ill(c);
            return;
        }
    }
    if (mode == 4) {
        ill(c);
        return;
    }
    uint32_t addr;
    uint32_t post_base = 0;
    uint32_t post_total = 0;
    bool is_program = false;
    if (mode == 3) {
        addr = cpu68000_get_a(c, (unsigned)reg);
        post_base = addr;
    } else {
        ea_t ea;
        if (!ea_resolve(c, mode, reg, size, &ea) || !ea.is_mem) {
            ill(c);
            return;
        }
        addr = ea.addr;
        is_program = ea.is_program;
    }
    for (unsigned r = 0; r < 16; r++) {
        if (!(mask & (1u << r)))
            continue;
        uint32_t v;
        if (!mem_read_fc(c, addr, size, &v, c->pc + 2u, is_program))
            return;
        if (size == SIZE_W)
            v = (uint32_t)(int32_t)(int16_t)(uint16_t)v;
        if (r < 8)
            c->d[r] = v;
        else
            cpu68000_set_a(c, r - 8u, v);
        addr += (uint32_t)size;
        post_total += (uint32_t)size;
    }
    if (mode == 3) {
        // (An)+ は最後に全体の長さだけ進める（An 自身が一覧にあっても後インクリメントが勝つ）
        cpu68000_set_a(c, (unsigned)reg, post_base + post_total);
    }
}

// ---- MOVEP ----
void exec_movep(cpu68000_t *c, uint16_t op) {
    unsigned dn = (op >> 9) & 7u;
    bool to_mem = ((op >> 7) & 1u) != 0;
    bool is_long = ((op >> 6) & 1u) != 0;
    unsigned an = op & 7u;
    int16_t disp = (int16_t)fetch16(c, NULL);
    uint32_t addr = cpu68000_get_a(c, an) + (uint32_t)(int32_t)disp;
    if (to_mem) {
        if (is_long) {
            for (int i = 0; i < 4; i++)
                w8_raw(c, addr + (uint32_t)i * 2u,
                       (uint8_t)(c->d[dn] >> (24 - 8 * i)));
        } else {
            w8_raw(c, addr, (uint8_t)(c->d[dn] >> 8));
            w8_raw(c, addr + 2u, (uint8_t)c->d[dn]);
        }
    } else {
        if (is_long) {
            uint32_t v = 0;
            for (int i = 0; i < 4; i++)
                v |= (uint32_t)r8_raw(c, addr + (uint32_t)i * 2u) << (24 - 8 * i);
            c->d[dn] = v;
        } else {
            uint32_t hi = r8_raw(c, addr);
            uint32_t lo = r8_raw(c, addr + 2u);
            c->d[dn] = (c->d[dn] & 0xFFFF0000u) | (hi << 8) | lo;
        }
    }
}

static void exec_group_4(cpu68000_t *c, uint16_t op) {
    int opmode = (int)((op >> 6) & 7u);
    int sub = (int)((op >> 9) & 7u);
    int mode = (int)((op >> 3) & 7u);
    if (opmode == 6) { // CHK <ea>,Dn
        exec_chk(c, op);
        return;
    }
    if (opmode == 7) { // LEA <ea>,An
        exec_lea(c, op);
        return;
    }
    if (sub == 0 && opmode <= 2) {
        int size = opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L);
        exec_single_rmw(c, op, 0, size);
        return;
    }
    if (sub == 1 && opmode <= 2) {
        int size = opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L);
        exec_single_rmw(c, op, 1, size);
        return;
    }
    if (sub == 2 && opmode <= 2) {
        int size = opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L);
        exec_single_rmw(c, op, 2, size);
        return;
    }
    if (sub == 3 && opmode <= 2) {
        int size = opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L);
        exec_single_rmw(c, op, 3, size);
        return;
    }
    if (sub == 7) {
        if (op >= 0x4E80u && op <= 0x4EBFu) {
            exec_jsr_jmp(c, op, true);
            return;
        }
        if (op >= 0x4EC0u && op <= 0x4EFFu) {
            exec_jsr_jmp(c, op, false);
            return;
        }
        if (op >= 0x4E40u && op <= 0x4E7Fu) {
            exec_link_unlink_other(c, op);
            return;
        }
        ill(c);
        return;
    }
    if (opmode == 3) {
        if (sub == 0) {
            exec_move_sr_ccr(c, op, 2);
            return;
        }
        if (sub == 2) {
            exec_move_sr_ccr(c, op, 0);
            return;
        }
        if (sub == 3) {
            exec_move_sr_ccr(c, op, 1);
            return;
        }
        if (sub == 4) {
            bool is_long = (op & 0x0040u) != 0; // 0x48C0 = EXT.L / MOVEM.L
            (void)is_long;
            if (mode == 0) {
                exec_ext(c, op);
            } else {
                exec_movem(c, op);
            }
            return;
        }
        if (sub == 5) {
            exec_tas(c, op);
            return;
        }
        if (sub == 6) {
            exec_movem(c, op);
            return;
        }
        ill(c);
        return;
    }
    if (sub == 4) {
        if (opmode == 0) {
            exec_nbcd(c, op);
            return;
        }
        if (opmode == 1) {
            if (mode == 0)
                exec_swap(c, op);
            else
                exec_pea(c, op);
            return;
        }
        if (opmode == 2) {
            if (mode == 0)
                exec_ext(c, op);
            else
                exec_movem(c, op);
            return;
        }
        if (opmode == 3) {
            if (mode == 0)
                exec_ext(c, op);
            else
                exec_movem(c, op);
            return;
        }
        ill(c);
        return;
    }
    if (sub == 5) {
        if (opmode <= 2) {
            int size = opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L);
            exec_single_rmw(c, op, 5, size);
            return;
        }
        ill(c);
        return;
    }
    if (sub == 6) {
        if (opmode == 2 || opmode == 3) {
            exec_movem(c, op);
            return;
        }
        ill(c);
        return;
    }
    ill(c);
}

static void exec_group_8(cpu68000_t *c, uint16_t op) {
    int opmode = (int)((op >> 6) & 7u);
    unsigned dn = (op >> 9) & 7u;
    int mode = (int)((op >> 3) & 7u), reg = (int)(op & 7u);
    if (opmode <= 2) {
        exec_ea_to_dn(c, op, 3, opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L));
        return;
    }
    if (opmode == 3) {
        exec_mul_div(c, op, true);
        return;
    }
    if (opmode == 7) {
        exec_mul_div(c, op, true);
        return;
    }
    int size = opmode == 4 ? SIZE_B : (opmode == 5 ? SIZE_W : SIZE_L);
    if (opmode == 4 && (mode == 0 || mode == 1)) {
        exec_abcd_sbcd(c, op, true);
        return;
    }
    (void)dn;
    exec_dn_to_ea(c, op, 3, size);
    (void)reg;
}

static void exec_group_9(cpu68000_t *c, uint16_t op) {
    int opmode = (int)((op >> 6) & 7u);
    int mode = (int)((op >> 3) & 7u);
    if (opmode <= 2) {
        exec_ea_to_dn(c, op, 1, opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L));
        return;
    }
    if (opmode == 3) {
        exec_ea_to_an(c, op, 1, SIZE_W);
        return;
    }
    if (opmode == 7) {
        exec_ea_to_an(c, op, 1, SIZE_L);
        return;
    }
    int size = opmode == 4 ? SIZE_B : (opmode == 5 ? SIZE_W : SIZE_L);
    if (mode == 0 || mode == 1) {
        exec_addx_subx(c, op, true, size);
        return;
    }
    exec_dn_to_ea(c, op, 1, size);
}

static void exec_group_b(cpu68000_t *c, uint16_t op) {
    int opmode = (int)((op >> 6) & 7u);
    int mode = (int)((op >> 3) & 7u);
    if (opmode <= 2) {
        exec_ea_to_dn(c, op, 5, opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L));
        return;
    }
    if (opmode == 3) {
        exec_ea_to_an(c, op, 2, SIZE_W);
        return;
    }
    if (opmode == 7) {
        exec_ea_to_an(c, op, 2, SIZE_L);
        return;
    }
    int size = opmode == 4 ? SIZE_B : (opmode == 5 ? SIZE_W : SIZE_L);
    if (mode == 1) {
        // CMPM (Ay)+,(Ax)+
        unsigned ax = (op >> 9) & 7u, ay = op & 7u;
        uint32_t sa = cpu68000_get_a(c, ay);
        uint32_t da;
        uint32_t step = (uint32_t)size;
        if (size == SIZE_B && ay == 7) step = 2u;
        uint32_t dstep = (uint32_t)size;
        if (size == SIZE_B && ax == 7) dstep = 2u;
        uint32_t sv, dv;
        if (size == SIZE_L) {
            // 長語: 先に読み出し元の高い語 (An)、次に低い語 (An+2)。
            // 読み出し元の An は 1 語読むごとに進み、読み先の An は 2 語読めたら進める。
            uint32_t hi_s, lo_s;
            cpu68000_set_a(c, ay, sa + 2u);
            if (!mem_read(c, sa, SIZE_W, &hi_s, c->pc + 2u)) return;
            cpu68000_set_a(c, ay, sa + 4u);
            if (!mem_read(c, sa + 2u, SIZE_W, &lo_s, c->pc + 2u)) return;
            da = cpu68000_get_a(c, ax);
            uint32_t hi_d, lo_d;
            if (!mem_read(c, da, SIZE_W, &hi_d, c->pc + 2u)) return;
            if (!mem_read(c, da + 2u, SIZE_W, &lo_d, c->pc + 2u)) return;
            cpu68000_set_a(c, ax, da + 4u);
            sv = (hi_s << 16) | lo_s;
            dv = (hi_d << 16) | lo_d;
        } else {
            // 語・バイト: 読み出し元 Ay は読む前に進める
            cpu68000_set_a(c, ay, sa + step);
            if (!mem_read(c, sa, size, &sv, c->pc + 2u)) return;
            da = cpu68000_get_a(c, ax);
            if (!mem_read(c, da, size, &dv, c->pc + 2u)) return;
            cpu68000_set_a(c, ax, da + dstep);
        }
        (void)alu_sub(c, dv, sv, 0, size, false, false);
        return;
    }
    exec_dn_to_ea(c, op, 4, size);
}

static void exec_group_c(cpu68000_t *c, uint16_t op) {
    int opmode = (int)((op >> 6) & 7u);
    int mode = (int)((op >> 3) & 7u);
    if (opmode <= 2) {
        exec_ea_to_dn(c, op, 2, opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L));
        return;
    }
    if (opmode == 3) {
        exec_mul_div(c, op, false);
        return;
    }
    if (opmode == 7) {
        exec_mul_div(c, op, false);
        return;
    }
    int size = opmode == 4 ? SIZE_B : (opmode == 5 ? SIZE_W : SIZE_L);
    if (opmode == 4 && (mode == 0 || mode == 1)) {
        exec_abcd_sbcd(c, op, false);
        return;
    }
    if ((opmode == 5 && (mode == 0 || mode == 1)) ||
        (opmode == 6 && mode == 1)) {
        exec_exg(c, op);
        return;
    }
    exec_dn_to_ea(c, op, 2, size);
}

static void exec_group_d(cpu68000_t *c, uint16_t op) {
    int opmode = (int)((op >> 6) & 7u);
    int mode = (int)((op >> 3) & 7u);
    if (opmode <= 2) {
        exec_ea_to_dn(c, op, 0, opmode == 0 ? SIZE_B : (opmode == 1 ? SIZE_W : SIZE_L));
        return;
    }
    if (opmode == 3) {
        exec_ea_to_an(c, op, 0, SIZE_W);
        return;
    }
    if (opmode == 7) {
        exec_ea_to_an(c, op, 0, SIZE_L);
        return;
    }
    int size = opmode == 4 ? SIZE_B : (opmode == 5 ? SIZE_W : SIZE_L);
    if (mode == 0 || mode == 1) {
        exec_addx_subx(c, op, false, size);
        return;
    }
    exec_dn_to_ea(c, op, 0, size);
}

static void exec_instruction(cpu68000_t *c, uint16_t op) {
    int top = (int)(op >> 12);
    switch (top) {
    case 0:
        exec_immediate_group(c, op);
        return;
    case 1:
    case 2:
    case 3:
        exec_move_group(c, op);
        return;
    case 4:
        exec_group_4(c, op);
        return;
    case 5: {
        if ((op & 0x00C0u) == 0x00C0u) {
            if ((op & 0x0038u) == 0x0008u) {
                exec_dbcc(c, op);
                return;
            }
            exec_scc(c, op);
            return;
        }
        bool is_sub = ((op >> 8) & 1u) != 0;
        exec_addq_subq(c, op, is_sub);
        return;
    }
    case 6:
        exec_bcc_bsr(c, op);
        return;
    case 7:
        do_moveq(c, op);
        return;
    case 8:
        exec_group_8(c, op);
        return;
    case 9:
        exec_group_9(c, op);
        return;
    case 10:
        exception_3word(c, 10u, c->insn_pc);
        return;
    case 11:
        exec_group_b(c, op);
        return;
    case 12:
        exec_group_c(c, op);
        return;
    case 13:
        exec_group_d(c, op);
        return;
    case 14:
        exec_shift_rotate(c, op);
        return;
    default:
        exception_3word(c, 11u, c->insn_pc);
        return;
    }
}

// ---- 公開の口 ----

void cpu68000_init(cpu68000_t *c, uint8_t (*rd)(void *, uint32_t),
                   void (*wr)(void *, uint32_t, uint8_t), void *ctx) {
    uint8_t *p = (uint8_t *)c;
    for (size_t i = 0; i < sizeof *c; i++)
        p[i] = 0;
    c->read = rd;
    c->write = wr;
    c->ctx = ctx;
}

void cpu68000_reset(cpu68000_t *c) {
    c->stopped = false;
    c->halted = false;
    c->faulted = false;
    c->usp = 0;
    c->ssp = 0;
    for (int i = 0; i < 8; i++)
        c->d[i] = 0;
    for (int i = 0; i < 7; i++)
        c->a[i] = 0;
    c->sr = (uint16_t)(SR_S | SR_I);
    c->ssp = r32_raw(c, 0);
    uint32_t newpc = r32_raw(c, 4);
    c->pc = newpc;
    c->pf[0] = r16_raw(c, newpc);
    c->pf[1] = r16_raw(c, newpc + 2u);
    c->cycles = 0;
    c->irq_level = 0;
    c->irq_pending = false;
    c->irq_vec = 0;
    c->faulted = false;
}

uint32_t cpu68000_step(cpu68000_t *c) {
    uint64_t start = c->cycles;
    if (c->halted) {
        c->cycles += 4;
        return (uint32_t)(c->cycles - start);
    }
    int mask = (int)((c->sr >> 8) & 7u);
    bool irq_wake = c->irq_pending ||
                    (c->irq_level > 0 && c->irq_level > mask);
    if (c->stopped) {
        if (!irq_wake) {
            c->cycles += 4;
            return (uint32_t)(c->cycles - start);
        }
        // STOP の次の命令の番地へ戻して先取りを読み直す
        uint32_t next = c->insn_pc + 4u;
        load_prefetch_raw(c, next);
        c->stopped = false;
    }
    int level = c->irq_pending ? 7 : c->irq_level;
    bool take_irq = c->irq_pending ||
                    (c->irq_level > 0 && c->irq_level > mask);
    if (take_irq) {
        unsigned vec = c->irq_vec ? c->irq_vec : (unsigned)(24 + level);
        c->irq_pending = false;
        if (level < 7)
            c->irq_level = 0; // 一度受けた線は下ろす（次は呼び手がまた上げる）
        uint16_t old_sr = c->sr;
        c->sr = (uint16_t)((c->sr & (uint16_t)~(SR_T | SR_I)) | SR_S |
                           ((uint16_t)level << 8));
        uint32_t sp = cpu68000_get_a(c, 7u) - 6u;
        cpu68000_set_a(c, 7u, sp);
        w16_raw(c, sp, old_sr);
        uint32_t retpc = c->pc;
        w16_raw(c, sp + 2u, (uint16_t)(retpc >> 16));
        w16_raw(c, sp + 4u, (uint16_t)retpc);
        load_prefetch_raw(c, r32_raw(c, vec * 4u));
        c->exception_taken = true;
        c->cycles += 44;
        return (uint32_t)(c->cycles - start);
    }
    c->faulted = false;
    c->exception_taken = false;
    c->insn_pc = c->pc;
    c->ir = fetch16(c, NULL);
    c->frame_ir = c->ir;
    uint16_t op = c->ir;
    uint16_t old_sr = c->sr;
    exec_instruction(c, op);
    if (c->trace_enable && (old_sr & SR_T) && !c->stopped &&
        !c->faulted && !c->exception_taken) {
        exception_3word(c, 9u, c->pc);
    }
    c->cycles += 4;
    return (uint32_t)(c->cycles - start);
}

uint32_t cpu68000_run(cpu68000_t *c, uint32_t max_cycles) {
    uint64_t start = c->cycles;
    while ((uint32_t)(c->cycles - start) < max_cycles) {
        if (c->stop_pc_en && c->pc == c->stop_pc)
            break;
        if (c->halted)
            break;
        cpu68000_step(c);
    }
    return (uint32_t)(c->cycles - start);
}

void cpu68000_set_irq(cpu68000_t *c, int level, int vector) {
    if (level < 0)
        level = 0;
    if (level > 7)
        level = 7;
    if (level == 0) {
        c->irq_level = 0;
        c->irq_vec = (uint8_t)(vector & 0xFF);
        return;
    }
    c->irq_level = level;
    c->irq_vec = (uint8_t)(vector & 0xFF);
    if (level == 7)
        c->irq_pending = true;
}

void cpu68000_nmi(cpu68000_t *c) {
    c->irq_pending = true;
    c->irq_level = 7;
    c->irq_vec = 0;
}
