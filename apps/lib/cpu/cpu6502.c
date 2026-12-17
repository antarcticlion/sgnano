// 6502（NMOS）の実行（共通の CPU の部品、SPEC_sidplay.md §5.2.1）。
#include "cpu6502.h"

#include <string.h>

#define RD(a) cpu6502_rd(c, (uint16_t)(a))
#define WR(a, v) cpu6502_wr(c, (uint16_t)(a), (uint8_t)(v))
#define FETCH() cpu6502_rd(c, c->pc++)

static inline void nz(cpu6502_t *c, uint8_t v) {
    c->p = (uint8_t)(((c->p & (~(P_N | P_Z))) | (v & P_N)) | (v ? 0 : P_Z));
}
static inline void push(cpu6502_t *c, uint8_t v) {
    WR((0x100 + c->sp), v);
    c->sp--;
}
static inline uint8_t pull(cpu6502_t *c) {
    c->sp++;
    return RD((0x100 + c->sp));
}

static inline uint16_t zp(cpu6502_t *c) {
    return FETCH();
}
static inline uint16_t zpx(cpu6502_t *c) {
    return (uint8_t)(FETCH() + c->x);
}
static inline uint16_t zpy(cpu6502_t *c) {
    return (uint8_t)(FETCH() + c->y);
}
static inline uint16_t abs_(cpu6502_t *c) {
    const uint16_t lo = FETCH();
    const uint16_t hi = FETCH();
    return (uint16_t)(lo | (hi << 8));
}
static inline uint16_t absx(cpu6502_t *c, bool *cross) {
    const uint16_t b = abs_(c);
    const uint16_t a = (uint16_t)(b + c->x);
    *cross = ((((b ^ a) & 0xFF00) != 0));
    return a;
}
static inline uint16_t absy(cpu6502_t *c, bool *cross) {
    const uint16_t b = abs_(c);
    const uint16_t a = (uint16_t)(b + c->y);
    *cross = ((((b ^ a) & 0xFF00) != 0));
    return a;
}
static inline uint16_t indx(cpu6502_t *c) {
    const uint8_t p = (uint8_t)(FETCH() + c->x);
    return (uint16_t)(RD(p) | (RD((uint8_t)(p + 1)) << 8));
}
static inline uint16_t indy(cpu6502_t *c, bool *cross) {
    const uint8_t p = FETCH();
    const uint16_t b = (uint16_t)(RD(p) | (RD((uint8_t)(p + 1)) << 8));
    const uint16_t a = (uint16_t)(b + c->y);
    *cross = ((((b ^ a) & 0xFF00) != 0));
    return a;
}
// SHA / SHX / SHY / TAS の書き込み: 値は reg & (元の番地の上の桁 + 1)。ページをまたぐと、書く番地の上の桁がその値になる
static inline void sh_store(cpu6502_t *c, uint16_t base, uint8_t idx,
                            uint8_t reg) {
    uint16_t a = (uint16_t)(base + idx);
    const uint8_t v = (uint8_t)(reg & (uint8_t)((base >> 8) + 1u));
    if (((base ^ a) & 0xFF00))
        a = (uint16_t)((a & 0x00FF) | (v << 8));
    WR(a, v);
}

static inline void branch(cpu6502_t *c, bool cond) {
    const int8_t off = (int8_t)FETCH();
    if (cond) {
        const uint16_t old = c->pc;
        c->pc = (uint16_t)(c->pc + off);
        c->cycles += ((1 + (((old ^ c->pc) & 0xFF00) ? 1 : 0)));
    }
}
static inline void cmp_(cpu6502_t *c, uint8_t r, uint8_t m) {
    const int d = (((int)r - (int)m));
    c->p = (uint8_t)((c->p & (~P_C)) | ((d >= 0) ? P_C : 0));
    nz(c, (uint8_t)d);
}
// ADC / SBC の 10 進モードは NMOS の決まりどおり（2026-11-22、SingleStepTests に合わせた）:
// ADC は N・V を下の桁だけ直した途中の値から、Z は 2 進の和から。SBC はフラグをすべて 2 進の差から取り、A だけ 10 進に直す
static void adc(cpu6502_t *c, uint8_t m) {
    const unsigned carry = (((c->p & P_C) ? 1u : 0u));
    const unsigned bin = ((((unsigned)c->a + m) + carry));
    if ((c->p & P_D)) {
        unsigned lo = ((((unsigned)(c->a & 0x0F) + (m & 0x0F)) + carry));
        if ((lo >= 0x0A))
            lo = ((((lo + 0x06) & 0x0F) + 0x10));
        unsigned sum = ((((unsigned)(c->a & 0xF0) + (m & 0xF0)) + lo));
        uint8_t p = (uint8_t)(c->p & (~(((P_C | P_V) | P_N) | P_Z)));
        if ((sum & 0x80))
            p |= P_N;
        if ((((~(c->a ^ m)) & (c->a ^ sum)) & 0x80))
            p |= P_V;
        if (((bin & 0xFF) == 0))
            p |= P_Z;
        if ((sum >= 0xA0))
            sum += 0x60;
        if ((sum >= 0x100))
            p |= P_C;
        c->p = p;
        c->a = (uint8_t)sum;
        return;
    }
    c->p = (uint8_t)(((c->p & (~(P_C | P_V))) | ((bin > 0xFF) ? P_C : 0)) |
                     ((((~(c->a ^ m)) & (c->a ^ bin)) & 0x80) ? P_V : 0));
    c->a = (uint8_t)bin;
    nz(c, c->a);
}
static void sbc(cpu6502_t *c, uint8_t m) {
    const unsigned borrow = (((c->p & P_C) ? 0u : 1u));
    const int diff = ((((int)c->a - (int)m) - (int)borrow));
    c->p =
        (uint8_t)(((c->p & (~(P_C | P_V))) | ((diff >= 0) ? P_C : 0)) |
                  ((((c->a ^ m) & (c->a ^ (uint8_t)diff)) & 0x80) ? P_V : 0));
    nz(c, (uint8_t)diff);
    if ((c->p & P_D)) {
        int lo = ((((int)(c->a & 0x0F) - (int)(m & 0x0F)) - (int)borrow));
        if ((lo < 0))
            lo = ((((lo - 0x06) & 0x0F) - 0x10));
        int r = ((((int)(c->a & 0xF0) - (int)(m & 0xF0)) + lo));
        if ((r < 0))
            r -= 0x60;
        c->a = (uint8_t)r;
    } else {
        c->a = (uint8_t)diff;
    }
}

// ARR（非公開）。10 進モードでは NMOS の独特の直し方をする
static void arr(cpu6502_t *c, uint8_t imm) {
    const uint8_t t = ((c->a & imm));
    const uint8_t cin = (((c->p & P_C) ? 1u : 0u));
    uint8_t r = (uint8_t)((t >> 1) | (cin << 7));
    if ((!(c->p & P_D))) {
        c->p = (uint8_t)(((c->p & (~(P_C | P_V))) | ((r >> 6) & 1)) |
                         ((((r >> 6) ^ (r >> 5)) & 1) ? P_V : 0));
        c->a = r;
        nz(c, r);
        return;
    }
    uint8_t p = (uint8_t)(c->p & (~(((P_C | P_V) | P_N) | P_Z)));
    if (cin)
        p |= P_N;
    if ((r == 0))
        p |= P_Z;
    if (((t ^ r) & 0x40))
        p |= P_V;
    const unsigned al = ((t & 0x0F)), ah = ((t >> 4));
    if (((al + (al & 1u)) > 5u))
        r = (uint8_t)((r & 0xF0) | ((r + 6u) & 0x0F));
    if (((ah + (ah & 1u)) > 5u)) {
        p |= P_C;
        r = (uint8_t)(r + 0x60);
    }
    c->p = p;
    c->a = r;
}

static inline void asl_v(cpu6502_t *c, uint16_t a, bool acc) {
    uint8_t v = ((acc ? c->a : RD(a)));
    c->p = (uint8_t)((c->p & (~P_C)) | ((v >> 7) & 1));
    v = (uint8_t)(v << 1);
    if (acc)
        c->a = v;
    else
        WR(a, v);
    nz(c, v);
}
static inline void lsr_v(cpu6502_t *c, uint16_t a, bool acc) {
    uint8_t v = ((acc ? c->a : RD(a)));
    c->p = (uint8_t)((c->p & (~P_C)) | (v & 1));
    v = (uint8_t)(v >> 1);
    if (acc)
        c->a = v;
    else
        WR(a, v);
    nz(c, v);
}
static inline void rol_v(cpu6502_t *c, uint16_t a, bool acc) {
    uint8_t v = ((acc ? c->a : RD(a)));
    const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
    c->p = (uint8_t)((c->p & (~P_C)) | ((v >> 7) & 1));
    if (acc)
        c->a = t;
    else
        WR(a, t);
    nz(c, t);
}
static inline void ror_v(cpu6502_t *c, uint16_t a, bool acc) {
    uint8_t v = ((acc ? c->a : RD(a)));
    const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
    c->p = (uint8_t)((c->p & (~P_C)) | (v & 1));
    if (acc)
        c->a = t;
    else
        WR(a, t);
    nz(c, t);
}
static inline void inc_v(cpu6502_t *c, uint16_t a) {
    const uint8_t v = (uint8_t)(RD(a) + 1);
    WR(a, v);
    nz(c, v);
}
static inline void dec_v(cpu6502_t *c, uint16_t a) {
    const uint8_t v = (uint8_t)(RD(a) - 1);
    WR(a, v);
    nz(c, v);
}

void cpu6502_init(cpu6502_t *c, uint8_t (*rd)(void *, uint16_t),
                  void (*wr)(void *, uint16_t, uint8_t), void *ctx) {
    memset(c, 0, sizeof *c);
    c->read = rd;
    c->write = wr;
    c->ctx = ctx;
    c->sp = 0xFD;
    c->p = ((P_I | P_U));
}

void cpu6502_reset(cpu6502_t *c) {
    c->pc = (uint16_t)(RD(0xFFFC) | (RD(0xFFFD) << 8));
    c->sp = 0xFD;
    c->p = ((P_I | P_U));
    c->jam = false;
    c->stop_pc_en = false;
    c->irq_level = false;
    c->nmi_pending = false;
}

void cpu6502_set_irq(cpu6502_t *c, bool level) {
    c->irq_level = level;
}
void cpu6502_nmi(cpu6502_t *c) {
    c->nmi_pending = true;
}

static inline void take_vector(cpu6502_t *c, uint16_t vector) {
    push(c, (uint8_t)(c->pc >> 8));
    push(c, (uint8_t)c->pc);
    push(c, (uint8_t)((c->p & (~P_B)) | P_U));
    c->p |= P_I;
    c->pc = (uint16_t)(RD(vector) | (RD((uint16_t)(vector + 1)) << 8));
    c->cycles += 7;
}

// 65C02 で増えた公式命令（is_65c02 のときだけ）。NMOS の非公開命令と同じ番号を使うので、
// 本体の switch へ入る前にここで拾う。拾ったら true と命令のサイクル数を返す。
static inline uint16_t ind_zp(cpu6502_t *c) {
    const uint8_t z = (uint8_t)FETCH();
    return (uint16_t)(RD(z) | (RD((uint8_t)(z + 1)) << 8));
}
static bool step_65c02(cpu6502_t *c, uint8_t op, uint32_t *cyc_out) {
    uint32_t cyc = 0;
    bool cross = false;
    uint16_t a;
    uint8_t v;
    switch (op) {
    case 0x12: // ORA (zp)
        c->a = (uint8_t)(c->a | RD(ind_zp(c)));
        nz(c, c->a);
        cyc = 5;
        break;
    case 0x32: // AND (zp)
        c->a = (uint8_t)(c->a & RD(ind_zp(c)));
        nz(c, c->a);
        cyc = 5;
        break;
    case 0x52: // EOR (zp)
        c->a = (uint8_t)(c->a ^ RD(ind_zp(c)));
        nz(c, c->a);
        cyc = 5;
        break;
    case 0x72: // ADC (zp)
        adc(c, RD(ind_zp(c)));
        cyc = 5;
        break;
    case 0x92: // STA (zp)
        WR(ind_zp(c), c->a);
        cyc = 5;
        break;
    case 0xB2: // LDA (zp)
        c->a = RD(ind_zp(c));
        nz(c, c->a);
        cyc = 5;
        break;
    case 0xD2: { // CMP (zp)
        const uint8_t m = RD(ind_zp(c));
        cmp_(c, c->a, m);
        cyc = 5;
    } break;
    case 0xF2: // SBC (zp)
        sbc(c, RD(ind_zp(c)));
        cyc = 5;
        break;
    case 0x04: // TSB zp
        a = zp(c);
        v = RD(a);
        c->p = (uint8_t)((c->p & (~P_Z)) | (((c->a & v) == 0) ? P_Z : 0));
        WR(a, (uint8_t)(v | c->a));
        cyc = 5;
        break;
    case 0x0C: // TSB abs
        a = abs_(c);
        v = RD(a);
        c->p = (uint8_t)((c->p & (~P_Z)) | (((c->a & v) == 0) ? P_Z : 0));
        WR(a, (uint8_t)(v | c->a));
        cyc = 6;
        break;
    case 0x14: // TRB zp
        a = zp(c);
        v = RD(a);
        c->p = (uint8_t)((c->p & (~P_Z)) | (((c->a & v) == 0) ? P_Z : 0));
        WR(a, (uint8_t)(v & (~c->a)));
        cyc = 5;
        break;
    case 0x1C: // TRB abs
        a = abs_(c);
        v = RD(a);
        c->p = (uint8_t)((c->p & (~P_Z)) | (((c->a & v) == 0) ? P_Z : 0));
        WR(a, (uint8_t)(v & (~c->a)));
        cyc = 6;
        break;
    case 0x1A: // INC A
        c->a++;
        nz(c, c->a);
        cyc = 2;
        break;
    case 0x3A: // DEC A
        c->a--;
        nz(c, c->a);
        cyc = 2;
        break;
    case 0x34: // BIT zp,x
        v = RD(zpx(c));
        c->p = (uint8_t)((c->p & (~(P_N | P_V | P_Z))) | (v & (P_N | P_V)) |
                         (((c->a & v) == 0) ? P_Z : 0));
        cyc = 4;
        break;
    case 0x3C: // BIT abs,x
        a = absx(c, (&cross));
        v = RD(a);
        c->p = (uint8_t)((c->p & (~(P_N | P_V | P_Z))) | (v & (P_N | P_V)) |
                         (((c->a & v) == 0) ? P_Z : 0));
        cyc = (uint32_t)(4 + (cross ? 1 : 0));
        break;
    case 0x89: // BIT #imm（N・V は変えない）
        v = (uint8_t)FETCH();
        c->p = (uint8_t)((c->p & (~P_Z)) | (((c->a & v) == 0) ? P_Z : 0));
        cyc = 2;
        break;
    case 0x5A: // PHY
        push(c, c->y);
        cyc = 3;
        break;
    case 0x7A: // PLY
        c->y = pull(c);
        nz(c, c->y);
        cyc = 4;
        break;
    case 0xDA: // PHX
        push(c, c->x);
        cyc = 3;
        break;
    case 0xFA: // PLX
        c->x = pull(c);
        nz(c, c->x);
        cyc = 4;
        break;
    case 0x64: // STZ zp
        WR(zp(c), 0);
        cyc = 3;
        break;
    case 0x74: // STZ zp,x
        WR(zpx(c), 0);
        cyc = 4;
        break;
    case 0x9C: // STZ abs
        WR(abs_(c), 0);
        cyc = 4;
        break;
    case 0x9E: // STZ abs,x
        a = absx(c, (&cross));
        WR(a, 0);
        cyc = 5;
        break;
    case 0x80: // BRA
        branch(c, true);
        cyc = 2;
        break;
    case 0x7C: { // JMP (abs,x)
        const uint16_t base = abs_(c);
        const uint16_t p = (uint16_t)(base + c->x);
        c->pc = (uint16_t)(RD(p) | (RD((uint8_t)(p + 1)) << 8));
        cyc = 6;
    } break;
    default:
        return false;
    }
    *cyc_out = cyc;
    return true;
}

uint32_t cpu6502_run(cpu6502_t *c, uint32_t max_cycles) {
    const uint64_t start = c->cycles;
    while (((uint32_t)(c->cycles - start) < max_cycles)) {
        if ((c->stop_pc_en && (c->pc == c->stop_pc)))
            break;
        if (c->nmi_pending) {
            c->nmi_pending = false;
            take_vector(c, 0xFFFA);
        } else if ((c->irq_level && (!(c->p & P_I))))
            take_vector(c, 0xFFFE);
        if (c->jam)
            break;

        const uint8_t op = FETCH();
        bool cross = false;
        uint16_t a;

        if (c->is_65c02) {
            uint32_t cyc65 = 0;
            if (step_65c02(c, op, (&cyc65))) {
                c->cycles += cyc65;
                continue;
            }
        }

        switch (op) {
        // ---- LDA ----
        case 0xA9:
            c->a = FETCH();
            nz(c, c->a);
            c->cycles += 2;
            break;
        case 0xA5:
            c->a = RD(zp(c));
            nz(c, c->a);
            c->cycles += 3;
            break;
        case 0xB5:
            c->a = RD(zpx(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0xAD:
            c->a = RD(abs_(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0xBD:
            a = absx(c, (&cross));
            c->a = RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0xB9:
            a = absy(c, (&cross));
            c->a = RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0xA1:
            c->a = RD(indx(c));
            nz(c, c->a);
            c->cycles += 6;
            break;
        case 0xB1:
            a = indy(c, (&cross));
            c->a = RD(a);
            nz(c, c->a);
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- LDX ----
        case 0xA2:
            c->x = FETCH();
            nz(c, c->x);
            c->cycles += 2;
            break;
        case 0xA6:
            c->x = RD(zp(c));
            nz(c, c->x);
            c->cycles += 3;
            break;
        case 0xB6:
            c->x = RD(zpy(c));
            nz(c, c->x);
            c->cycles += 4;
            break;
        case 0xAE:
            c->x = RD(abs_(c));
            nz(c, c->x);
            c->cycles += 4;
            break;
        case 0xBE:
            a = absy(c, (&cross));
            c->x = RD(a);
            nz(c, c->x);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        // ---- LDY ----
        case 0xA0:
            c->y = FETCH();
            nz(c, c->y);
            c->cycles += 2;
            break;
        case 0xA4:
            c->y = RD(zp(c));
            nz(c, c->y);
            c->cycles += 3;
            break;
        case 0xB4:
            c->y = RD(zpx(c));
            nz(c, c->y);
            c->cycles += 4;
            break;
        case 0xAC:
            c->y = RD(abs_(c));
            nz(c, c->y);
            c->cycles += 4;
            break;
        case 0xBC:
            a = absx(c, (&cross));
            c->y = RD(a);
            nz(c, c->y);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        // ---- STA ----
        case 0x85:
            WR(zp(c), c->a);
            c->cycles += 3;
            break;
        case 0x95:
            WR(zpx(c), c->a);
            c->cycles += 4;
            break;
        case 0x8D:
            WR(abs_(c), c->a);
            c->cycles += 4;
            break;
        case 0x9D:
            a = absx(c, (&cross));
            WR(a, c->a);
            c->cycles += 5;
            break;
        case 0x99:
            a = absy(c, (&cross));
            WR(a, c->a);
            c->cycles += 5;
            break;
        case 0x81:
            WR(indx(c), c->a);
            c->cycles += 6;
            break;
        case 0x91:
            a = indy(c, (&cross));
            WR(a, c->a);
            c->cycles += 6;
            break;
        // ---- STX / STY ----
        case 0x86:
            WR(zp(c), c->x);
            c->cycles += 3;
            break;
        case 0x96:
            WR(zpy(c), c->x);
            c->cycles += 4;
            break;
        case 0x8E:
            WR(abs_(c), c->x);
            c->cycles += 4;
            break;
        case 0x84:
            WR(zp(c), c->y);
            c->cycles += 3;
            break;
        case 0x94:
            WR(zpx(c), c->y);
            c->cycles += 4;
            break;
        case 0x8C:
            WR(abs_(c), c->y);
            c->cycles += 4;
            break;
        // ---- ORA ----
        case 0x09:
            c->a |= FETCH();
            nz(c, c->a);
            c->cycles += 2;
            break;
        case 0x05:
            c->a |= RD(zp(c));
            nz(c, c->a);
            c->cycles += 3;
            break;
        case 0x15:
            c->a |= RD(zpx(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0x0D:
            c->a |= RD(abs_(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0x1D:
            a = absx(c, (&cross));
            c->a |= RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x19:
            a = absy(c, (&cross));
            c->a |= RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x01:
            c->a |= RD(indx(c));
            nz(c, c->a);
            c->cycles += 6;
            break;
        case 0x11:
            a = indy(c, (&cross));
            c->a |= RD(a);
            nz(c, c->a);
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- AND ----
        case 0x29:
            c->a &= FETCH();
            nz(c, c->a);
            c->cycles += 2;
            break;
        case 0x25:
            c->a &= RD(zp(c));
            nz(c, c->a);
            c->cycles += 3;
            break;
        case 0x35:
            c->a &= RD(zpx(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0x2D:
            c->a &= RD(abs_(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0x3D:
            a = absx(c, (&cross));
            c->a &= RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x39:
            a = absy(c, (&cross));
            c->a &= RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x21:
            c->a &= RD(indx(c));
            nz(c, c->a);
            c->cycles += 6;
            break;
        case 0x31:
            a = indy(c, (&cross));
            c->a &= RD(a);
            nz(c, c->a);
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- EOR ----
        case 0x49:
            c->a ^= FETCH();
            nz(c, c->a);
            c->cycles += 2;
            break;
        case 0x45:
            c->a ^= RD(zp(c));
            nz(c, c->a);
            c->cycles += 3;
            break;
        case 0x55:
            c->a ^= RD(zpx(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0x4D:
            c->a ^= RD(abs_(c));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0x5D:
            a = absx(c, (&cross));
            c->a ^= RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x59:
            a = absy(c, (&cross));
            c->a ^= RD(a);
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x41:
            c->a ^= RD(indx(c));
            nz(c, c->a);
            c->cycles += 6;
            break;
        case 0x51:
            a = indy(c, (&cross));
            c->a ^= RD(a);
            nz(c, c->a);
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- ADC ----
        case 0x69:
            adc(c, FETCH());
            c->cycles += 2;
            break;
        case 0x65:
            adc(c, RD(zp(c)));
            c->cycles += 3;
            break;
        case 0x75:
            adc(c, RD(zpx(c)));
            c->cycles += 4;
            break;
        case 0x6D:
            adc(c, RD(abs_(c)));
            c->cycles += 4;
            break;
        case 0x7D:
            a = absx(c, (&cross));
            adc(c, RD(a));
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x79:
            a = absy(c, (&cross));
            adc(c, RD(a));
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0x61:
            adc(c, RD(indx(c)));
            c->cycles += 6;
            break;
        case 0x71:
            a = indy(c, (&cross));
            adc(c, RD(a));
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- SBC ----
        case 0xE9:
        case 0xEB:
            sbc(c, FETCH());
            c->cycles += 2;
            break;
        case 0xE5:
            sbc(c, RD(zp(c)));
            c->cycles += 3;
            break;
        case 0xF5:
            sbc(c, RD(zpx(c)));
            c->cycles += 4;
            break;
        case 0xED:
            sbc(c, RD(abs_(c)));
            c->cycles += 4;
            break;
        case 0xFD:
            a = absx(c, (&cross));
            sbc(c, RD(a));
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0xF9:
            a = absy(c, (&cross));
            sbc(c, RD(a));
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0xE1:
            sbc(c, RD(indx(c)));
            c->cycles += 6;
            break;
        case 0xF1:
            a = indy(c, (&cross));
            sbc(c, RD(a));
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- CMP ----
        case 0xC9:
            cmp_(c, c->a, FETCH());
            c->cycles += 2;
            break;
        case 0xC5:
            cmp_(c, c->a, RD(zp(c)));
            c->cycles += 3;
            break;
        case 0xD5:
            cmp_(c, c->a, RD(zpx(c)));
            c->cycles += 4;
            break;
        case 0xCD:
            cmp_(c, c->a, RD(abs_(c)));
            c->cycles += 4;
            break;
        case 0xDD:
            a = absx(c, (&cross));
            cmp_(c, c->a, RD(a));
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0xD9:
            a = absy(c, (&cross));
            cmp_(c, c->a, RD(a));
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0xC1:
            cmp_(c, c->a, RD(indx(c)));
            c->cycles += 6;
            break;
        case 0xD1:
            a = indy(c, (&cross));
            cmp_(c, c->a, RD(a));
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- CPX / CPY ----
        case 0xE0:
            cmp_(c, c->x, FETCH());
            c->cycles += 2;
            break;
        case 0xE4:
            cmp_(c, c->x, RD(zp(c)));
            c->cycles += 3;
            break;
        case 0xEC:
            cmp_(c, c->x, RD(abs_(c)));
            c->cycles += 4;
            break;
        case 0xC0:
            cmp_(c, c->y, FETCH());
            c->cycles += 2;
            break;
        case 0xC4:
            cmp_(c, c->y, RD(zp(c)));
            c->cycles += 3;
            break;
        case 0xCC:
            cmp_(c, c->y, RD(abs_(c)));
            c->cycles += 4;
            break;
        // ---- BIT ----
        case 0x24: {
            const uint8_t v = RD(zp(c));
            c->p = (uint8_t)(((c->p & (~((P_N | P_V) | P_Z))) |
                              (v & (P_N | P_V))) |
                             ((c->a & v) ? 0 : P_Z));
            c->cycles += 3;
        } break;
        case 0x2C: {
            const uint8_t v = RD(abs_(c));
            c->p = (uint8_t)(((c->p & (~((P_N | P_V) | P_Z))) |
                              (v & (P_N | P_V))) |
                             ((c->a & v) ? 0 : P_Z));
            c->cycles += 4;
        } break;
        // ---- INC / DEC ----
        case 0xE6:
            inc_v(c, zp(c));
            c->cycles += 5;
            break;
        case 0xF6:
            inc_v(c, zpx(c));
            c->cycles += 6;
            break;
        case 0xEE:
            inc_v(c, abs_(c));
            c->cycles += 6;
            break;
        case 0xFE:
            a = absx(c, (&cross));
            inc_v(c, a);
            c->cycles += 7;
            break;
        case 0xC6:
            dec_v(c, zp(c));
            c->cycles += 5;
            break;
        case 0xD6:
            dec_v(c, zpx(c));
            c->cycles += 6;
            break;
        case 0xCE:
            dec_v(c, abs_(c));
            c->cycles += 6;
            break;
        case 0xDE:
            a = absx(c, (&cross));
            dec_v(c, a);
            c->cycles += 7;
            break;
        // ---- ASL / LSR / ROL / ROR ----
        case 0x0A:
            asl_v(c, 0, true);
            c->cycles += 2;
            break;
        case 0x06:
            asl_v(c, zp(c), false);
            c->cycles += 5;
            break;
        case 0x16:
            asl_v(c, zpx(c), false);
            c->cycles += 6;
            break;
        case 0x0E:
            asl_v(c, abs_(c), false);
            c->cycles += 6;
            break;
        case 0x1E:
            a = absx(c, (&cross));
            asl_v(c, a, false);
            c->cycles += 7;
            break;
        case 0x4A:
            lsr_v(c, 0, true);
            c->cycles += 2;
            break;
        case 0x46:
            lsr_v(c, zp(c), false);
            c->cycles += 5;
            break;
        case 0x56:
            lsr_v(c, zpx(c), false);
            c->cycles += 6;
            break;
        case 0x4E:
            lsr_v(c, abs_(c), false);
            c->cycles += 6;
            break;
        case 0x5E:
            a = absx(c, (&cross));
            lsr_v(c, a, false);
            c->cycles += 7;
            break;
        case 0x2A:
            rol_v(c, 0, true);
            c->cycles += 2;
            break;
        case 0x26:
            rol_v(c, zp(c), false);
            c->cycles += 5;
            break;
        case 0x36:
            rol_v(c, zpx(c), false);
            c->cycles += 6;
            break;
        case 0x2E:
            rol_v(c, abs_(c), false);
            c->cycles += 6;
            break;
        case 0x3E:
            a = absx(c, (&cross));
            rol_v(c, a, false);
            c->cycles += 7;
            break;
        case 0x6A:
            ror_v(c, 0, true);
            c->cycles += 2;
            break;
        case 0x66:
            ror_v(c, zp(c), false);
            c->cycles += 5;
            break;
        case 0x76:
            ror_v(c, zpx(c), false);
            c->cycles += 6;
            break;
        case 0x6E:
            ror_v(c, abs_(c), false);
            c->cycles += 6;
            break;
        case 0x7E:
            a = absx(c, (&cross));
            ror_v(c, a, false);
            c->cycles += 7;
            break;
        // ---- 分岐 ----
        case 0x10:
            branch(c, (!(c->p & P_N)));
            c->cycles += 2;
            break;
        case 0x30:
            branch(c, (c->p & P_N));
            c->cycles += 2;
            break;
        case 0x50:
            branch(c, (!(c->p & P_V)));
            c->cycles += 2;
            break;
        case 0x70:
            branch(c, (c->p & P_V));
            c->cycles += 2;
            break;
        case 0x90:
            branch(c, (!(c->p & P_C)));
            c->cycles += 2;
            break;
        case 0xB0:
            branch(c, (c->p & P_C));
            c->cycles += 2;
            break;
        case 0xD0:
            branch(c, (!(c->p & P_Z)));
            c->cycles += 2;
            break;
        case 0xF0:
            branch(c, (c->p & P_Z));
            c->cycles += 2;
            break;
        // ---- ジャンプ・割り込み ----
        case 0x4C:
            c->pc = abs_(c);
            c->cycles += 3;
            break;
        case 0x6C: {
            const uint16_t p = abs_(c);
            c->pc = (uint16_t)(RD(p) |
                               (RD((uint16_t)((p & 0xFF00) | ((p + 1) & 0xFF)))
                                << 8));
            c->cycles += 5;
        } break;
        case 0x20: { // 実機の順: 下の桁を読む -> 戻り番地を積む -> 上の桁を読む（スタックが自分の引数に重なると、積んだ値を読む）
            const uint8_t lo = FETCH();
            const uint16_t r = c->pc;
            push(c, (uint8_t)(r >> 8));
            push(c, (uint8_t)r);
            c->pc = (uint16_t)(lo | (RD(r) << 8));
            c->cycles += 6;
        } break;
        case 0x60: {
            const uint8_t lo = pull(c);
            const uint8_t hi = pull(c);
            c->pc = (uint16_t)((lo | (hi << 8)) + 1);
            c->cycles += 6;
        } break;
        case 0x40: {
            const uint8_t v = pull(c);
            c->p = (uint8_t)((v & (~P_B)) | P_U);
            const uint8_t lo = pull(c);
            const uint8_t hi = pull(c);
            c->pc = (uint16_t)(lo | (hi << 8));
            c->cycles += 6;
        } break;
        case 0x00:
            c->pc++;
            push(c, (uint8_t)(c->pc >> 8));
            push(c, (uint8_t)c->pc);
            push(c, (uint8_t)((c->p | P_B) | P_U));
            c->p |= P_I;
            c->pc = (uint16_t)(RD(0xFFFE) | (RD(0xFFFF) << 8));
            c->cycles += 7;
            break;
        // ---- スタック ----
        case 0x08:
            push(c, (uint8_t)((c->p | P_B) | P_U));
            c->cycles += 3;
            break;
        case 0x28: {
            const uint8_t v = pull(c);
            c->p = (uint8_t)((v & (~P_B)) | P_U);
            c->cycles += 4;
        } break;
        case 0x48:
            push(c, c->a);
            c->cycles += 3;
            break;
        case 0x68:
            c->a = pull(c);
            nz(c, c->a);
            c->cycles += 4;
            break;
        // ---- フラグ ----
        case 0x18:
            c->p &= (uint8_t)(~P_C);
            c->cycles += 2;
            break;
        case 0x38:
            c->p |= P_C;
            c->cycles += 2;
            break;
        case 0x58:
            c->p &= (uint8_t)(~P_I);
            c->cycles += 2;
            break;
        case 0x78:
            c->p |= P_I;
            c->cycles += 2;
            break;
        case 0xB8:
            c->p &= (uint8_t)(~P_V);
            c->cycles += 2;
            break;
        case 0xD8:
            c->p &= (uint8_t)(~P_D);
            c->cycles += 2;
            break;
        case 0xF8:
            c->p |= P_D;
            c->cycles += 2;
            break;
        // ---- 転送 ----
        case 0xAA:
            c->x = c->a;
            nz(c, c->x);
            c->cycles += 2;
            break;
        case 0x8A:
            c->a = c->x;
            nz(c, c->a);
            c->cycles += 2;
            break;
        case 0xA8:
            c->y = c->a;
            nz(c, c->y);
            c->cycles += 2;
            break;
        case 0x98:
            c->a = c->y;
            nz(c, c->a);
            c->cycles += 2;
            break;
        case 0xBA:
            c->x = c->sp;
            nz(c, c->x);
            c->cycles += 2;
            break;
        case 0x9A:
            c->sp = c->x;
            c->cycles += 2;
            break;
        case 0xE8:
            c->x++;
            nz(c, c->x);
            c->cycles += 2;
            break;
        case 0xC8:
            c->y++;
            nz(c, c->y);
            c->cycles += 2;
            break;
        case 0xCA:
            c->x--;
            nz(c, c->x);
            c->cycles += 2;
            break;
        case 0x88:
            c->y--;
            nz(c, c->y);
            c->cycles += 2;
            break;
        // ---- NOP ----
        case 0xEA:
            c->cycles += 2;
            break;
        case 0x1A:
        case 0x3A:
        case 0x5A:
        case 0x7A:
        case 0xDA:
        case 0xFA:
            c->cycles += 2;
            break;
        case 0x80:
        case 0x82:
        case 0x89:
        case 0xC2:
        case 0xE2:
            (void)FETCH();
            c->cycles += 2;
            break;
        case 0x04:
        case 0x44:
        case 0x64:
            (void)zp(c);
            c->cycles += 3;
            break;
        case 0x14:
        case 0x34:
        case 0x54:
        case 0x74:
        case 0xD4:
        case 0xF4:
            (void)zpx(c);
            c->cycles += 4;
            break;
        case 0x0C:
            (void)abs_(c);
            c->cycles += 4;
            break;
        case 0x1C:
        case 0x3C:
        case 0x5C:
        case 0x7C:
        case 0xDC:
        case 0xFC:
            (void)absx(c, (&cross));
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        // ---- 非公開: LAX ----
        case 0xA7:
            c->a = ((c->x = RD(zp(c))));
            nz(c, c->a);
            c->cycles += 3;
            break;
        case 0xB7:
            c->a = ((c->x = RD(zpy(c))));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0xAF:
            c->a = ((c->x = RD(abs_(c))));
            nz(c, c->a);
            c->cycles += 4;
            break;
        case 0xBF:
            a = absy(c, (&cross));
            c->a = ((c->x = RD(a)));
            nz(c, c->a);
            c->cycles += ((4 + (cross ? 1 : 0)));
            break;
        case 0xA3:
            c->a = ((c->x = RD(indx(c))));
            nz(c, c->a);
            c->cycles += 6;
            break;
        case 0xB3:
            a = indy(c, (&cross));
            c->a = ((c->x = RD(a)));
            nz(c, c->a);
            c->cycles += ((5 + (cross ? 1 : 0)));
            break;
        // ---- 非公開: SAX ----
        case 0x87:
            WR(zp(c), (uint8_t)(c->a & c->x));
            c->cycles += 3;
            break;
        case 0x97:
            WR(zpy(c), (uint8_t)(c->a & c->x));
            c->cycles += 4;
            break;
        case 0x8F:
            WR(abs_(c), (uint8_t)(c->a & c->x));
            c->cycles += 4;
            break;
        case 0x83:
            WR(indx(c), (uint8_t)(c->a & c->x));
            c->cycles += 6;
            break;
        // ---- 非公開: DCP ----
        case 0xC7:
            a = zp(c);
            dec_v(c, a);
            cmp_(c, c->a, RD(a));
            c->cycles += 5;
            break;
        case 0xD7:
            a = zpx(c);
            dec_v(c, a);
            cmp_(c, c->a, RD(a));
            c->cycles += 6;
            break;
        case 0xCF:
            a = abs_(c);
            dec_v(c, a);
            cmp_(c, c->a, RD(a));
            c->cycles += 6;
            break;
        case 0xDF:
            a = absx(c, (&cross));
            dec_v(c, a);
            cmp_(c, c->a, RD(a));
            c->cycles += 7;
            break;
        case 0xDB:
            a = absy(c, (&cross));
            dec_v(c, a);
            cmp_(c, c->a, RD(a));
            c->cycles += 7;
            break;
        case 0xC3:
            a = indx(c);
            dec_v(c, a);
            cmp_(c, c->a, RD(a));
            c->cycles += 8;
            break;
        case 0xD3:
            a = indy(c, (&cross));
            dec_v(c, a);
            cmp_(c, c->a, RD(a));
            c->cycles += 8;
            break;
        // ---- 非公開: ISC ----
        case 0xE7:
            a = zp(c);
            inc_v(c, a);
            sbc(c, RD(a));
            c->cycles += 5;
            break;
        case 0xF7:
            a = zpx(c);
            inc_v(c, a);
            sbc(c, RD(a));
            c->cycles += 6;
            break;
        case 0xEF:
            a = abs_(c);
            inc_v(c, a);
            sbc(c, RD(a));
            c->cycles += 6;
            break;
        case 0xFF:
            a = absx(c, (&cross));
            inc_v(c, a);
            sbc(c, RD(a));
            c->cycles += 7;
            break;
        case 0xFB:
            a = absy(c, (&cross));
            inc_v(c, a);
            sbc(c, RD(a));
            c->cycles += 7;
            break;
        case 0xE3:
            a = indx(c);
            inc_v(c, a);
            sbc(c, RD(a));
            c->cycles += 8;
            break;
        case 0xF3:
            a = indy(c, (&cross));
            inc_v(c, a);
            sbc(c, RD(a));
            c->cycles += 8;
            break;
        // ---- 非公開: SLO / RLA / SRE / RRA ----
        case 0x07:
            a = zp(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, (uint8_t)(v << 1));
                c->a |= (uint8_t)(v << 1);
                nz(c, c->a);
            }
            c->cycles += 5;
            break;
        case 0x17:
            a = zpx(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, (uint8_t)(v << 1));
                c->a |= (uint8_t)(v << 1);
                nz(c, c->a);
            }
            c->cycles += 6;
            break;
        case 0x0F:
            a = abs_(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, (uint8_t)(v << 1));
                c->a |= (uint8_t)(v << 1);
                nz(c, c->a);
            }
            c->cycles += 6;
            break;
        case 0x1F:
            a = absx(c, (&cross));
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, (uint8_t)(v << 1));
                c->a |= (uint8_t)(v << 1);
                nz(c, c->a);
            }
            c->cycles += 7;
            break;
        case 0x1B:
            a = absy(c, (&cross));
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, (uint8_t)(v << 1));
                c->a |= (uint8_t)(v << 1);
                nz(c, c->a);
            }
            c->cycles += 7;
            break;
        case 0x03:
            a = indx(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, (uint8_t)(v << 1));
                c->a |= (uint8_t)(v << 1);
                nz(c, c->a);
            }
            c->cycles += 8;
            break;
        case 0x13:
            a = indy(c, (&cross));
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, (uint8_t)(v << 1));
                c->a |= (uint8_t)(v << 1);
                nz(c, c->a);
            }
            c->cycles += 8;
            break;
        case 0x27:
            a = zp(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, t);
                c->a &= t;
                nz(c, c->a);
            }
            c->cycles += 5;
            break;
        case 0x37:
            a = zpx(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, t);
                c->a &= t;
                nz(c, c->a);
            }
            c->cycles += 6;
            break;
        case 0x2F:
            a = abs_(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, t);
                c->a &= t;
                nz(c, c->a);
            }
            c->cycles += 6;
            break;
        case 0x3F:
            a = absx(c, (&cross));
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, t);
                c->a &= t;
                nz(c, c->a);
            }
            c->cycles += 7;
            break;
        case 0x3B:
            a = absy(c, (&cross));
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, t);
                c->a &= t;
                nz(c, c->a);
            }
            c->cycles += 7;
            break;
        case 0x23:
            a = indx(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, t);
                c->a &= t;
                nz(c, c->a);
            }
            c->cycles += 8;
            break;
        case 0x33:
            a = indy(c, (&cross));
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v << 1) | (c->p & P_C));
                c->p = (((c->p & (~P_C)) | ((v >> 7) & 1)));
                WR(a, t);
                c->a &= t;
                nz(c, c->a);
            }
            c->cycles += 8;
            break;
        case 0x47:
            a = zp(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, (uint8_t)(v >> 1));
                c->a ^= (uint8_t)(v >> 1);
                nz(c, c->a);
            }
            c->cycles += 5;
            break;
        case 0x57:
            a = zpx(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, (uint8_t)(v >> 1));
                c->a ^= (uint8_t)(v >> 1);
                nz(c, c->a);
            }
            c->cycles += 6;
            break;
        case 0x4F:
            a = abs_(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, (uint8_t)(v >> 1));
                c->a ^= (uint8_t)(v >> 1);
                nz(c, c->a);
            }
            c->cycles += 6;
            break;
        case 0x5F:
            a = absx(c, (&cross));
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, (uint8_t)(v >> 1));
                c->a ^= (uint8_t)(v >> 1);
                nz(c, c->a);
            }
            c->cycles += 7;
            break;
        case 0x5B:
            a = absy(c, (&cross));
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, (uint8_t)(v >> 1));
                c->a ^= (uint8_t)(v >> 1);
                nz(c, c->a);
            }
            c->cycles += 7;
            break;
        case 0x43:
            a = indx(c);
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, (uint8_t)(v >> 1));
                c->a ^= (uint8_t)(v >> 1);
                nz(c, c->a);
            }
            c->cycles += 8;
            break;
        case 0x53:
            a = indy(c, (&cross));
            {
                const uint8_t v = RD(a);
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, (uint8_t)(v >> 1));
                c->a ^= (uint8_t)(v >> 1);
                nz(c, c->a);
            }
            c->cycles += 8;
            break;
        case 0x67:
            a = zp(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, t);
                adc(c, t);
            }
            c->cycles += 5;
            break;
        case 0x77:
            a = zpx(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, t);
                adc(c, t);
            }
            c->cycles += 6;
            break;
        case 0x6F:
            a = abs_(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, t);
                adc(c, t);
            }
            c->cycles += 6;
            break;
        case 0x7F:
            a = absx(c, (&cross));
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, t);
                adc(c, t);
            }
            c->cycles += 7;
            break;
        case 0x7B:
            a = absy(c, (&cross));
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, t);
                adc(c, t);
            }
            c->cycles += 7;
            break;
        case 0x63:
            a = indx(c);
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, t);
                adc(c, t);
            }
            c->cycles += 8;
            break;
        case 0x73:
            a = indy(c, (&cross));
            {
                const uint8_t v = RD(a);
                const uint8_t t = (uint8_t)((v >> 1) | ((c->p & P_C) << 7));
                c->p = (((c->p & (~P_C)) | (v & 1)));
                WR(a, t);
                adc(c, t);
            }
            c->cycles += 8;
            break;
        // ---- 非公開: ANC / ALR / ARR / SBX ----
        case 0x0B:
        case 0x2B:
            c->a &= FETCH();
            nz(c, c->a);
            c->p = (((c->p & (~P_C)) | ((c->a >> 7) & 1)));
            c->cycles += 2;
            break;
        case 0x4B:
            c->a &= FETCH();
            c->p = (((c->p & (~P_C)) | (c->a & 1)));
            c->a >>= 1;
            nz(c, c->a);
            c->cycles += 2;
            break;
        case 0x6B:
            arr(c, FETCH());
            c->cycles += 2;
            break;
        case 0xCB: {
            const uint8_t m = FETCH();
            const uint8_t t = (uint8_t)((c->a & c->x) - m);
            c->p = (((c->p & (~P_C)) | (((c->a & c->x) >= m) ? P_C : 0)));
            c->x = t;
            nz(c, c->x);
            c->cycles += 2;
        } break;
        // ---- 非公開の「不安定」な命令（2026-11-22、SingleStepTests の決まりに合わせた。魔法の定数は 0xEE）----
        case 0x8B:
            c->a = (uint8_t)(((c->a | 0xEE) & c->x) & FETCH());
            nz(c, c->a);
            c->cycles += 2;
            break; // ANE
        case 0xAB:
            c->a = ((c->x = (uint8_t)((c->a | 0xEE) & FETCH())));
            nz(c, c->a);
            c->cycles += 2;
            break; // LXA
        case 0x9F: {
            const uint16_t b = abs_(c);
            sh_store(c, b, c->y, (uint8_t)(c->a & c->x));
            c->cycles += 5;
        } break; // SHA abs,Y
        case 0x93: {
            const uint8_t za = FETCH();
            const uint16_t b =
                (uint16_t)(RD(za) |
                           (RD((uint8_t)(za + 1))
                            << 8)); // za: 関数 zp() と同じ名前にしない（2026-11-28、cppcheck）
            sh_store(c, b, c->y, (uint8_t)(c->a & c->x));
            c->cycles += 6;
        } break; // SHA (zp),Y
        case 0x9E: {
            const uint16_t b = abs_(c);
            sh_store(c, b, c->y, c->x);
            c->cycles += 5;
        } break; // SHX abs,Y
        case 0x9C: {
            const uint16_t b = abs_(c);
            sh_store(c, b, c->x, c->y);
            c->cycles += 5;
        } break; // SHY abs,X
        case 0x9B: {
            const uint16_t b = abs_(c);
            c->sp = (uint8_t)(c->a & c->x);
            sh_store(c, b, c->y, c->sp);
            c->cycles += 5;
        } break; // TAS
        case 0xBB: {
            a = absy(c, (&cross));
            const uint8_t v = (uint8_t)(RD(a) & c->sp);
            c->a = ((c->x = ((c->sp = v))));
            nz(c, v);
            c->cycles += ((4u + (cross ? 1u : 0u)));
        } break; // LAS
        // ---- JAM ----
        case 0x02:
        case 0x12:
        case 0x22:
        case 0x32:
        case 0x42:
        case 0x52:
        case 0x62:
        case 0x72:
        case 0x92:
        case 0xB2:
        case 0xD2:
        case 0xF2:
            c->jam = true;
            break;
        default:
            c->jam = true;
            break;
        }
        if (c->jam)
            break;
    }
    return (uint32_t)(c->cycles - start);
}
