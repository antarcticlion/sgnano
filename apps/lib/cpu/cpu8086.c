// 8086 / 80186 / NEC V30 の共通 CPU 部品（2026-12-06、SPEC_sidplay.md
// §5.2.1）。
//
// 1 つのコアで CPU8086_MODEL_8086 / CPU8086_MODEL_80186 / CPU8086_MODEL_V30 を
// 切り替える。V30 の 8080 エミュレーションモード（BRKEM / RETEM /
// CALLN）も内蔵。
#include "cpu8086.h"

// パリティ表（下位 8 ビットの 1 の個数が偶数なら 1）
static const uint8_t k_parity[256] = {
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0,
    0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0,
    1, 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1, 0, 0, 1};

static uint8_t default_io_read(void *ctx, uint16_t port) {
  (void)ctx;
  (void)port;
  return 0xFFu;
}

static void default_io_write(void *ctx, uint16_t port, uint8_t v) {
  (void)ctx;
  (void)port;
  (void)v;
}

static inline bool is_pm(const cpu8086_t *c) {
  return (((c->model == CPU8086_MODEL_80286) &&
           ((c->msw & CPU80286_MSW_PE) != 0u)));
}

static inline uint16_t flags_mask(const cpu8086_t *c, uint16_t f) {
  if ((c->model == CPU8086_MODEL_V30)) {
    return (uint16_t)((f & 0x8FD5u) | 0x7002u);
  }
  if ((c->model == CPU8086_MODEL_80286)) {
    uint16_t mask = ((is_pm(c) ? 0x7FD5u : 0x0FD5u));
    return (uint16_t)((f & mask) | 0x0002u);
  }
  return (uint16_t)((f & 0x0FD5u) | 0xF002u);
}

static inline uint8_t get_r8(const cpu8086_t *c, uint8_t r) {
  uint16_t v = c->regs[(r & 3u)];
  return (uint8_t)(((r & 4u) != 0u) ? (v >> 8) : (v & 0xFFu));
}

static inline void set_r8(cpu8086_t *c, uint8_t r, uint8_t v) {
  uint16_t *p = (&c->regs[(r & 3u)]);
  if (((r & 4u) != 0u)) {
    *p = (uint16_t)(((*p) & 0x00FFu) | ((uint16_t)v << 8));
  } else {
    *p = (uint16_t)(((*p) & 0xFF00u) | (uint16_t)v);
  }
}

static inline uint32_t seg_phys(const cpu8086_t *c, int sr, uint16_t off) {
  if ((c->model == CPU8086_MODEL_80286)) {
    return (((c->seg_base[sr] + (uint32_t)off) & c->addr_mask));
  }
  return (((((uint32_t)c->sregs[sr] << 4) + (uint32_t)off) & 0xFFFFFu));
}

static inline uint8_t rd8_sreg(cpu8086_t *c, int sr, uint16_t off) {
  return cpu8086_rd(c, seg_phys(c, sr, off));
}

static inline void wr8_sreg(cpu8086_t *c, int sr, uint16_t off, uint8_t v) {
  cpu8086_wr(c, seg_phys(c, sr, off), v);
}

static inline uint16_t rd16_sreg(cpu8086_t *c, int sr, uint16_t off) {
  uint8_t lo = rd8_sreg(c, sr, off);
  uint8_t hi = rd8_sreg(c, sr, (uint16_t)(off + 1u));
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline void wr16_sreg(cpu8086_t *c, int sr, uint16_t off, uint16_t v) {
  wr8_sreg(c, sr, off, (uint8_t)(v & 0xFFu));
  wr8_sreg(c, sr, (uint16_t)(off + 1u), (uint8_t)(v >> 8));
}

static inline uint16_t rd16_phys(cpu8086_t *c, uint32_t pa) {
  uint8_t lo = cpu8086_rd(c, pa);
  uint8_t hi = cpu8086_rd(c, (pa + 1u));
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline uint8_t rd8_seg(cpu8086_t *c, uint16_t seg, uint16_t off) {
  return cpu8086_rd(c, cpu8086_phys(seg, off));
}

static inline void wr8_seg(cpu8086_t *c, uint16_t seg, uint16_t off,
                           uint8_t v) {
  cpu8086_wr(c, cpu8086_phys(seg, off), v);
}

static inline uint16_t rd16_seg(cpu8086_t *c, uint16_t seg, uint16_t off) {
  uint8_t lo = rd8_seg(c, seg, off);
  uint8_t hi = rd8_seg(c, seg, (uint16_t)(off + 1u));
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline void wr16_seg(cpu8086_t *c, uint16_t seg, uint16_t off,
                            uint16_t v) {
  wr8_seg(c, seg, off, (uint8_t)(v & 0xFFu));
  wr8_seg(c, seg, (uint16_t)(off + 1u), (uint8_t)(v >> 8));
}

static inline uint8_t fetch8(cpu8086_t *c) {
  uint8_t v = rd8_sreg(c, CPU8086_CS, c->ip);
  c->ip = (uint16_t)(c->ip + 1u);
  return v;
}

static inline uint16_t fetch16(cpu8086_t *c) {
  uint8_t lo = fetch8(c);
  uint8_t hi = fetch8(c);
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline void push16(cpu8086_t *c, uint16_t v) {
  c->regs[CPU8086_SP] = (uint16_t)(c->regs[CPU8086_SP] - 2u);
  wr16_sreg(c, CPU8086_SS, c->regs[CPU8086_SP], v);
}

static inline uint16_t pop16(cpu8086_t *c) {
  uint16_t v = rd16_sreg(c, CPU8086_SS, c->regs[CPU8086_SP]);
  c->regs[CPU8086_SP] = (uint16_t)(c->regs[CPU8086_SP] + 2u);
  return v;
}

static inline uint8_t io_rd8(cpu8086_t *c, uint16_t port) {
  return c->io_read(c->ctx, port);
}

static inline uint16_t io_rd16(cpu8086_t *c, uint16_t port) {
  uint8_t lo = c->io_read(c->ctx, port);
  uint8_t hi = c->io_read(c->ctx, (uint16_t)(port + 1u));
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline void io_wr8(cpu8086_t *c, uint16_t port, uint8_t v) {
  c->io_write(c->ctx, port, v);
}

static inline void io_wr16(cpu8086_t *c, uint16_t port, uint16_t v) {
  c->io_write(c->ctx, port, (uint8_t)(v & 0xFFu));
  c->io_write(c->ctx, (uint16_t)(port + 1u), (uint8_t)(v >> 8));
}

static inline void set_szp8(cpu8086_t *c, uint8_t r) {
  uint16_t f =
      (uint16_t)(c->flags & (~((CPU8086_SF | CPU8086_ZF) | CPU8086_PF)));
  if (((r & 0x80u) != 0u)) {
    f |= CPU8086_SF;
  }
  if ((r == 0u)) {
    f |= CPU8086_ZF;
  }
  if ((k_parity[r] != 0u)) {
    f |= CPU8086_PF;
  }
  c->flags = f;
}

static inline void set_szp16(cpu8086_t *c, uint16_t r) {
  uint16_t f =
      (uint16_t)(c->flags & (~((CPU8086_SF | CPU8086_ZF) | CPU8086_PF)));
  if (((r & 0x8000u) != 0u)) {
    f |= CPU8086_SF;
  }
  if ((r == 0u)) {
    f |= CPU8086_ZF;
  }
  if ((k_parity[(r & 0xFFu)] != 0u)) {
    f |= CPU8086_PF;
  }
  c->flags = f;
}

static inline void set_flag(cpu8086_t *c, uint16_t mask, bool on) {
  if (on) {
    c->flags |= mask;
  } else {
    c->flags = (uint16_t)(c->flags & (~mask));
  }
}

// 80286 デスクリプタ読み取り（GDT / LDT から 8 バイト取得）
static bool read_desc286(cpu8086_t *c, uint16_t sel, uint32_t *base,
                         uint16_t *limit, uint8_t *access) {
  uint32_t idx = (uint32_t)(sel & 0xFFF8u);
  uint32_t tbl_base;
  uint16_t tbl_limit;
  uint32_t addr;
  if (((sel & 4u) != 0u)) { // TI=1 -> LDT
    if (((c->ldtr & 0xFFF8u) == 0u)) {
      return false;
    }
    tbl_base = c->ldtr_base;
    tbl_limit = c->ldtr_limit;
  } else { // TI=0 -> GDT
    if ((idx == 0u)) {
      return false;
    }
    tbl_base = c->gdtr_base;
    tbl_limit = c->gdtr_limit;
  }
  if (((idx + 7u) > (uint32_t)tbl_limit)) {
    return false;
  }
  addr = (((tbl_base + idx) & c->addr_mask));
  *limit = rd16_phys(c, addr);
  *base = (((uint32_t)rd16_phys(c, (addr + 2u)) |
            ((uint32_t)cpu8086_rd(c, (addr + 4u)) << 16)));
  *access = cpu8086_rd(c, (addr + 5u));
  return true;
}

static void raise_int_ex(cpu8086_t *c, uint8_t vec, bool has_err,
                         uint16_t err_code);

static bool load_seg(cpu8086_t *c, int sr, uint16_t sel) {
  if ((!is_pm(c))) {
    c->sregs[sr] = sel;
    c->seg_base[sr] = (((uint32_t)sel << 4));
    c->seg_limit[sr] = 0xFFFFu;
    c->seg_access[sr] = (((sr == CPU8086_CS) ? 0x9Bu : 0x93u));
    return true;
  }
  // 80286 プロテクトモード: DS / ES にヌルセレクタはロード可
  if ((((sel & 0xFFFCu) == 0u) && ((sr == CPU8086_DS) || (sr == CPU8086_ES)))) {
    c->sregs[sr] = sel;
    c->seg_base[sr] = 0u;
    c->seg_limit[sr] = 0u;
    c->seg_access[sr] = 0u;
    return true;
  }
  uint32_t base = 0u;
  uint16_t limit = 0u;
  uint8_t acc = 0u;
  if ((!read_desc286(c, sel, (&base), (&limit), (&acc)))) {
    raise_int_ex(c, 13u, true, (uint16_t)(sel & 0xFFF8u));
    return false;
  }
  if (((acc & 0x80u) == 0u)) { // P=0 (Not Present)
    uint8_t exc = (((sr == CPU8086_SS) ? 12u : 11u));
    raise_int_ex(c, exc, true, (uint16_t)(sel & 0xFFF8u));
    return false;
  }
  if (((acc & 0x10u) == 0u)) { // 非コード/データセグメント
    raise_int_ex(c, 13u, true, (uint16_t)(sel & 0xFFF8u));
    return false;
  }
  c->sregs[sr] = sel;
  c->seg_base[sr] = base;
  c->seg_limit[sr] = limit;
  c->seg_access[sr] = acc;
  if ((sr == CPU8086_CS)) {
    c->cpl = (uint8_t)(sel & 3u);
  }
  return true;
}

static void raise_int_ex(cpu8086_t *c, uint8_t vec, bool has_err,
                         uint16_t err_code) {
  uint16_t new_ip;
  uint16_t new_cs;
  c->halted = false;
  if (is_pm(c)) {
    uint32_t off = (((uint32_t)vec * 8u));
    uint32_t addr;
    uint8_t acc;
    uint8_t type;
    if (((off + 7u) > (uint32_t)c->idtr_limit)) {
      c->jam = true;
      return;
    }
    addr = (((c->idtr_base + off) & c->addr_mask));
    new_ip = rd16_phys(c, addr);
    new_cs = rd16_phys(c, (addr + 2u));
    acc = cpu8086_rd(c, (addr + 5u));
    type = (uint8_t)(acc & 0x0Fu);
    if ((((acc & 0x80u) == 0u) || ((type != 6u) && (type != 7u)))) {
      c->jam = true;
      return;
    }
    push16(c, flags_mask(c, c->flags));
    push16(c, c->sregs[CPU8086_CS]);
    push16(c, c->ip);
    if (has_err) {
      push16(c, err_code);
    }
    c->flags = (uint16_t)(c->flags & (~CPU8086_TF));
    if ((type == 6u)) { // 286 割り込みゲートは IF をクリア
      c->flags = (uint16_t)(c->flags & (~CPU8086_IF));
    }
    if (load_seg(c, CPU8086_CS, new_cs)) {
      c->ip = new_ip;
    }
    return;
  }
  push16(c, flags_mask(c, c->flags));
  push16(c, c->sregs[CPU8086_CS]);
  push16(c, c->ip);
  c->flags = (uint16_t)(c->flags & (~(CPU8086_IF | CPU8086_TF)));
  if ((c->model == CPU8086_MODEL_V30)) {
    c->flags |= CPU8086_MD;
  }
  uint32_t ivt = (((c->model == CPU8086_MODEL_80286) ? c->idtr_base : 0u));
  new_ip = rd16_phys(c, ((ivt + ((uint32_t)vec * 4u)) & c->addr_mask));
  new_cs = rd16_phys(c, (((ivt + ((uint32_t)vec * 4u)) + 2u) & c->addr_mask));
  c->ip = new_ip;
  (void)load_seg(c, CPU8086_CS, new_cs);
}

static void raise_int(cpu8086_t *c, uint8_t vec) {
  raise_int_ex(c, vec, false, 0u);
}

// ModR/M デコード結果
typedef struct {
  uint8_t mod;
  uint8_t reg;
  uint8_t rm;
  bool is_reg;
  int sreg;
  uint16_t off;
} modrm_t;

static void decode_modrm(cpu8086_t *c, int seg_ov, modrm_t *m) {
  uint8_t b = fetch8(c);
  int def_seg = CPU8086_DS;
  uint16_t off = 0u;
  m->mod = (uint8_t)((b >> 6) & 3u);
  m->reg = (uint8_t)((b >> 3) & 7u);
  m->rm = (uint8_t)(b & 7u);
  if ((m->mod == 3u)) {
    m->is_reg = true;
    m->sreg = CPU8086_DS;
    m->off = 0u;
    return;
  }
  m->is_reg = false;
  if (((m->mod == 0u) && (m->rm == 6u))) {
    off = fetch16(c);
  } else {
    switch (m->rm) {
    case 0:
      off = (uint16_t)(c->regs[CPU8086_BX] + c->regs[CPU8086_SI]);
      break;
    case 1:
      off = (uint16_t)(c->regs[CPU8086_BX] + c->regs[CPU8086_DI]);
      break;
    case 2:
      off = (uint16_t)(c->regs[CPU8086_BP] + c->regs[CPU8086_SI]);
      def_seg = CPU8086_SS;
      break;
    case 3:
      off = (uint16_t)(c->regs[CPU8086_BP] + c->regs[CPU8086_DI]);
      def_seg = CPU8086_SS;
      break;
    case 4:
      off = c->regs[CPU8086_SI];
      break;
    case 5:
      off = c->regs[CPU8086_DI];
      break;
    case 6:
      off = c->regs[CPU8086_BP];
      def_seg = CPU8086_SS;
      break;
    default:
      off = c->regs[CPU8086_BX];
      break;
    }
    if ((m->mod == 1u)) {
      int8_t d8 = (int8_t)fetch8(c);
      off = (uint16_t)(off + (uint16_t)(int16_t)d8);
    } else if ((m->mod == 2u)) {
      off = (uint16_t)(off + fetch16(c));
    }
  }
  m->sreg = (((seg_ov >= 0) ? seg_ov : def_seg));
  m->off = off;
}

static inline uint8_t read_rm8(cpu8086_t *c, const modrm_t *m) {
  if (m->is_reg) {
    return get_r8(c, m->rm);
  }
  return rd8_sreg(c, m->sreg, m->off);
}

static inline void write_rm8(cpu8086_t *c, const modrm_t *m, uint8_t v) {
  if (m->is_reg) {
    set_r8(c, m->rm, v);
  } else {
    wr8_sreg(c, m->sreg, m->off, v);
  }
}

static inline uint16_t read_rm16(cpu8086_t *c, const modrm_t *m) {
  if (m->is_reg) {
    return c->regs[m->rm];
  }
  return rd16_sreg(c, m->sreg, m->off);
}

static inline void write_rm16(cpu8086_t *c, const modrm_t *m, uint16_t v) {
  if (m->is_reg) {
    c->regs[m->rm] = v;
  } else {
    wr16_sreg(c, m->sreg, m->off, v);
  }
}

// 8 ビット ALU（op: 0=ADD 1=OR 2=ADC 3=SBB 4=AND 5=SUB 6=XOR 7=CMP）
static uint8_t alu8(cpu8086_t *c, uint8_t op, uint8_t a, uint8_t b) {
  uint32_t cf_in = ((((c->flags & CPU8086_CF) != 0u) ? 1u : 0u));
  uint32_t res = 0u;
  uint8_t r8;
  switch (op) {
  case 0: // ADD
    res = (((uint32_t)a + (uint32_t)b));
    r8 = (uint8_t)res;
    set_flag(c, CPU8086_CF, (res > 0xFFu));
    set_flag(c, CPU8086_OF, ((((a ^ r8) & (b ^ r8)) & 0x80u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r8) & 0x10u) != 0u));
    set_szp8(c, r8);
    return r8;
  case 1: // OR
    r8 = (uint8_t)(a | b);
    set_flag(c, ((CPU8086_CF | CPU8086_OF) | CPU8086_AF), false);
    set_szp8(c, r8);
    return r8;
  case 2: // ADC
    res = ((((uint32_t)a + (uint32_t)b) + cf_in));
    r8 = (uint8_t)res;
    set_flag(c, CPU8086_CF, (res > 0xFFu));
    set_flag(c, CPU8086_OF, ((((a ^ r8) & (b ^ r8)) & 0x80u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r8) & 0x10u) != 0u));
    set_szp8(c, r8);
    return r8;
  case 3: // SBB
    res = ((((uint32_t)a - (uint32_t)b) - cf_in));
    r8 = (uint8_t)res;
    set_flag(c, CPU8086_CF, ((res & 0x100u) != 0u));
    set_flag(c, CPU8086_OF, ((((a ^ b) & (a ^ r8)) & 0x80u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r8) & 0x10u) != 0u));
    set_szp8(c, r8);
    return r8;
  case 4: // AND
    r8 = (uint8_t)(a & b);
    set_flag(c, ((CPU8086_CF | CPU8086_OF) | CPU8086_AF), false);
    set_szp8(c, r8);
    return r8;
  case 5: // SUB
  case 7: // CMP
    res = (((uint32_t)a - (uint32_t)b));
    r8 = (uint8_t)res;
    set_flag(c, CPU8086_CF, ((res & 0x100u) != 0u));
    set_flag(c, CPU8086_OF, ((((a ^ b) & (a ^ r8)) & 0x80u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r8) & 0x10u) != 0u));
    set_szp8(c, r8);
    return (((op == 7u) ? a : r8));
  default: // XOR (6)
    r8 = (uint8_t)(a ^ b);
    set_flag(c, ((CPU8086_CF | CPU8086_OF) | CPU8086_AF), false);
    set_szp8(c, r8);
    return r8;
  }
}

// 16 ビット ALU
static uint16_t alu16(cpu8086_t *c, uint8_t op, uint16_t a, uint16_t b) {
  uint32_t cf_in = ((((c->flags & CPU8086_CF) != 0u) ? 1u : 0u));
  uint32_t res = 0u;
  uint16_t r16;
  switch (op) {
  case 0: // ADD
    res = (((uint32_t)a + (uint32_t)b));
    r16 = (uint16_t)res;
    set_flag(c, CPU8086_CF, (res > 0xFFFFu));
    set_flag(c, CPU8086_OF, ((((a ^ r16) & (b ^ r16)) & 0x8000u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r16) & 0x10u) != 0u));
    set_szp16(c, r16);
    return r16;
  case 1: // OR
    r16 = (uint16_t)(a | b);
    set_flag(c, ((CPU8086_CF | CPU8086_OF) | CPU8086_AF), false);
    set_szp16(c, r16);
    return r16;
  case 2: // ADC
    res = ((((uint32_t)a + (uint32_t)b) + cf_in));
    r16 = (uint16_t)res;
    set_flag(c, CPU8086_CF, (res > 0xFFFFu));
    set_flag(c, CPU8086_OF, ((((a ^ r16) & (b ^ r16)) & 0x8000u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r16) & 0x10u) != 0u));
    set_szp16(c, r16);
    return r16;
  case 3: // SBB
    res = ((((uint32_t)a - (uint32_t)b) - cf_in));
    r16 = (uint16_t)res;
    set_flag(c, CPU8086_CF, ((res & 0x10000u) != 0u));
    set_flag(c, CPU8086_OF, ((((a ^ b) & (a ^ r16)) & 0x8000u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r16) & 0x10u) != 0u));
    set_szp16(c, r16);
    return r16;
  case 4: // AND
    r16 = (uint16_t)(a & b);
    set_flag(c, ((CPU8086_CF | CPU8086_OF) | CPU8086_AF), false);
    set_szp16(c, r16);
    return r16;
  case 5: // SUB
  case 7: // CMP
    res = (((uint32_t)a - (uint32_t)b));
    r16 = (uint16_t)res;
    set_flag(c, CPU8086_CF, ((res & 0x10000u) != 0u));
    set_flag(c, CPU8086_OF, ((((a ^ b) & (a ^ r16)) & 0x8000u) != 0u));
    set_flag(c, CPU8086_AF, ((((a ^ b) ^ r16) & 0x10u) != 0u));
    set_szp16(c, r16);
    return (((op == 7u) ? a : r16));
  default: // XOR (6)
    r16 = (uint16_t)(a ^ b);
    set_flag(c, ((CPU8086_CF | CPU8086_OF) | CPU8086_AF), false);
    set_szp16(c, r16);
    return r16;
  }
}

static uint8_t shift8(cpu8086_t *c, uint8_t op, uint8_t val, uint8_t cnt) {
  uint8_t i;
  uint8_t cf = ((((c->flags & CPU8086_CF) != 0u) ? 1u : 0u));
  uint8_t of = ((((c->flags & CPU8086_OF) != 0u) ? 1u : 0u));
  if ((c->model != CPU8086_MODEL_8086)) {
    cnt = (uint8_t)(cnt & 0x1Fu);
  }
  if ((cnt == 0u)) {
    return val;
  }
  for ((i = 0u); (i < cnt); (i++)) {
    switch (op) {
    case 0: // ROL
      cf = (uint8_t)((val >> 7) & 1u);
      val = (uint8_t)((val << 1) | cf);
      of = (uint8_t)(((val >> 7) ^ cf) & 1u);
      break;
    case 1: // ROR
      cf = (uint8_t)(val & 1u);
      val = (uint8_t)((val >> 1) | (cf << 7));
      of = (uint8_t)(((val >> 7) ^ (val >> 6)) & 1u);
      break;
    case 2: { // RCL
      uint8_t ncf = (uint8_t)((val >> 7) & 1u);
      val = (uint8_t)((val << 1) | cf);
      cf = ncf;
      of = (uint8_t)(((val >> 7) ^ cf) & 1u);
      break;
    }
    case 3: { // RCR
      uint8_t ncf = (uint8_t)(val & 1u);
      val = (uint8_t)((val >> 1) | (cf << 7));
      cf = ncf;
      of = (uint8_t)(((val >> 7) ^ (val >> 6)) & 1u);
      break;
    }
    case 4: // SHL / SAL
    case 6: // SETMO (8086) / SHL (186/V30)
      if (((op == 6u) && (c->model == CPU8086_MODEL_8086))) {
        val = 0xFFu;
        cf = 0u;
        of = 0u;
        set_flag(c, CPU8086_AF, false);
        set_flag(c, CPU8086_CF, false);
        set_flag(c, CPU8086_OF, false);
        set_szp8(c, val);
        return val;
      }
      cf = (uint8_t)((val >> 7) & 1u);
      val = (uint8_t)(val << 1);
      of = (uint8_t)(((val >> 7) ^ cf) & 1u);
      break;
    case 5: // SHR
      of = (uint8_t)((val >> 7) & 1u);
      cf = (uint8_t)(val & 1u);
      val = (uint8_t)(val >> 1);
      break;
    default: { // SAR (7)
      uint8_t msb = (uint8_t)(val & 0x80u);
      cf = (uint8_t)(val & 1u);
      val = (uint8_t)((val >> 1) | msb);
      of = 0u;
      break;
    }
    }
  }
  set_flag(c, CPU8086_CF, (cf != 0u));
  set_flag(c, CPU8086_OF, (of != 0u));
  if ((op >= 4u)) {
    set_flag(c, CPU8086_AF,
             (((op == 4u) || (op == 6u)) && ((val & 0x10u) != 0u)));
    set_szp8(c, val);
  }
  return val;
}

static uint16_t shift16(cpu8086_t *c, uint8_t op, uint16_t val, uint8_t cnt) {
  uint8_t i;
  uint16_t cf = ((((c->flags & CPU8086_CF) != 0u) ? 1u : 0u));
  uint16_t of = ((((c->flags & CPU8086_OF) != 0u) ? 1u : 0u));
  if ((c->model != CPU8086_MODEL_8086)) {
    cnt = (uint8_t)(cnt & 0x1Fu);
  }
  if ((cnt == 0u)) {
    return val;
  }
  for ((i = 0u); (i < cnt); (i++)) {
    switch (op) {
    case 0: // ROL
      cf = (uint16_t)((val >> 15) & 1u);
      val = (uint16_t)((val << 1) | cf);
      of = (uint16_t)(((val >> 15) ^ cf) & 1u);
      break;
    case 1: // ROR
      cf = (uint16_t)(val & 1u);
      val = (uint16_t)((val >> 1) | (cf << 15));
      of = (uint16_t)(((val >> 15) ^ (val >> 14)) & 1u);
      break;
    case 2: { // RCL
      uint16_t ncf = (uint16_t)((val >> 15) & 1u);
      val = (uint16_t)((val << 1) | cf);
      cf = ncf;
      of = (uint16_t)(((val >> 15) ^ cf) & 1u);
      break;
    }
    case 3: { // RCR
      uint16_t ncf = (uint16_t)(val & 1u);
      val = (uint16_t)((val >> 1) | (cf << 15));
      cf = ncf;
      of = (uint16_t)(((val >> 15) ^ (val >> 14)) & 1u);
      break;
    }
    case 4: // SHL / SAL
    case 6: // SETMO (8086) / SHL (186/V30)
      if (((op == 6u) && (c->model == CPU8086_MODEL_8086))) {
        val = 0xFFFFu;
        set_flag(c, CPU8086_AF, false);
        set_flag(c, CPU8086_CF, false);
        set_flag(c, CPU8086_OF, false);
        set_szp16(c, val);
        return val;
      }
      cf = (uint16_t)((val >> 15) & 1u);
      val = (uint16_t)(val << 1);
      of = (uint16_t)(((val >> 15) ^ cf) & 1u);
      break;
    case 5: // SHR
      of = (uint16_t)((val >> 15) & 1u);
      cf = (uint16_t)(val & 1u);
      val = (uint16_t)(val >> 1);
      break;
    default: { // SAR (7)
      uint16_t msb = (uint16_t)(val & 0x8000u);
      cf = (uint16_t)(val & 1u);
      val = (uint16_t)((val >> 1) | msb);
      of = 0u;
      break;
    }
    }
  }
  set_flag(c, CPU8086_CF, (cf != 0u));
  set_flag(c, CPU8086_OF, (of != 0u));
  if ((op >= 4u)) {
    set_flag(c, CPU8086_AF,
             (((op == 4u) || (op == 6u)) && ((val & 0x10u) != 0u)));
    set_szp16(c, val);
  }
  return val;
}

static bool eval_cc(const cpu8086_t *c, uint8_t cc) {
  bool cf = (((c->flags & CPU8086_CF) != 0u));
  bool pf = (((c->flags & CPU8086_PF) != 0u));
  bool zf = (((c->flags & CPU8086_ZF) != 0u));
  bool sf = (((c->flags & CPU8086_SF) != 0u));
  bool of = (((c->flags & CPU8086_OF) != 0u));
  bool cond = false;
  switch (((cc >> 1) & 7u)) {
  case 0:
    cond = of;
    break;
  case 1:
    cond = cf;
    break;
  case 2:
    cond = zf;
    break;
  case 3:
    cond = ((cf || zf));
    break;
  case 4:
    cond = sf;
    break;
  case 5:
    cond = pf;
    break;
  case 6:
    cond = ((sf != of));
    break;
  default:
    cond = ((zf || (sf != of)));
    break;
  }
  return ((((cc & 1u) != 0u) ? (!cond) : cond));
}

// ============================================================================
// NEC V30: 8080 エミュレーションモード（MD == 0）
// レジスタ対応: A=AL, B=CH, C=CL, D=DH, E=DL, H=BH, L=BL, SP=BP, PC=IP
// ============================================================================

static inline uint8_t i80_get_r(const cpu8086_t *c, uint8_t r) {
  switch ((r & 7u)) {
  case 0: // B = CH
    return (uint8_t)(c->regs[CPU8086_CX] >> 8);
  case 1: // C = CL
    return (uint8_t)(c->regs[CPU8086_CX] & 0xFFu);
  case 2: // D = DH
    return (uint8_t)(c->regs[CPU8086_DX] >> 8);
  case 3: // E = DL
    return (uint8_t)(c->regs[CPU8086_DX] & 0xFFu);
  case 4: // H = BH
    return (uint8_t)(c->regs[CPU8086_BX] >> 8);
  case 5: // L = BL
    return (uint8_t)(c->regs[CPU8086_BX] & 0xFFu);
  default: // A = AL (7)
    return (uint8_t)(c->regs[CPU8086_AX] & 0xFFu);
  }
}

static inline void i80_set_r(cpu8086_t *c, uint8_t r, uint8_t v) {
  switch ((r & 7u)) {
  case 0:
    c->regs[CPU8086_CX] =
        (uint16_t)((c->regs[CPU8086_CX] & 0x00FFu) | ((uint16_t)v << 8));
    break;
  case 1:
    c->regs[CPU8086_CX] =
        (uint16_t)((c->regs[CPU8086_CX] & 0xFF00u) | (uint16_t)v);
    break;
  case 2:
    c->regs[CPU8086_DX] =
        (uint16_t)((c->regs[CPU8086_DX] & 0x00FFu) | ((uint16_t)v << 8));
    break;
  case 3:
    c->regs[CPU8086_DX] =
        (uint16_t)((c->regs[CPU8086_DX] & 0xFF00u) | (uint16_t)v);
    break;
  case 4:
    c->regs[CPU8086_BX] =
        (uint16_t)((c->regs[CPU8086_BX] & 0x00FFu) | ((uint16_t)v << 8));
    break;
  case 5:
    c->regs[CPU8086_BX] =
        (uint16_t)((c->regs[CPU8086_BX] & 0xFF00u) | (uint16_t)v);
    break;
  default:
    c->regs[CPU8086_AX] =
        (uint16_t)((c->regs[CPU8086_AX] & 0xFF00u) | (uint16_t)v);
    break;
  }
}

static inline uint16_t i80_get_rp(const cpu8086_t *c, uint8_t rp) {
  switch ((rp & 3u)) {
  case 0:
    return c->regs[CPU8086_CX]; // BC
  case 1:
    return c->regs[CPU8086_DX]; // DE
  case 2:
    return c->regs[CPU8086_BX]; // HL
  default:
    return c->regs[CPU8086_BP]; // SP
  }
}

static inline void i80_set_rp(cpu8086_t *c, uint8_t rp, uint16_t v) {
  switch ((rp & 3u)) {
  case 0:
    c->regs[CPU8086_CX] = v;
    break;
  case 1:
    c->regs[CPU8086_DX] = v;
    break;
  case 2:
    c->regs[CPU8086_BX] = v;
    break;
  default:
    c->regs[CPU8086_BP] = v;
    break;
  }
}

static inline uint8_t i80_rd8(cpu8086_t *c, uint16_t a) {
  return rd8_seg(c, c->sregs[CPU8086_DS], a);
}

static inline void i80_wr8(cpu8086_t *c, uint16_t a, uint8_t v) {
  wr8_seg(c, c->sregs[CPU8086_DS], a, v);
}

static inline uint16_t i80_rd16(cpu8086_t *c, uint16_t a) {
  return rd16_seg(c, c->sregs[CPU8086_DS], a);
}

static inline void i80_wr16(cpu8086_t *c, uint16_t a, uint16_t v) {
  wr16_seg(c, c->sregs[CPU8086_DS], a, v);
}

static inline void i80_push16(cpu8086_t *c, uint16_t v) {
  c->regs[CPU8086_BP] = (uint16_t)(c->regs[CPU8086_BP] - 2u);
  i80_wr16(c, c->regs[CPU8086_BP], v);
}

static inline uint16_t i80_pop16(cpu8086_t *c) {
  uint16_t v = i80_rd16(c, c->regs[CPU8086_BP]);
  c->regs[CPU8086_BP] = (uint16_t)(c->regs[CPU8086_BP] + 2u);
  return v;
}

static inline bool i80_cc(const cpu8086_t *c, uint8_t cc) {
  bool cond = false;
  switch (((cc >> 1) & 3u)) {
  case 0:
    cond = (((c->flags & CPU8086_ZF) != 0u));
    break;
  case 1:
    cond = (((c->flags & CPU8086_CF) != 0u));
    break;
  case 2:
    cond = (((c->flags & CPU8086_PF) != 0u));
    break;
  default:
    cond = (((c->flags & CPU8086_SF) != 0u));
    break;
  }
  return ((((cc & 1u) != 0u) ? cond : (!cond)));
}

static void i80_alu(cpu8086_t *c, uint8_t op, uint8_t v) {
  uint8_t a = i80_get_r(c, 7u);
  uint8_t r = a;
  uint16_t cf = ((((c->flags & CPU8086_CF) != 0u) ? 1u : 0u));
  uint32_t tmp;
  switch (op) {
  case 0: // ADD
    tmp = (((uint32_t)a + (uint32_t)v));
    r = (uint8_t)tmp;
    set_flag(c, CPU8086_CF, (tmp > 0xFFu));
    set_flag(c, CPU8086_AF, (((a & 0x0Fu) + (v & 0x0Fu)) > 0x0Fu));
    set_szp8(c, r);
    i80_set_r(c, 7u, r);
    break;
  case 1: // ADC
    tmp = ((((uint32_t)a + (uint32_t)v) + cf));
    r = (uint8_t)tmp;
    set_flag(c, CPU8086_CF, (tmp > 0xFFu));
    set_flag(c, CPU8086_AF, ((((a & 0x0Fu) + (v & 0x0Fu)) + cf) > 0x0Fu));
    set_szp8(c, r);
    i80_set_r(c, 7u, r);
    break;
  case 2: // SUB
    tmp = (((uint32_t)a - (uint32_t)v));
    r = (uint8_t)tmp;
    set_flag(c, CPU8086_CF, ((tmp & 0x100u) != 0u));
    set_flag(c, CPU8086_AF, ((a & 0x0Fu) < (v & 0x0Fu)));
    set_szp8(c, r);
    i80_set_r(c, 7u, r);
    break;
  case 3: // SBB
    tmp = ((((uint32_t)a - (uint32_t)v) - cf));
    r = (uint8_t)tmp;
    set_flag(c, CPU8086_CF, ((tmp & 0x100u) != 0u));
    set_flag(c, CPU8086_AF, ((uint32_t)(a & 0x0Fu) < ((v & 0x0Fu) + cf)));
    set_szp8(c, r);
    i80_set_r(c, 7u, r);
    break;
  case 4: // ANA
    r = (uint8_t)(a & v);
    set_flag(c, CPU8086_CF, false);
    set_flag(c, CPU8086_AF, (((a | v) & 0x08u) != 0u));
    set_szp8(c, r);
    i80_set_r(c, 7u, r);
    break;
  case 5: // XRA
    r = (uint8_t)(a ^ v);
    set_flag(c, (CPU8086_CF | CPU8086_AF), false);
    set_szp8(c, r);
    i80_set_r(c, 7u, r);
    break;
  case 6: // ORA
    r = (uint8_t)(a | v);
    set_flag(c, (CPU8086_CF | CPU8086_AF), false);
    set_szp8(c, r);
    i80_set_r(c, 7u, r);
    break;
  default: // CMP (7)
    tmp = (((uint32_t)a - (uint32_t)v));
    r = (uint8_t)tmp;
    set_flag(c, CPU8086_CF, ((tmp & 0x100u) != 0u));
    set_flag(c, CPU8086_AF, ((a & 0x0Fu) < (v & 0x0Fu)));
    set_szp8(c, r);
    break;
  }
}

static uint32_t step_8080(cpu8086_t *c) {
  uint8_t op = fetch8(c);
  uint32_t cyc = 4u;
  if (((op >= 0x40u) && (op <= 0x7Fu))) {
    if ((op == 0x76u)) { // HLT
      c->halted = true;
      return 7u;
    }
    uint8_t dst = (uint8_t)((op >> 3) & 7u);
    uint8_t src = (uint8_t)(op & 7u);
    uint8_t v =
        (((src == 6u) ? i80_rd8(c, c->regs[CPU8086_BX]) : i80_get_r(c, src)));
    if ((dst == 6u)) {
      i80_wr8(c, c->regs[CPU8086_BX], v);
    } else {
      i80_set_r(c, dst, v);
    }
    return ((((src == 6u) || (dst == 6u)) ? 7u : 5u));
  }
  if (((op >= 0x80u) && (op <= 0xBFu))) {
    uint8_t src = (uint8_t)(op & 7u);
    uint8_t v =
        (((src == 6u) ? i80_rd8(c, c->regs[CPU8086_BX]) : i80_get_r(c, src)));
    i80_alu(c, (uint8_t)((op >> 3) & 7u), v);
    return (((src == 6u) ? 7u : 4u));
  }
  switch (op) {
  case 0x00:
  case 0x08:
  case 0x10:
  case 0x18:
  case 0x20:
  case 0x28:
  case 0x30:
  case 0x38:
    break; // NOP
  case 0x01:
  case 0x11:
  case 0x21:
  case 0x31: // LXI
    i80_set_rp(c, (uint8_t)(op >> 4), fetch16(c));
    cyc = 10u;
    break;
  case 0x02: // STAX B
    i80_wr8(c, c->regs[CPU8086_CX], i80_get_r(c, 7u));
    cyc = 7u;
    break;
  case 0x12: // STAX D
    i80_wr8(c, c->regs[CPU8086_DX], i80_get_r(c, 7u));
    cyc = 7u;
    break;
  case 0x0A: // LDAX B
    i80_set_r(c, 7u, i80_rd8(c, c->regs[CPU8086_CX]));
    cyc = 7u;
    break;
  case 0x1A: // LDAX D
    i80_set_r(c, 7u, i80_rd8(c, c->regs[CPU8086_DX]));
    cyc = 7u;
    break;
  case 0x22: // SHLD
    i80_wr16(c, fetch16(c), c->regs[CPU8086_BX]);
    cyc = 16u;
    break;
  case 0x2A: // LHLD
    c->regs[CPU8086_BX] = i80_rd16(c, fetch16(c));
    cyc = 16u;
    break;
  case 0x32: // STA
    i80_wr8(c, fetch16(c), i80_get_r(c, 7u));
    cyc = 13u;
    break;
  case 0x3A: // LDA
    i80_set_r(c, 7u, i80_rd8(c, fetch16(c)));
    cyc = 13u;
    break;
  case 0x03:
  case 0x13:
  case 0x23:
  case 0x33: { // INX
    uint8_t rp = (uint8_t)(op >> 4);
    i80_set_rp(c, rp, (uint16_t)(i80_get_rp(c, rp) + 1u));
    cyc = 5u;
    break;
  }
  case 0x0B:
  case 0x1B:
  case 0x2B:
  case 0x3B: { // DCX
    uint8_t rp = (uint8_t)(op >> 4);
    i80_set_rp(c, rp, (uint16_t)(i80_get_rp(c, rp) - 1u));
    cyc = 5u;
    break;
  }
  case 0x04:
  case 0x0C:
  case 0x14:
  case 0x1C:
  case 0x24:
  case 0x2C:
  case 0x34:
  case 0x3C: { // INR
    uint8_t r = (uint8_t)((op >> 3) & 7u);
    uint8_t v =
        (((r == 6u) ? i80_rd8(c, c->regs[CPU8086_BX]) : i80_get_r(c, r)));
    uint8_t nv = (uint8_t)(v + 1u);
    set_flag(c, CPU8086_AF, ((nv & 0x0Fu) == 0u));
    set_szp8(c, nv);
    if ((r == 6u)) {
      i80_wr8(c, c->regs[CPU8086_BX], nv);
      cyc = 10u;
    } else {
      i80_set_r(c, r, nv);
      cyc = 5u;
    }
    break;
  }
  case 0x05:
  case 0x0D:
  case 0x15:
  case 0x1D:
  case 0x25:
  case 0x2D:
  case 0x35:
  case 0x3D: { // DCR
    uint8_t r = (uint8_t)((op >> 3) & 7u);
    uint8_t v =
        (((r == 6u) ? i80_rd8(c, c->regs[CPU8086_BX]) : i80_get_r(c, r)));
    uint8_t nv = (uint8_t)(v - 1u);
    set_flag(c, CPU8086_AF, ((v & 0x0Fu) == 0u));
    set_szp8(c, nv);
    if ((r == 6u)) {
      i80_wr8(c, c->regs[CPU8086_BX], nv);
      cyc = 10u;
    } else {
      i80_set_r(c, r, nv);
      cyc = 5u;
    }
    break;
  }
  case 0x06:
  case 0x0E:
  case 0x16:
  case 0x1E:
  case 0x26:
  case 0x2E:
  case 0x36:
  case 0x3E: { // MVI
    uint8_t r = (uint8_t)((op >> 3) & 7u);
    uint8_t v = fetch8(c);
    if ((r == 6u)) {
      i80_wr8(c, c->regs[CPU8086_BX], v);
      cyc = 10u;
    } else {
      i80_set_r(c, r, v);
      cyc = 7u;
    }
    break;
  }
  case 0x09:
  case 0x19:
  case 0x29:
  case 0x39: { // DAD
    uint32_t sum = (((uint32_t)c->regs[CPU8086_BX] +
                     (uint32_t)i80_get_rp(c, (uint8_t)(op >> 4))));
    c->regs[CPU8086_BX] = (uint16_t)sum;
    set_flag(c, CPU8086_CF, (sum > 0xFFFFu));
    cyc = 10u;
    break;
  }
  case 0x07: { // RLC
    uint8_t a = i80_get_r(c, 7u);
    uint8_t cf = (uint8_t)((a >> 7) & 1u);
    i80_set_r(c, 7u, (uint8_t)((a << 1) | cf));
    set_flag(c, CPU8086_CF, (cf != 0u));
    break;
  }
  case 0x0F: { // RRC
    uint8_t a = i80_get_r(c, 7u);
    uint8_t cf = (uint8_t)(a & 1u);
    i80_set_r(c, 7u, (uint8_t)((a >> 1) | (cf << 7)));
    set_flag(c, CPU8086_CF, (cf != 0u));
    break;
  }
  case 0x17: { // RAL
    uint8_t a = i80_get_r(c, 7u);
    uint8_t ocf = ((((c->flags & CPU8086_CF) != 0u) ? 1u : 0u));
    set_flag(c, CPU8086_CF, ((a & 0x80u) != 0u));
    i80_set_r(c, 7u, (uint8_t)((a << 1) | ocf));
    break;
  }
  case 0x1F: { // RAR
    uint8_t a = i80_get_r(c, 7u);
    uint8_t ocf = ((((c->flags & CPU8086_CF) != 0u) ? 0x80u : 0u));
    set_flag(c, CPU8086_CF, ((a & 1u) != 0u));
    i80_set_r(c, 7u, (uint8_t)((a >> 1) | ocf));
    break;
  }
  case 0x27: { // DAA
    uint8_t a = i80_get_r(c, 7u);
    uint8_t add = 0u;
    bool ncf = (((c->flags & CPU8086_CF) != 0u));
    if ((((a & 0x0Fu) > 9u) || ((c->flags & CPU8086_AF) != 0u))) {
      add |= 0x06u;
    }
    if (((a > 0x99u) || ncf)) {
      add |= 0x60u;
      ncf = true;
    }
    set_flag(c, CPU8086_AF, (((a & 0x0Fu) + (add & 0x0Fu)) > 0x0Fu));
    a = (uint8_t)(a + add);
    i80_set_r(c, 7u, a);
    set_flag(c, CPU8086_CF, ncf);
    set_szp8(c, a);
    break;
  }
  case 0x2F: // CMA
    i80_set_r(c, 7u, (uint8_t)(~i80_get_r(c, 7u)));
    break;
  case 0x37: // STC
    set_flag(c, CPU8086_CF, true);
    break;
  case 0x3F: // CMC
    c->flags ^= CPU8086_CF;
    break;
  case 0xC0:
  case 0xC8:
  case 0xD0:
  case 0xD8:
  case 0xE0:
  case 0xE8:
  case 0xF0:
  case 0xF8: // Rcc
    if (i80_cc(c, (uint8_t)((op >> 3) & 7u))) {
      c->ip = i80_pop16(c);
      cyc = 11u;
    } else {
      cyc = 5u;
    }
    break;
  case 0xC9:
  case 0xD9: // RET
    c->ip = i80_pop16(c);
    cyc = 10u;
    break;
  case 0xC2:
  case 0xCA:
  case 0xD2:
  case 0xDA:
  case 0xE2:
  case 0xEA:
  case 0xF2:
  case 0xFA: { // Jcc
    uint16_t dst = fetch16(c);
    if (i80_cc(c, (uint8_t)((op >> 3) & 7u))) {
      c->ip = dst;
    }
    cyc = 10u;
    break;
  }
  case 0xC3:
  case 0xCB: // JMP
    c->ip = fetch16(c);
    cyc = 10u;
    break;
  case 0xC4:
  case 0xCC:
  case 0xD4:
  case 0xDC:
  case 0xE4:
  case 0xEC:
  case 0xF4:
  case 0xFC: { // Ccc
    uint16_t dst = fetch16(c);
    if (i80_cc(c, (uint8_t)((op >> 3) & 7u))) {
      i80_push16(c, c->ip);
      c->ip = dst;
      cyc = 17u;
    } else {
      cyc = 11u;
    }
    break;
  }
  case 0xCD:
  case 0xDD:
  case 0xFD: { // CALL
    uint16_t dst = fetch16(c);
    i80_push16(c, c->ip);
    c->ip = dst;
    cyc = 17u;
    break;
  }
  case 0xED: { // V30 拡張: RETEM (ED FD) / CALLN (ED ED imm8)
    uint8_t op2 = fetch8(c);
    if ((op2 == 0xFDu)) { // RETEM
      c->ip = pop16(c);
      c->sregs[CPU8086_CS] = pop16(c);
      c->flags = flags_mask(c, pop16(c));
      cyc = 24u;
    } else if ((op2 == 0xEDu)) { // CALLN imm8
      uint8_t vec = fetch8(c);
      raise_int(c, vec);
      cyc = 38u;
    }
    break;
  }
  case 0xC1:
  case 0xD1:
  case 0xE1:
  case 0xF1: { // POP
    uint16_t v = i80_pop16(c);
    if ((op == 0xF1u)) {
      i80_set_r(c, 7u, (uint8_t)(v >> 8));
      c->flags = (uint16_t)((c->flags & 0xFF00u) | ((v & 0xD5u) | 0x02u));
    } else {
      i80_set_rp(c, (uint8_t)((op >> 4) & 3u), v);
    }
    cyc = 10u;
    break;
  }
  case 0xC5:
  case 0xD5:
  case 0xE5:
  case 0xF5: { // PUSH
    uint16_t v;
    if ((op == 0xF5u)) {
      v = (uint16_t)(((uint16_t)i80_get_r(c, 7u) << 8) |
                     ((c->flags & 0xD5u) | 0x02u));
    } else {
      v = i80_get_rp(c, (uint8_t)((op >> 4) & 3u));
    }
    i80_push16(c, v);
    cyc = 11u;
    break;
  }
  case 0xC6:
  case 0xCE:
  case 0xD6:
  case 0xDE:
  case 0xE6:
  case 0xEE:
  case 0xF6:
  case 0xFE: // ALU imm8
    i80_alu(c, (uint8_t)((op >> 3) & 7u), fetch8(c));
    cyc = 7u;
    break;
  case 0xC7:
  case 0xCF:
  case 0xD7:
  case 0xDF:
  case 0xE7:
  case 0xEF:
  case 0xF7:
  case 0xFF: // RST n
    i80_push16(c, c->ip);
    c->ip = (uint16_t)(op & 0x38u);
    cyc = 11u;
    break;
  case 0xD3: // OUT imm8
    io_wr8(c, fetch8(c), i80_get_r(c, 7u));
    cyc = 10u;
    break;
  case 0xDB: // IN imm8
    i80_set_r(c, 7u, io_rd8(c, fetch8(c)));
    cyc = 10u;
    break;
  case 0xE3: { // XTHL
    uint16_t v = i80_rd16(c, c->regs[CPU8086_BP]);
    i80_wr16(c, c->regs[CPU8086_BP], c->regs[CPU8086_BX]);
    c->regs[CPU8086_BX] = v;
    cyc = 18u;
    break;
  }
  case 0xE9: // PCHL
    c->ip = c->regs[CPU8086_BX];
    cyc = 5u;
    break;
  case 0xEB: { // XCHG (DE <-> HL)
    uint16_t t = c->regs[CPU8086_DX];
    c->regs[CPU8086_DX] = c->regs[CPU8086_BX];
    c->regs[CPU8086_BX] = t;
    break;
  }
  case 0xF3: // DI
    set_flag(c, CPU8086_IF, false);
    break;
  case 0xFB: // EI
    set_flag(c, CPU8086_IF, true);
    c->int_shadow = 1u;
    break;
  case 0xF9: // SPHL
    c->regs[CPU8086_BP] = c->regs[CPU8086_BX];
    cyc = 5u;
    break;
  default:
    break;
  }
  return cyc;
}

// ============================================================================
// NEC V30: 0x0F 拡張命令群
// ============================================================================

static uint32_t exec_v30_0f(cpu8086_t *c, int seg_ov, uint16_t start_ip) {
  uint8_t op2 = fetch8(c);
  modrm_t m;
  switch (op2) {
  case 0x10:
  case 0x12:
  case 0x14:
  case 0x16:
  case 0x18:
  case 0x1A:
  case 0x1C:
  case 0x1E: { // 8 ビット TEST1 / CLR1 / SET1 / NOT1
    uint8_t bit;
    uint8_t v;
    uint8_t mask;
    decode_modrm(c, seg_ov, (&m));
    bit = (((op2 >= 0x18u) ? fetch8(c) : get_r8(c, 1u)));
    mask = (uint8_t)(1u << (bit & 7u));
    v = read_rm8(c, (&m));
    switch ((op2 & 0x06u)) {
    case 0x00: // TEST1
      set_flag(c, CPU8086_ZF, ((v & mask) == 0u));
      set_flag(c, (CPU8086_CF | CPU8086_OF), false);
      break;
    case 0x02: // CLR1
      write_rm8(c, (&m), (uint8_t)(v & (~mask)));
      break;
    case 0x04: // SET1
      write_rm8(c, (&m), (uint8_t)(v | mask));
      break;
    default: // NOT1
      write_rm8(c, (&m), (uint8_t)(v ^ mask));
      break;
    }
    return 6u;
  }
  case 0x11:
  case 0x13:
  case 0x15:
  case 0x17:
  case 0x19:
  case 0x1B:
  case 0x1D:
  case 0x1F: { // 16 ビット TEST1 / CLR1 / SET1 / NOT1
    uint8_t bit;
    uint16_t v;
    uint16_t mask;
    decode_modrm(c, seg_ov, (&m));
    bit = (((op2 >= 0x18u) ? fetch8(c) : get_r8(c, 1u)));
    mask = (uint16_t)(1u << (bit & 15u));
    v = read_rm16(c, (&m));
    switch ((op2 & 0x06u)) {
    case 0x00: // TEST1
      set_flag(c, CPU8086_ZF, ((v & mask) == 0u));
      set_flag(c, (CPU8086_CF | CPU8086_OF), false);
      break;
    case 0x02: // CLR1
      write_rm16(c, (&m), (uint16_t)(v & (~mask)));
      break;
    case 0x04: // SET1
      write_rm16(c, (&m), (uint16_t)(v | mask));
      break;
    default: // NOT1
      write_rm16(c, (&m), (uint16_t)(v ^ mask));
      break;
    }
    return 6u;
  }
  case 0x20:
  case 0x22:
  case 0x26: { // ADD4S / SUB4S / CMP4S（パック BCD 文字列演算）
    uint16_t digits = (uint16_t)get_r8(c, 1u);
    uint16_t nbytes = (uint16_t)((digits + 1u) / 2u);
    uint16_t i;
    uint8_t carry = 0u;
    bool all_zero = true;
    uint16_t sseg = c->sregs[((seg_ov >= 0) ? seg_ov : CPU8086_DS)];
    uint16_t dseg = c->sregs[CPU8086_ES];
    for ((i = 0u); (i < nbytes); (i++)) {
      uint8_t s = rd8_seg(c, sseg, (uint16_t)(c->regs[CPU8086_SI] + i));
      uint8_t d = rd8_seg(c, dseg, (uint16_t)(c->regs[CPU8086_DI] + i));
      uint8_t lo;
      uint8_t hi;
      uint8_t r;
      if ((op2 == 0x20u)) { // ADD4S
        uint16_t t = (uint16_t)(((d & 0x0Fu) + (s & 0x0Fu)) + carry);
        carry = (((t >= 10u) ? 1u : 0u));
        lo = (uint8_t)((t >= 10u) ? (t - 10u) : t);
        t = (uint16_t)(((d >> 4) + (s >> 4)) + carry);
        carry = (((t >= 10u) ? 1u : 0u));
        hi = (uint8_t)((t >= 10u) ? (t - 10u) : t);
        r = (uint8_t)((hi << 4) | lo);
        wr8_seg(c, dseg, (uint16_t)(c->regs[CPU8086_DI] + i), r);
      } else { // SUB4S / CMP4S
        int t = ((((int)(d & 0x0Fu) - (int)(s & 0x0Fu)) - (int)carry));
        carry = (((t < 0) ? 1u : 0u));
        lo = (uint8_t)((t < 0) ? (t + 10) : t);
        t = ((((int)(d >> 4) - (int)(s >> 4)) - (int)carry));
        carry = (((t < 0) ? 1u : 0u));
        hi = (uint8_t)((t < 0) ? (t + 10) : t);
        r = (uint8_t)((hi << 4) | lo);
        if ((op2 == 0x22u)) {
          wr8_seg(c, dseg, (uint16_t)(c->regs[CPU8086_DI] + i), r);
        }
      }
      if ((r != 0u)) {
        all_zero = false;
      }
    }
    set_flag(c, CPU8086_CF, (carry != 0u));
    set_flag(c, CPU8086_ZF, all_zero);
    return (uint32_t)(7u + (nbytes * 19u));
  }
  case 0x28: { // ROL4 r/m8
    uint8_t v;
    uint8_t al;
    decode_modrm(c, seg_ov, (&m));
    v = read_rm8(c, (&m));
    al = get_r8(c, 0u);
    write_rm8(c, (&m), (uint8_t)(((v & 0x0Fu) << 4) | (al & 0x0Fu)));
    set_r8(c, 0u, (uint8_t)((al & 0xF0u) | (v >> 4)));
    return 25u;
  }
  case 0x2A: { // ROR4 r/m8
    uint8_t v;
    uint8_t al;
    decode_modrm(c, seg_ov, (&m));
    v = read_rm8(c, (&m));
    al = get_r8(c, 0u);
    write_rm8(c, (&m), (uint8_t)(((al & 0x0Fu) << 4) | (v >> 4)));
    set_r8(c, 0u, (uint8_t)((al & 0xF0u) | (v & 0x0Fu)));
    return 29u;
  }
  case 0x31:
  case 0x39: { // INS（ビットフィールド挿入）
    uint8_t bit_off;
    uint8_t len;
    uint8_t i;
    uint16_t dseg = c->sregs[CPU8086_ES];
    decode_modrm(c, seg_ov, (&m));
    bit_off = (uint8_t)(get_r8(c, m.rm) & 0x0Fu);
    len = (uint8_t)((((op2 == 0x39u) ? fetch8(c) : get_r8(c, m.reg)) & 0x0Fu) +
                    1u);
    for ((i = 0u); (i < len); (i++)) {
      uint8_t pos = (uint8_t)(bit_off + i);
      uint16_t addr = (uint16_t)(c->regs[CPU8086_DI] + (pos >> 3));
      uint8_t b = rd8_seg(c, dseg, addr);
      uint8_t bmask = (uint8_t)(1u << (pos & 7u));
      if ((((c->regs[CPU8086_AX] >> i) & 1u) != 0u)) {
        b |= bmask;
      } else {
        b = (uint8_t)(b & (~bmask));
      }
      wr8_seg(c, dseg, addr, b);
    }
    bit_off = (uint8_t)(bit_off + len);
    c->regs[CPU8086_DI] =
        (uint16_t)(c->regs[CPU8086_DI] + ((bit_off >> 3) & (~1u)));
    set_r8(c, m.rm, (uint8_t)(bit_off & 0x0Fu));
    return 35u;
  }
  case 0x33:
  case 0x3B: { // EXT（ビットフィールド抽出）
    uint8_t bit_off;
    uint8_t len;
    uint8_t i;
    uint16_t res = 0u;
    uint16_t sseg = c->sregs[((seg_ov >= 0) ? seg_ov : CPU8086_DS)];
    decode_modrm(c, seg_ov, (&m));
    bit_off = (uint8_t)(get_r8(c, m.rm) & 0x0Fu);
    len = (uint8_t)((((op2 == 0x3Bu) ? fetch8(c) : get_r8(c, m.reg)) & 0x0Fu) +
                    1u);
    for ((i = 0u); (i < len); (i++)) {
      uint8_t pos = (uint8_t)(bit_off + i);
      uint16_t addr = (uint16_t)(c->regs[CPU8086_SI] + (pos >> 3));
      uint8_t b = rd8_seg(c, sseg, addr);
      if ((((b >> (pos & 7u)) & 1u) != 0u)) {
        res |= (uint16_t)(1u << i);
      }
    }
    c->regs[CPU8086_AX] = res;
    bit_off = (uint8_t)(bit_off + len);
    c->regs[CPU8086_SI] =
        (uint16_t)(c->regs[CPU8086_SI] + ((bit_off >> 3) & (~1u)));
    set_r8(c, m.rm, (uint8_t)(bit_off & 0x0Fu));
    return 26u;
  }
  case 0xFF: { // BRKEM imm8（8080 エミュレーションモード開始）
    uint8_t vec = fetch8(c);
    uint16_t new_ip;
    uint16_t new_cs;
    push16(c, flags_mask(c, c->flags));
    push16(c, c->sregs[CPU8086_CS]);
    push16(c, c->ip);
    c->flags =
        (uint16_t)(c->flags & (~((CPU8086_IF | CPU8086_TF) | CPU8086_MD)));
    new_ip = rd16_seg(c, 0u, (uint16_t)((uint16_t)vec * 4u));
    new_cs = rd16_seg(c, 0u, (uint16_t)(((uint16_t)vec * 4u) + 2u));
    c->ip = new_ip;
    c->sregs[CPU8086_CS] = new_cs;
    return 38u;
  }
  default:
    c->ip = start_ip;
    raise_int(c, 6u);
    return 30u;
  }
}

// ============================================================================
// Intel 80286: 0x0F 拡張命令群（00..03, 05 LOADALL, 06 CLTS）
// ============================================================================

static uint32_t exec_286_0f(cpu8086_t *c, int seg_ov, uint16_t start_ip) {
  uint8_t op2 = fetch8(c);
  modrm_t m;
  switch (op2) {
  case 0x00: { // Group 6: SLDT / STR / LLDT / LTR / VERR / VERW
    if ((!is_pm(c))) {
      c->ip = start_ip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, (&m));
    switch (m.reg) {
    case 0: // SLDT
      write_rm16(c, (&m), c->ldtr);
      return 2u;
    case 1: // STR
      write_rm16(c, (&m), c->tr);
      return 2u;
    case 2: { // LLDT
      uint16_t sel = read_rm16(c, (&m));
      uint32_t base = 0u;
      uint16_t lim = 0u;
      uint8_t acc = 0u;
      if ((c->cpl != 0u)) {
        c->ip = start_ip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      if (((sel & 0xFFFCu) == 0u)) {
        c->ldtr = 0u;
        c->ldtr_base = 0u;
        c->ldtr_limit = 0u;
        return 17u;
      }
      if (((((sel & 4u) != 0u) ||
            (!read_desc286(c, sel, (&base), (&lim), (&acc)))) ||
           ((acc & 0x1Fu) != 0x02u))) {
        c->ip = start_ip;
        raise_int_ex(c, 13u, true, (uint16_t)(sel & 0xFFF8u));
        return 30u;
      }
      if (((acc & 0x80u) == 0u)) {
        c->ip = start_ip;
        raise_int_ex(c, 11u, true, (uint16_t)(sel & 0xFFF8u));
        return 30u;
      }
      c->ldtr = sel;
      c->ldtr_base = base;
      c->ldtr_limit = lim;
      return 17u;
    }
    case 3: { // LTR
      uint16_t sel = read_rm16(c, (&m));
      uint32_t base = 0u;
      uint16_t lim = 0u;
      uint8_t acc = 0u;
      if ((c->cpl != 0u)) {
        c->ip = start_ip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      if (((((sel & 4u) != 0u) ||
            (!read_desc286(c, sel, (&base), (&lim), (&acc)))) ||
           ((acc & 0x1Fu) != 0x01u))) {
        c->ip = start_ip;
        raise_int_ex(c, 13u, true, (uint16_t)(sel & 0xFFF8u));
        return 30u;
      }
      if (((acc & 0x80u) == 0u)) {
        c->ip = start_ip;
        raise_int_ex(c, 11u, true, (uint16_t)(sel & 0xFFF8u));
        return 30u;
      }
      // Busy ビットを立てる
      uint32_t daddr =
          (((c->gdtr_base + (uint32_t)(sel & 0xFFF8u)) & c->addr_mask));
      cpu8086_wr(c, (daddr + 5u), (uint8_t)(acc | 0x02u));
      c->tr = sel;
      c->tr_base = base;
      c->tr_limit = lim;
      return 17u;
    }
    case 4: { // VERR
      uint16_t sel = read_rm16(c, (&m));
      uint32_t base = 0u;
      uint16_t lim = 0u;
      uint8_t acc = 0u;
      bool ok = false;
      if ((read_desc286(c, sel, (&base), (&lim), (&acc)) &&
           ((acc & 0x90u) == 0x90u))) {
        bool is_code = (((acc & 0x08u) != 0u));
        bool readable = (((!is_code) || ((acc & 0x02u) != 0u)));
        uint8_t dpl = (uint8_t)((acc >> 5) & 3u);
        bool conforming = ((is_code && ((acc & 0x04u) != 0u)));
        ok = ((readable &&
               (conforming || ((c->cpl <= dpl) && ((sel & 3u) <= dpl)))));
      }
      set_flag(c, CPU8086_ZF, ok);
      return 14u;
    }
    case 5: { // VERW
      uint16_t sel = read_rm16(c, (&m));
      uint32_t base = 0u;
      uint16_t lim = 0u;
      uint8_t acc = 0u;
      bool ok = false;
      if ((read_desc286(c, sel, (&base), (&lim), (&acc)) &&
           ((acc & 0x9Au) == 0x92u))) { // Present, Data, Writable
        uint8_t dpl = (uint8_t)((acc >> 5) & 3u);
        ok = (((c->cpl <= dpl) && ((sel & 3u) <= dpl)));
      }
      set_flag(c, CPU8086_ZF, ok);
      return 14u;
    }
    default:
      c->ip = start_ip;
      raise_int(c, 6u);
      return 30u;
    }
  }
  case 0x01: { // Group 7: SGDT / SIDT / LGDT / LIDT / SMSW / LMSW
    decode_modrm(c, seg_ov, (&m));
    switch (m.reg) {
    case 0: // SGDT m16&24
      if (m.is_reg) {
        c->ip = start_ip;
        raise_int(c, 6u);
        return 30u;
      }
      wr16_sreg(c, m.sreg, m.off, c->gdtr_limit);
      wr16_sreg(c, m.sreg, (uint16_t)(m.off + 2u),
                (uint16_t)(c->gdtr_base & 0xFFFFu));
      wr8_sreg(c, m.sreg, (uint16_t)(m.off + 4u),
               (uint8_t)((c->gdtr_base >> 16) & 0xFFu));
      wr8_sreg(c, m.sreg, (uint16_t)(m.off + 5u), 0xFFu);
      return 11u;
    case 1: // SIDT m16&24
      if (m.is_reg) {
        c->ip = start_ip;
        raise_int(c, 6u);
        return 30u;
      }
      wr16_sreg(c, m.sreg, m.off, c->idtr_limit);
      wr16_sreg(c, m.sreg, (uint16_t)(m.off + 2u),
                (uint16_t)(c->idtr_base & 0xFFFFu));
      wr8_sreg(c, m.sreg, (uint16_t)(m.off + 4u),
               (uint8_t)((c->idtr_base >> 16) & 0xFFu));
      wr8_sreg(c, m.sreg, (uint16_t)(m.off + 5u), 0xFFu);
      return 11u;
    case 2: // LGDT m16&24
      if (m.is_reg) {
        c->ip = start_ip;
        raise_int(c, 6u);
        return 30u;
      }
      if ((is_pm(c) && (c->cpl != 0u))) {
        c->ip = start_ip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      c->gdtr_limit = rd16_sreg(c, m.sreg, m.off);
      c->gdtr_base =
          (((uint32_t)rd16_sreg(c, m.sreg, (uint16_t)(m.off + 2u)) |
            ((uint32_t)rd8_sreg(c, m.sreg, (uint16_t)(m.off + 4u)) << 16)));
      return 11u;
    case 3: // LIDT m16&24
      if (m.is_reg) {
        c->ip = start_ip;
        raise_int(c, 6u);
        return 30u;
      }
      if ((is_pm(c) && (c->cpl != 0u))) {
        c->ip = start_ip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      c->idtr_limit = rd16_sreg(c, m.sreg, m.off);
      c->idtr_base =
          (((uint32_t)rd16_sreg(c, m.sreg, (uint16_t)(m.off + 2u)) |
            ((uint32_t)rd8_sreg(c, m.sreg, (uint16_t)(m.off + 4u)) << 16)));
      return 11u;
    case 4: // SMSW r/m16
      write_rm16(c, (&m), c->msw);
      return 2u;
    case 6: { // LMSW r/m16（PE は 0->1 のみ可、1->0 には戻せない）
      uint16_t v;
      if ((is_pm(c) && (c->cpl != 0u))) {
        c->ip = start_ip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      v = read_rm16(c, (&m));
      c->msw = (uint16_t)(((c->msw & 0xFFF0u) | (v & 0x000Fu)) |
                          (c->msw & CPU80286_MSW_PE));
      return 3u;
    }
    default:
      c->ip = start_ip;
      raise_int(c, 6u);
      return 30u;
    }
  }
  case 0x02: { // LAR r16, r/m16
    uint16_t sel;
    uint32_t base = 0u;
    uint16_t lim = 0u;
    uint8_t acc = 0u;
    if ((!is_pm(c))) {
      c->ip = start_ip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, (&m));
    sel = read_rm16(c, (&m));
    if (read_desc286(c, sel, (&base), (&lim), (&acc))) {
      uint8_t dpl = (uint8_t)((acc >> 5) & 3u);
      bool conf = (((acc & 0x1Cu) == 0x1Cu));
      if ((conf || ((c->cpl <= dpl) && ((sel & 3u) <= dpl)))) {
        c->regs[m.reg] = (uint16_t)((uint16_t)acc << 8);
        set_flag(c, CPU8086_ZF, true);
        return 14u;
      }
    }
    set_flag(c, CPU8086_ZF, false);
    return 14u;
  }
  case 0x03: { // LSL r16, r/m16
    uint16_t sel;
    uint32_t base = 0u;
    uint16_t lim = 0u;
    uint8_t acc = 0u;
    if ((!is_pm(c))) {
      c->ip = start_ip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, (&m));
    sel = read_rm16(c, (&m));
    if (read_desc286(c, sel, (&base), (&lim), (&acc))) {
      uint8_t dpl = (uint8_t)((acc >> 5) & 3u);
      bool conf = (((acc & 0x1Cu) == 0x1Cu));
      if ((conf || ((c->cpl <= dpl) && ((sel & 3u) <= dpl)))) {
        c->regs[m.reg] = lim;
        set_flag(c, CPU8086_ZF, true);
        return 14u;
      }
    }
    set_flag(c, CPU8086_ZF, false);
    return 14u;
  }
  case 0x05: { // LOADALL（物理 0x0800 の 102 バイト表から全状態をロード）
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->ip = start_ip;
      raise_int_ex(c, 13u, true, 0u);
      return 30u;
    }
    c->msw = (uint16_t)((c->msw & 0xFFF0u) | (rd16_phys(c, 0x0806u) & 0x000Fu));
    c->tr = rd16_phys(c, 0x0816u);
    c->flags = flags_mask(c, rd16_phys(c, 0x0818u));
    c->ip = rd16_phys(c, 0x081Au);
    c->ldtr = rd16_phys(c, 0x081Cu);
    c->sregs[CPU8086_DS] = rd16_phys(c, 0x081Eu);
    c->sregs[CPU8086_SS] = rd16_phys(c, 0x0820u);
    c->sregs[CPU8086_CS] = rd16_phys(c, 0x0822u);
    c->sregs[CPU8086_ES] = rd16_phys(c, 0x0824u);
    c->regs[CPU8086_DI] = rd16_phys(c, 0x0826u);
    c->regs[CPU8086_SI] = rd16_phys(c, 0x0828u);
    c->regs[CPU8086_BP] = rd16_phys(c, 0x082Au);
    c->regs[CPU8086_SP] = rd16_phys(c, 0x082Cu);
    c->regs[CPU8086_BX] = rd16_phys(c, 0x082Eu);
    c->regs[CPU8086_DX] = rd16_phys(c, 0x0830u);
    c->regs[CPU8086_CX] = rd16_phys(c, 0x0832u);
    c->regs[CPU8086_AX] = rd16_phys(c, 0x0834u);
    // 隠しキャッシュ: ES(0836), CS(083C), SS(0842), DS(0848)
    static const uint16_t k_cache_off[4] = {0x0836u, 0x083Cu, 0x0842u, 0x0848u};
    for (int i = 0; (i < 4); (i++)) {
      uint32_t a = k_cache_off[i];
      c->seg_base[i] = (((uint32_t)rd16_phys(c, a) |
                         ((uint32_t)cpu8086_rd(c, (a + 2u)) << 16)));
      c->seg_access[i] = cpu8086_rd(c, (a + 3u));
      c->seg_limit[i] = rd16_phys(c, (a + 4u));
    }
    c->gdtr_base = (((uint32_t)rd16_phys(c, 0x084Eu) |
                     ((uint32_t)cpu8086_rd(c, 0x0850u) << 16)));
    c->gdtr_limit = rd16_phys(c, 0x0852u);
    c->ldtr_base = (((uint32_t)rd16_phys(c, 0x0854u) |
                     ((uint32_t)cpu8086_rd(c, 0x0856u) << 16)));
    c->ldtr_limit = rd16_phys(c, 0x0858u);
    c->idtr_base = (((uint32_t)rd16_phys(c, 0x085Au) |
                     ((uint32_t)cpu8086_rd(c, 0x085Cu) << 16)));
    c->idtr_limit = rd16_phys(c, 0x085Eu);
    c->tr_base = (((uint32_t)rd16_phys(c, 0x0860u) |
                   ((uint32_t)cpu8086_rd(c, 0x0862u) << 16)));
    c->tr_limit = rd16_phys(c, 0x0864u);
    c->cpl = (uint8_t)(c->sregs[CPU8086_CS] & 3u);
    return 195u;
  }
  case 0x06: // CLTS
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->ip = start_ip;
      raise_int_ex(c, 13u, true, 0u);
      return 30u;
    }
    c->msw = (uint16_t)(c->msw & (~CPU80286_MSW_TS));
    return 2u;
  default:
    c->ip = start_ip;
    raise_int(c, 6u);
    return 30u;
  }
}

// ============================================================================
// ストリング命令（REP / REPZ / REPNZ / V30 REPC / REPNC 対応）
// rep: 0=なし, 1=REPNZ(F2), 2=REPZ(F3), 3=REPNC(V30 64), 4=REPC(V30 65)
// ============================================================================

static uint32_t exec_string(cpu8086_t *c, uint8_t op, int seg_ov, int rep) {
  int sreg = (((seg_ov >= 0) ? seg_ov : CPU8086_DS));
  int16_t step = ((((c->flags & CPU8086_DF) != 0u) ? -1 : 1));
  bool is_word = (((op & 1u) != 0u));
  int16_t delta = ((is_word ? (int16_t)(step * 2) : step));
  uint32_t cyc = 0u;
  bool has_cond =
      (((((op == 0xA6u) || (op == 0xA7u)) || (op == 0xAEu)) || (op == 0xAFu)));
  if ((rep != 0)) {
    if ((c->regs[CPU8086_CX] == 0u)) {
      return 9u;
    }
  }
  for (;;) {
    switch (op) {
    case 0x6C: // INSB (186/V30/286)
      wr8_sreg(c, CPU8086_ES, c->regs[CPU8086_DI],
               io_rd8(c, c->regs[CPU8086_DX]));
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 14u;
      break;
    case 0x6D: // INSW (186/V30/286)
      wr16_sreg(c, CPU8086_ES, c->regs[CPU8086_DI],
                io_rd16(c, c->regs[CPU8086_DX]));
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 14u;
      break;
    case 0x6E: // OUTSB (186/V30/286)
      io_wr8(c, c->regs[CPU8086_DX], rd8_sreg(c, sreg, c->regs[CPU8086_SI]));
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      cyc += 14u;
      break;
    case 0x6F: // OUTSW (186/V30/286)
      io_wr16(c, c->regs[CPU8086_DX], rd16_sreg(c, sreg, c->regs[CPU8086_SI]));
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      cyc += 14u;
      break;
    case 0xA4: // MOVSB
      wr8_sreg(c, CPU8086_ES, c->regs[CPU8086_DI],
               rd8_sreg(c, sreg, c->regs[CPU8086_SI]));
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 17u;
      break;
    case 0xA5: // MOVSW
      wr16_sreg(c, CPU8086_ES, c->regs[CPU8086_DI],
                rd16_sreg(c, sreg, c->regs[CPU8086_SI]));
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 17u;
      break;
    case 0xA6: { // CMPSB
      uint8_t a = rd8_sreg(c, sreg, c->regs[CPU8086_SI]);
      uint8_t b = rd8_sreg(c, CPU8086_ES, c->regs[CPU8086_DI]);
      (void)alu8(c, 7u, a, b);
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 22u;
      break;
    }
    case 0xA7: { // CMPSW
      uint16_t a = rd16_sreg(c, sreg, c->regs[CPU8086_SI]);
      uint16_t b = rd16_sreg(c, CPU8086_ES, c->regs[CPU8086_DI]);
      (void)alu16(c, 7u, a, b);
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 22u;
      break;
    }
    case 0xAA: // STOSB
      wr8_sreg(c, CPU8086_ES, c->regs[CPU8086_DI], get_r8(c, 0u));
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 11u;
      break;
    case 0xAB: // STOSW
      wr16_sreg(c, CPU8086_ES, c->regs[CPU8086_DI], c->regs[CPU8086_AX]);
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 11u;
      break;
    case 0xAC: // LODSB
      set_r8(c, 0u, rd8_sreg(c, sreg, c->regs[CPU8086_SI]));
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      cyc += 12u;
      break;
    case 0xAD: // LODSW
      c->regs[CPU8086_AX] = rd16_sreg(c, sreg, c->regs[CPU8086_SI]);
      c->regs[CPU8086_SI] = (uint16_t)(c->regs[CPU8086_SI] + delta);
      cyc += 12u;
      break;
    case 0xAE: { // SCASB
      uint8_t b = rd8_sreg(c, CPU8086_ES, c->regs[CPU8086_DI]);
      (void)alu8(c, 7u, get_r8(c, 0u), b);
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 15u;
      break;
    }
    default: { // SCASW (0xAF)
      uint16_t b = rd16_sreg(c, CPU8086_ES, c->regs[CPU8086_DI]);
      (void)alu16(c, 7u, c->regs[CPU8086_AX], b);
      c->regs[CPU8086_DI] = (uint16_t)(c->regs[CPU8086_DI] + delta);
      cyc += 15u;
      break;
    }
    }
    if ((rep == 0)) {
      break;
    }
    c->regs[CPU8086_CX] = (uint16_t)(c->regs[CPU8086_CX] - 1u);
    if ((c->regs[CPU8086_CX] == 0u)) {
      break;
    }
    if (has_cond) {
      bool zf = (((c->flags & CPU8086_ZF) != 0u));
      bool cf = (((c->flags & CPU8086_CF) != 0u));
      if (((rep == 1) && zf)) {
        break; // REPNZ: ZF==1 で終了
      }
      if (((rep == 2) && (!zf))) {
        break; // REPZ: ZF==0 で終了
      }
      if (((rep == 3) && cf)) {
        break; // REPNC: CF==1 で終了
      }
      if (((rep == 4) && (!cf))) {
        break; // REPC: CF==0 で終了
      }
    }
  }
  return cyc;
}

// ============================================================================
// メイン 1 命令実行（ネイティブ 8086 / 80186 / V30）
// ============================================================================

static uint32_t step_native(cpu8086_t *c) {
  uint16_t start_ip = c->ip;
  int seg_ov = -1;
  int rep = 0;
  uint8_t op;
  modrm_t m;
  uint32_t cyc = 4u;

  // プレフィックスの読み取り（最大 15 バイトで打ち切り、無限ループ防止）
  for (int p = 0; (p < 15); (p++)) {
    op = fetch8(c);
    if ((op == 0x26u)) {
      seg_ov = CPU8086_ES;
    } else if ((op == 0x2Eu)) {
      seg_ov = CPU8086_CS;
    } else if ((op == 0x36u)) {
      seg_ov = CPU8086_SS;
    } else if ((op == 0x3Eu)) {
      seg_ov = CPU8086_DS;
    } else if ((op == 0xF0u)) {
      // LOCK
    } else if (((op == 0xF1u) && (c->model == CPU8086_MODEL_8086))) {
      // 8086: LOCK エイリアス
    } else if ((op == 0xF2u)) {
      rep = 1; // REPNZ
    } else if ((op == 0xF3u)) {
      rep = 2; // REPZ / REP
    } else if (((op == 0x64u) && (c->model == CPU8086_MODEL_V30))) {
      rep = 3; // V30 REPNC
    } else if (((op == 0x65u) && (c->model == CPU8086_MODEL_V30))) {
      rep = 4; // V30 REPC
    } else {
      break;
    }
    if ((p == 14)) {
      return 4u;
    }
  }

  // 8086 のエイリアスマッピング
  if ((c->model == CPU8086_MODEL_8086)) {
    if (((op >= 0x60u) && (op <= 0x6Fu))) {
      op = (uint8_t)(op + 0x10u);
    } else if ((op == 0xC0u)) {
      op = 0xC2u;
    } else if ((op == 0xC1u)) {
      op = 0xC3u;
    } else if ((op == 0xC8u)) {
      op = 0xCAu;
    } else if ((op == 0xC9u)) {
      op = 0xCBu;
    }
  }

  // 00..3F の基本 ALU 命令（r/m8,r8 / r/m16,r16 / r8,r/m8 / r16,r/m16 / AL,imm8
  // / AX,imm16）
  if (((op < 0x40u) && ((op & 7u) < 6u))) {
    uint8_t alu_op = (uint8_t)((op >> 3) & 7u);
    uint8_t sub = (uint8_t)(op & 7u);
    if ((sub == 0u)) {
      decode_modrm(c, seg_ov, (&m));
      write_rm8(c, (&m), alu8(c, alu_op, read_rm8(c, (&m)), get_r8(c, m.reg)));
      return ((m.is_reg ? 3u : 16u));
    }
    if ((sub == 1u)) {
      decode_modrm(c, seg_ov, (&m));
      write_rm16(c, (&m), alu16(c, alu_op, read_rm16(c, (&m)), c->regs[m.reg]));
      return ((m.is_reg ? 3u : 16u));
    }
    if ((sub == 2u)) {
      decode_modrm(c, seg_ov, (&m));
      set_r8(c, m.reg, alu8(c, alu_op, get_r8(c, m.reg), read_rm8(c, (&m))));
      return ((m.is_reg ? 3u : 9u));
    }
    if ((sub == 3u)) {
      decode_modrm(c, seg_ov, (&m));
      c->regs[m.reg] = alu16(c, alu_op, c->regs[m.reg], read_rm16(c, (&m)));
      return ((m.is_reg ? 3u : 9u));
    }
    if ((sub == 4u)) {
      set_r8(c, 0u, alu8(c, alu_op, get_r8(c, 0u), fetch8(c)));
      return 4u;
    }
    c->regs[CPU8086_AX] = alu16(c, alu_op, c->regs[CPU8086_AX], fetch16(c));
    return 4u;
  }

  switch (op) {
  // セグメント PUSH / POP
  case 0x06:
    push16(c, c->sregs[CPU8086_ES]);
    cyc = 10u;
    break;
  case 0x07:
    (void)load_seg(c, CPU8086_ES, pop16(c));
    cyc = 8u;
    break;
  case 0x0E:
    push16(c, c->sregs[CPU8086_CS]);
    cyc = 10u;
    break;
  case 0x0F:
    if ((c->model == CPU8086_MODEL_8086)) {
      (void)load_seg(c, CPU8086_CS, pop16(c));
      cyc = 8u;
    } else if ((c->model == CPU8086_MODEL_V30)) {
      cyc = exec_v30_0f(c, seg_ov, start_ip);
    } else if ((c->model == CPU8086_MODEL_80286)) {
      cyc = exec_286_0f(c, seg_ov, start_ip);
    } else {
      c->ip = start_ip;
      raise_int(c, 6u);
      cyc = 30u;
    }
    break;
  case 0x16:
    push16(c, c->sregs[CPU8086_SS]);
    cyc = 10u;
    break;
  case 0x17:
    if (load_seg(c, CPU8086_SS, pop16(c))) {
      c->int_shadow = 1u;
    }
    cyc = 8u;
    break;
  case 0x1E:
    push16(c, c->sregs[CPU8086_DS]);
    cyc = 10u;
    break;
  case 0x1F:
    (void)load_seg(c, CPU8086_DS, pop16(c));
    cyc = 8u;
    break;

  // BCD / ASCII 調整
  case 0x27: { // DAA
    uint8_t al = get_r8(c, 0u);
    uint8_t old_al = al;
    bool old_cf = (((c->flags & CPU8086_CF) != 0u));
    bool old_af = (((c->flags & CPU8086_AF) != 0u));
    bool ncf = false;
    bool naf = false;
    if ((((al & 0x0Fu) > 9u) || old_af)) {
      al = (uint8_t)(al + 6u);
      ncf = ((old_cf || (al < old_al)));
      naf = true;
    }
    if (((old_al > (old_af ? 0x9Fu : 0x99u)) || old_cf)) {
      al = (uint8_t)(al + 0x60u);
      ncf = true;
    }
    set_r8(c, 0u, al);
    set_flag(c, CPU8086_CF, ncf);
    set_flag(c, CPU8086_AF, naf);
    set_flag(c, CPU8086_OF, (((old_al ^ al) & 0x80u) != 0u));
    set_szp8(c, al);
    break;
  }
  case 0x2F: { // DAS
    uint8_t al = get_r8(c, 0u);
    uint8_t old_al = al;
    bool old_cf = (((c->flags & CPU8086_CF) != 0u));
    bool old_af = (((c->flags & CPU8086_AF) != 0u));
    bool ncf = false;
    bool naf = false;
    if ((((al & 0x0Fu) > 9u) || old_af)) {
      al = (uint8_t)(al - 6u);
      ncf = ((old_cf || (al > old_al)));
      naf = true;
    }
    if (((old_al > (old_af ? 0x9Fu : 0x99u)) || old_cf)) {
      al = (uint8_t)(al - 0x60u);
      ncf = true;
    }
    set_r8(c, 0u, al);
    set_flag(c, CPU8086_CF, ncf);
    set_flag(c, CPU8086_AF, naf);
    set_flag(c, CPU8086_OF, (((old_al ^ al) & 0x80u) != 0u));
    set_szp8(c, al);
    break;
  }
  case 0x37: { // AAA
    uint8_t al = get_r8(c, 0u);
    uint8_t ah = get_r8(c, 4u);
    if ((((al & 0x0Fu) > 9u) || ((c->flags & CPU8086_AF) != 0u))) {
      uint8_t nal = (uint8_t)(al + 6u);
      set_flag(c, CPU8086_OF, (((al ^ nal) & 0x80u) != 0u));
      al = nal;
      ah = (uint8_t)(ah + 1u);
      set_flag(c, (CPU8086_AF | CPU8086_CF), true);
    } else {
      set_flag(c, ((CPU8086_AF | CPU8086_CF) | CPU8086_OF), false);
    }
    set_szp8(c, al);
    set_r8(c, 0u, (uint8_t)(al & 0x0Fu));
    set_r8(c, 4u, ah);
    break;
  }
  case 0x3F: { // AAS
    uint8_t al = get_r8(c, 0u);
    uint8_t ah = get_r8(c, 4u);
    if ((((al & 0x0Fu) > 9u) || ((c->flags & CPU8086_AF) != 0u))) {
      uint8_t nal = (uint8_t)(al - 6u);
      set_flag(c, CPU8086_OF, (((al ^ nal) & 0x80u) != 0u));
      al = nal;
      ah = (uint8_t)(ah - 1u);
      set_flag(c, (CPU8086_AF | CPU8086_CF), true);
    } else {
      set_flag(c, ((CPU8086_AF | CPU8086_CF) | CPU8086_OF), false);
    }
    set_szp8(c, al);
    set_r8(c, 0u, (uint8_t)(al & 0x0Fu));
    set_r8(c, 4u, ah);
    break;
  }

  // INC / DEC / PUSH / POP r16
  case 0x40:
  case 0x41:
  case 0x42:
  case 0x43:
  case 0x44:
  case 0x45:
  case 0x46:
  case 0x47: {
    uint8_t r = (uint8_t)(op & 7u);
    uint16_t a = c->regs[r];
    uint16_t res = (uint16_t)(a + 1u);
    c->regs[r] = res;
    set_flag(c, CPU8086_OF, (a == 0x7FFFu));
    set_flag(c, CPU8086_AF, ((res & 0x0Fu) == 0u));
    set_szp16(c, res);
    cyc = 2u;
    break;
  }
  case 0x48:
  case 0x49:
  case 0x4A:
  case 0x4B:
  case 0x4C:
  case 0x4D:
  case 0x4E:
  case 0x4F: {
    uint8_t r = (uint8_t)(op & 7u);
    uint16_t a = c->regs[r];
    uint16_t res = (uint16_t)(a - 1u);
    c->regs[r] = res;
    set_flag(c, CPU8086_OF, (a == 0x8000u));
    set_flag(c, CPU8086_AF, ((a & 0x0Fu) == 0u));
    set_szp16(c, res);
    cyc = 2u;
    break;
  }
  case 0x50:
  case 0x51:
  case 0x52:
  case 0x53:
  case 0x54:
  case 0x55:
  case 0x56:
  case 0x57: {
    uint8_t r = (uint8_t)(op & 7u);
    if (((r == CPU8086_SP) && (c->model != CPU8086_MODEL_80286))) {
      // 8086 / 80186 / V30 はデクリメント後の SP、80286 はデクリメント前の SP
      c->regs[CPU8086_SP] = (uint16_t)(c->regs[CPU8086_SP] - 2u);
      wr16_sreg(c, CPU8086_SS, c->regs[CPU8086_SP], c->regs[CPU8086_SP]);
    } else {
      push16(c, c->regs[r]);
    }
    cyc = 11u;
    break;
  }
  case 0x58:
  case 0x59:
  case 0x5A:
  case 0x5B:
  case 0x5C:
  case 0x5D:
  case 0x5E:
  case 0x5F:
    c->regs[(op & 7u)] = pop16(c);
    cyc = 8u;
    break;

  // 80186 / V30 拡張（60..6F）
  case 0x60: { // PUSHA
    uint16_t old_sp = c->regs[CPU8086_SP];
    push16(c, c->regs[CPU8086_AX]);
    push16(c, c->regs[CPU8086_CX]);
    push16(c, c->regs[CPU8086_DX]);
    push16(c, c->regs[CPU8086_BX]);
    push16(c, old_sp);
    push16(c, c->regs[CPU8086_BP]);
    push16(c, c->regs[CPU8086_SI]);
    push16(c, c->regs[CPU8086_DI]);
    cyc = 36u;
    break;
  }
  case 0x61: // POPA
    c->regs[CPU8086_DI] = pop16(c);
    c->regs[CPU8086_SI] = pop16(c);
    c->regs[CPU8086_BP] = pop16(c);
    (void)pop16(c); // SP は捨てる
    c->regs[CPU8086_BX] = pop16(c);
    c->regs[CPU8086_DX] = pop16(c);
    c->regs[CPU8086_CX] = pop16(c);
    c->regs[CPU8086_AX] = pop16(c);
    cyc = 51u;
    break;
  case 0x62: { // BOUND r16, m16&16
    decode_modrm(c, seg_ov, (&m));
    if (m.is_reg) {
      c->ip = start_ip;
      raise_int(c, 6u);
      cyc = 30u;
    } else {
      int16_t idx = (int16_t)c->regs[m.reg];
      int16_t lo = (int16_t)rd16_sreg(c, m.sreg, m.off);
      int16_t hi = (int16_t)rd16_sreg(c, m.sreg, (uint16_t)(m.off + 2u));
      if (((idx < lo) || (idx > hi))) {
        c->ip = start_ip;
        raise_int(c, 5u);
        cyc = 35u;
      } else {
        cyc = 13u;
      }
    }
    break;
  }
  case 0x63: { // ARPL r/m16, r16 (80286 プロテクトモード)
    if ((!is_pm(c))) {
      c->ip = start_ip;
      raise_int(c, 6u);
      cyc = 30u;
    } else {
      uint16_t dst;
      uint16_t src;
      decode_modrm(c, seg_ov, (&m));
      dst = read_rm16(c, (&m));
      src = c->regs[m.reg];
      if (((dst & 3u) < (src & 3u))) {
        dst = (uint16_t)((dst & 0xFFFCu) | (src & 3u));
        write_rm16(c, (&m), dst);
        set_flag(c, CPU8086_ZF, true);
      } else {
        set_flag(c, CPU8086_ZF, false);
      }
      cyc = 10u;
    }
    break;
  }
  case 0x68: // PUSH imm16
    push16(c, fetch16(c));
    cyc = 10u;
    break;
  case 0x69: { // IMUL r16, r/m16, imm16
    int32_t a;
    int32_t b;
    int32_t res;
    decode_modrm(c, seg_ov, (&m));
    a = (int32_t)(int16_t)read_rm16(c, (&m));
    b = (int32_t)(int16_t)fetch16(c);
    res = ((a * b));
    c->regs[m.reg] = (uint16_t)res;
    set_flag(c, (CPU8086_CF | CPU8086_OF), (res != (int32_t)(int16_t)res));
    cyc = 22u;
    break;
  }
  case 0x6A: // PUSH imm8 (符号拡張)
    push16(c, (uint16_t)(int16_t)(int8_t)fetch8(c));
    cyc = 10u;
    break;
  case 0x6B: { // IMUL r16, r/m16, imm8
    int32_t a;
    int32_t b;
    int32_t res;
    decode_modrm(c, seg_ov, (&m));
    a = (int32_t)(int16_t)read_rm16(c, (&m));
    b = (int32_t)(int8_t)fetch8(c);
    res = ((a * b));
    c->regs[m.reg] = (uint16_t)res;
    set_flag(c, (CPU8086_CF | CPU8086_OF), (res != (int32_t)(int16_t)res));
    cyc = 22u;
    break;
  }
  case 0x6C:
  case 0x6D:
  case 0x6E:
  case 0x6F:
    cyc = exec_string(c, op, seg_ov, rep);
    break;

  // 条件ジャンプ Jcc rel8
  case 0x70:
  case 0x71:
  case 0x72:
  case 0x73:
  case 0x74:
  case 0x75:
  case 0x76:
  case 0x77:
  case 0x78:
  case 0x79:
  case 0x7A:
  case 0x7B:
  case 0x7C:
  case 0x7D:
  case 0x7E:
  case 0x7F: {
    int8_t d = (int8_t)fetch8(c);
    if (eval_cc(c, (uint8_t)(op & 0x0Fu))) {
      c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)d);
      cyc = 16u;
    } else {
      cyc = 4u;
    }
    break;
  }

  // Group 1 ALU (80..83)
  case 0x80:
  case 0x82: {
    uint8_t imm;
    decode_modrm(c, seg_ov, (&m));
    imm = fetch8(c);
    write_rm8(c, (&m), alu8(c, m.reg, read_rm8(c, (&m)), imm));
    cyc = ((m.is_reg ? 4u : 17u));
    break;
  }
  case 0x81: {
    uint16_t imm;
    decode_modrm(c, seg_ov, (&m));
    imm = fetch16(c);
    write_rm16(c, (&m), alu16(c, m.reg, read_rm16(c, (&m)), imm));
    cyc = ((m.is_reg ? 4u : 17u));
    break;
  }
  case 0x83: {
    uint16_t imm;
    decode_modrm(c, seg_ov, (&m));
    imm = (uint16_t)(int16_t)(int8_t)fetch8(c);
    write_rm16(c, (&m), alu16(c, m.reg, read_rm16(c, (&m)), imm));
    cyc = ((m.is_reg ? 4u : 17u));
    break;
  }

  // TEST / XCHG / MOV / LEA
  case 0x84:
    decode_modrm(c, seg_ov, (&m));
    (void)alu8(c, 4u, read_rm8(c, (&m)), get_r8(c, m.reg));
    cyc = ((m.is_reg ? 3u : 9u));
    break;
  case 0x85:
    decode_modrm(c, seg_ov, (&m));
    (void)alu16(c, 4u, read_rm16(c, (&m)), c->regs[m.reg]);
    cyc = ((m.is_reg ? 3u : 9u));
    break;
  case 0x86: {
    uint8_t a;
    uint8_t b;
    decode_modrm(c, seg_ov, (&m));
    a = read_rm8(c, (&m));
    b = get_r8(c, m.reg);
    write_rm8(c, (&m), b);
    set_r8(c, m.reg, a);
    cyc = ((m.is_reg ? 4u : 17u));
    break;
  }
  case 0x87: {
    uint16_t a;
    uint16_t b;
    decode_modrm(c, seg_ov, (&m));
    a = read_rm16(c, (&m));
    b = c->regs[m.reg];
    write_rm16(c, (&m), b);
    c->regs[m.reg] = a;
    cyc = ((m.is_reg ? 4u : 17u));
    break;
  }
  case 0x88:
    decode_modrm(c, seg_ov, (&m));
    write_rm8(c, (&m), get_r8(c, m.reg));
    cyc = ((m.is_reg ? 2u : 9u));
    break;
  case 0x89:
    decode_modrm(c, seg_ov, (&m));
    write_rm16(c, (&m), c->regs[m.reg]);
    cyc = ((m.is_reg ? 2u : 9u));
    break;
  case 0x8A:
    decode_modrm(c, seg_ov, (&m));
    set_r8(c, m.reg, read_rm8(c, (&m)));
    cyc = ((m.is_reg ? 2u : 8u));
    break;
  case 0x8B:
    decode_modrm(c, seg_ov, (&m));
    c->regs[m.reg] = read_rm16(c, (&m));
    cyc = ((m.is_reg ? 2u : 8u));
    break;
  case 0x8C:
    decode_modrm(c, seg_ov, (&m));
    write_rm16(c, (&m), c->sregs[(m.reg & 3u)]);
    cyc = ((m.is_reg ? 2u : 9u));
    break;
  case 0x8D: // LEA
    decode_modrm(c, seg_ov, (&m));
    c->regs[m.reg] = m.off;
    cyc = 2u;
    break;
  case 0x8E: {
    uint8_t sr;
    decode_modrm(c, seg_ov, (&m));
    sr = (uint8_t)(m.reg & 3u);
    if (((c->model == CPU8086_MODEL_80286) && (sr == CPU8086_CS))) {
      c->ip = start_ip;
      raise_int(c, 6u);
      cyc = 30u;
      break;
    }
    if ((load_seg(c, sr, read_rm16(c, (&m))) && (sr == CPU8086_SS))) {
      c->int_shadow = 1u;
    }
    cyc = ((m.is_reg ? 2u : 8u));
    break;
  }
  case 0x8F: { // POP r/m16
    uint16_t v = pop16(c);
    decode_modrm(c, seg_ov, (&m));
    write_rm16(c, (&m), v);
    cyc = 17u;
    break;
  }

  // NOP / XCHG AX, r16
  case 0x90:
    cyc = 3u;
    break;
  case 0x91:
  case 0x92:
  case 0x93:
  case 0x94:
  case 0x95:
  case 0x96:
  case 0x97: {
    uint8_t r = (uint8_t)(op & 7u);
    uint16_t t = c->regs[CPU8086_AX];
    c->regs[CPU8086_AX] = c->regs[r];
    c->regs[r] = t;
    cyc = 3u;
    break;
  }
  case 0x98: // CBW
    c->regs[CPU8086_AX] = (uint16_t)(int16_t)(int8_t)get_r8(c, 0u);
    cyc = 2u;
    break;
  case 0x99: // CWD
    c->regs[CPU8086_DX] =
        ((((c->regs[CPU8086_AX] & 0x8000u) != 0u) ? 0xFFFFu : 0x0000u));
    cyc = 5u;
    break;
  case 0x9A: { // CALL far ptr16:16
    uint16_t new_ip = fetch16(c);
    uint16_t new_cs = fetch16(c);
    push16(c, c->sregs[CPU8086_CS]);
    push16(c, c->ip);
    if (load_seg(c, CPU8086_CS, new_cs)) {
      c->ip = new_ip;
    }
    cyc = 28u;
    break;
  }
  case 0x9B: // WAIT
    cyc = 4u;
    break;
  case 0x9C: // PUSHF
    push16(c, flags_mask(c, c->flags));
    cyc = 10u;
    break;
  case 0x9D: { // POPF（V30 は MD 保持、80286 PM は特権レベルに従い IOPL/IF
               // 保護）
    uint16_t nf = pop16(c);
    if ((c->model == CPU8086_MODEL_V30)) {
      uint16_t md = (uint16_t)(c->flags & CPU8086_MD);
      c->flags = (uint16_t)((flags_mask(c, nf) & (~CPU8086_MD)) | md);
    } else if (is_pm(c)) {
      uint8_t iopl = (uint8_t)((c->flags >> 12) & 3u);
      uint16_t keep = 0u;
      if ((c->cpl > 0u)) {
        keep |= CPU8086_IOPL_MASK;
      }
      if ((c->cpl > iopl)) {
        keep |= CPU8086_IF;
      }
      c->flags = (uint16_t)((flags_mask(c, nf) & (~keep)) | (c->flags & keep));
    } else {
      c->flags = flags_mask(c, nf);
    }
    cyc = 8u;
    break;
  }
  case 0x9E: // SAHF
    c->flags =
        (uint16_t)((c->flags & 0xFF00u) | ((get_r8(c, 4u) & 0xD5u) | 2u));
    cyc = 4u;
    break;
  case 0x9F: // LAHF
    set_r8(c, 4u, (uint8_t)(flags_mask(c, c->flags) & 0xFFu));
    cyc = 4u;
    break;

  // MOV AL/AX, moffs
  case 0xA0: {
    uint16_t off = fetch16(c);
    set_r8(c, 0u, rd8_sreg(c, ((seg_ov >= 0) ? seg_ov : CPU8086_DS), off));
    cyc = 10u;
    break;
  }
  case 0xA1: {
    uint16_t off = fetch16(c);
    c->regs[CPU8086_AX] =
        rd16_sreg(c, ((seg_ov >= 0) ? seg_ov : CPU8086_DS), off);
    cyc = 10u;
    break;
  }
  case 0xA2: {
    uint16_t off = fetch16(c);
    wr8_sreg(c, ((seg_ov >= 0) ? seg_ov : CPU8086_DS), off, get_r8(c, 0u));
    cyc = 10u;
    break;
  }
  case 0xA3: {
    uint16_t off = fetch16(c);
    wr16_sreg(c, ((seg_ov >= 0) ? seg_ov : CPU8086_DS), off,
              c->regs[CPU8086_AX]);
    cyc = 10u;
    break;
  }

  // ストリング命令（A4..A7, AA..AF）
  case 0xA4:
  case 0xA5:
  case 0xA6:
  case 0xA7:
  case 0xAA:
  case 0xAB:
  case 0xAC:
  case 0xAD:
  case 0xAE:
  case 0xAF:
    cyc = exec_string(c, op, seg_ov, rep);
    break;

  case 0xA8: // TEST AL, imm8
    (void)alu8(c, 4u, get_r8(c, 0u), fetch8(c));
    break;
  case 0xA9: // TEST AX, imm16
    (void)alu16(c, 4u, c->regs[CPU8086_AX], fetch16(c));
    break;

  // MOV r8, imm8 / MOV r16, imm16
  case 0xB0:
  case 0xB1:
  case 0xB2:
  case 0xB3:
  case 0xB4:
  case 0xB5:
  case 0xB6:
  case 0xB7:
    set_r8(c, (uint8_t)(op & 7u), fetch8(c));
    break;
  case 0xB8:
  case 0xB9:
  case 0xBA:
  case 0xBB:
  case 0xBC:
  case 0xBD:
  case 0xBE:
  case 0xBF:
    c->regs[(op & 7u)] = fetch16(c);
    break;

  // 80186 / V30 即値シフト（C0 / C1）
  case 0xC0: {
    uint8_t cnt;
    decode_modrm(c, seg_ov, (&m));
    cnt = fetch8(c);
    write_rm8(c, (&m), shift8(c, m.reg, read_rm8(c, (&m)), cnt));
    cyc = 8u;
    break;
  }
  case 0xC1: {
    uint8_t cnt;
    decode_modrm(c, seg_ov, (&m));
    cnt = fetch8(c);
    write_rm16(c, (&m), shift16(c, m.reg, read_rm16(c, (&m)), cnt));
    cyc = 8u;
    break;
  }
  case 0xC2: { // RET imm16
    uint16_t imm = fetch16(c);
    c->ip = pop16(c);
    c->regs[CPU8086_SP] = (uint16_t)(c->regs[CPU8086_SP] + imm);
    cyc = 20u;
    break;
  }
  case 0xC3: // RET
    c->ip = pop16(c);
    cyc = 16u;
    break;
  case 0xC4: // LES
    decode_modrm(c, seg_ov, (&m));
    c->regs[m.reg] = rd16_sreg(c, m.sreg, m.off);
    (void)load_seg(c, CPU8086_ES, rd16_sreg(c, m.sreg, (uint16_t)(m.off + 2u)));
    cyc = 16u;
    break;
  case 0xC5: // LDS
    decode_modrm(c, seg_ov, (&m));
    c->regs[m.reg] = rd16_sreg(c, m.sreg, m.off);
    (void)load_seg(c, CPU8086_DS, rd16_sreg(c, m.sreg, (uint16_t)(m.off + 2u)));
    cyc = 16u;
    break;
  case 0xC6: { // MOV r/m8, imm8
    uint8_t imm;
    decode_modrm(c, seg_ov, (&m));
    imm = fetch8(c);
    write_rm8(c, (&m), imm);
    cyc = ((m.is_reg ? 4u : 10u));
    break;
  }
  case 0xC7: { // MOV r/m16, imm16
    uint16_t imm;
    decode_modrm(c, seg_ov, (&m));
    imm = fetch16(c);
    write_rm16(c, (&m), imm);
    cyc = ((m.is_reg ? 4u : 10u));
    break;
  }
  case 0xC8: { // ENTER imm16, imm8 (186/V30)
    uint16_t alloc_sz = fetch16(c);
    uint8_t level = (uint8_t)(fetch8(c) & 0x1Fu);
    uint16_t frame_temp;
    push16(c, c->regs[CPU8086_BP]);
    frame_temp = c->regs[CPU8086_SP];
    if ((level > 0u)) {
      uint8_t i;
      for ((i = 1u); (i < level); (i++)) {
        c->regs[CPU8086_BP] = (uint16_t)(c->regs[CPU8086_BP] - 2u);
        push16(c, rd16_sreg(c, CPU8086_SS, c->regs[CPU8086_BP]));
      }
      push16(c, frame_temp);
    }
    c->regs[CPU8086_BP] = frame_temp;
    c->regs[CPU8086_SP] = (uint16_t)(c->regs[CPU8086_SP] - alloc_sz);
    cyc = (uint32_t)(15u + (level * 16u));
    break;
  }
  case 0xC9: // LEAVE (186/V30/286)
    c->regs[CPU8086_SP] = c->regs[CPU8086_BP];
    c->regs[CPU8086_BP] = pop16(c);
    cyc = 8u;
    break;
  case 0xCA: { // RETF imm16
    uint16_t imm = fetch16(c);
    uint16_t nip = pop16(c);
    uint16_t ncs = pop16(c);
    c->regs[CPU8086_SP] = (uint16_t)(c->regs[CPU8086_SP] + imm);
    if (load_seg(c, CPU8086_CS, ncs)) {
      c->ip = nip;
    }
    cyc = 25u;
    break;
  }
  case 0xCB: { // RETF
    uint16_t nip = pop16(c);
    uint16_t ncs = pop16(c);
    if (load_seg(c, CPU8086_CS, ncs)) {
      c->ip = nip;
    }
    cyc = 26u;
    break;
  }
  case 0xCC: // INT 3
    raise_int(c, 3u);
    cyc = 52u;
    break;
  case 0xCD: // INT imm8
    raise_int(c, fetch8(c));
    cyc = 51u;
    break;
  case 0xCE: // INTO
    if (((c->flags & CPU8086_OF) != 0u)) {
      raise_int(c, 4u);
      cyc = 53u;
    }
    break;
  case 0xCF: { // IRET
    uint16_t nip = pop16(c);
    uint16_t ncs = pop16(c);
    uint16_t nf = pop16(c);
    if (load_seg(c, CPU8086_CS, ncs)) {
      c->ip = nip;
      c->flags = flags_mask(c, nf);
    }
    cyc = 32u;
    break;
  }

  // シフト / ローテート（D0..D3）
  case 0xD0:
    decode_modrm(c, seg_ov, (&m));
    write_rm8(c, (&m), shift8(c, m.reg, read_rm8(c, (&m)), 1u));
    cyc = ((m.is_reg ? 2u : 15u));
    break;
  case 0xD1:
    decode_modrm(c, seg_ov, (&m));
    write_rm16(c, (&m), shift16(c, m.reg, read_rm16(c, (&m)), 1u));
    cyc = ((m.is_reg ? 2u : 15u));
    break;
  case 0xD2:
    decode_modrm(c, seg_ov, (&m));
    write_rm8(c, (&m), shift8(c, m.reg, read_rm8(c, (&m)), get_r8(c, 1u)));
    cyc = ((m.is_reg ? 8u : 20u));
    break;
  case 0xD3:
    decode_modrm(c, seg_ov, (&m));
    write_rm16(c, (&m), shift16(c, m.reg, read_rm16(c, (&m)), get_r8(c, 1u)));
    cyc = ((m.is_reg ? 8u : 20u));
    break;

  case 0xD4: { // AAM imm8
    uint8_t base = fetch8(c);
    uint8_t al = get_r8(c, 0u);
    if ((base == 0u)) {
      if ((c->model != CPU8086_MODEL_8086)) {
        c->ip = start_ip;
      }
      raise_int(c, 0u);
      cyc = 50u;
    } else {
      set_r8(c, 4u, (uint8_t)(al / base));
      set_r8(c, 0u, (uint8_t)(al % base));
      set_flag(c, ((CPU8086_CF | CPU8086_OF) | CPU8086_AF), false);
      set_szp8(c, get_r8(c, 0u));
      cyc = 83u;
    }
    break;
  }
  case 0xD5: { // AAD imm8
    uint8_t base = fetch8(c);
    uint8_t al = get_r8(c, 0u);
    uint8_t ah = get_r8(c, 4u);
    uint8_t prod = (uint8_t)(ah * base);
    uint16_t sum = (uint16_t)((uint16_t)al + (uint16_t)prod);
    uint8_t r8 = (uint8_t)sum;
    set_r8(c, 0u, r8);
    set_r8(c, 4u, 0u);
    set_flag(c, CPU8086_CF, (sum > 0xFFu));
    set_flag(c, CPU8086_AF, ((((al ^ prod) ^ r8) & 0x10u) != 0u));
    set_flag(c, CPU8086_OF, ((((al ^ r8) & (prod ^ r8)) & 0x80u) != 0u));
    set_szp8(c, r8);
    cyc = 60u;
    break;
  }
  case 0xD6: // SALC (8086 / V30) / #UD (80186 / 80286)
    if (((c->model == CPU8086_MODEL_80186) ||
         (c->model == CPU8086_MODEL_80286))) {
      c->ip = start_ip;
      raise_int(c, 6u);
      cyc = 30u;
    } else {
      set_r8(c, 0u, (((c->flags & CPU8086_CF) != 0u) ? 0xFFu : 0x00u));
    }
    break;
  case 0xD7: { // XLAT
    int sr = (((seg_ov >= 0) ? seg_ov : CPU8086_DS));
    uint16_t off = (uint16_t)(c->regs[CPU8086_BX] + (uint16_t)get_r8(c, 0u));
    set_r8(c, 0u, rd8_sreg(c, sr, off));
    cyc = 11u;
    break;
  }
  case 0xD8:
  case 0xD9:
  case 0xDA:
  case 0xDB:
  case 0xDC:
  case 0xDD:
  case 0xDE:
  case 0xDF: // ESC (x87 なし: ModR/M だけ消費)
    decode_modrm(c, seg_ov, (&m));
    cyc = 8u;
    break;

  // LOOP / JCXZ
  case 0xE0:
  case 0xE1:
  case 0xE2: {
    int8_t d = (int8_t)fetch8(c);
    c->regs[CPU8086_CX] = (uint16_t)(c->regs[CPU8086_CX] - 1u);
    bool zf = (((c->flags & CPU8086_ZF) != 0u));
    bool take = (((c->regs[CPU8086_CX] != 0u) &&
                  ((op == 0xE2u) || ((op == 0xE1u) ? zf : (!zf)))));
    if (take) {
      c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)d);
      cyc = 17u;
    } else {
      cyc = 5u;
    }
    break;
  }
  case 0xE3: { // JCXZ
    int8_t d = (int8_t)fetch8(c);
    if ((c->regs[CPU8086_CX] == 0u)) {
      c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)d);
      cyc = 18u;
    } else {
      cyc = 6u;
    }
    break;
  }

  // I/O ポート
  case 0xE4:
    set_r8(c, 0u, io_rd8(c, fetch8(c)));
    cyc = 10u;
    break;
  case 0xE5:
    c->regs[CPU8086_AX] = io_rd16(c, fetch8(c));
    cyc = 10u;
    break;
  case 0xE6:
    io_wr8(c, fetch8(c), get_r8(c, 0u));
    cyc = 10u;
    break;
  case 0xE7:
    io_wr16(c, fetch8(c), c->regs[CPU8086_AX]);
    cyc = 10u;
    break;
  case 0xEC:
    set_r8(c, 0u, io_rd8(c, c->regs[CPU8086_DX]));
    cyc = 8u;
    break;
  case 0xED:
    c->regs[CPU8086_AX] = io_rd16(c, c->regs[CPU8086_DX]);
    cyc = 8u;
    break;
  case 0xEE:
    io_wr8(c, c->regs[CPU8086_DX], get_r8(c, 0u));
    cyc = 8u;
    break;
  case 0xEF:
    io_wr16(c, c->regs[CPU8086_DX], c->regs[CPU8086_AX]);
    cyc = 8u;
    break;

  // CALL / JMP
  case 0xE8: { // CALL rel16
    uint16_t d = fetch16(c);
    push16(c, c->ip);
    c->ip = (uint16_t)(c->ip + d);
    cyc = 19u;
    break;
  }
  case 0xE9: { // JMP rel16
    uint16_t d = fetch16(c);
    c->ip = (uint16_t)(c->ip + d);
    cyc = 15u;
    break;
  }
  case 0xEA: { // JMP far ptr16:16
    uint16_t new_ip = fetch16(c);
    uint16_t new_cs = fetch16(c);
    if (load_seg(c, CPU8086_CS, new_cs)) {
      c->ip = new_ip;
    }
    cyc = 15u;
    break;
  }
  case 0xEB: { // JMP rel8
    int8_t d = (int8_t)fetch8(c);
    c->ip = (uint16_t)(c->ip + (uint16_t)(int16_t)d);
    cyc = 15u;
    break;
  }

  // 制御・フラグ操作
  case 0xF4: // HLT
    c->halted = true;
    cyc = 2u;
    break;
  case 0xF5: // CMC
    c->flags ^= CPU8086_CF;
    cyc = 2u;
    break;
  case 0xF8: // CLC
    set_flag(c, CPU8086_CF, false);
    cyc = 2u;
    break;
  case 0xF9: // STC
    set_flag(c, CPU8086_CF, true);
    cyc = 2u;
    break;
  case 0xFA: // CLI
    set_flag(c, CPU8086_IF, false);
    cyc = 2u;
    break;
  case 0xFB: // STI
    set_flag(c, CPU8086_IF, true);
    c->int_shadow = 1u;
    cyc = 2u;
    break;
  case 0xFC: // CLD
    set_flag(c, CPU8086_DF, false);
    cyc = 2u;
    break;
  case 0xFD: // STD
    set_flag(c, CPU8086_DF, true);
    cyc = 2u;
    break;

  // Group 3 (F6 / F7): TEST, NOT, NEG, MUL, IMUL, DIV, IDIV
  case 0xF6: {
    uint8_t v;
    decode_modrm(c, seg_ov, (&m));
    v = read_rm8(c, (&m));
    switch (m.reg) {
    case 0:
    case 1:
      (void)alu8(c, 4u, v, fetch8(c));
      cyc = 5u;
      break;
    case 2: // NOT
      write_rm8(c, (&m), (uint8_t)(~v));
      cyc = 3u;
      break;
    case 3: // NEG
      write_rm8(c, (&m), alu8(c, 5u, 0u, v));
      set_flag(c, CPU8086_CF, (v != 0u));
      cyc = 3u;
      break;
    case 4: { // MUL r/m8
      uint16_t p = (uint16_t)((uint16_t)get_r8(c, 0u) * (uint16_t)v);
      c->regs[CPU8086_AX] = p;
      set_flag(c, (CPU8086_CF | CPU8086_OF), ((p & 0xFF00u) != 0u));
      cyc = 70u;
      break;
    }
    case 5: { // IMUL r/m8
      int16_t p =
          (int16_t)((int16_t)(int8_t)get_r8(c, 0u) * (int16_t)(int8_t)v);
      c->regs[CPU8086_AX] = (uint16_t)p;
      set_flag(c, (CPU8086_CF | CPU8086_OF),
               (p != (int16_t)(int8_t)(p & 0xFF)));
      cyc = 80u;
      break;
    }
    case 6: { // DIV r/m8
      uint16_t num = c->regs[CPU8086_AX];
      if (((v == 0u) || ((num / v) > 0xFFu))) {
        if ((c->model != CPU8086_MODEL_8086)) {
          c->ip = start_ip;
        }
        raise_int(c, 0u);
        cyc = 80u;
      } else {
        set_r8(c, 0u, (uint8_t)(num / v));
        set_r8(c, 4u, (uint8_t)(num % v));
        cyc = 80u;
      }
      break;
    }
    default: { // IDIV r/m8 (7)
      int16_t num = (int16_t)c->regs[CPU8086_AX];
      int16_t den = (int16_t)(int8_t)v;
      int min_q = (((c->model == CPU8086_MODEL_8086) ? -127 : -128));
      if ((((den == 0) || ((num / den) > 127)) || ((num / den) < min_q))) {
        if ((c->model != CPU8086_MODEL_8086)) {
          c->ip = start_ip;
        }
        raise_int(c, 0u);
        cyc = 101u;
      } else {
        set_r8(c, 0u, (uint8_t)(int8_t)(num / den));
        set_r8(c, 4u, (uint8_t)(int8_t)(num % den));
        cyc = 101u;
      }
      break;
    }
    }
    break;
  }
  case 0xF7: {
    uint16_t v;
    decode_modrm(c, seg_ov, (&m));
    v = read_rm16(c, (&m));
    switch (m.reg) {
    case 0:
    case 1:
      (void)alu16(c, 4u, v, fetch16(c));
      cyc = 5u;
      break;
    case 2: // NOT
      write_rm16(c, (&m), (uint16_t)(~v));
      cyc = 3u;
      break;
    case 3: // NEG
      write_rm16(c, (&m), alu16(c, 5u, 0u, v));
      set_flag(c, CPU8086_CF, (v != 0u));
      cyc = 3u;
      break;
    case 4: { // MUL r/m16
      uint32_t p = (((uint32_t)c->regs[CPU8086_AX] * (uint32_t)v));
      c->regs[CPU8086_AX] = (uint16_t)(p & 0xFFFFu);
      c->regs[CPU8086_DX] = (uint16_t)(p >> 16);
      set_flag(c, (CPU8086_CF | CPU8086_OF), (c->regs[CPU8086_DX] != 0u));
      cyc = 118u;
      break;
    }
    case 5: { // IMUL r/m16
      int32_t p =
          (((int32_t)(int16_t)c->regs[CPU8086_AX] * (int32_t)(int16_t)v));
      c->regs[CPU8086_AX] = (uint16_t)(p & 0xFFFF);
      c->regs[CPU8086_DX] = (uint16_t)((uint32_t)p >> 16);
      set_flag(c, (CPU8086_CF | CPU8086_OF),
               (p != (int32_t)(int16_t)(p & 0xFFFF)));
      cyc = 128u;
      break;
    }
    case 6: { // DIV r/m16
      uint32_t num = ((((uint32_t)c->regs[CPU8086_DX] << 16) |
                       (uint32_t)c->regs[CPU8086_AX]));
      if (((v == 0u) || ((num / v) > 0xFFFFu))) {
        if ((c->model != CPU8086_MODEL_8086)) {
          c->ip = start_ip;
        }
        raise_int(c, 0u);
        cyc = 144u;
      } else {
        c->regs[CPU8086_AX] = (uint16_t)(num / v);
        c->regs[CPU8086_DX] = (uint16_t)(num % v);
        cyc = 144u;
      }
      break;
    }
    default: { // IDIV r/m16 (7)
      int32_t num = (int32_t)(((uint32_t)c->regs[CPU8086_DX] << 16) |
                              (uint32_t)c->regs[CPU8086_AX]);
      int32_t den = (int32_t)(int16_t)v;
      int32_t min_q = (((c->model == CPU8086_MODEL_8086) ? -32767 : -32768));
      if ((((den == 0) || ((num / den) > 32767)) || ((num / den) < min_q))) {
        if ((c->model != CPU8086_MODEL_8086)) {
          c->ip = start_ip;
        }
        raise_int(c, 0u);
        cyc = 165u;
      } else {
        c->regs[CPU8086_AX] = (uint16_t)(int16_t)(num / den);
        c->regs[CPU8086_DX] = (uint16_t)(int16_t)(num % den);
        cyc = 165u;
      }
      break;
    }
    }
    break;
  }

  // Group 4 (FE): INC / DEC r/m8
  case 0xFE: {
    uint8_t a;
    uint8_t res;
    decode_modrm(c, seg_ov, (&m));
    if ((m.reg == 0u)) {
      a = read_rm8(c, (&m));
      res = (uint8_t)(a + 1u);
      write_rm8(c, (&m), res);
      set_flag(c, CPU8086_OF, (a == 0x7Fu));
      set_flag(c, CPU8086_AF, ((res & 0x0Fu) == 0u));
      set_szp8(c, res);
      cyc = ((m.is_reg ? 3u : 15u));
    } else if ((m.reg == 1u)) {
      a = read_rm8(c, (&m));
      res = (uint8_t)(a - 1u);
      write_rm8(c, (&m), res);
      set_flag(c, CPU8086_OF, (a == 0x80u));
      set_flag(c, CPU8086_AF, ((a & 0x0Fu) == 0u));
      set_szp8(c, res);
      cyc = ((m.is_reg ? 3u : 15u));
    } else if ((c->model != CPU8086_MODEL_8086)) {
      c->ip = start_ip;
      raise_int(c, 6u);
      cyc = 30u;
    }
    break;
  }

  // Group 5 (FF): INC / DEC / CALL / CALLF / JMP / JMPF / PUSH
  case 0xFF: {
    uint16_t a;
    uint16_t res;
    decode_modrm(c, seg_ov, (&m));
    switch (m.reg) {
    case 0: // INC r/m16
      a = read_rm16(c, (&m));
      res = (uint16_t)(a + 1u);
      write_rm16(c, (&m), res);
      set_flag(c, CPU8086_OF, (a == 0x7FFFu));
      set_flag(c, CPU8086_AF, ((res & 0x0Fu) == 0u));
      set_szp16(c, res);
      cyc = ((m.is_reg ? 3u : 15u));
      break;
    case 1: // DEC r/m16
      a = read_rm16(c, (&m));
      res = (uint16_t)(a - 1u);
      write_rm16(c, (&m), res);
      set_flag(c, CPU8086_OF, (a == 0x8000u));
      set_flag(c, CPU8086_AF, ((a & 0x0Fu) == 0u));
      set_szp16(c, res);
      cyc = ((m.is_reg ? 3u : 15u));
      break;
    case 2: // CALL r/m16
      a = read_rm16(c, (&m));
      push16(c, c->ip);
      c->ip = a;
      cyc = 16u;
      break;
    case 3: { // CALL far m16:16
      uint16_t nip = rd16_sreg(c, m.sreg, m.off);
      uint16_t ncs = rd16_sreg(c, m.sreg, (uint16_t)(m.off + 2u));
      push16(c, c->sregs[CPU8086_CS]);
      push16(c, c->ip);
      if (load_seg(c, CPU8086_CS, ncs)) {
        c->ip = nip;
      }
      cyc = 37u;
      break;
    }
    case 4: // JMP r/m16
      c->ip = read_rm16(c, (&m));
      cyc = 11u;
      break;
    case 5: { // JMP far m16:16
      uint16_t nip = rd16_sreg(c, m.sreg, m.off);
      uint16_t ncs = rd16_sreg(c, m.sreg, (uint16_t)(m.off + 2u));
      if (load_seg(c, CPU8086_CS, ncs)) {
        c->ip = nip;
      }
      cyc = 24u;
      break;
    }
    case 6:
    case 7: // PUSH r/m16
      if ((((m.is_reg) && (m.rm == CPU8086_SP)) &&
           (c->model != CPU8086_MODEL_80286))) {
        c->regs[CPU8086_SP] = (uint16_t)(c->regs[CPU8086_SP] - 2u);
        wr16_sreg(c, CPU8086_SS, c->regs[CPU8086_SP], c->regs[CPU8086_SP]);
      } else {
        push16(c, read_rm16(c, (&m)));
      }
      cyc = 16u;
      break;
    default:
      break;
    }
    break;
  }

  default:
    // 80186 / V30 の未定義命令は INT 6 (#UD)
    if ((c->model != CPU8086_MODEL_8086)) {
      c->ip = start_ip;
      raise_int(c, 6u);
      cyc = 30u;
    }
    break;
  }
  return cyc;
}

// ============================================================================
// 公開 API
// ============================================================================

void cpu8086_init_model(cpu8086_t *c, cpu8086_model_t model,
                        uint8_t (*rd)(void *, uint32_t),
                        void (*wr)(void *, uint32_t, uint8_t), void *ctx) {
  uint32_t i;
  c->model = (uint8_t)model;
  for ((i = 0u); (i < 8u); (i++)) {
    c->regs[i] = 0u;
  }
  for ((i = 0u); (i < 4u); (i++)) {
    c->sregs[i] = 0u;
    c->seg_base[i] = 0u;
    c->seg_limit[i] = 0xFFFFu;
    c->seg_access[i] = (((i == CPU8086_CS) ? 0x9Bu : 0x93u));
  }
  c->addr_mask = (((model == CPU8086_MODEL_80286) ? 0xFFFFFFu : 0xFFFFFu));
  c->msw = (((model == CPU8086_MODEL_80286) ? 0xFFF0u : 0u));
  c->gdtr_base = 0u;
  c->gdtr_limit = 0xFFFFu;
  c->idtr_base = 0u;
  c->idtr_limit = 0x03FFu;
  c->ldtr = 0u;
  c->ldtr_base = 0u;
  c->ldtr_limit = 0u;
  c->tr = 0u;
  c->tr_base = 0u;
  c->tr_limit = 0u;
  c->cpl = 0u;
  c->ip = 0u;
  c->flags = flags_mask(c, ((model == CPU8086_MODEL_V30) ? CPU8086_MD : 0u));
  c->cycles = 0u;
  c->halted = false;
  c->jam = false;
  c->stop_pc_en = false;
  c->stop_pc = 0u;
  c->irq_level = false;
  c->nmi_pending = false;
  c->irq_vector = 0x08u;
  c->int_shadow = 0u;
  c->ctx = ctx;
  c->read = rd;
  c->write = wr;
  c->io_read = default_io_read;
  c->io_write = default_io_write;
  c->int_ack = 0;
  for ((i = 0u); (i < 256u); (i++)) {
    c->rd_page[i] = 0;
    c->wr_page[i] = 0;
  }
}

void cpu8086_init(cpu8086_t *c, uint8_t (*rd)(void *, uint32_t),
                  void (*wr)(void *, uint32_t, uint8_t), void *ctx) {
  cpu8086_init_model(c, CPU8086_MODEL_8086, rd, wr, ctx);
}

void cpu8086_set_io(cpu8086_t *c, uint8_t (*io_rd)(void *, uint16_t),
                    void (*io_wr)(void *, uint16_t, uint8_t)) {
  c->io_read = ((io_rd ? io_rd : default_io_read));
  c->io_write = ((io_wr ? io_wr : default_io_write));
}

void cpu8086_set_int_ack(cpu8086_t *c, uint8_t (*ack)(void *)) {
  c->int_ack = ack;
}

void cpu80286_set_a20(cpu8086_t *c, bool enable) {
  if ((c->model == CPU8086_MODEL_80286)) {
    c->addr_mask = ((enable ? 0xFFFFFFu : 0xFFFFFu));
  }
}

void cpu8086_reset(cpu8086_t *c) {
  uint32_t i;
  for ((i = 0u); (i < 8u); (i++)) {
    c->regs[i] = 0u;
  }
  for ((i = 0u); (i < 4u); (i++)) {
    c->sregs[i] = 0u;
    c->seg_base[i] = 0u;
    c->seg_limit[i] = 0xFFFFu;
    c->seg_access[i] = (((i == CPU8086_CS) ? 0x9Bu : 0x93u));
  }
  if ((c->model == CPU8086_MODEL_80286)) {
    c->sregs[CPU8086_CS] = 0xF000u;
    c->seg_base[CPU8086_CS] = 0xFF0000u;
    c->ip = 0xFFF0u;
    c->msw = 0xFFF0u;
    c->gdtr_base = 0u;
    c->gdtr_limit = 0xFFFFu;
    c->idtr_base = 0u;
    c->idtr_limit = 0x03FFu;
    c->ldtr = 0u;
    c->ldtr_base = 0u;
    c->ldtr_limit = 0u;
    c->tr = 0u;
    c->tr_base = 0u;
    c->tr_limit = 0u;
    c->cpl = 0u;
  } else {
    c->sregs[CPU8086_CS] = 0xFFFFu;
    c->seg_base[CPU8086_CS] = 0xFFFF0u;
    c->ip = 0u;
  }
  c->flags = flags_mask(c, ((c->model == CPU8086_MODEL_V30) ? CPU8086_MD : 0u));
  c->halted = false;
  c->jam = false;
  c->nmi_pending = false;
  c->int_shadow = 0u;
}

void cpu8086_set_irq(cpu8086_t *c, bool level) { c->irq_level = level; }

void cpu8086_irq(cpu8086_t *c, uint8_t vector) {
  c->irq_vector = vector;
  c->irq_level = true;
}

void cpu8086_nmi(cpu8086_t *c) { c->nmi_pending = true; }

uint32_t cpu8086_step(cpu8086_t *c) {
  uint32_t cyc;
  bool tf_before;
  uint8_t shadow_before;
  if (c->jam) {
    return 0u;
  }
  // 割り込みの受理（int_shadow == 0 のとき）
  if ((c->int_shadow == 0u)) {
    if (c->nmi_pending) {
      c->nmi_pending = false;
      raise_int(c, 2u);
      c->cycles += 50u;
      return 50u;
    }
    if (((c->irq_level) && ((c->flags & CPU8086_IF) != 0u))) {
      uint8_t vec = ((c->int_ack ? c->int_ack(c->ctx) : c->irq_vector));
      c->irq_level = false;
      raise_int(c, vec);
      c->cycles += 61u;
      return 61u;
    }
  }
  if (c->halted) {
    c->cycles += 4u;
    return 4u;
  }
  tf_before = (((c->flags & CPU8086_TF) != 0u));
  shadow_before = c->int_shadow;
  c->int_shadow = 0u;

  if (((c->model == CPU8086_MODEL_V30) && ((c->flags & CPU8086_MD) == 0u))) {
    cyc = step_8080(c);
  } else {
    cyc = step_native(c);
  }
  c->cycles += cyc;

  // トラップ割り込み（INT 1）
  if ((((tf_before) && (shadow_before == 0u)) && (c->int_shadow == 0u))) {
    raise_int(c, 1u);
    c->cycles += 50u;
    cyc += 50u;
  }
  return cyc;
}

uint32_t cpu8086_run(cpu8086_t *c, uint32_t max_cycles) {
  uint32_t done = 0u;
  while ((done < max_cycles)) {
    if (c->jam) {
      break;
    }
    if (((c->stop_pc_en) && (seg_phys(c, CPU8086_CS, c->ip) == c->stop_pc))) {
      break;
    }
    done += cpu8086_step(c);
  }
  return done;
}
