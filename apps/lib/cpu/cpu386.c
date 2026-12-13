// Intel 80386（IA-32）の共通 CPU 部品（2026-12-06、SPEC_sidplay.md §5.2.1）。
//
// リアルモード・32 ビットプロテクトモード・2 段ページング（CR0.PG）・SIB・
// 0x66/0x67 オーバーライド・386 拡張命令群を備える。
#include "cpu386.h"
#include <math.h>
#include <stddef.h>
#include <string.h>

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

// CPUID の機能ビットの組み合わせ（マクロは規約の対象外）。
#define X86_FEAT_486DX (CPU386_FEAT_FPU)
#define X86_FEAT_PENTIUM                                                     \
  (CPU386_FEAT_FPU | CPU386_FEAT_VME | CPU386_FEAT_DE | CPU386_FEAT_PSE |    \
   CPU386_FEAT_TSC | CPU386_FEAT_MSR | CPU386_FEAT_MCE | CPU386_FEAT_CX8)
#define X86_FEAT_PENTIUM_MMX (X86_FEAT_PENTIUM | CPU386_FEAT_MMX)
#define X86_FEAT_P6                                                          \
  (X86_FEAT_PENTIUM | CPU386_FEAT_PAE | CPU386_FEAT_SEP |                    \
   CPU386_FEAT_MTRR | CPU386_FEAT_PGE | CPU386_FEAT_CMOV)

static inline bool is_pm(const cpu386_t *c) {
  return (((c->cr[0] & CPU386_CR0_PE) != 0u));
}

static inline bool is_vm86(const cpu386_t *c) {
  return ((is_pm(c) && ((c->eflags & CPU386_VM) != 0u)));
}

static inline bool cpu_is_486(const cpu386_t *c) {
  return ((c->model >= CPU386_MODEL_486SX));
}

static inline bool cpu_is_pentium(const cpu386_t *c) {
  return ((c->model >= CPU386_MODEL_PENTIUM));
}

static inline bool cpu_is_p6(const cpu386_t *c) {
  return ((c->model >= CPU386_MODEL_P6));
}

static inline uint32_t eflags_mask(uint32_t f) {
  return (((f & 0x00237FD5u) | 0x00000002u));
}

static inline uint8_t get_r8(const cpu386_t *c, uint8_t r) {
  uint32_t v = c->regs[(r & 3u)];
  return (uint8_t)(((r & 4u) != 0u) ? ((v >> 8) & 0xFFu) : (v & 0xFFu));
}

static inline void set_r8(cpu386_t *c, uint8_t r, uint8_t v) {
  uint32_t *p = (&c->regs[(r & 3u)]);
  if (((r & 4u) != 0u)) {
    *p = ((((*p) & 0xFFFF00FFu) | ((uint32_t)v << 8)));
  } else {
    *p = ((((*p) & 0xFFFFFF00u) | (uint32_t)v));
  }
}

static inline uint16_t get_r16(const cpu386_t *c, uint8_t r) {
  return (uint16_t)(c->regs[(r & 7u)] & 0xFFFFu);
}

static inline void set_r16(cpu386_t *c, uint8_t r, uint16_t v) {
  c->regs[(r & 7u)] = (((c->regs[(r & 7u)] & 0xFFFF0000u) | (uint32_t)v));
}

static inline uint16_t rd16_phys(cpu386_t *c, uint32_t pa) {
  uint8_t lo = cpu386_rd_phys(c, pa);
  uint8_t hi = cpu386_rd_phys(c, (pa + 1u));
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline uint32_t rd32_phys(cpu386_t *c, uint32_t pa) {
  uint32_t lo = (uint32_t)rd16_phys(c, pa);
  uint32_t hi = (uint32_t)rd16_phys(c, (pa + 2u));
  return ((lo | (hi << 16)));
}

static inline void wr32_phys(cpu386_t *c, uint32_t pa, uint32_t v) {
  cpu386_wr_phys(c, (pa + 0u), (uint8_t)(v & 0xFFu));
  cpu386_wr_phys(c, (pa + 1u), (uint8_t)((v >> 8) & 0xFFu));
  cpu386_wr_phys(c, (pa + 2u), (uint8_t)((v >> 16) & 0xFFu));
  cpu386_wr_phys(c, (pa + 3u), (uint8_t)((v >> 24) & 0xFFu));
}

// 64 ビットのセグメント相対読み書き（x87 / CMPXCHG8B 用）。
static uint64_t rd64_sreg(cpu386_t *c, int sr, uint32_t off);
static void wr64_sreg(cpu386_t *c, int sr, uint32_t off, uint64_t v);

static inline uint64_t rd64_phys(cpu386_t *c, uint32_t pa) {
  return (((uint64_t)rd32_phys(c, pa) |
           ((uint64_t)rd32_phys(c, (pa + 4u)) << 32)));
}

static inline void wr64_phys(cpu386_t *c, uint32_t pa, uint64_t v) {
  wr32_phys(c, pa, (uint32_t)(v & 0xFFFFFFFFu));
  wr32_phys(c, (pa + 4u), (uint32_t)(v >> 32));
}

static void raise_int_ex(cpu386_t *c, uint8_t vec, bool has_err,
                         uint32_t err_code);

static bool page_fault(cpu386_t *c, uint32_t lin, bool is_write,
                       bool user, bool rsvd, bool present) {
  uint32_t err = 0u;
  c->cr[2] = lin;
  c->eip = c->insn_eip;
  if (rsvd) {
    err |= 8u;
  }
  if (is_write) {
    err |= 2u;
  }
  if (user) {
    err |= 4u;
  }
  if (present) {
    err |= 1u;
  }
  raise_int_ex(c, 14u, true, err);
  c->faulted = true;
  return false;
}

// PAE（CR4.PAE=1）の 3 段ページング。Pentium Pro の範囲。
static bool lin_to_phys_pae(cpu386_t *c, uint32_t lin, bool is_write,
                            uint32_t *phys) {
  uint32_t pdpt = ((c->cr[3] & 0xFFFFFFE0u));
  uint64_t e;
  uint64_t base;
  bool user = ((c->cpl == 3u));
  e = rd64_phys(c, (pdpt + (((lin >> 30) & 3u) * 8u)));
  if (((e & 1u) == 0u)) {
    return page_fault(c, lin, is_write, user, false, false);
  }
  if ((user && ((e & 4u) == 0u))) {
    return page_fault(c, lin, is_write, user, false, true);
  }
  base = ((e & 0x000FFFFFFFFFF000ull));
  e = rd64_phys(c, ((uint32_t)base + (((lin >> 21) & 0x1FFu) * 8u)));
  if (((e & 1u) == 0u)) {
    return page_fault(c, lin, is_write, user, false, false);
  }
  if (((user && ((e & 4u) == 0u)) || (is_write && ((e & 2u) == 0u)))) {
    return page_fault(c, lin, is_write, user, false, true);
  }
  if (((e & 0x80u) != 0u)) { // 2MB ページ
    uint64_t npde = (((e | 0x20u) | (is_write ? 0x40u : 0u)));
    if ((npde != e)) {
      wr64_phys(c, ((uint32_t)base + (((lin >> 21) & 0x1FFu) * 8u)), npde);
    }
    *phys = (uint32_t)((e & 0x000FFFFFFFE00000ull) | (lin & 0x1FFFFFu));
    return true;
  }
  base = ((e & 0x000FFFFFFFFFF000ull));
  e = rd64_phys(c, ((uint32_t)base + (((lin >> 12) & 0x1FFu) * 8u)));
  if (((e & 1u) == 0u)) {
    return page_fault(c, lin, is_write, user, false, false);
  }
  if (((user && ((e & 4u) == 0u)) || (is_write && ((e & 2u) == 0u)))) {
    return page_fault(c, lin, is_write, user, false, true);
  }
  {
    uint64_t npte = (((e | 0x20u) | (is_write ? 0x40u : 0u)));
    if ((npte != e)) {
      wr64_phys(c, ((uint32_t)base + (((lin >> 12) & 0x1FFu) * 8u)), npte);
    }
  }
  *phys = (uint32_t)((e & 0x000FFFFFFFFFF000ull) | (lin & 0xFFFu));
  return true;
}

// 2 段ページング変換（CR0.PG == 1 のとき）
void cpu386_tlb_flush(cpu386_t *c) {
  for (uint32_t i = 0u; (i < CPU386_TLB_ENTRIES); (i++)) {
    c->tlb[i].valid = 0u;
  }
}

static void pt_mark(cpu386_t *c, uint32_t pa) {
  const uint32_t page = ((pa >> 12));
  if ((page < ((uint32_t)CPU386_PT_MAP_BYTES * 8u))) {
    c->pt_map[(page >> 3)] |= ((uint8_t)(1u << (page & 7u)));
  }
}

static bool lin_to_phys(cpu386_t *c, uint32_t lin, bool is_write,
                        uint32_t *phys) {
  uint32_t pd_addr;
  uint32_t pde;
  uint32_t pt_addr;
  uint32_t pte;
  if (((c->cr[0] & CPU386_CR0_PG) == 0u)) {
    *phys = lin;
    return true;
  }
  if (((c->cr[4] & CPU386_CR4_PAE) != 0u)) {
    return lin_to_phys_pae(c, lin, is_write, phys);
  }
  const uint32_t vpn = ((lin >> 12));
  cpu386_tlb_ent_t *te = (&c->tlb[(vpn & (CPU386_TLB_ENTRIES - 1u))]);
  if (((te->valid) && (te->vpn == vpn))) {
    if (((c->cpl == 3u) &&
         ((((te->perm & 1u) == 0u) ||
           (is_write && ((te->perm & 2u) == 0u)))))) {
      return page_fault(c, lin, is_write, true, false, true);
    }
    *phys = ((te->ppage | (lin & 0xFFFu)));
    return true;
  }
  pd_addr = (((c->cr[3] & 0xFFFFF000u) | ((lin >> 22) << 2)));
  pde = rd32_phys(c, pd_addr);
  pt_mark(c, (c->cr[3] & 0xFFFFF000u));
  if (((pde & 1u) == 0u)) {
    return page_fault(c, lin, is_write, (c->cpl == 3u), false, false);
  }
  // 4MB ページ（PSE。CR4.PSE=1 かつ PDE.PS=1）
  if ((((c->cr[4] & CPU386_CR4_PSE) != 0u) && ((pde & 0x80u) != 0u))) {
    if ((c->cpl == 3u)) {
      bool user_ok = (((pde & 4u) != 0u));
      bool wr_ok = (((!is_write) || ((pde & 2u) != 0u)));
      if (((!user_ok) || (!wr_ok))) {
        return page_fault(c, lin, is_write, true, false, true);
      }
    }
    {
      uint32_t npde = (((pde | 0x20u) | (is_write ? 0x40u : 0u)));
      if ((npde != pde)) {
        c->in_pt_walk = true;
        wr32_phys(c, pd_addr, npde);
        c->in_pt_walk = false;
      }
    }
    *phys = (((pde & 0xFFC00000u) | (lin & 0x3FFFFFu)));
    te->vpn = vpn;
    te->ppage = ((pde & 0xFFC00000u));
    uint8_t perm = 0u;
    if (((pde & 4u) != 0u)) {
      perm |= 1u;
    }
    if (((pde & 2u) != 0u)) {
      perm |= 2u;
    }
    te->perm = perm;
    te->valid = 1u;
    return true;
  }
  pt_addr = (((pde & 0xFFFFF000u) | (((lin >> 12) & 0x3FFu) << 2)));
  pt_mark(c, (pde & 0xFFFFF000u));
  pte = rd32_phys(c, pt_addr);
  if (((pte & 1u) == 0u)) {
    return page_fault(c, lin, is_write, (c->cpl == 3u), false, false);
  }
  if ((c->cpl == 3u)) {
    bool user_ok = ((((pde & 4u) != 0u) && ((pte & 4u) != 0u)));
    bool wr_ok = (((!is_write) || (((pde & 2u) != 0u) && ((pte & 2u) != 0u))));
    if (((!user_ok) || (!wr_ok))) {
      return page_fault(c, lin, is_write, true, false, true);
    }
  }
  // Accessed / Dirty ビットを更新（この中の書き込みでは TLB を捨てない）
  c->in_pt_walk = true;
  if (((pde & 0x20u) == 0u)) {
    wr32_phys(c, pd_addr, (pde | 0x20u));
  }
  uint32_t npte = (((pte | 0x20u) | (is_write ? 0x40u : 0u)));
  if ((npte != pte)) {
    wr32_phys(c, pt_addr, npte);
  }
  c->in_pt_walk = false;
  *phys = (((pte & 0xFFFFF000u) | (lin & 0xFFFu)));
  te->vpn = vpn;
  te->ppage = ((pte & 0xFFFFF000u));
  uint8_t perm = 0u;
  if ((((pde & 4u) != 0u) && ((pte & 4u) != 0u))) {
    perm |= 1u;
  }
  if ((((pde & 2u) != 0u) && ((pte & 2u) != 0u))) {
    perm |= 2u;
  }
  te->perm = perm;
  te->valid = 1u;
  return true;
}

static inline uint8_t rd8_lin(cpu386_t *c, uint32_t lin) {
  if (c->faulted) {
    return 0u;
  }
  if (((c->cr[0] & CPU386_CR0_PG) == 0u)) {
    uint32_t pa = ((lin & c->addr_mask));
    uint32_t pg = ((pa >> 12));
    if (((pg < 256u) && (c->rd_page[pg] != NULL))) {
      return c->rd_page[pg][(pa & 0xFFFu)];
    }
    return c->read(c->ctx, pa);
  }
  uint32_t pa = 0u;
  if ((!lin_to_phys(c, lin, false, (&pa)))) {
    return 0u;
  }
  return cpu386_rd_phys(c, pa);
}

uint8_t cpu386_rd_lin(cpu386_t *c, uint32_t lin) {
  return (rd8_lin(c, lin));
}

static inline void wr8_lin(cpu386_t *c, uint32_t lin, uint8_t v) {
  if (c->faulted) {
    return;
  }
  if (((c->cr[0] & CPU386_CR0_PG) == 0u)) {
    uint32_t pa = ((lin & c->addr_mask));
    uint32_t pg = ((pa >> 12));
    if (((pg < 256u) && (c->wr_page[pg] != NULL))) {
      c->wr_page[pg][(pa & 0xFFFu)] = v;
      return;
    }
    c->write(c->ctx, pa, v);
    return;
  }
  uint32_t pa = 0u;
  if ((!lin_to_phys(c, lin, true, (&pa)))) {
    return;
  }
  cpu386_wr_phys(c, pa, v);
}

void cpu386_wr_lin(cpu386_t *c, uint32_t lin, uint8_t v) { wr8_lin(c, lin, v); }

static inline uint16_t rd16_lin(cpu386_t *c, uint32_t lin) {
  if (((!c->faulted) && ((c->cr[0] & CPU386_CR0_PG) == 0u))) {
    uint32_t pa = ((lin & c->addr_mask));
    uint32_t off = ((pa & 0xFFFu));
    uint32_t pg = ((pa >> 12));
    if ((((off < 0xFFFu) && (pg < 256u)) && (c->rd_page[pg] != NULL))) {
      const uint8_t *p = ((c->rd_page[pg] + off));
      return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    }
  }
  if (c->read16) {
    uint32_t la = ((lin & c->addr_mask));
    if ((((la >= 0xA8000u) && (la < 0xC0000u)) ||
         ((la >= 0xE0000u) && (la < 0xE8000u)))) {
      uint16_t w = 0u;
      if (c->read16(c->ctx, la, (&w))) {
        return w;
      }
    }
  }
  uint8_t lo = rd8_lin(c, lin);
  uint8_t hi = rd8_lin(c, (lin + 1u));
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline void wr16_lin(cpu386_t *c, uint32_t lin, uint16_t v) {
  if (((!c->faulted) && ((c->cr[0] & CPU386_CR0_PG) == 0u))) {
    uint32_t pa = ((lin & c->addr_mask));
    uint32_t off = ((pa & 0xFFFu));
    uint32_t pg = ((pa >> 12));
    if ((((off < 0xFFFu) && (pg < 256u)) && (c->wr_page[pg] != NULL))) {
      uint8_t *p = ((c->wr_page[pg] + off));
      p[0] = (uint8_t)(v & 0xFFu);
      p[1] = (uint8_t)(v >> 8);
      return;
    }
  }
  if (c->write16) {
    uint32_t la = ((lin & c->addr_mask));
    if ((((la >= 0xA8000u) && (la < 0xC0000u)) ||
         ((la >= 0xE0000u) && (la < 0xE8000u)))) {
      if (c->write16(c->ctx, la, v)) {
        return;
      }
    }
  }
  wr8_lin(c, lin, (uint8_t)(v & 0xFFu));
  wr8_lin(c, (lin + 1u), (uint8_t)(v >> 8));
}

static inline uint32_t rd32_lin(cpu386_t *c, uint32_t lin) {
  uint32_t lo = (uint32_t)rd16_lin(c, lin);
  uint32_t hi = (uint32_t)rd16_lin(c, (lin + 2u));
  return ((lo | (hi << 16)));
}

static inline void wr32_lin(cpu386_t *c, uint32_t lin, uint32_t v) {
  wr16_lin(c, lin, (uint16_t)(v & 0xFFFFu));
  wr16_lin(c, (lin + 2u), (uint16_t)(v >> 16));
}

static inline uint8_t rd8_sreg(cpu386_t *c, int sr, uint32_t off) {
  return rd8_lin(c, (c->seg_base[sr] + off));
}

static inline void wr8_sreg(cpu386_t *c, int sr, uint32_t off, uint8_t v) {
  wr8_lin(c, (c->seg_base[sr] + off), v);
}

static inline uint16_t rd16_sreg(cpu386_t *c, int sr, uint32_t off) {
  return rd16_lin(c, (c->seg_base[sr] + off));
}

static inline void wr16_sreg(cpu386_t *c, int sr, uint32_t off, uint16_t v) {
  wr16_lin(c, (c->seg_base[sr] + off), v);
}

static inline uint32_t rd32_sreg(cpu386_t *c, int sr, uint32_t off) {
  return rd32_lin(c, (c->seg_base[sr] + off));
}

static inline void wr32_sreg(cpu386_t *c, int sr, uint32_t off, uint32_t v) {
  wr32_lin(c, (c->seg_base[sr] + off), v);
}

static inline uint8_t rd8_sys(cpu386_t *c, uint32_t lin) {
  uint8_t saved = c->cpl;
  c->cpl = 0u;
  uint8_t v = rd8_lin(c, lin);
  c->cpl = saved;
  return v;
}

static inline uint16_t rd16_sys(cpu386_t *c, uint32_t lin) {
  uint8_t saved = c->cpl;
  c->cpl = 0u;
  uint16_t v = rd16_lin(c, lin);
  c->cpl = saved;
  return v;
}

static inline uint32_t rd32_sys(cpu386_t *c, uint32_t lin) {
  uint8_t saved = c->cpl;
  c->cpl = 0u;
  uint32_t v = rd32_lin(c, lin);
  c->cpl = saved;
  return v;
}

static inline uint8_t fetch8(cpu386_t *c) {
  uint8_t v = rd8_sreg(c, CPU386_CS, c->eip);
  if (c->faulted) {
    return 0u;
  }
  if (((c->seg_flags[CPU386_CS] & 0x40u) != 0u)) {
    c->eip = ((c->eip + 1u));
  } else {
    c->eip = (((c->eip + 1u) & 0xFFFFu));
  }
  return v;
}

static inline uint16_t fetch16(cpu386_t *c) {
  uint8_t lo = fetch8(c);
  uint8_t hi = fetch8(c);
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline uint32_t fetch32(cpu386_t *c) {
  uint32_t lo = (uint32_t)fetch16(c);
  uint32_t hi = (uint32_t)fetch16(c);
  return ((lo | (hi << 16)));
}

static inline bool is_ss32(const cpu386_t *c) {
  return (((c->seg_flags[CPU386_SS] & 0x40u) != 0u));
}

static void push16(cpu386_t *c, uint16_t v) {
  if (is_ss32(c)) {
    c->regs[CPU386_ESP] -= 2u;
    wr16_sreg(c, CPU386_SS, c->regs[CPU386_ESP], v);
  } else {
    uint16_t sp = (uint16_t)(get_r16(c, CPU386_ESP) - 2u);
    set_r16(c, CPU386_ESP, sp);
    wr16_sreg(c, CPU386_SS, (uint32_t)sp, v);
  }
}

static uint16_t pop16(cpu386_t *c) {
  uint16_t v;
  if (is_ss32(c)) {
    v = rd16_sreg(c, CPU386_SS, c->regs[CPU386_ESP]);
    c->regs[CPU386_ESP] += 2u;
  } else {
    uint16_t sp = get_r16(c, CPU386_ESP);
    v = rd16_sreg(c, CPU386_SS, (uint32_t)sp);
    set_r16(c, CPU386_ESP, (uint16_t)(sp + 2u));
  }
  return v;
}

static void push32(cpu386_t *c, uint32_t v) {
  if (is_ss32(c)) {
    c->regs[CPU386_ESP] -= 4u;
    wr32_sreg(c, CPU386_SS, c->regs[CPU386_ESP], v);
  } else {
    uint16_t sp = (uint16_t)(get_r16(c, CPU386_ESP) - 4u);
    set_r16(c, CPU386_ESP, sp);
    wr32_sreg(c, CPU386_SS, (uint32_t)sp, v);
  }
}

static uint32_t pop32(cpu386_t *c) {
  uint32_t v;
  if (is_ss32(c)) {
    v = rd32_sreg(c, CPU386_SS, c->regs[CPU386_ESP]);
    c->regs[CPU386_ESP] += 4u;
  } else {
    uint16_t sp = get_r16(c, CPU386_ESP);
    v = rd32_sreg(c, CPU386_SS, (uint32_t)sp);
    set_r16(c, CPU386_ESP, (uint16_t)(sp + 4u));
  }
  return v;
}

static inline uint8_t io_rd8(cpu386_t *c, uint16_t port) {
  return c->io_read(c->ctx, port);
}

static inline uint16_t io_rd16(cpu386_t *c, uint16_t port) {
  uint8_t lo = c->io_read(c->ctx, port);
  uint8_t hi = c->io_read(c->ctx, (uint16_t)(port + 1u));
  return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static inline uint32_t io_rd32(cpu386_t *c, uint16_t port) {
  uint32_t lo = (uint32_t)io_rd16(c, port);
  uint32_t hi = (uint32_t)io_rd16(c, (uint16_t)(port + 2u));
  return ((lo | (hi << 16)));
}

static inline void io_wr8(cpu386_t *c, uint16_t port, uint8_t v) {
  c->io_write(c->ctx, port, v);
}

static inline void io_wr16(cpu386_t *c, uint16_t port, uint16_t v) {
  c->io_write(c->ctx, port, (uint8_t)(v & 0xFFu));
  c->io_write(c->ctx, (uint16_t)(port + 1u), (uint8_t)(v >> 8));
}

static inline void io_wr32(cpu386_t *c, uint16_t port, uint32_t v) {
  io_wr16(c, port, (uint16_t)(v & 0xFFFFu));
  io_wr16(c, (uint16_t)(port + 2u), (uint16_t)(v >> 16));
}

static inline void set_flag(cpu386_t *c, uint32_t mask, bool on) {
  if (on) {
    c->eflags |= mask;
  } else {
    c->eflags &= (~mask);
  }
}

static inline void set_szp8(cpu386_t *c, uint8_t r) {
  uint32_t f = ((c->eflags & (~((CPU386_SF | CPU386_ZF) | CPU386_PF))));
  if (((r & 0x80u) != 0u)) {
    f |= CPU386_SF;
  }
  if ((r == 0u)) {
    f |= CPU386_ZF;
  }
  if ((k_parity[r] != 0u)) {
    f |= CPU386_PF;
  }
  c->eflags = f;
}

static inline void set_szp16(cpu386_t *c, uint16_t r) {
  uint32_t f = ((c->eflags & (~((CPU386_SF | CPU386_ZF) | CPU386_PF))));
  if (((r & 0x8000u) != 0u)) {
    f |= CPU386_SF;
  }
  if ((r == 0u)) {
    f |= CPU386_ZF;
  }
  if ((k_parity[(r & 0xFFu)] != 0u)) {
    f |= CPU386_PF;
  }
  c->eflags = f;
}

static inline void set_szp32(cpu386_t *c, uint32_t r) {
  uint32_t f = ((c->eflags & (~((CPU386_SF | CPU386_ZF) | CPU386_PF))));
  if (((r & 0x80000000u) != 0u)) {
    f |= CPU386_SF;
  }
  if ((r == 0u)) {
    f |= CPU386_ZF;
  }
  if ((k_parity[(r & 0xFFu)] != 0u)) {
    f |= CPU386_PF;
  }
  c->eflags = f;
}

// ============================================================================
// 80386 デスクリプタ・セグメントロード・割り込み
// ============================================================================

static bool read_desc386(cpu386_t *c, uint16_t sel, uint32_t *base,
                         uint32_t *limit, uint8_t *access, uint8_t *flags) {
  uint32_t idx = (uint32_t)(sel & 0xFFF8u);
  uint32_t tbl_base;
  uint32_t tbl_limit;
  uint32_t addr;
  uint32_t lim;
  uint8_t b6;
  if (((sel & 4u) != 0u)) {
    if (((c->ldtr & 0xFFF8u) == 0u)) {
      return false;
    }
    tbl_base = c->ldtr_base;
    tbl_limit = c->ldtr_limit;
  } else {
    if ((idx == 0u)) {
      return false;
    }
    tbl_base = c->gdtr_base;
    tbl_limit = c->gdtr_limit;
  }
  if (((idx + 7u) > tbl_limit)) {
    return false;
  }
  addr = ((tbl_base + idx));
  lim = (uint32_t)rd16_sys(c, addr);
  b6 = rd8_sys(c, (addr + 6u));
  lim |= (((uint32_t)(b6 & 0x0Fu) << 16));
  if (((b6 & 0x80u) != 0u)) { // G=1 (4KB 粒度)
    lim = (((lim << 12) | 0xFFFu));
  }
  *limit = lim;
  *base = ((((uint32_t)rd16_sys(c, (addr + 2u)) |
             ((uint32_t)rd8_sys(c, (addr + 4u)) << 16)) |
            ((uint32_t)rd8_sys(c, (addr + 7u)) << 24)));
  *access = rd8_sys(c, (addr + 5u));
  *flags = (uint8_t)(b6 & 0xF0u);
  return true;
}

static bool load_seg(cpu386_t *c, int sr, uint16_t sel) {
  if (((!is_pm(c)) || is_vm86(c))) {
    c->sregs[sr] = sel;
    c->seg_base[sr] = (((uint32_t)sel << 4));
    c->seg_limit[sr] = 0xFFFFu;
    if (is_vm86(c)) {
      c->seg_access[sr] = (((sr == CPU386_CS) ? 0xFBu : 0xF3u));
      if ((sr == CPU386_CS)) {
        c->cpl = 3u;
      }
    } else {
      c->seg_access[sr] = (((sr == CPU386_CS) ? 0x9Bu : 0x93u));
    }
    c->seg_flags[sr] = 0u;
    return true;
  }
  if (((((sel & 0xFFFCu) == 0u) && (sr != CPU386_CS)) && (sr != CPU386_SS))) {
    c->sregs[sr] = sel;
    c->seg_base[sr] = 0u;
    c->seg_limit[sr] = 0u;
    c->seg_access[sr] = 0u;
    c->seg_flags[sr] = 0u;
    return true;
  }
  uint32_t base = 0u;
  uint32_t limit = 0u;
  uint8_t acc = 0u;
  uint8_t fl = 0u;
  if ((!read_desc386(c, sel, (&base), (&limit), (&acc), (&fl)))) {
    c->eip = c->insn_eip;
    raise_int_ex(c, 13u, true, (uint32_t)(sel & 0xFFFCu));
    c->faulted = true;
    return false;
  }
  if (((acc & 0x10u) == 0u)) {
    c->eip = c->insn_eip;
    raise_int_ex(c, 13u, true, (uint32_t)(sel & 0xFFFCu));
    c->faulted = true;
    return false;
  }
  if (((acc & 0x80u) == 0u)) {
    uint8_t exc = (((sr == CPU386_SS) ? 12u : 11u));
    c->eip = c->insn_eip;
    raise_int_ex(c, exc, true, (uint32_t)(sel & 0xFFFCu));
    c->faulted = true;
    return false;
  }
  c->sregs[sr] = sel;
  c->seg_base[sr] = base;
  c->seg_limit[sr] = limit;
  c->seg_access[sr] = acc;
  c->seg_flags[sr] = fl;
  if ((sr == CPU386_CS)) {
    c->cpl = (uint8_t)(sel & 3u);
  }
  return true;
}

static bool pop_seg(cpu386_t *c, int sr, bool op32) {
  bool was_ss32 = is_ss32(c);
  uint32_t sp =
      ((was_ss32 ? c->regs[CPU386_ESP] : (uint32_t)get_r16(c, CPU386_ESP)));
  uint16_t sel = rd16_sreg(c, CPU386_SS, sp);
  if (c->faulted) {
    return false;
  }
  if ((!load_seg(c, sr, sel))) {
    return false;
  }
  uint32_t adj = ((op32 ? 4u : 2u));
  if (was_ss32) {
    c->regs[CPU386_ESP] += adj;
  } else {
    set_r16(c, CPU386_ESP, (uint16_t)(get_r16(c, CPU386_ESP) + adj));
  }
  return true;
}

static void raise_int_ex(cpu386_t *c, uint8_t vec, bool has_err,
                         uint32_t err_code) {
  c->halted = false;
  uint32_t old_eflags = c->eflags;
  if (is_pm(c)) {
    uint32_t off = (((uint32_t)vec * 8u));
    uint32_t addr;
    uint32_t new_eip;
    uint16_t new_cs;
    uint8_t acc;
    uint8_t type;
    uint8_t old_cpl = c->cpl;
    bool from_v86 = (((old_eflags & CPU386_VM) != 0u));
    if (((off + 7u) > (uint32_t)c->idtr_limit)) {
      c->jam = true;
      return;
    }
    addr = ((c->idtr_base + off));
    new_eip = (((uint32_t)rd16_sys(c, addr) |
                ((uint32_t)rd16_sys(c, (addr + 6u)) << 16)));
    new_cs = rd16_sys(c, (addr + 2u));
    acc = rd8_sys(c, (addr + 5u));
    type = (uint8_t)(acc & 0x0Fu);
    if ((((acc & 0x80u) == 0u) ||
         ((((type != 6u) && (type != 7u)) && (type != 14u)) &&
          (type != 15u)))) {
      c->jam = true;
      return;
    }
    // 割り込み先のコードセグメントの DPL を見て、必要なら TSS の
    // 内側リングスタックへ切り替える（286 TSS は SPn/SSn、386 TSS は
    // ESPn/SSn）。V86 からは必ず ring 0 へ移行し、GS/FS/DS/ES も積む。
    uint32_t cs_base = 0u;
    uint32_t cs_limit = 0u;
    uint8_t cs_acc = 0u;
    uint8_t cs_flags = 0u;
    if (((!read_desc386(c, new_cs, (&cs_base), (&cs_limit), (&cs_acc),
                        (&cs_flags))) ||
         (((cs_acc & 0x18u) != 0x18u) || ((cs_acc & 0x80u) == 0u)))) {
      c->jam = true;
      return;
    }
    uint8_t target_dpl = (uint8_t)((cs_acc >> 5) & 3u);
    if (((target_dpl > old_cpl) || (from_v86 && (target_dpl != 0u)))) {
      c->jam = true;
      return;
    }
    bool switch_stack = (((target_dpl < old_cpl) || from_v86));
    uint16_t old_gs = c->sregs[CPU386_GS];
    uint16_t old_fs = c->sregs[CPU386_FS];
    uint16_t old_ds = c->sregs[CPU386_DS];
    uint16_t old_es = c->sregs[CPU386_ES];
    uint16_t old_ss = c->sregs[CPU386_SS];
    uint16_t old_sp = (uint16_t)get_r16(c, CPU386_ESP);
    uint32_t old_esp = c->regs[CPU386_ESP];
    if (switch_stack) {
      if (((c->tr == 0u) || (c->tr_limit < 0x2Bu))) {
        c->jam = true;
        return;
      }
      bool tss32 = ((c->tr_limit >= 0x67u));
      uint16_t new_ss;
      uint32_t new_sp;
      if (tss32) {
        new_sp = rd32_sys(c, ((c->tr_base + 4u) + ((uint32_t)target_dpl * 8u)));
        new_ss = rd16_sys(c, ((c->tr_base + 8u) + ((uint32_t)target_dpl * 8u)));
      } else {
        new_sp = rd16_sys(c, ((c->tr_base + 2u) + ((uint32_t)target_dpl * 4u)));
        new_ss = rd16_sys(c, ((c->tr_base + 4u) + ((uint32_t)target_dpl * 4u)));
      }
      // V86 からの割り込みでは、TSS の SS0 はプロテクトモードの
      // セレクタである。VM を落とし、特権を target_dpl にしてから積む。
      c->eflags &= (~CPU386_VM);
      c->cpl = target_dpl;
      if (((new_ss == 0u) || (!load_seg(c, CPU386_SS, new_ss)))) {
        c->jam = true;
        return;
      }
      c->regs[CPU386_ESP] = new_sp;
    } else {
      c->cpl = target_dpl;
    }
    if (((type == 14u) || (type == 15u))) { // 386 32 ビットゲート
      if (switch_stack) {
        if (from_v86) {
          push32(c, (uint32_t)old_gs);
          push32(c, (uint32_t)old_fs);
          push32(c, (uint32_t)old_ds);
          push32(c, (uint32_t)old_es);
        }
        push32(c, (uint32_t)old_ss);
        push32(c, old_esp);
      }
      push32(c, eflags_mask(old_eflags));
      push32(c, (uint32_t)c->sregs[CPU386_CS]);
      push32(c, c->eip);
      if (has_err) {
        push32(c, err_code);
      }
    } else { // 286 16 ビットゲート
      new_eip &= 0xFFFFu;
      if (switch_stack) {
        if (from_v86) {
          push16(c, old_gs);
          push16(c, old_fs);
          push16(c, old_ds);
          push16(c, old_es);
        }
        push16(c, old_ss);
        push16(c, old_sp);
      }
      push16(c, (uint16_t)eflags_mask(old_eflags));
      push16(c, c->sregs[CPU386_CS]);
      push16(c, (uint16_t)c->eip);
      if (has_err) {
        push16(c, (uint16_t)err_code);
      }
    }
    if (from_v86) {
      // Intel 386 仕様: V86 から ring 0 へ移行したら DS/ES/FS/GS を 0 にする
      static const int k_v86_segs[4] = {CPU386_DS, CPU386_ES, CPU386_FS,
                                        CPU386_GS};
      for (int i = 0; (i < 4); (i++)) {
        int sr = k_v86_segs[i];
        c->sregs[sr] = 0u;
        c->seg_base[sr] = 0u;
        c->seg_limit[sr] = 0u;
        c->seg_access[sr] = 0u;
        c->seg_flags[sr] = 0u;
      }
    }
    c->eflags &= (~(((CPU386_TF | CPU386_VM) | CPU386_RF) | CPU386_NT));
    if (((type == 6u) || (type == 14u))) {
      c->eflags &= (~CPU386_IF);
    }
    c->sregs[CPU386_CS] = (uint16_t)((new_cs & 0xFFFCu) | (uint16_t)target_dpl);
    c->seg_base[CPU386_CS] = cs_base;
    c->seg_limit[CPU386_CS] = cs_limit;
    c->seg_access[CPU386_CS] = cs_acc;
    c->seg_flags[CPU386_CS] = cs_flags;
    c->cpl = target_dpl;
    c->eip = new_eip;
    return;
  }
  push16(c, (uint16_t)eflags_mask(c->eflags));
  push16(c, c->sregs[CPU386_CS]);
  push16(c, (uint16_t)c->eip);
  c->eflags &= (~(CPU386_IF | CPU386_TF));
  // 実モードの IVT は常に線形 0（IDTR は使わない）。プロテクトモードから
  // 実モードへ戻ったとき idtr_base が残っていても、そちらを読んではいけない。
  uint32_t ivt = (((uint32_t)vec * 4u));
  uint16_t nip = rd16_lin(c, ivt);
  uint16_t ncs = rd16_lin(c, (ivt + 2u));
  c->eip = (uint32_t)nip;
  (void)load_seg(c, CPU386_CS, ncs);
}

static void raise_int(cpu386_t *c, uint8_t vec) {
  raise_int_ex(c, vec, false, 0u);
}

// ソフトウェア INT（INT n / INT3 / INTO）の特権検査（Intel 386 仕様）。
//   - 実モード: そのまま IVT へ配送
//   - V86 の INT n（check_iopl=true）: IOPL < 3 なら常に #GP(0)。
//     IOPL == 3 でも IVT へ直接飛ばず、必ず保護モード IDT を経由する。
//   - V86 の INT3 / INTO（check_iopl=false）および通常保護モード:
//     IDT ゲートの DPL < CPL なら #GP(n*8+2)、非 present なら #NP(n*8+2)。
static void pm_soft_int(cpu386_t *c, uint8_t n, uint32_t start_eip,
                        bool check_iopl) {
  if ((!is_pm(c))) {
    raise_int(c, n);
    return;
  }
  if (((is_vm86(c) && check_iopl) &&
       ((c->eflags & CPU386_IOPL_MASK) != CPU386_IOPL_MASK))) {
    c->eip = start_eip;
    raise_int_ex(c, 13u, true, 0u);
    return;
  }
  uint32_t err = ((((uint32_t)n * 8u) | 2u));
  if (((((uint32_t)n * 8u) + 7u) > (uint32_t)c->idtr_limit)) {
    c->eip = start_eip;
    raise_int_ex(c, 13u, true, err);
    return;
  }
  uint8_t acc = rd8_sys(c, ((c->idtr_base + ((uint32_t)n * 8u)) + 5u));
  uint8_t gate_dpl = (uint8_t)((acc >> 5) & 3u);
  if ((gate_dpl < c->cpl)) {
    c->eip = start_eip;
    raise_int_ex(c, 13u, true, err);
    return;
  }
  if (((acc & 0x80u) == 0u)) {
    c->eip = start_eip;
    raise_int_ex(c, 11u, true, err);
    return;
  }
  raise_int(c, n);
}

// I/O ポート許可判定（Intel 386 仕様）。
//   - 実モード: 常に許可
//   - 通常保護モード: CPL <= IOPL なら許可。CPL > IOPL なら TSS IOPB を検査
//   - V86 モード: IOPL にかかわらず常に TSS IOPB を検査（IOPL==3 でも検査）
//   IOPB が無い・tr_limit を超えるポートはビット=1（禁止 -> #GP(0)）。
static bool io_allowed(cpu386_t *c, uint16_t port, uint8_t width) {
  if ((!is_pm(c))) {
    return true;
  }
  if ((!is_vm86(c))) {
    uint8_t iopl = (uint8_t)((c->eflags >> 12) & 3u);
    if ((c->cpl <= iopl)) {
      return true;
    }
  }
  if (((c->tr == 0u) || (c->tr_limit < 0x67u))) {
    return false;
  }
  uint16_t base = rd16_sys(c, (c->tr_base + 0x66u));
  for (uint8_t i = 0u; (i < width); (i++)) {
    uint32_t p = (((uint32_t)port + (uint32_t)i));
    if ((p > 0xFFFFu)) {
      return false;
    }
    uint32_t off = (((uint32_t)base + (p >> 3)));
    if ((off > (uint32_t)c->tr_limit)) {
      return false;
    }
    uint8_t b = rd8_sys(c, (c->tr_base + off));
    if ((((b >> (p & 7u)) & 1u) != 0u)) {
      return false;
    }
  }
  return true;
}

// ============================================================================
// ModR/M + SIB デコード（16 ビット / 32 ビット両対応）
// ============================================================================

typedef struct {
  uint8_t mod;
  uint8_t reg;
  uint8_t rm;
  bool is_reg;
  int sreg;
  uint32_t off;
} modrm386_t;

static void decode_modrm(cpu386_t *c, int seg_ov, bool ad32, modrm386_t *m) {
  uint8_t b = fetch8(c);
  int def_seg = CPU386_DS;
  uint32_t off = 0u;
  m->mod = (uint8_t)((b >> 6) & 3u);
  m->reg = (uint8_t)((b >> 3) & 7u);
  m->rm = (uint8_t)(b & 7u);
  if ((m->mod == 3u)) {
    m->is_reg = true;
    m->sreg = CPU386_DS;
    m->off = 0u;
    return;
  }
  m->is_reg = false;
  if ((!ad32)) {
    if (((m->mod == 0u) && (m->rm == 6u))) {
      off = (uint32_t)fetch16(c);
    } else {
      switch (m->rm) {
      case 0:
        off = (uint32_t)(uint16_t)(get_r16(c, CPU386_EBX) +
                                   get_r16(c, CPU386_ESI));
        break;
      case 1:
        off = (uint32_t)(uint16_t)(get_r16(c, CPU386_EBX) +
                                   get_r16(c, CPU386_EDI));
        break;
      case 2:
        off = (uint32_t)(uint16_t)(get_r16(c, CPU386_EBP) +
                                   get_r16(c, CPU386_ESI));
        def_seg = CPU386_SS;
        break;
      case 3:
        off = (uint32_t)(uint16_t)(get_r16(c, CPU386_EBP) +
                                   get_r16(c, CPU386_EDI));
        def_seg = CPU386_SS;
        break;
      case 4:
        off = (uint32_t)get_r16(c, CPU386_ESI);
        break;
      case 5:
        off = (uint32_t)get_r16(c, CPU386_EDI);
        break;
      case 6:
        off = (uint32_t)get_r16(c, CPU386_EBP);
        def_seg = CPU386_SS;
        break;
      default:
        off = (uint32_t)get_r16(c, CPU386_EBX);
        break;
      }
      if ((m->mod == 1u)) {
        off = (((off + (uint32_t)(int32_t)(int8_t)fetch8(c)) & 0xFFFFu));
      } else if ((m->mod == 2u)) {
        off = (((off + (uint32_t)fetch16(c)) & 0xFFFFu));
      }
    }
  } else {
    if (((m->mod == 0u) && (m->rm == 5u))) {
      off = fetch32(c);
    } else if ((m->rm == 4u)) { // SIB バイト
      uint8_t sib = fetch8(c);
      uint8_t scale = (uint8_t)((sib >> 6) & 3u);
      uint8_t index = (uint8_t)((sib >> 3) & 7u);
      uint8_t base = (uint8_t)(sib & 7u);
      if (((m->mod == 0u) && (base == 5u))) {
        off = fetch32(c);
      } else {
        off = c->regs[base];
        if (((base == 4u) || (base == 5u))) {
          def_seg = CPU386_SS;
        }
      }
      if ((index != 4u)) {
        off += ((c->regs[index] << scale));
      }
      if ((m->mod == 1u)) {
        off += (uint32_t)(int32_t)(int8_t)fetch8(c);
      } else if ((m->mod == 2u)) {
        off += fetch32(c);
      }
    } else {
      off = c->regs[m->rm];
      if ((m->rm == 5u)) {
        def_seg = CPU386_SS;
      }
      if ((m->mod == 1u)) {
        off += (uint32_t)(int32_t)(int8_t)fetch8(c);
      } else if ((m->mod == 2u)) {
        off += fetch32(c);
      }
    }
  }
  m->sreg = (((seg_ov >= 0) ? seg_ov : def_seg));
  m->off = off;
}

static inline uint8_t read_rm8(cpu386_t *c, const modrm386_t *m) {
  return ((m->is_reg ? get_r8(c, m->rm) : rd8_sreg(c, m->sreg, m->off)));
}

static inline void write_rm8(cpu386_t *c, const modrm386_t *m, uint8_t v) {
  if (m->is_reg) {
    set_r8(c, m->rm, v);
  } else {
    wr8_sreg(c, m->sreg, m->off, v);
  }
}

static inline uint16_t read_rm16(cpu386_t *c, const modrm386_t *m) {
  return ((m->is_reg ? get_r16(c, m->rm) : rd16_sreg(c, m->sreg, m->off)));
}

static inline void write_rm16(cpu386_t *c, const modrm386_t *m, uint16_t v) {
  if (m->is_reg) {
    set_r16(c, m->rm, v);
  } else {
    wr16_sreg(c, m->sreg, m->off, v);
  }
}

static inline uint32_t read_rm32(cpu386_t *c, const modrm386_t *m) {
  return ((m->is_reg ? c->regs[m->rm] : rd32_sreg(c, m->sreg, m->off)));
}

static inline void write_rm32(cpu386_t *c, const modrm386_t *m, uint32_t v) {
  if (m->is_reg) {
    c->regs[m->rm] = v;
  } else {
    wr32_sreg(c, m->sreg, m->off, v);
  }
}

// ============================================================================
// ALU / シフト（8 / 16 / 32 ビット）
// ============================================================================

static uint8_t alu8(cpu386_t *c, uint8_t op, uint8_t a, uint8_t b) {
  uint32_t cf = ((((c->eflags & CPU386_CF) != 0u) ? 1u : 0u));
  uint32_t res;
  uint8_t r;
  switch (op) {
  case 0:
    res = (((uint32_t)a + (uint32_t)b));
    r = (uint8_t)res;
    set_flag(c, CPU386_CF, (res > 0xFFu));
    set_flag(c, CPU386_OF, ((((a ^ r) & (b ^ r)) & 0x80u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp8(c, r);
    return r;
  case 1:
    r = (uint8_t)(a | b);
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp8(c, r);
    return r;
  case 2:
    res = ((((uint32_t)a + (uint32_t)b) + cf));
    r = (uint8_t)res;
    set_flag(c, CPU386_CF, (res > 0xFFu));
    set_flag(c, CPU386_OF, ((((a ^ r) & (b ^ r)) & 0x80u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp8(c, r);
    return r;
  case 3:
    res = ((((uint32_t)a - (uint32_t)b) - cf));
    r = (uint8_t)res;
    set_flag(c, CPU386_CF, ((res & 0x100u) != 0u));
    set_flag(c, CPU386_OF, ((((a ^ b) & (a ^ r)) & 0x80u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp8(c, r);
    return r;
  case 4:
    r = (uint8_t)(a & b);
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp8(c, r);
    return r;
  case 5:
  case 7:
    res = (((uint32_t)a - (uint32_t)b));
    r = (uint8_t)res;
    set_flag(c, CPU386_CF, ((res & 0x100u) != 0u));
    set_flag(c, CPU386_OF, ((((a ^ b) & (a ^ r)) & 0x80u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp8(c, r);
    return (((op == 7u) ? a : r));
  default:
    r = (uint8_t)(a ^ b);
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp8(c, r);
    return r;
  }
}

static uint16_t alu16(cpu386_t *c, uint8_t op, uint16_t a, uint16_t b) {
  uint32_t cf = ((((c->eflags & CPU386_CF) != 0u) ? 1u : 0u));
  uint32_t res;
  uint16_t r;
  switch (op) {
  case 0:
    res = (((uint32_t)a + (uint32_t)b));
    r = (uint16_t)res;
    set_flag(c, CPU386_CF, (res > 0xFFFFu));
    set_flag(c, CPU386_OF, ((((a ^ r) & (b ^ r)) & 0x8000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp16(c, r);
    return r;
  case 1:
    r = (uint16_t)(a | b);
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp16(c, r);
    return r;
  case 2:
    res = ((((uint32_t)a + (uint32_t)b) + cf));
    r = (uint16_t)res;
    set_flag(c, CPU386_CF, (res > 0xFFFFu));
    set_flag(c, CPU386_OF, ((((a ^ r) & (b ^ r)) & 0x8000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp16(c, r);
    return r;
  case 3:
    res = ((((uint32_t)a - (uint32_t)b) - cf));
    r = (uint16_t)res;
    set_flag(c, CPU386_CF, ((res & 0x10000u) != 0u));
    set_flag(c, CPU386_OF, ((((a ^ b) & (a ^ r)) & 0x8000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp16(c, r);
    return r;
  case 4:
    r = (uint16_t)(a & b);
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp16(c, r);
    return r;
  case 5:
  case 7:
    res = (((uint32_t)a - (uint32_t)b));
    r = (uint16_t)res;
    set_flag(c, CPU386_CF, ((res & 0x10000u) != 0u));
    set_flag(c, CPU386_OF, ((((a ^ b) & (a ^ r)) & 0x8000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp16(c, r);
    return (((op == 7u) ? a : r));
  default:
    r = (uint16_t)(a ^ b);
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp16(c, r);
    return r;
  }
}

static uint32_t alu32(cpu386_t *c, uint8_t op, uint32_t a, uint32_t b) {
  uint64_t cf = ((((c->eflags & CPU386_CF) != 0u) ? 1u : 0u));
  uint64_t res;
  uint32_t r;
  switch (op) {
  case 0:
    res = (((uint64_t)a + (uint64_t)b));
    r = (uint32_t)res;
    set_flag(c, CPU386_CF, (res > 0xFFFFFFFFull));
    set_flag(c, CPU386_OF, ((((a ^ r) & (b ^ r)) & 0x80000000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp32(c, r);
    return r;
  case 1:
    r = ((a | b));
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp32(c, r);
    return r;
  case 2:
    res = ((((uint64_t)a + (uint64_t)b) + cf));
    r = (uint32_t)res;
    set_flag(c, CPU386_CF, (res > 0xFFFFFFFFull));
    set_flag(c, CPU386_OF, ((((a ^ r) & (b ^ r)) & 0x80000000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp32(c, r);
    return r;
  case 3:
    res = ((((uint64_t)a - (uint64_t)b) - cf));
    r = (uint32_t)res;
    set_flag(c, CPU386_CF, ((res & 0x100000000ull) != 0u));
    set_flag(c, CPU386_OF, ((((a ^ b) & (a ^ r)) & 0x80000000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp32(c, r);
    return r;
  case 4:
    r = ((a & b));
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp32(c, r);
    return r;
  case 5:
  case 7:
    res = (((uint64_t)a - (uint64_t)b));
    r = (uint32_t)res;
    set_flag(c, CPU386_CF, ((res & 0x100000000ull) != 0u));
    set_flag(c, CPU386_OF, ((((a ^ b) & (a ^ r)) & 0x80000000u) != 0u));
    set_flag(c, CPU386_AF, ((((a ^ b) ^ r) & 0x10u) != 0u));
    set_szp32(c, r);
    return (((op == 7u) ? a : r));
  default:
    r = ((a ^ b));
    set_flag(c, ((CPU386_CF | CPU386_OF) | CPU386_AF), false);
    set_szp32(c, r);
    return r;
  }
}

static uint32_t shift_n(cpu386_t *c, uint8_t op, uint32_t val, uint8_t cnt,
                        uint8_t bits) {
  uint32_t mask = (((bits == 32u) ? 0xFFFFFFFFu : ((1u << bits) - 1u)));
  uint32_t msb_bit = ((1u << (bits - 1u)));
  uint32_t cf = ((((c->eflags & CPU386_CF) != 0u) ? 1u : 0u));
  uint32_t of = ((((c->eflags & CPU386_OF) != 0u) ? 1u : 0u));
  uint8_t i;
  cnt = (uint8_t)(cnt & 0x1Fu);
  if ((cnt == 0u)) {
    return ((val & mask));
  }
  val &= mask;
  for ((i = 0u); (i < cnt); (i++)) {
    switch (op) {
    case 0: // ROL
      cf = (((val >> (bits - 1u)) & 1u));
      val = ((((val << 1) | cf) & mask));
      of = ((((val >> (bits - 1u)) ^ cf) & 1u));
      break;
    case 1: // ROR
      cf = ((val & 1u));
      val = ((((val >> 1) | (cf << (bits - 1u))) & mask));
      of = ((((val >> (bits - 1u)) ^ (val >> (bits - 2u))) & 1u));
      break;
    case 2: { // RCL
      uint32_t ncf = (((val >> (bits - 1u)) & 1u));
      val = ((((val << 1) | cf) & mask));
      cf = ncf;
      of = ((((val >> (bits - 1u)) ^ cf) & 1u));
      break;
    }
    case 3: { // RCR
      uint32_t ncf = ((val & 1u));
      val = ((((val >> 1) | (cf << (bits - 1u))) & mask));
      cf = ncf;
      of = ((((val >> (bits - 1u)) ^ (val >> (bits - 2u))) & 1u));
      break;
    }
    case 4: // SHL / SAL
    case 6:
      cf = (((val >> (bits - 1u)) & 1u));
      val = (((val << 1) & mask));
      of = ((((val >> (bits - 1u)) ^ cf) & 1u));
      break;
    case 5: // SHR
      of = (((val >> (bits - 1u)) & 1u));
      cf = ((val & 1u));
      val = (((val >> 1) & mask));
      break;
    default: { // SAR (7)
      uint32_t sign = ((val & msb_bit));
      cf = ((val & 1u));
      val = ((((val >> 1) | sign) & mask));
      of = 0u;
      break;
    }
    }
  }
  set_flag(c, CPU386_CF, (cf != 0u));
  set_flag(c, CPU386_OF, (of != 0u));
  if ((op >= 4u)) {
    if ((bits == 8u)) {
      set_szp8(c, (uint8_t)val);
    } else if ((bits == 16u)) {
      set_szp16(c, (uint16_t)val);
    } else {
      set_szp32(c, val);
    }
  }
  return val;
}

static bool eval_cc(const cpu386_t *c, uint8_t cc) {
  bool cf = (((c->eflags & CPU386_CF) != 0u));
  bool pf = (((c->eflags & CPU386_PF) != 0u));
  bool zf = (((c->eflags & CPU386_ZF) != 0u));
  bool sf = (((c->eflags & CPU386_SF) != 0u));
  bool of = (((c->eflags & CPU386_OF) != 0u));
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
// ストリング命令（16/32 ビットオペランド・16/32 ビットアドレス対応）
// ============================================================================

static uint32_t exec_string(cpu386_t *c, uint8_t op, int seg_ov, int rep,
                            bool op32, bool ad32) {
  int sreg = (((seg_ov >= 0) ? seg_ov : CPU386_DS));
  int32_t dir = ((((c->eflags & CPU386_DF) != 0u) ? -1 : 1));
  bool is_word = (((op & 1u) != 0u));
  int32_t delta = ((is_word ? (op32 ? (dir * 4) : (dir * 2)) : dir));
  bool has_cond =
      (((((op == 0xA6u) || (op == 0xA7u)) || (op == 0xAEu)) || (op == 0xAFu)));
  uint32_t cyc = 0u;
  uint32_t cnt =
      ((ad32 ? c->regs[CPU386_ECX] : (uint32_t)get_r16(c, CPU386_ECX)));
  if (((rep != 0) && (cnt == 0u))) {
    return 5u;
  }
  // 高速パス: 16bit 前方向 REP MOVSB/MOVSW/STOSB/STOSW（ページ直結時）
  if (((((((rep != 0) && (!ad32)) && (!op32)) && (dir > 0)) &&
        ((c->cr[0] & CPU386_CR0_PG) == 0u)) &&
       ((((op == 0xA4u) || (op == 0xA5u)) || (op == 0xAAu)) ||
        (op == 0xABu)))) {
    uint32_t si = (uint32_t)get_r16(c, CPU386_ESI);
    uint32_t di = (uint32_t)get_r16(c, CPU386_EDI);
    uint32_t step_b = ((is_word ? 2u : 1u));
    while ((cnt > 0u)) {
      uint32_t dst_pa = (((c->seg_base[CPU386_ES] + di) & c->addr_mask));
      uint32_t dst_pg = ((dst_pa >> 12));
      uint32_t dst_off = ((dst_pa & 0xFFFu));
      uint8_t *dp = (((dst_pg < 256u) ? c->wr_page[dst_pg] : NULL));
      if (((op == 0xA4u) || (op == 0xA5u))) {
        uint32_t src_pa = (((c->seg_base[sreg] + si) & c->addr_mask));
        uint32_t src_pg = ((src_pa >> 12));
        uint32_t src_off = ((src_pa & 0xFFFu));
        const uint8_t *sp = (((src_pg < 256u) ? c->rd_page[src_pg] : NULL));
        if (((sp != NULL) && (dp != NULL))) {
          uint32_t srem = ((4096u - src_off));
          uint32_t drem = ((4096u - dst_off));
          uint32_t rem = (((srem < drem) ? srem : drem));
          uint32_t n = ((rem / step_b));
          if ((n > cnt)) {
            n = cnt;
          }
          if ((n > 0u)) {
            uint32_t bytes = ((n * step_b));
            const uint8_t *sptr = ((sp + src_off));
            uint8_t *dptr = ((dp + dst_off));
            for (uint32_t i = 0u; (i < bytes); (i++)) {
              dptr[i] = sptr[i];
            }
            si = (((si + bytes) & 0xFFFFu));
            di = (((di + bytes) & 0xFFFFu));
            cnt -= n;
            cyc += ((n * 4u));
            continue;
          }
        }
        if (is_word) {
          wr16_sreg(c, CPU386_ES, di, rd16_sreg(c, sreg, si));
        } else {
          wr8_sreg(c, CPU386_ES, di, rd8_sreg(c, sreg, si));
        }
        si = (((si + step_b) & 0xFFFFu));
        di = (((di + step_b) & 0xFFFFu));
      } else {
        if ((dp != NULL)) {
          uint32_t n = (((4096u - dst_off) / step_b));
          if ((n > cnt)) {
            n = cnt;
          }
          if ((n > 0u)) {
            uint8_t *dptr = ((dp + dst_off));
            if (is_word) {
              uint8_t lo = get_r8(c, 0u);
              uint8_t hi = get_r8(c, 4u);
              for (uint32_t i = 0u; (i < n); (i++)) {
                dptr[(i * 2u)] = lo;
                dptr[((i * 2u) + 1u)] = hi;
              }
            } else {
              uint8_t al = get_r8(c, 0u);
              for (uint32_t i = 0u; (i < n); (i++)) {
                dptr[i] = al;
              }
            }
            di = (((di + (n * step_b)) & 0xFFFFu));
            cnt -= n;
            cyc += ((n * 4u));
            continue;
          }
        }
        if (is_word) {
          wr16_sreg(c, CPU386_ES, di, get_r16(c, CPU386_EAX));
        } else {
          wr8_sreg(c, CPU386_ES, di, get_r8(c, 0u));
        }
        di = (((di + step_b) & 0xFFFFu));
      }
      cnt--;
      cyc += 4u;
    }
    set_r16(c, CPU386_ESI, (uint16_t)si);
    set_r16(c, CPU386_EDI, (uint16_t)di);
    set_r16(c, CPU386_ECX, 0u);
    return ((cyc + 5u));
  }
  for (;;) {
    uint32_t si =
        ((ad32 ? c->regs[CPU386_ESI] : (uint32_t)get_r16(c, CPU386_ESI)));
    uint32_t di =
        ((ad32 ? c->regs[CPU386_EDI] : (uint32_t)get_r16(c, CPU386_EDI)));
    switch (op) {
    case 0x6C:
      wr8_sreg(c, CPU386_ES, di, io_rd8(c, get_r16(c, CPU386_EDX)));
      di += (uint32_t)delta;
      break;
    case 0x6D:
      if (op32) {
        wr32_sreg(c, CPU386_ES, di, io_rd32(c, get_r16(c, CPU386_EDX)));
      } else {
        wr16_sreg(c, CPU386_ES, di, io_rd16(c, get_r16(c, CPU386_EDX)));
      }
      di += (uint32_t)delta;
      break;
    case 0x6E:
      io_wr8(c, get_r16(c, CPU386_EDX), rd8_sreg(c, sreg, si));
      si += (uint32_t)delta;
      break;
    case 0x6F:
      if (op32) {
        io_wr32(c, get_r16(c, CPU386_EDX), rd32_sreg(c, sreg, si));
      } else {
        io_wr16(c, get_r16(c, CPU386_EDX), rd16_sreg(c, sreg, si));
      }
      si += (uint32_t)delta;
      break;
    case 0xA4:
      wr8_sreg(c, CPU386_ES, di, rd8_sreg(c, sreg, si));
      si += (uint32_t)delta;
      di += (uint32_t)delta;
      break;
    case 0xA5:
      if (op32) {
        wr32_sreg(c, CPU386_ES, di, rd32_sreg(c, sreg, si));
      } else {
        wr16_sreg(c, CPU386_ES, di, rd16_sreg(c, sreg, si));
      }
      si += (uint32_t)delta;
      di += (uint32_t)delta;
      break;
    case 0xA6:
      (void)alu8(c, 7u, rd8_sreg(c, sreg, si), rd8_sreg(c, CPU386_ES, di));
      si += (uint32_t)delta;
      di += (uint32_t)delta;
      break;
    case 0xA7:
      if (op32) {
        (void)alu32(c, 7u, rd32_sreg(c, sreg, si), rd32_sreg(c, CPU386_ES, di));
      } else {
        (void)alu16(c, 7u, rd16_sreg(c, sreg, si), rd16_sreg(c, CPU386_ES, di));
      }
      si += (uint32_t)delta;
      di += (uint32_t)delta;
      break;
    case 0xAA:
      wr8_sreg(c, CPU386_ES, di, get_r8(c, 0u));
      di += (uint32_t)delta;
      break;
    case 0xAB:
      if (op32) {
        wr32_sreg(c, CPU386_ES, di, c->regs[CPU386_EAX]);
      } else {
        wr16_sreg(c, CPU386_ES, di, get_r16(c, CPU386_EAX));
      }
      di += (uint32_t)delta;
      break;
    case 0xAC:
      set_r8(c, 0u, rd8_sreg(c, sreg, si));
      si += (uint32_t)delta;
      break;
    case 0xAD:
      if (op32) {
        c->regs[CPU386_EAX] = rd32_sreg(c, sreg, si);
      } else {
        set_r16(c, CPU386_EAX, rd16_sreg(c, sreg, si));
      }
      si += (uint32_t)delta;
      break;
    case 0xAE:
      (void)alu8(c, 7u, get_r8(c, 0u), rd8_sreg(c, CPU386_ES, di));
      di += (uint32_t)delta;
      break;
    default: // 0xAF
      if (op32) {
        (void)alu32(c, 7u, c->regs[CPU386_EAX], rd32_sreg(c, CPU386_ES, di));
      } else {
        (void)alu16(c, 7u, get_r16(c, CPU386_EAX), rd16_sreg(c, CPU386_ES, di));
      }
      di += (uint32_t)delta;
      break;
    }
    if (c->faulted) {
      return ((cyc + 4u));
    }
    if (ad32) {
      c->regs[CPU386_ESI] = si;
      c->regs[CPU386_EDI] = di;
    } else {
      set_r16(c, CPU386_ESI, (uint16_t)si);
      set_r16(c, CPU386_EDI, (uint16_t)di);
    }
    cyc += 8u;
    if ((rep == 0)) {
      break;
    }
    cnt -= 1u;
    if (ad32) {
      c->regs[CPU386_ECX] = cnt;
    } else {
      set_r16(c, CPU386_ECX, (uint16_t)cnt);
    }
    if ((cnt == 0u)) {
      break;
    }
    if (has_cond) {
      bool zf = (((c->eflags & CPU386_ZF) != 0u));
      if ((((rep == 1) && zf) || ((rep == 2) && (!zf)))) {
        break;
      }
    }
  }
  return cyc;
}

// ============================================================================
// 0x0F 2 バイト命令（286 + 386 拡張）
// ============================================================================

static void bit_op(cpu386_t *c, uint8_t kind, const modrm386_t *m,
                   int32_t bit_idx, bool op32) {
  uint8_t width = ((op32 ? 32u : 16u));
  uint32_t off = m->off;
  uint32_t bit;
  uint32_t val;
  uint32_t mask;
  if (m->is_reg) {
    bit = (((uint32_t)bit_idx & (uint32_t)(width - 1u)));
    val = ((op32 ? c->regs[m->rm] : (uint32_t)get_r16(c, m->rm)));
  } else {
    int32_t word_off = ((
        (bit_idx >= 0) ? (bit_idx / (int32_t)width)
                       : (((bit_idx - (int32_t)width) + 1) / (int32_t)width)));
    bit = (uint32_t)(bit_idx - (word_off * (int32_t)width));
    off = ((m->off + (uint32_t)(word_off * (op32 ? 4 : 2))));
    val = ((op32 ? rd32_sreg(c, m->sreg, off)
                 : (uint32_t)rd16_sreg(c, m->sreg, off)));
  }
  mask = ((1u << bit));
  set_flag(c, CPU386_CF, ((val & mask) != 0u));
  if ((kind == 1u)) { // BTS
    val |= mask;
  } else if ((kind == 2u)) { // BTR
    val &= (~mask);
  } else if ((kind == 3u)) { // BTC
    val ^= mask;
  } else { // BT (0)
    return;
  }
  if (m->is_reg) {
    if (op32) {
      c->regs[m->rm] = val;
    } else {
      set_r16(c, m->rm, (uint16_t)val);
    }
  } else {
    if (op32) {
      wr32_sreg(c, m->sreg, off, val);
    } else {
      wr16_sreg(c, m->sreg, off, (uint16_t)val);
    }
  }
}

static void x86_cpuid(cpu386_t *c) {
  uint32_t leaf = c->regs[CPU386_EAX];
  if ((leaf == 0u)) {
    c->regs[CPU386_EAX] = 1u;
    c->regs[CPU386_EBX] = 0x756E6547u; // "Genu"
    c->regs[CPU386_EDX] = 0x49656E69u; // "ineI"
    c->regs[CPU386_ECX] = 0x6C65746Eu; // "ntel"
  } else if ((leaf == 1u)) {
    c->regs[CPU386_EAX] = c->cpu_id;
    c->regs[CPU386_EBX] = 0u; // ブランド 0、論理 CPU 1、APIC ID 0
    c->regs[CPU386_ECX] = 0u;
    c->regs[CPU386_EDX] = c->features;
  } else {
    c->regs[CPU386_EAX] = 0u;
    c->regs[CPU386_EBX] = 0u;
    c->regs[CPU386_ECX] = 0u;
    c->regs[CPU386_EDX] = 0u;
  }
}

static uint32_t exec_0f(cpu386_t *c, int seg_ov, bool op32, bool ad32,
                        uint32_t start_eip) {
  uint8_t op2 = fetch8(c);
  modrm386_t m;

  // 0F 80..8F: Jcc rel16 / rel32
  if (((op2 >= 0x80u) && (op2 <= 0x8Fu))) {
    int32_t d = ((op32 ? (int32_t)fetch32(c) : (int32_t)(int16_t)fetch16(c)));
    if (eval_cc(c, (uint8_t)(op2 & 0x0Fu))) {
      c->eip = ((op32 ? (c->eip + (uint32_t)d)
                      : ((c->eip + (uint32_t)d) & 0xFFFFu)));
      return 7u;
    }
    return 3u;
  }

  // 0F 90..9F: SETcc r/m8
  if (((op2 >= 0x90u) && (op2 <= 0x9Fu))) {
    decode_modrm(c, seg_ov, ad32, (&m));
    write_rm8(c, (&m), (eval_cc(c, (uint8_t)(op2 & 0x0Fu)) ? 1u : 0u));
    return 4u;
  }

  // 0F 40..4F: CMOVcc r, r/m（Pentium Pro 以降）
  if (((op2 >= 0x40u) && (op2 <= 0x4Fu))) {
    if ((!cpu_is_p6(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t v = read_rm32(c, (&m));
      if (eval_cc(c, (uint8_t)(op2 & 0x0Fu))) {
        c->regs[m.reg] = v;
      }
    } else {
      uint16_t v = read_rm16(c, (&m));
      if (eval_cc(c, (uint8_t)(op2 & 0x0Fu))) {
        set_r16(c, m.reg, v);
      }
    }
    return 4u;
  }

  // 0F C8..CF: BSWAP r32（486 以降）
  if (((op2 >= 0xC8u) && (op2 <= 0xCFu))) {
    uint32_t v;
    if ((!cpu_is_486(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    v = c->regs[(op2 & 7u)];
    c->regs[(op2 & 7u)] =
        (((((v >> 24) & 0xFFu) | ((v >> 8) & 0xFF00u)) |
          (((v << 8) & 0xFF0000u) | (v << 24))));
    return 1u;
  }

  switch (op2) {
  case 0x00: { // Group 6: SLDT / STR / LLDT / LTR / VERR / VERW
    if (((!is_pm(c)) || is_vm86(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    switch (m.reg) {
    case 0:
      write_rm16(c, (&m), c->ldtr);
      return 2u;
    case 1:
      write_rm16(c, (&m), c->tr);
      return 2u;
    case 2: { // LLDT
      if ((c->cpl != 0u)) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      uint16_t sel = read_rm16(c, (&m));
      uint32_t base = 0u;
      uint32_t lim = 0u;
      uint8_t acc = 0u;
      uint8_t fl = 0u;
      if (((sel & 0xFFFCu) == 0u)) {
        c->ldtr = 0u;
        c->ldtr_base = 0u;
        c->ldtr_limit = 0u;
        return 20u;
      }
      if ((!read_desc386(c, sel, (&base), (&lim), (&acc), (&fl)))) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, (uint32_t)(sel & 0xFFF8u));
        return 30u;
      }
      c->ldtr = sel;
      c->ldtr_base = base;
      c->ldtr_limit = lim;
      return 20u;
    }
    case 3: { // LTR
      if ((c->cpl != 0u)) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      uint16_t sel = read_rm16(c, (&m));
      uint32_t base = 0u;
      uint32_t lim = 0u;
      uint8_t acc = 0u;
      uint8_t fl = 0u;
      if ((!read_desc386(c, sel, (&base), (&lim), (&acc), (&fl)))) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, (uint32_t)(sel & 0xFFF8u));
        return 30u;
      }
      wr8_lin(c, ((c->gdtr_base + (uint32_t)(sel & 0xFFF8u)) + 5u),
              (uint8_t)(acc | 0x02u));
      c->tr = sel;
      c->tr_base = base;
      c->tr_limit = lim;
      return 23u;
    }
    case 4:
    case 5: { // VERR / VERW
      uint16_t sel = read_rm16(c, (&m));
      uint32_t base = 0u;
      uint32_t lim = 0u;
      uint8_t acc = 0u;
      uint8_t fl = 0u;
      bool ok = false;
      if ((read_desc386(c, sel, (&base), (&lim), (&acc), (&fl)) &&
           ((acc & 0x90u) == 0x90u))) {
        if ((m.reg == 4u)) {
          ok = ((((acc & 0x08u) == 0u) || ((acc & 0x02u) != 0u)));
        } else {
          ok = (((acc & 0x0Au) == 0x02u));
        }
      }
      set_flag(c, CPU386_ZF, ok);
      return 10u;
    }
    default:
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
  }
  case 0x01: { // Group 7: SGDT / SIDT / LGDT / LIDT / SMSW / LMSW
    decode_modrm(c, seg_ov, ad32, (&m));
    switch (m.reg) {
    case 0: // SGDT
      wr16_sreg(c, m.sreg, m.off, c->gdtr_limit);
      wr32_sreg(c, m.sreg, (m.off + 2u),
                (op32 ? c->gdtr_base : (c->gdtr_base & 0x00FFFFFFu)));
      return 9u;
    case 1: // SIDT
      wr16_sreg(c, m.sreg, m.off, c->idtr_limit);
      wr32_sreg(c, m.sreg, (m.off + 2u),
                (op32 ? c->idtr_base : (c->idtr_base & 0x00FFFFFFu)));
      return 9u;
    case 2: // LGDT
      if ((is_pm(c) && (c->cpl != 0u))) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      c->gdtr_limit = rd16_sreg(c, m.sreg, m.off);
      c->gdtr_base = rd32_sreg(c, m.sreg, (m.off + 2u));
      if ((!op32)) {
        c->gdtr_base &= 0x00FFFFFFu;
      }
      return 11u;
    case 3: // LIDT
      if ((is_pm(c) && (c->cpl != 0u))) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      c->idtr_limit = rd16_sreg(c, m.sreg, m.off);
      c->idtr_base = rd32_sreg(c, m.sreg, (m.off + 2u));
      if ((!op32)) {
        c->idtr_base &= 0x00FFFFFFu;
      }
      return 11u;
    case 4: // SMSW
      write_rm16(c, (&m), (uint16_t)(c->cr[0] & 0xFFFFu));
      return 2u;
    case 6: { // LMSW (PE 0->1 のみ、1->0 不可)
      if ((is_pm(c) && (c->cpl != 0u))) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      uint16_t v = read_rm16(c, (&m));
      c->cr[0] = ((((c->cr[0] & 0xFFFFFFF0u) | ((uint32_t)v & 0x000Fu)) |
                   (c->cr[0] & CPU386_CR0_PE)));
      cpu386_tlb_flush(c);
      return 10u;
    }
    case 7: // INVLPG（1 ページだけ捨てる。簡単のため全部捨てる）
      if ((is_pm(c) && (c->cpl != 0u))) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, 0u);
        return 30u;
      }
      cpu386_tlb_flush(c);
      return 12u;
    default:
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
  }
  case 0x02:
  case 0x03: { // LAR / LSL
    uint16_t sel;
    uint32_t base = 0u;
    uint32_t lim = 0u;
    uint8_t acc = 0u;
    uint8_t fl = 0u;
    if (((!is_pm(c)) || is_vm86(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    sel = read_rm16(c, (&m));
    if (read_desc386(c, sel, (&base), (&lim), (&acc), (&fl))) {
      uint32_t res =
          (((op2 == 0x02u) ? (((uint32_t)acc << 8) | ((uint32_t)fl << 16))
                           : lim));
      if (op32) {
        c->regs[m.reg] = res;
      } else {
        set_r16(c, m.reg, (uint16_t)res);
      }
      set_flag(c, CPU386_ZF, true);
    } else {
      set_flag(c, CPU386_ZF, false);
    }
    return 15u;
  }
  case 0x06: // CLTS
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
      return 30u;
    }
    c->cr[0] &= (~CPU386_CR0_TS);
    return 5u;

  case 0x08: // INVD（キャッシュは持たない）
    if ((!cpu_is_486(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    return 4u;
  case 0x09: // WBINVD（キャッシュは持たない）
    if ((!cpu_is_486(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    return 5u;

  // WRMSR / RDTSC / RDMSR（Pentium 以降）
  case 0x30: { // WRMSR
    uint32_t msr;
    uint64_t v;
    if ((!cpu_is_pentium(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    msr = c->regs[CPU386_ECX];
    v = ((((uint64_t)c->regs[CPU386_EDX] << 32) |
          (uint64_t)c->regs[CPU386_EAX]));
    if ((msr == 0x10u)) {
      c->tsc = v;
    } else if ((msr == 0x174u)) {
      c->sysenter_cs = (uint32_t)v;
    } else if ((msr == 0x175u)) {
      c->sysenter_esp = (uint32_t)v;
    } else if ((msr == 0x176u)) {
      c->sysenter_eip = (uint32_t)v;
    }
    return 30u;
  }
  case 0x31: // RDTSC
    if ((!cpu_is_pentium(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    c->regs[CPU386_EAX] = (uint32_t)(c->tsc & 0xFFFFFFFFu);
    c->regs[CPU386_EDX] = (uint32_t)(c->tsc >> 32);
    return 6u;
  case 0x32: { // RDMSR
    uint32_t msr;
    uint64_t v = 0u;
    if ((!cpu_is_pentium(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    msr = c->regs[CPU386_ECX];
    if ((msr == 0x10u)) {
      v = c->tsc;
    } else if ((msr == 0x174u)) {
      v = (uint64_t)c->sysenter_cs;
    } else if ((msr == 0x175u)) {
      v = (uint64_t)c->sysenter_esp;
    } else if ((msr == 0x176u)) {
      v = (uint64_t)c->sysenter_eip;
    }
    c->regs[CPU386_EAX] = (uint32_t)(v & 0xFFFFFFFFu);
    c->regs[CPU386_EDX] = (uint32_t)(v >> 32);
    return 20u;
  }

  // SYSENTER / SYSEXIT（Pentium Pro 以降）
  case 0x34: {
    uint16_t cs;
    uint16_t ss;
    if (((!cpu_is_p6(c)) || ((c->cr[0] & CPU386_CR0_PE) == 0u))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    cs = (uint16_t)(c->sysenter_cs & 0xFFFFu);
    ss = (uint16_t)(cs + 8u);
    c->sregs[CPU386_CS] = cs;
    c->seg_base[CPU386_CS] = 0u;
    c->seg_limit[CPU386_CS] = 0xFFFFFu;
    c->seg_access[CPU386_CS] = 0x9Bu;
    c->seg_flags[CPU386_CS] = 0xC0u;
    c->sregs[CPU386_SS] = ss;
    c->seg_base[CPU386_SS] = 0u;
    c->seg_limit[CPU386_SS] = 0xFFFFFu;
    c->seg_access[CPU386_SS] = 0x93u;
    c->seg_flags[CPU386_SS] = 0xC0u;
    c->cpl = 0u;
    c->eip = c->sysenter_eip;
    c->regs[CPU386_ESP] = c->sysenter_esp;
    c->eflags &= (~CPU386_VM);
    c->eflags &= (~CPU386_IF);
    c->eflags &= (~CPU386_RF);
    return 15u;
  }
  case 0x35: { // SYSEXIT
    uint16_t cs;
    uint16_t ss;
    if (((!cpu_is_p6(c)) || (c->cpl != 0u))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    cs = (uint16_t)((c->sysenter_cs & 0xFFFFu) + 16u);
    ss = (uint16_t)((c->sysenter_cs & 0xFFFFu) + 24u);
    if (((!load_seg(c, CPU386_CS, cs)) || (!load_seg(c, CPU386_SS, ss)))) {
      c->eip = start_eip;
      return 30u;
    }
    c->cpl = 3u;
    c->eip = c->regs[CPU386_EDX];
    c->regs[CPU386_ESP] = c->regs[CPU386_ECX];
    return 20u;
  }

  // 0F 20..23: MOV r32, CRn / DRn および MOV CRn / DRn, r32
  case 0x20:
    decode_modrm(c, seg_ov, ad32, (&m));
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
      return 30u;
    }
    if (((m.reg >= 4u) && (!cpu_is_486(c)))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    c->regs[m.rm] = c->cr[(m.reg & 7u)];
    return 6u;
  case 0x21:
    decode_modrm(c, seg_ov, ad32, (&m));
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
      return 30u;
    }
    c->regs[m.rm] = c->dr[(m.reg & 7u)];
    return 22u;
  case 0x22:
    decode_modrm(c, seg_ov, ad32, (&m));
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
      return 30u;
    }
    if (((m.reg >= 4u) && (!cpu_is_486(c)))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    c->cr[(m.reg & 7u)] = c->regs[m.rm];
    if ((((m.reg & 7u) == 0u) || (((m.reg & 7u) == 3u) ||
                                  ((m.reg & 7u) == 4u)))) {
      cpu386_tlb_flush(c);
    }
    return 10u;
  case 0x23:
    decode_modrm(c, seg_ov, ad32, (&m));
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
      return 30u;
    }
    c->dr[(m.reg & 7u)] = c->regs[m.rm];
    return 22u;

  // PUSH / POP FS / GS
  case 0xA0:
    if (op32) {
      push32(c, (uint32_t)c->sregs[CPU386_FS]);
    } else {
      push16(c, c->sregs[CPU386_FS]);
    }
    return 2u;
  case 0xA1:
    (void)pop_seg(c, CPU386_FS, op32);
    return 7u;
  case 0xA8:
    if (op32) {
      push32(c, (uint32_t)c->sregs[CPU386_GS]);
    } else {
      push16(c, c->sregs[CPU386_GS]);
    }
    return 2u;
  case 0xA9:
    (void)pop_seg(c, CPU386_GS, op32);
    return 7u;

  // BT / BTS / BTR / BTC r/m, r
  case 0xA3:
  case 0xAB:
  case 0xB3:
  case 0xBB: {
    uint8_t kind =
        (((op2 == 0xA3u) ? 0u
                         : ((op2 == 0xABu) ? 1u : ((op2 == 0xB3u) ? 2u : 3u))));
    int32_t idx;
    decode_modrm(c, seg_ov, ad32, (&m));
    idx = ((op32 ? (int32_t)c->regs[m.reg]
                 : (int32_t)(int16_t)get_r16(c, m.reg)));
    bit_op(c, kind, (&m), idx, op32);
    return 6u;
  }
  case 0xBA: { // Group 8: BT/BTS/BTR/BTC r/m, imm8
    uint8_t imm;
    decode_modrm(c, seg_ov, ad32, (&m));
    imm = fetch8(c);
    if ((m.reg < 4u)) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    bit_op(c, (uint8_t)(m.reg - 4u), (&m), (int32_t)imm, op32);
    return 6u;
  }

  // SHLD / SHRD（0F A4/A5/AC/AD）
  case 0xA4:
  case 0xA5:
  case 0xAC:
  case 0xAD: {
    bool right = ((op2 >= 0xACu));
    uint8_t cnt;
    decode_modrm(c, seg_ov, ad32, (&m));
    cnt = ((((op2 & 1u) != 0u) ? get_r8(c, 1u) : fetch8(c)));
    cnt = (uint8_t)(cnt & 0x1Fu);
    if ((cnt == 0u)) {
      return 3u;
    }
    if (op32) {
      uint32_t dst = read_rm32(c, (&m));
      uint32_t src = c->regs[m.reg];
      uint32_t res;
      if ((!right)) {
        set_flag(c, CPU386_CF, (((dst >> (32u - cnt)) & 1u) != 0u));
        res = (((dst << cnt) | (src >> (32u - cnt))));
      } else {
        set_flag(c, CPU386_CF, (((dst >> (cnt - 1u)) & 1u) != 0u));
        res = (((dst >> cnt) | (src << (32u - cnt))));
      }
      write_rm32(c, (&m), res);
      set_szp32(c, res);
    } else {
      uint16_t dst = read_rm16(c, (&m));
      uint16_t src = get_r16(c, m.reg);
      uint16_t res;
      if ((cnt > 16u)) {
        cnt = (uint8_t)(cnt & 15u);
      }
      if ((!right)) {
        set_flag(c, CPU386_CF, (((dst >> (16u - cnt)) & 1u) != 0u));
        res = (uint16_t)((dst << cnt) | (src >> (16u - cnt)));
      } else {
        set_flag(c, CPU386_CF, (((dst >> (cnt - 1u)) & 1u) != 0u));
        res = (uint16_t)((dst >> cnt) | (src << (16u - cnt)));
      }
      write_rm16(c, (&m), res);
      set_szp16(c, res);
    }
    return 7u;
  }

  // CMPXCHG r/m8, r8（0F B0） / r/m16/32, r16/32（0F B1）
  case 0xB0: {
    uint8_t dst;
    uint8_t src;
    if ((!cpu_is_486(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    dst = read_rm8(c, (&m));
    src = get_r8(c, m.reg);
    if ((get_r8(c, 0u) == dst)) {
      set_flag(c, CPU386_ZF, true);
      write_rm8(c, (&m), src);
    } else {
      set_flag(c, CPU386_ZF, false);
      set_r8(c, 0u, dst);
    }
    return 6u;
  }
  case 0xB1:
    if ((!cpu_is_486(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t dst = read_rm32(c, (&m));
      uint32_t src = c->regs[m.reg];
      if ((c->regs[CPU386_EAX] == dst)) {
        set_flag(c, CPU386_ZF, true);
        write_rm32(c, (&m), src);
      } else {
        set_flag(c, CPU386_ZF, false);
        c->regs[CPU386_EAX] = dst;
      }
    } else {
      uint16_t dst = read_rm16(c, (&m));
      uint16_t src = get_r16(c, m.reg);
      if ((get_r16(c, 0u) == dst)) {
        set_flag(c, CPU386_ZF, true);
        write_rm16(c, (&m), src);
      } else {
        set_flag(c, CPU386_ZF, false);
        set_r16(c, 0u, dst);
      }
    }
    return 6u;

  // XADD r/m8, r8（0F C0） / r/m16/32, r16/32（0F C1）
  case 0xC0: {
    uint8_t dst;
    uint8_t src;
    if ((!cpu_is_486(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    dst = read_rm8(c, (&m));
    src = get_r8(c, m.reg);
    write_rm8(c, (&m), alu8(c, 0u, dst, src));
    set_r8(c, m.reg, dst);
    return 4u;
  }
  case 0xC1:
    if ((!cpu_is_486(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t dst = read_rm32(c, (&m));
      uint32_t src = c->regs[m.reg];
      write_rm32(c, (&m), alu32(c, 0u, dst, src));
      c->regs[m.reg] = dst;
    } else {
      uint16_t dst = read_rm16(c, (&m));
      uint16_t src = get_r16(c, m.reg);
      write_rm16(c, (&m), alu16(c, 0u, dst, src));
      set_r16(c, m.reg, dst);
    }
    return 4u;

  // CMPXCHG8B m64（0F C7 /1、Pentium 以降）
  case 0xC7:
    if ((!cpu_is_pentium(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    decode_modrm(c, seg_ov, ad32, (&m));
    if (((m.reg != 1u) || (m.mod == 3))) {
      c->eip = start_eip;
      raise_int(c, 6u);
      return 30u;
    }
    {
      uint64_t mem = rd64_sreg(c, m.sreg, m.off);
      uint64_t acc = ((((uint64_t)c->regs[CPU386_EDX] << 32) |
                       (uint64_t)c->regs[CPU386_EAX]));
      if ((mem == acc)) {
        set_flag(c, CPU386_ZF, true);
        wr64_sreg(c, m.sreg, m.off,
                  (((uint64_t)c->regs[CPU386_ECX] << 32) |
                   (uint64_t)c->regs[CPU386_EBX]));
      } else {
        set_flag(c, CPU386_ZF, false);
        c->regs[CPU386_EAX] = (uint32_t)(mem & 0xFFFFFFFFu);
        c->regs[CPU386_EDX] = (uint32_t)(mem >> 32);
      }
    }
    return 10u;

  // CPUID（486 以降。386 でも型番を返して互換性を保つ）
  case 0xA2:
    x86_cpuid(c);
    return 14u;

  // IMUL r, r/m（0F AF）
  case 0xAF:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      int64_t p = (((int64_t)(int32_t)c->regs[m.reg] *
                    (int64_t)(int32_t)read_rm32(c, (&m))));
      c->regs[m.reg] = (uint32_t)p;
      set_flag(c, (CPU386_CF | CPU386_OF), (p != (int64_t)(int32_t)p));
    } else {
      int32_t p = (((int32_t)(int16_t)get_r16(c, m.reg) *
                    (int32_t)(int16_t)read_rm16(c, (&m))));
      set_r16(c, m.reg, (uint16_t)p);
      set_flag(c, (CPU386_CF | CPU386_OF), (p != (int32_t)(int16_t)p));
    }
    return 22u;

  // LSS / LFS / LGS（0F B2 / B4 / B5）
  case 0xB2:
  case 0xB4:
  case 0xB5: {
    int sr = (((op2 == 0xB2u) ? CPU386_SS
                              : ((op2 == 0xB4u) ? CPU386_FS : CPU386_GS)));
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t off = rd32_sreg(c, m.sreg, m.off);
      uint16_t sel = rd16_sreg(c, m.sreg, (m.off + 4u));
      if (load_seg(c, sr, sel)) {
        c->regs[m.reg] = off;
        if ((sr == CPU386_SS)) {
          c->int_shadow = 1u;
        }
      }
    } else {
      uint16_t off = rd16_sreg(c, m.sreg, m.off);
      uint16_t sel = rd16_sreg(c, m.sreg, (m.off + 2u));
      if (load_seg(c, sr, sel)) {
        set_r16(c, m.reg, off);
        if ((sr == CPU386_SS)) {
          c->int_shadow = 1u;
        }
      }
    }
    return 7u;
  }

  // MOVZX / MOVSX（0F B6/B7/BE/BF）
  case 0xB6:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      c->regs[m.reg] = (uint32_t)read_rm8(c, (&m));
    } else {
      set_r16(c, m.reg, (uint16_t)read_rm8(c, (&m)));
    }
    return 3u;
  case 0xB7:
    decode_modrm(c, seg_ov, ad32, (&m));
    c->regs[m.reg] = (uint32_t)read_rm16(c, (&m));
    return 3u;
  case 0xBE:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      c->regs[m.reg] = (uint32_t)(int32_t)(int8_t)read_rm8(c, (&m));
    } else {
      set_r16(c, m.reg, (uint16_t)(int16_t)(int8_t)read_rm8(c, (&m)));
    }
    return 3u;
  case 0xBF:
    decode_modrm(c, seg_ov, ad32, (&m));
    c->regs[m.reg] = (uint32_t)(int32_t)(int16_t)read_rm16(c, (&m));
    return 3u;

  // BSF / BSR（0F BC / BD）
  case 0xBC:
  case 0xBD: {
    uint32_t v;
    uint8_t bits = ((op32 ? 32u : 16u));
    decode_modrm(c, seg_ov, ad32, (&m));
    v = ((op32 ? read_rm32(c, (&m)) : (uint32_t)read_rm16(c, (&m))));
    if ((v == 0u)) {
      set_flag(c, CPU386_ZF, true);
    } else {
      uint8_t idx = 0u;
      set_flag(c, CPU386_ZF, false);
      if ((op2 == 0xBCu)) {
        while ((((v >> idx) & 1u) == 0u)) {
          idx++;
        }
      } else {
        idx = (uint8_t)(bits - 1u);
        while ((((v >> idx) & 1u) == 0u)) {
          idx--;
        }
      }
      if (op32) {
        c->regs[m.reg] = (uint32_t)idx;
      } else {
        set_r16(c, m.reg, (uint16_t)idx);
      }
    }
    return 10u;
  }

  default:
    c->eip = start_eip;
    raise_int(c, 6u);
    return 30u;
  }
}

// ============================================================================
// メイン 1 命令実行
// ============================================================================


// ============================================================================
// x87 FPU（486DX / Pentium。まずは Windows 3.1 に必要な範囲）
// ============================================================================

static inline uint8_t x87_top(const cpu386_t *c) {
  return (uint8_t)((c->x87.status >> 11) & 7u);
}

static inline void x87_set_top(cpu386_t *c, uint8_t top) {
  c->x87.status = (uint16_t)((c->x87.status & (uint16_t)(~0x3800u)) |
                             ((uint16_t)(top & 7u) << 11));
}

static inline uint8_t x87_phys(const cpu386_t *c, uint8_t i) {
  return (uint8_t)((x87_top(c) + i) & 7u);
}

#if defined(__i386__) || defined(__x86_64__)
// ホストの long double は x87 の 80-bit と同じ形式（先頭 10 バイト）。
static long double x87_get80(const uint8_t *p) {
  long double v = 0.0L;
  memcpy((&v), p, 10u);
  return v;
}

static void x87_set80(uint8_t *p, long double v) {
  memset(p, 0, 10u);
  memcpy(p, (&v), 10u);
}
#else
// M33/DCP 用の暫定: 80-bit を long double（M33 では double）に近似する。
// 拡張精度のソフト実装は docs/notes/devenv.md の 486DX 設計を参照。
static long double x87_get80(const uint8_t *p) {
  uint64_t mant = 0u;
  uint16_t se;
  int exp;
  bool neg;
  uint32_t i;
  for ((i = 0u); (i < 8u); (i++)) {
    mant |= (((uint64_t)p[i] << (8u * i)));
  }
  se = (uint16_t)((uint16_t)p[8] | ((uint16_t)p[9] << 8));
  exp = ((se & 0x7FFFu));
  neg = (((se & 0x8000u) != 0u));
  if ((exp == 0x7FFFu)) {
    if (((mant & 0x7FFFFFFFFFFFFFFFull) != 0u)) {
      return (long double)NAN;
    }
    return ((neg ? (-(long double)INFINITY) : ((long double)INFINITY)));
  }
  if ((exp == 0)) {
    if ((mant == 0u)) {
      if (neg) {
        return -0.0L;
      }
      return 0.0L;
    }
    long double d = (long double)mant;
    d = ldexpl(d, -16445);
    if (neg) {
      return (-d);
    }
    return d;
  }
  {
    long double v = (long double)mant;
    int sh = exp;
    sh -= 16383;
    sh -= 63;
    v = ldexpl(v, sh);
    if (neg) {
      return (-v);
    }
    return v;
  }
}

static void x87_set80(uint8_t *p, long double v) {
  bool neg;
  long double a;
  int e = 0;
  long double f;
  uint64_t mant;
  int ex;
  uint16_t se;
  uint32_t i;
  memset(p, 0, 10u);
  if ((v == 0.0L)) {
    if (signbit(v)) {
      p[9] = 0x80u;
    }
    return;
  }
  neg = ((signbit(v) != 0));
  a = fabsl(v);
  f = frexpl(a, (&e));
  mant = (uint64_t)ldexpl(f, 64);
  ex = e;
  ex -= 1;
  ex += 16383;
  if ((ex <= 0)) {
    // 非正規化数（近似）。0 に落とす。
    return;
  }
  if ((ex >= 0x7FFFu)) {
    ex = 0x7FFFu;
    mant = 0x8000000000000000ull;
  }
  for ((i = 0u); (i < 8u); (i++)) {
    p[i] = (uint8_t)((mant >> (8u * i)) & 0xFFu);
  }
  se = (uint16_t)(((uint16_t)(neg ? 0x8000u : 0u)) | ((uint16_t)ex & 0x7FFFu));
  p[8] = (uint8_t)(se & 0xFFu);
  p[9] = (uint8_t)(se >> 8);
}
#endif

static long double x87_get(const cpu386_t *c, uint8_t i) {
  return x87_get80(c->x87.reg[x87_phys(c, i)]);
}

static void x87_set(cpu386_t *c, uint8_t i, long double v) {
  uint8_t p = x87_phys(c, i);
  x87_set80(c->x87.reg[p], v);
  c->x87.tag = (uint16_t)(c->x87.tag & (uint16_t)(~(3u << (p * 2u))));
}

static void x87_push(cpu386_t *c, long double v) {
  x87_set_top(c, (uint8_t)((x87_top(c) + 7u) & 7u));
  x87_set(c, 0u, v);
}

static void x87_pop(cpu386_t *c) {
  uint8_t p = x87_phys(c, 0u);
  c->x87.tag = (uint16_t)(c->x87.tag | (uint16_t)(3u << (p * 2u)));
  x87_set_top(c, (uint8_t)((x87_top(c) + 1u) & 7u));
}

static void x87_compare(cpu386_t *c, long double a, long double b) {
  uint16_t s = (uint16_t)(c->x87.status & (uint16_t)(~0x4500u));
  if ((isnan(a) || isnan(b))) {
    s |= 0x4500u; // C3=C2=C0=1（unordered）
  } else if ((a < b)) {
    s |= 0x0100u; // C0=1
  } else if ((a == b)) {
    s |= 0x4000u; // C3=1
  }
  c->x87.status = s;
}

static void x87_init(cpu386_t *c) {
  memset(c->x87.reg, 0, sizeof(c->x87.reg));
  c->x87.control = 0x037Fu;
  c->x87.status = 0u;
  c->x87.tag = 0xFFFFu;
  c->x87.ip = 0u;
  c->x87.dp = 0u;
  c->x87.fcs = 0u;
  c->x87.fds = 0u;
  c->x87.fop = 0u;
}

// x87 の丸め（制御ワードの RC ビット）に従って整数へ丸める。
static long double x87_round(const cpu386_t *c, long double v) {
  switch (((c->x87.control >> 10) & 3u)) {
  case 1u:
    return floorl(v);
  case 2u:
    return ceill(v);
  case 3u:
    return truncl(v);
  default:
    return nearbyintl(v);
  }
}

// x87 の比較結果（C3/C2/C0）を EFLAGS の ZF/PF/CF に移す。
static void x87_flags_from_status(cpu386_t *c) {
  uint32_t f = c->eflags;
  f &= (~CPU386_CF);
  f &= (~CPU386_PF);
  f &= (~CPU386_ZF);
  f &= (~CPU386_OF);
  f &= (~CPU386_SF);
  f &= (~CPU386_AF);
  if (((c->x87.status & 0x4000u) != 0u)) {
    f |= CPU386_ZF;
  }
  if (((c->x87.status & 0x0400u) != 0u)) {
    f |= CPU386_PF;
  }
  if (((c->x87.status & 0x0100u) != 0u)) {
    f |= CPU386_CF;
  }
  c->eflags = f;
}

// FPU 環境（FSTENV / FLDENV）。op32 なら 28 バイト、16 ビットなら 14 バイト。
static void x87_save_env(cpu386_t *c, const modrm386_t *m, bool op32) {
  uint32_t o = m->off;
  wr16_sreg(c, m->sreg, o, c->x87.control);
  wr16_sreg(c, m->sreg, (o + 2u), c->x87.status);
  wr16_sreg(c, m->sreg, (o + 4u), c->x87.tag);
  if (op32) {
    wr32_sreg(c, m->sreg, (o + 6u), c->x87.ip);
    wr16_sreg(c, m->sreg, (o + 10u), c->x87.fcs);
    wr16_sreg(c, m->sreg, (o + 12u), c->x87.fop);
    wr32_sreg(c, m->sreg, (o + 14u), c->x87.dp);
    wr16_sreg(c, m->sreg, (o + 18u), c->x87.fds);
    for (uint32_t i = 20u; (i < 28u); (i++)) {
      wr8_sreg(c, m->sreg, (o + i), 0u);
    }
  } else {
    wr16_sreg(c, m->sreg, (o + 6u), (uint16_t)c->x87.ip);
    wr16_sreg(c, m->sreg, (o + 8u), c->x87.fcs);
    wr16_sreg(c, m->sreg, (o + 10u), (uint16_t)c->x87.dp);
    wr16_sreg(c, m->sreg, (o + 12u), c->x87.fds);
  }
  // FSTENV / FNSAVE は保存後に例外をマスクする。
  c->x87.control = (uint16_t)(c->x87.control | 0x003Fu);
}

static void x87_load_env(cpu386_t *c, const modrm386_t *m, bool op32) {
  uint32_t o = m->off;
  c->x87.control = rd16_sreg(c, m->sreg, o);
  c->x87.status = rd16_sreg(c, m->sreg, (o + 2u));
  c->x87.tag = rd16_sreg(c, m->sreg, (o + 4u));
  if (op32) {
    c->x87.ip = rd32_sreg(c, m->sreg, (o + 6u));
    c->x87.fcs = rd16_sreg(c, m->sreg, (o + 10u));
    c->x87.fop = rd16_sreg(c, m->sreg, (o + 12u));
    c->x87.dp = rd32_sreg(c, m->sreg, (o + 14u));
    c->x87.fds = rd16_sreg(c, m->sreg, (o + 18u));
  } else {
    c->x87.ip = (uint32_t)rd16_sreg(c, m->sreg, (o + 6u));
    c->x87.fcs = rd16_sreg(c, m->sreg, (o + 8u));
    c->x87.dp = (uint32_t)rd16_sreg(c, m->sreg, (o + 10u));
    c->x87.fds = rd16_sreg(c, m->sreg, (o + 12u));
  }
}

// FNSAVE / FRSTOR。環境の後ろに ST(0)..ST(7) の 10 バイト×8。
static void x87_save(cpu386_t *c, const modrm386_t *m, bool op32) {
  uint32_t o = ((m->off + (op32 ? 28u : 14u)));
  uint32_t i;
  uint32_t j;
  x87_save_env(c, m, op32);
  for ((i = 0u); (i < 8u); (i++)) {
    uint8_t p = x87_phys(c, (uint8_t)i);
    for ((j = 0u); (j < 10u); (j++)) {
      wr8_sreg(c, m->sreg, (o + ((i * 10u) + j)), c->x87.reg[p][j]);
    }
  }
  x87_init(c);
}

static void x87_restore(cpu386_t *c, const modrm386_t *m, bool op32) {
  uint32_t o = ((m->off + (op32 ? 28u : 14u)));
  uint32_t i;
  uint32_t j;
  x87_load_env(c, m, op32);
  for ((i = 0u); (i < 8u); (i++)) {
    uint8_t p = x87_phys(c, (uint8_t)i);
    for ((j = 0u); (j < 10u); (j++)) {
      c->x87.reg[p][j] = rd8_sreg(c, m->sreg, (o + ((i * 10u) + j)));
    }
  }
}

// 18 桁のパック BCD（FBLD / FBSTP）。
static long double x87_bcd_get(cpu386_t *c, const modrm386_t *m) {
  uint32_t o = m->off;
  uint8_t sign = rd8_sreg(c, m->sreg, (o + 9u));
  long double v = 0.0L;
  long double mul = 1.0L;
  uint32_t i;
  for ((i = 0u); (i < 9u); (i++)) {
    uint8_t b = rd8_sreg(c, m->sreg, (o + i));
    uint8_t lo = (uint8_t)(b & 0x0Fu);
    uint8_t hi = (uint8_t)((b >> 4) & 0x0Fu);
    if ((lo > 9u)) {
      lo = 0u;
    }
    if ((hi > 9u)) {
      hi = 0u;
    }
    v += (((long double)lo * mul));
    mul *= 10.0L;
    v += (((long double)hi * mul));
    mul *= 10.0L;
  }
  if (((sign & 0x80u) != 0u)) {
    v = (-v);
  }
  return v;
}

static int32_t x87_to_i32(cpu386_t *c, long double v) {
  long double r = x87_round(c, v);
  if ((isnan(v))) {
    c->x87.status = (uint16_t)(c->x87.status | 0x0001u);
    return ((-2147483647 - 1));
  }
  if ((r >= 2147483648.0L)) {
    c->x87.status = (uint16_t)(c->x87.status | 0x0001u);
    return ((-2147483647 - 1));
  }
  if ((r < (-2147483648.0L))) {
    c->x87.status = (uint16_t)(c->x87.status | 0x0001u);
    return ((-2147483647 - 1));
  }
  return (int32_t)r;
}

static int16_t x87_to_i16(cpu386_t *c, long double v) {
  long double r = x87_round(c, v);
  if ((isnan(v))) {
    c->x87.status = (uint16_t)(c->x87.status | 0x0001u);
    return ((int16_t)(-32767 - 1));
  }
  if ((r >= 32768.0L)) {
    c->x87.status = (uint16_t)(c->x87.status | 0x0001u);
    return ((int16_t)(-32767 - 1));
  }
  if ((r < (-32768.0L))) {
    c->x87.status = (uint16_t)(c->x87.status | 0x0001u);
    return ((int16_t)(-32767 - 1));
  }
  return (int16_t)r;
}

static void x87_bcd_put(cpu386_t *c, const modrm386_t *m, long double v) {
  uint32_t o = m->off;
  bool neg = ((v < 0.0L));
  uint8_t bcd[9];
  uint32_t i;
  long double a = fabsl(x87_round(c, v));
  memset(bcd, 0, sizeof(bcd));
  // 18 桁を超える値は 10^18-1 に飽和させる（実機の範囲外）。
  if ((a >= 1.0e18L)) {
    a = ((1.0e18L - 1.0L));
  }
  for ((i = 0u); (i < 18u); (i++)) {
    long double q = floorl((a / 10.0L));
    uint8_t d = (uint8_t)(a - (q * 10.0L));
    bcd[(i >> 1)] |= (uint8_t)(d << ((i & 1u) * 4u));
    a = q;
  }
  for ((i = 0u); (i < 9u); (i++)) {
    wr8_sreg(c, m->sreg, (o + i), bcd[i]);
  }
  wr8_sreg(c, m->sreg, (o + 9u), (neg ? 0x80u : 0x00u));
}

static uint64_t rd64_sreg(cpu386_t *c, int sr, uint32_t off) {
  return (((uint64_t)rd32_sreg(c, sr, off) |
           ((uint64_t)rd32_sreg(c, sr, (off + 4u)) << 32)));
}

static void wr64_sreg(cpu386_t *c, int sr, uint32_t off, uint64_t v) {
  wr32_sreg(c, sr, off, (uint32_t)(v & 0xFFFFFFFFu));
  wr32_sreg(c, sr, (off + 4u), (uint32_t)(v >> 32));
}

static float x87_bits_f32(uint32_t b) {
  float f;
  memcpy((&f), (&b), 4u);
  return f;
}

static uint32_t x87_f32_bits(float f) {
  uint32_t b;
  memcpy((&b), (&f), 4u);
  return b;
}

static double x87_bits_f64(uint64_t b) {
  double d;
  memcpy((&d), (&b), 8u);
  return d;
}

static uint64_t x87_f64_bits(double d) {
  uint64_t b;
  memcpy((&b), (&d), 8u);
  return b;
}

static void x87_rd80(cpu386_t *c, const modrm386_t *m, uint8_t *out) {
  uint32_t i;
  for ((i = 0u); (i < 10u); (i++)) {
    out[i] = rd8_sreg(c, m->sreg, (m->off + i));
  }
}

static void x87_wr80(cpu386_t *c, const modrm386_t *m, const uint8_t *in) {
  uint32_t i;
  for ((i = 0u); (i < 10u); (i++)) {
    wr8_sreg(c, m->sreg, (m->off + i), in[i]);
  }
}

static void x87_exec(cpu386_t *c, uint8_t op, int seg_ov, bool op32,
                     bool ad32, uint32_t start_eip) {
  modrm386_t m;
  c->x87.fop = (uint16_t)op;
  c->x87.ip = start_eip;
  c->x87.fcs = c->sregs[CPU386_CS];
  decode_modrm(c, seg_ov, ad32, (&m));

  if ((m.mod == 3)) {
    uint8_t i = (uint8_t)(m.rm & 7u);
    // FCMOVcc（DA / DB の C0..DF）
    if (((op == 0xDAu) && (m.reg < 4u))) {
      bool cc = false;
      if ((m.reg == 0u)) {
        cc = (((c->eflags & CPU386_CF) != 0u)); // FCMOVB
      } else if ((m.reg == 1u)) {
        cc = (((c->eflags & CPU386_ZF) != 0u)); // FCMOVE
      } else if ((m.reg == 2u)) {
        cc = ((((c->eflags & CPU386_CF) != 0u) ||
               ((c->eflags & CPU386_ZF) != 0u))); // FCMOVBE
      } else {
        cc = (((c->eflags & CPU386_PF) != 0u)); // FCMOVU
      }
      if (cc) {
        x87_set(c, 0u, x87_get(c, i));
      }
      return;
    }
    if (((op == 0xDBu) && (m.reg < 4u))) {
      bool cc = false;
      if ((m.reg == 0u)) {
        cc = (((c->eflags & CPU386_CF) == 0u)); // FCMOVNB
      } else if ((m.reg == 1u)) {
        cc = (((c->eflags & CPU386_ZF) == 0u)); // FCMOVNE
      } else if ((m.reg == 2u)) {
        cc = ((((c->eflags & CPU386_CF) == 0u) &&
               ((c->eflags & CPU386_ZF) == 0u))); // FCMOVNBE
      } else {
        cc = (((c->eflags & CPU386_PF) == 0u)); // FCMOVNU
      }
      if (cc) {
        x87_set(c, 0u, x87_get(c, i));
      }
      return;
    }
    // FNINIT / FCLEX はレジスタ形式（DB E3 / DB E2）。
    if ((((op == 0xDBu) && (m.reg == 4u)) && (m.rm == 3u))) {
      x87_init(c);
      return;
    }
    if ((((op == 0xDBu) && (m.reg == 4u)) && (m.rm == 2u))) {
      c->x87.status = (uint16_t)(c->x87.status & 0x7F00u);
      return;
    }
    // FUCOMPP（DA E9）
    if ((((op == 0xDAu) && (m.reg == 5u)) && (m.rm == 1u))) {
      x87_compare(c, x87_get(c, 0u), x87_get(c, 1u));
      x87_pop(c);
      x87_pop(c);
      return;
    }
    // FFREEP ST(i)（DF C0..C7、287 互換）
    if (((op == 0xDFu) && (m.reg == 0u))) {
      x87_pop(c);
      return;
    }
    // FNSTSW AX（DF E0）
    if ((((op == 0xDFu) && (m.reg == 4u)) && (m.rm == 0u))) {
      set_r16(c, CPU386_EAX, c->x87.status);
      return;
    }
    // FCOMI / FUCOMI（DB E8..F7）と FCOMIP / FUCOMIP（DF E8..F7）
    if ((((op == 0xDBu) || (op == 0xDFu)) &&
         ((m.reg == 5u) || (m.reg == 6u)))) {
      x87_compare(c, x87_get(c, 0u), x87_get(c, i));
      x87_flags_from_status(c);
      if ((op == 0xDFu)) {
        x87_pop(c);
      }
      return;
    }
    if ((op == 0xD8u)) {
      switch (m.reg) {
      case 0:
        x87_set(c, 0u, (x87_get(c, 0u) + x87_get(c, i)));
        return;
      case 1:
        x87_set(c, 0u, (x87_get(c, 0u) * x87_get(c, i)));
        return;
      case 2:
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        return;
      case 3:
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        x87_pop(c);
        return;
      case 4:
        x87_set(c, 0u, (x87_get(c, 0u) - x87_get(c, i)));
        return;
      case 5:
        x87_set(c, 0u, (x87_get(c, i) - x87_get(c, 0u)));
        return;
      case 6:
        x87_set(c, 0u, (x87_get(c, 0u) / x87_get(c, i)));
        return;
      default:
        x87_set(c, 0u, (x87_get(c, i) / x87_get(c, 0u)));
        return;
      }
    }
    if ((op == 0xD9u)) {
      if ((m.reg == 0u)) {
        x87_push(c, x87_get(c, i));
        return;
      }
      if ((m.reg == 1u)) {
        long double t = x87_get(c, 0u);
        x87_set(c, 0u, x87_get(c, i));
        x87_set(c, i, t);
        return;
      }
      if (((m.reg == 2u) && (m.rm == 0u))) {
        return; // FNOP
      }
      if ((m.reg == 3u)) {
        x87_set(c, i, x87_get(c, 0u));
        x87_pop(c);
        return; // FSTP ST(i)
      }
      if (((m.reg == 4u) && (m.rm == 0u))) {
        x87_set(c, 0u, (-x87_get(c, 0u)));
        return; // FCHS
      }
      if (((m.reg == 4u) && (m.rm == 1u))) {
        x87_set(c, 0u, fabsl(x87_get(c, 0u)));
        return; // FABS
      }
      if (((m.reg == 4u) && (m.rm == 4u))) {
        x87_compare(c, x87_get(c, 0u), 0.0L);
        return; // FTST
      }
      if (((m.reg == 4u) && (m.rm == 5u))) {
        uint16_t s = (uint16_t)(c->x87.status & (uint16_t)(~0x4500u));
        long double v = x87_get(c, 0u);
        if ((isnan(v))) {
          s |= 0x0100u;
        } else if ((isinf(v))) {
          s |= 0x0500u;
        } else if ((v == 0.0L)) {
          s |= 0x4000u;
        } else {
          s |= 0x0400u;
        }
        c->x87.status = s;
        return; // FXAM（簡略）
      }
      if (((m.reg == 5u) && (m.rm == 0u))) {
        x87_push(c, 1.0L);
        return; // FLD1
      }
      if (((m.reg == 5u) && (m.rm == 6u))) {
        x87_push(c, 0.0L);
        return; // FLDZ
      }
      if (((m.reg == 5u) && (m.rm == 1u))) {
        x87_push(c, 3.32192809488736234787L);
        return;
      }
      if (((m.reg == 5u) && (m.rm == 2u))) {
        x87_push(c, 1.44269504088896340736L);
        return;
      }
      if (((m.reg == 5u) && (m.rm == 3u))) {
        x87_push(c, 3.14159265358979323846L);
        return;
      }
      if (((m.reg == 5u) && (m.rm == 4u))) {
        x87_push(c, 0.30102999566398119521L);
        return;
      }
      if (((m.reg == 5u) && (m.rm == 5u))) {
        x87_push(c, 0.69314718055994530942L);
        return;
      }
      if (((m.reg == 6u) && (m.rm == 0u))) {
        x87_set(c, 0u, (exp2l(x87_get(c, 0u)) - 1.0L));
        return; // F2XM1
      }
      if (((m.reg == 6u) && (m.rm == 1u))) {
        x87_set(c, 1u, (x87_get(c, 1u) * log2l(x87_get(c, 0u))));
        x87_pop(c);
        return; // FYL2X
      }
      if (((m.reg == 6u) && (m.rm == 2u))) {
        x87_set(c, 0u, tanl(x87_get(c, 0u)));
        x87_push(c, 1.0L);
        return; // FPTAN
      }
      if (((m.reg == 6u) && (m.rm == 3u))) {
        x87_set(c, 1u, atan2l(x87_get(c, 1u), x87_get(c, 0u)));
        x87_pop(c);
        return; // FPATAN
      }
      if (((m.reg == 6u) && (m.rm == 4u))) {
        int e = 0;
        long double v = x87_get(c, 0u);
        long double mnt = frexpl(v, (&e));
        x87_set(c, 0u, (mnt * 2.0L));
        x87_push(c, (long double)(e - 1));
        return; // FXTRACT
      }
      if (((m.reg == 6u) && (m.rm == 5u))) {
        long double a = x87_get(c, 0u);
        long double b = x87_get(c, 1u);
        long double q = truncl((a / b));
        long double r = ((a - (q * b)));
        uint32_t qb = (((uint32_t)((int64_t)q) & 7u));
        c->x87.status = (uint16_t)(c->x87.status & (uint16_t)(~0x4500u));
        if (((qb & 1u) != 0u)) {
          c->x87.status = (uint16_t)(c->x87.status | 0x0100u);
        }
        if (((qb & 2u) != 0u)) {
          c->x87.status = (uint16_t)(c->x87.status | 0x4000u);
        }
        if (((qb & 4u) != 0u)) {
          c->x87.status = (uint16_t)(c->x87.status | 0x0400u);
        }
        x87_set(c, 0u, r);
        return; // FPREM1（簡略。C2=0）
      }
      if (((m.reg == 6u) && (m.rm == 6u))) {
        x87_set_top(c, (uint8_t)((x87_top(c) + 7u) & 7u));
        return; // FDECSTP
      }
      if (((m.reg == 6u) && (m.rm == 7u))) {
        x87_set_top(c, (uint8_t)((x87_top(c) + 1u) & 7u));
        return; // FINCSTP
      }
      if (((m.reg == 7u) && (m.rm == 0u))) {
        long double a = x87_get(c, 0u);
        long double b = x87_get(c, 1u);
        long double q = truncl((a / b));
        long double r = ((a - (q * b)));
        uint32_t qb = (((uint32_t)((int64_t)q) & 7u));
        c->x87.status = (uint16_t)(c->x87.status & (uint16_t)(~0x4500u));
        if (((qb & 1u) != 0u)) {
          c->x87.status = (uint16_t)(c->x87.status | 0x0100u);
        }
        if (((qb & 2u) != 0u)) {
          c->x87.status = (uint16_t)(c->x87.status | 0x4000u);
        }
        if (((qb & 4u) != 0u)) {
          c->x87.status = (uint16_t)(c->x87.status | 0x0400u);
        }
        x87_set(c, 0u, r);
        return; // FPREM（簡略。C2=0）
      }
      if (((m.reg == 7u) && (m.rm == 1u))) {
        x87_set(c, 1u, (x87_get(c, 1u) * log2l((x87_get(c, 0u) + 1.0L))));
        x87_pop(c);
        return; // FYL2XP1
      }
      if (((m.reg == 7u) && (m.rm == 2u))) {
        x87_set(c, 0u, sqrtl(x87_get(c, 0u)));
        return; // FSQRT
      }
      if (((m.reg == 7u) && (m.rm == 3u))) {
        long double v = x87_get(c, 0u);
        long double sv = sinl(v);
        long double cv = cosl(v);
        x87_set(c, 0u, sv);
        x87_push(c, cv);
        return; // FSINCOS（ST(0)=cos, ST(1)=sin）
      }
      if (((m.reg == 7u) && (m.rm == 4u))) {
        x87_set(c, 0u, x87_round(c, x87_get(c, 0u)));
        return; // FRNDINT
      }
      if (((m.reg == 7u) && (m.rm == 5u))) {
        x87_set(c, 0u, ldexpl(x87_get(c, 0u),
                             (int)truncl(x87_get(c, 1u))));
        return; // FSCALE
      }
      if (((m.reg == 7u) && (m.rm == 6u))) {
        x87_set(c, 0u, sinl(x87_get(c, 0u)));
        return; // FSIN
      }
      if (((m.reg == 7u) && (m.rm == 7u))) {
        x87_set(c, 0u, cosl(x87_get(c, 0u)));
        return; // FCOS
      }
    }
    if ((op == 0xDCu)) {
      switch (m.reg) {
      case 0:
        x87_set(c, i, (x87_get(c, i) + x87_get(c, 0u)));
        return;
      case 1:
        x87_set(c, i, (x87_get(c, i) * x87_get(c, 0u)));
        return;
      case 2:
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        return;
      case 3:
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        x87_pop(c);
        return;
      case 4:
        x87_set(c, i, (x87_get(c, 0u) - x87_get(c, i)));
        return;
      case 5:
        x87_set(c, i, (x87_get(c, i) - x87_get(c, 0u)));
        return;
      case 6:
        x87_set(c, i, (x87_get(c, 0u) / x87_get(c, i)));
        return;
      default:
        x87_set(c, i, (x87_get(c, i) / x87_get(c, 0u)));
        return;
      }
    }
    if ((op == 0xDDu)) {
      if ((m.reg == 0u)) {
        uint8_t p = x87_phys(c, i);
        c->x87.tag = (uint16_t)(c->x87.tag | (uint16_t)(3u << (p * 2u)));
        return; // FFREE
      }
      if ((m.reg == 2u)) {
        x87_set(c, i, x87_get(c, 0u));
        return; // FST ST(i)
      }
      if ((m.reg == 3u)) {
        x87_set(c, i, x87_get(c, 0u));
        x87_pop(c);
        return; // FSTP ST(i)
      }
      if ((m.reg == 4u)) {
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        return; // FUCOM
      }
      if ((m.reg == 5u)) {
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        x87_pop(c);
        return; // FUCOMP
      }
    }
    if ((op == 0xDEu)) {
      if (((m.rm == 1u) && (m.reg == 3u))) {
        x87_compare(c, x87_get(c, 0u), x87_get(c, 1u));
        x87_pop(c);
        x87_pop(c);
        return; // FCOMPP
      }
      switch (m.reg) {
      case 0:
        x87_set(c, i, (x87_get(c, i) + x87_get(c, 0u)));
        x87_pop(c);
        return;
      case 1:
        x87_set(c, i, (x87_get(c, i) * x87_get(c, 0u)));
        x87_pop(c);
        return;
      case 4:
        x87_set(c, i, (x87_get(c, 0u) - x87_get(c, i)));
        x87_pop(c);
        return;
      case 5:
        x87_set(c, i, (x87_get(c, i) - x87_get(c, 0u)));
        x87_pop(c);
        return;
      case 6:
        x87_set(c, i, (x87_get(c, 0u) / x87_get(c, i)));
        x87_pop(c);
        return;
      case 7:
        x87_set(c, i, (x87_get(c, i) / x87_get(c, 0u)));
        x87_pop(c);
        return;
      default: break;
      }
    }
    if ((op == 0xDFu)) {
      if (((m.reg == 4u) && (m.rm == 0u))) {
        set_r16(c, CPU386_EAX, c->x87.status);
        return; // FNSTSW AX
      }
      if ((m.reg == 5u)) {
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        x87_pop(c);
        return; // FUCOMIP（フラグ設定は簡略）
      }
      if ((m.reg == 6u)) {
        x87_compare(c, x87_get(c, 0u), x87_get(c, i));
        x87_pop(c);
        return; // FCOMIP（フラグ設定は簡略）
      }
    }
    c->eip = start_eip;
    raise_int(c, 6u);
    return;
  }

  // メモリオペランド
  if ((op == 0xD8u)) {
    float f = x87_bits_f32(rd32_sreg(c, m.sreg, m.off));
    long double v = (long double)f;
    switch (m.reg) {
    case 0:
      x87_set(c, 0u, (x87_get(c, 0u) + v));
      return;
    case 1:
      x87_set(c, 0u, (x87_get(c, 0u) * v));
      return;
    case 2:
      x87_compare(c, x87_get(c, 0u), v);
      return;
    case 3:
      x87_compare(c, x87_get(c, 0u), v);
      x87_pop(c);
      return;
    case 4:
      x87_set(c, 0u, (x87_get(c, 0u) - v));
      return;
    case 5:
      x87_set(c, 0u, (v - x87_get(c, 0u)));
      return;
    case 6:
      x87_set(c, 0u, (x87_get(c, 0u) / v));
      return;
    default:
      x87_set(c, 0u, (v / x87_get(c, 0u)));
      return;
    }
  }
  if ((op == 0xD9u)) {
    if ((m.reg == 0u)) {
      x87_push(c, (long double)x87_bits_f32(rd32_sreg(c, m.sreg, m.off)));
      return; // FLD m32
    }
    if ((m.reg == 2u)) {
      wr32_sreg(c, m.sreg, m.off, x87_f32_bits((float)x87_get(c, 0u)));
      return; // FST m32
    }
    if ((m.reg == 3u)) {
      wr32_sreg(c, m.sreg, m.off, x87_f32_bits((float)x87_get(c, 0u)));
      x87_pop(c);
      return; // FSTP m32
    }
    if ((m.reg == 4u)) {
      x87_load_env(c, (&m), op32);
      return; // FLDENV
    }
    if ((m.reg == 5u)) {
      c->x87.control = rd16_sreg(c, m.sreg, m.off);
      return; // FLDCW
    }
    if ((m.reg == 6u)) {
      x87_save_env(c, (&m), op32);
      return; // FNSTENV
    }
    if ((m.reg == 7u)) {
      wr16_sreg(c, m.sreg, m.off, c->x87.control);
      return; // FNSTCW
    }
  }
  if ((op == 0xDAu)) {
    int32_t iv = (int32_t)rd32_sreg(c, m.sreg, m.off);
    long double v = (long double)iv;
    switch (m.reg) {
    case 0:
      x87_set(c, 0u, (x87_get(c, 0u) + v));
      return;
    case 1:
      x87_set(c, 0u, (x87_get(c, 0u) * v));
      return;
    case 2:
      x87_compare(c, x87_get(c, 0u), v);
      return;
    case 3:
      x87_compare(c, x87_get(c, 0u), v);
      x87_pop(c);
      return;
    case 4:
      x87_set(c, 0u, (x87_get(c, 0u) - v));
      return;
    case 5:
      x87_set(c, 0u, (v - x87_get(c, 0u)));
      return;
    case 6:
      x87_set(c, 0u, (x87_get(c, 0u) / v));
      return;
    default:
      x87_set(c, 0u, (v / x87_get(c, 0u)));
      return;
    }
  }
  if ((op == 0xDBu)) {
    if ((m.reg == 0u)) {
      x87_push(c, (long double)(int32_t)rd32_sreg(c, m.sreg, m.off));
      return; // FILD m32
    }
    if ((m.reg == 2u)) {
      wr32_sreg(c, m.sreg, m.off, (uint32_t)x87_to_i32(c, x87_get(c, 0u)));
      return; // FIST m32
    }
    if ((m.reg == 3u)) {
      wr32_sreg(c, m.sreg, m.off, (uint32_t)x87_to_i32(c, x87_get(c, 0u)));
      x87_pop(c);
      return; // FISTP m32
    }
    if ((m.reg == 5u)) {
      uint8_t buf[10];
      x87_rd80(c, (&m), buf);
      x87_push(c, x87_get80(buf));
      return; // FLD m80
    }
    if ((m.reg == 7u)) {
      uint8_t buf[10];
      x87_set80(buf, x87_get(c, 0u));
      x87_wr80(c, (&m), buf);
      x87_pop(c);
      return; // FSTP m80
    }
  }
  if ((op == 0xDCu)) {
    double d = x87_bits_f64(rd64_sreg(c, m.sreg, m.off));
    long double v = (long double)d;
    switch (m.reg) {
    case 0:
      x87_set(c, 0u, (x87_get(c, 0u) + v));
      return;
    case 1:
      x87_set(c, 0u, (x87_get(c, 0u) * v));
      return;
    case 2:
      x87_compare(c, x87_get(c, 0u), v);
      return;
    case 3:
      x87_compare(c, x87_get(c, 0u), v);
      x87_pop(c);
      return;
    case 4:
      x87_set(c, 0u, (x87_get(c, 0u) - v));
      return;
    case 5:
      x87_set(c, 0u, (v - x87_get(c, 0u)));
      return;
    case 6:
      x87_set(c, 0u, (x87_get(c, 0u) / v));
      return;
    default:
      x87_set(c, 0u, (v / x87_get(c, 0u)));
      return;
    }
  }
  if ((op == 0xDDu)) {
    if ((m.reg == 0u)) {
      x87_push(c, (long double)x87_bits_f64(rd64_sreg(c, m.sreg, m.off)));
      return; // FLD m64
    }
    if ((m.reg == 2u)) {
      wr64_sreg(c, m.sreg, m.off, x87_f64_bits((double)x87_get(c, 0u)));
      return; // FST m64
    }
    if ((m.reg == 3u)) {
      wr64_sreg(c, m.sreg, m.off, x87_f64_bits((double)x87_get(c, 0u)));
      x87_pop(c);
      return; // FSTP m64
    }
    if ((m.reg == 4u)) {
      x87_restore(c, (&m), op32);
      return; // FRSTOR
    }
    if ((m.reg == 6u)) {
      x87_save(c, (&m), op32);
      return; // FNSAVE
    }
    if ((m.reg == 7u)) {
      wr16_sreg(c, m.sreg, m.off, c->x87.status);
      return; // FNSTSW m16
    }
  }
  if ((op == 0xDEu)) {
    int16_t iv = (int16_t)rd16_sreg(c, m.sreg, m.off);
    long double v = (long double)iv;
    switch (m.reg) {
    case 0:
      x87_set(c, 0u, (x87_get(c, 0u) + v));
      return;
    case 1:
      x87_set(c, 0u, (x87_get(c, 0u) * v));
      return;
    case 2:
      x87_compare(c, x87_get(c, 0u), v);
      return;
    case 3:
      x87_compare(c, x87_get(c, 0u), v);
      x87_pop(c);
      return;
    case 4:
      x87_set(c, 0u, (x87_get(c, 0u) - v));
      return;
    case 5:
      x87_set(c, 0u, (v - x87_get(c, 0u)));
      return;
    case 6:
      x87_set(c, 0u, (x87_get(c, 0u) / v));
      return;
    default:
      x87_set(c, 0u, (v / x87_get(c, 0u)));
      return;
    }
  }
  if ((op == 0xDFu)) {
    if ((m.reg == 0u)) {
      x87_push(c, (long double)(int16_t)rd16_sreg(c, m.sreg, m.off));
      return; // FILD m16
    }
    if ((m.reg == 2u)) {
      wr16_sreg(c, m.sreg, m.off, (uint16_t)x87_to_i16(c, x87_get(c, 0u)));
      return; // FIST m16
    }
    if ((m.reg == 3u)) {
      wr16_sreg(c, m.sreg, m.off, (uint16_t)x87_to_i16(c, x87_get(c, 0u)));
      x87_pop(c);
      return; // FISTP m16
    }
    if ((m.reg == 4u)) {
      x87_push(c, x87_bcd_get(c, (&m)));
      return; // FBLD m80
    }
    if ((m.reg == 5u)) {
      x87_push(c, (long double)(int64_t)rd64_sreg(c, m.sreg, m.off));
      return; // FILD m64
    }
    if ((m.reg == 6u)) {
      x87_bcd_put(c, (&m), x87_get(c, 0u));
      x87_pop(c);
      return; // FBSTP m80
    }
    if ((m.reg == 7u)) {
      wr64_sreg(c, m.sreg, m.off,
                (uint64_t)(int64_t)x87_round(c, x87_get(c, 0u)));
      x87_pop(c);
      return; // FISTP m64
    }
  }

  c->eip = start_eip;
  raise_int(c, 6u);
}

static uint32_t step_main(cpu386_t *c) {
  uint32_t start_eip = c->eip;
  bool def32 = (((c->seg_flags[CPU386_CS] & 0x40u) != 0u));
  bool op32 = def32;
  bool ad32 = def32;
  int seg_ov = -1;
  int rep = 0;
  uint8_t op = 0u;
  modrm386_t m;
  uint32_t cyc = 4u;

  c->faulted = false;
  c->insn_eip = start_eip;
  for (int p = 0; (p < 15); (p++)) {
    op = fetch8(c);
    if (c->faulted) {
      return 30u;
    }
    if ((op == 0x26u)) {
      seg_ov = CPU386_ES;
    } else if ((op == 0x2Eu)) {
      seg_ov = CPU386_CS;
    } else if ((op == 0x36u)) {
      seg_ov = CPU386_SS;
    } else if ((op == 0x3Eu)) {
      seg_ov = CPU386_DS;
    } else if ((op == 0x64u)) {
      seg_ov = CPU386_FS;
    } else if ((op == 0x65u)) {
      seg_ov = CPU386_GS;
    } else if ((op == 0x66u)) {
      op32 = (!def32);
    } else if ((op == 0x67u)) {
      ad32 = (!def32);
    } else if ((op == 0xF0u)) {
      // LOCK
    } else if ((op == 0xF2u)) {
      rep = 1;
    } else if ((op == 0xF3u)) {
      rep = 2;
    } else {
      break;
    }
    if ((p == 14)) {
      return 4u;
    }
  }

  // 00..3F 基本 ALU
  if (((op < 0x40u) && ((op & 7u) < 6u))) {
    uint8_t alu_op = (uint8_t)((op >> 3) & 7u);
    uint8_t sub = (uint8_t)(op & 7u);
    if ((sub == 0u)) {
      decode_modrm(c, seg_ov, ad32, (&m));
      write_rm8(c, (&m), alu8(c, alu_op, read_rm8(c, (&m)), get_r8(c, m.reg)));
      return 4u;
    }
    if ((sub == 1u)) {
      decode_modrm(c, seg_ov, ad32, (&m));
      if (op32) {
        write_rm32(c, (&m),
                   alu32(c, alu_op, read_rm32(c, (&m)), c->regs[m.reg]));
      } else {
        write_rm16(c, (&m),
                   alu16(c, alu_op, read_rm16(c, (&m)), get_r16(c, m.reg)));
      }
      return 4u;
    }
    if ((sub == 2u)) {
      decode_modrm(c, seg_ov, ad32, (&m));
      set_r8(c, m.reg, alu8(c, alu_op, get_r8(c, m.reg), read_rm8(c, (&m))));
      return 4u;
    }
    if ((sub == 3u)) {
      decode_modrm(c, seg_ov, ad32, (&m));
      if (op32) {
        c->regs[m.reg] = alu32(c, alu_op, c->regs[m.reg], read_rm32(c, (&m)));
      } else {
        set_r16(c, m.reg,
                alu16(c, alu_op, get_r16(c, m.reg), read_rm16(c, (&m))));
      }
      return 4u;
    }
    if ((sub == 4u)) {
      set_r8(c, 0u, alu8(c, alu_op, get_r8(c, 0u), fetch8(c)));
      return 2u;
    }
    if (op32) {
      c->regs[CPU386_EAX] = alu32(c, alu_op, c->regs[CPU386_EAX], fetch32(c));
    } else {
      set_r16(c, CPU386_EAX,
              alu16(c, alu_op, get_r16(c, CPU386_EAX), fetch16(c)));
    }
    return 2u;
  }

  switch (op) {
  case 0x06:
    if (op32) {
      push32(c, (uint32_t)c->sregs[CPU386_ES]);
    } else {
      push16(c, c->sregs[CPU386_ES]);
    }
    break;
  case 0x07:
    (void)pop_seg(c, CPU386_ES, op32);
    break;
  case 0x0E:
    if (op32) {
      push32(c, (uint32_t)c->sregs[CPU386_CS]);
    } else {
      push16(c, c->sregs[CPU386_CS]);
    }
    break;
  case 0x0F:
    cyc = exec_0f(c, seg_ov, op32, ad32, start_eip);
    break;
  case 0x16:
    if (op32) {
      push32(c, (uint32_t)c->sregs[CPU386_SS]);
    } else {
      push16(c, c->sregs[CPU386_SS]);
    }
    break;
  case 0x17:
    if (pop_seg(c, CPU386_SS, op32)) {
      c->int_shadow = 1u;
    }
    break;
  case 0x1E:
    if (op32) {
      push32(c, (uint32_t)c->sregs[CPU386_DS]);
    } else {
      push16(c, c->sregs[CPU386_DS]);
    }
    break;
  case 0x1F:
    (void)pop_seg(c, CPU386_DS, op32);
    break;

  // DAA / DAS / AAA / AAS
  case 0x27: {
    uint8_t al = get_r8(c, 0u);
    uint8_t old_al = al;
    bool old_cf = (((c->eflags & CPU386_CF) != 0u));
    bool old_af = (((c->eflags & CPU386_AF) != 0u));
    bool ncf = false;
    bool naf = false;
    if ((((al & 0x0Fu) > 9u) || old_af)) {
      al = (uint8_t)(al + 6u);
      ncf = ((old_cf || (al < old_al)));
      naf = true;
    }
    if (((old_al > 0x99u) || old_cf)) {
      al = (uint8_t)(al + 0x60u);
      ncf = true;
    }
    set_r8(c, 0u, al);
    set_flag(c, CPU386_CF, ncf);
    set_flag(c, CPU386_AF, naf);
    set_szp8(c, al);
    break;
  }
  case 0x2F: {
    uint8_t al = get_r8(c, 0u);
    uint8_t old_al = al;
    bool old_cf = (((c->eflags & CPU386_CF) != 0u));
    bool old_af = (((c->eflags & CPU386_AF) != 0u));
    bool ncf = false;
    bool naf = false;
    if ((((al & 0x0Fu) > 9u) || old_af)) {
      al = (uint8_t)(al - 6u);
      ncf = ((old_cf || (al > old_al)));
      naf = true;
    }
    if (((old_al > 0x99u) || old_cf)) {
      al = (uint8_t)(al - 0x60u);
      ncf = true;
    }
    set_r8(c, 0u, al);
    set_flag(c, CPU386_CF, ncf);
    set_flag(c, CPU386_AF, naf);
    set_szp8(c, al);
    break;
  }
  case 0x37: {
    uint8_t al = get_r8(c, 0u);
    uint8_t ah = get_r8(c, 4u);
    if ((((al & 0x0Fu) > 9u) || ((c->eflags & CPU386_AF) != 0u))) {
      al = (uint8_t)(al + 6u);
      ah = (uint8_t)(ah + 1u);
      set_flag(c, (CPU386_AF | CPU386_CF), true);
    } else {
      set_flag(c, (CPU386_AF | CPU386_CF), false);
    }
    set_r8(c, 0u, (uint8_t)(al & 0x0Fu));
    set_r8(c, 4u, ah);
    break;
  }
  case 0x3F: {
    uint8_t al = get_r8(c, 0u);
    uint8_t ah = get_r8(c, 4u);
    if ((((al & 0x0Fu) > 9u) || ((c->eflags & CPU386_AF) != 0u))) {
      al = (uint8_t)(al - 6u);
      ah = (uint8_t)(ah - 1u);
      set_flag(c, (CPU386_AF | CPU386_CF), true);
    } else {
      set_flag(c, (CPU386_AF | CPU386_CF), false);
    }
    set_r8(c, 0u, (uint8_t)(al & 0x0Fu));
    set_r8(c, 4u, ah);
    break;
  }

  // INC / DEC / PUSH / POP r16/r32
  case 0x40:
  case 0x41:
  case 0x42:
  case 0x43:
  case 0x44:
  case 0x45:
  case 0x46:
  case 0x47: {
    uint8_t r = (uint8_t)(op & 7u);
    if (op32) {
      uint32_t a = c->regs[r];
      uint32_t res = ((a + 1u));
      c->regs[r] = res;
      set_flag(c, CPU386_OF, (a == 0x7FFFFFFFu));
      set_flag(c, CPU386_AF, ((res & 0x0Fu) == 0u));
      set_szp32(c, res);
    } else {
      uint16_t a = get_r16(c, r);
      uint16_t res = (uint16_t)(a + 1u);
      set_r16(c, r, res);
      set_flag(c, CPU386_OF, (a == 0x7FFFu));
      set_flag(c, CPU386_AF, ((res & 0x0Fu) == 0u));
      set_szp16(c, res);
    }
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
    if (op32) {
      uint32_t a = c->regs[r];
      uint32_t res = ((a - 1u));
      c->regs[r] = res;
      set_flag(c, CPU386_OF, (a == 0x80000000u));
      set_flag(c, CPU386_AF, ((a & 0x0Fu) == 0u));
      set_szp32(c, res);
    } else {
      uint16_t a = get_r16(c, r);
      uint16_t res = (uint16_t)(a - 1u);
      set_r16(c, r, res);
      set_flag(c, CPU386_OF, (a == 0x8000u));
      set_flag(c, CPU386_AF, ((a & 0x0Fu) == 0u));
      set_szp16(c, res);
    }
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
  case 0x57:
    if (op32) {
      push32(c, c->regs[(op & 7u)]);
    } else {
      push16(c, get_r16(c, (uint8_t)(op & 7u)));
    }
    cyc = 2u;
    break;
  case 0x58:
  case 0x59:
  case 0x5A:
  case 0x5B:
  case 0x5C:
  case 0x5D:
  case 0x5E:
  case 0x5F:
    if (op32) {
      c->regs[(op & 7u)] = pop32(c);
    } else {
      set_r16(c, (uint8_t)(op & 7u), pop16(c));
    }
    cyc = 4u;
    break;

  // PUSHA/PUSHAD, POPA/POPAD, BOUND, ARPL, PUSH imm, IMUL imm, INS/OUTS
  case 0x60:
    if (op32) {
      uint32_t old_esp = c->regs[CPU386_ESP];
      push32(c, c->regs[CPU386_EAX]);
      push32(c, c->regs[CPU386_ECX]);
      push32(c, c->regs[CPU386_EDX]);
      push32(c, c->regs[CPU386_EBX]);
      push32(c, old_esp);
      push32(c, c->regs[CPU386_EBP]);
      push32(c, c->regs[CPU386_ESI]);
      push32(c, c->regs[CPU386_EDI]);
    } else {
      uint16_t old_sp = get_r16(c, CPU386_ESP);
      push16(c, get_r16(c, CPU386_EAX));
      push16(c, get_r16(c, CPU386_ECX));
      push16(c, get_r16(c, CPU386_EDX));
      push16(c, get_r16(c, CPU386_EBX));
      push16(c, old_sp);
      push16(c, get_r16(c, CPU386_EBP));
      push16(c, get_r16(c, CPU386_ESI));
      push16(c, get_r16(c, CPU386_EDI));
    }
    cyc = 18u;
    break;
  case 0x61:
    if (op32) {
      c->regs[CPU386_EDI] = pop32(c);
      c->regs[CPU386_ESI] = pop32(c);
      c->regs[CPU386_EBP] = pop32(c);
      (void)pop32(c);
      c->regs[CPU386_EBX] = pop32(c);
      c->regs[CPU386_EDX] = pop32(c);
      c->regs[CPU386_ECX] = pop32(c);
      c->regs[CPU386_EAX] = pop32(c);
    } else {
      set_r16(c, CPU386_EDI, pop16(c));
      set_r16(c, CPU386_ESI, pop16(c));
      set_r16(c, CPU386_EBP, pop16(c));
      (void)pop16(c);
      set_r16(c, CPU386_EBX, pop16(c));
      set_r16(c, CPU386_EDX, pop16(c));
      set_r16(c, CPU386_ECX, pop16(c));
      set_r16(c, CPU386_EAX, pop16(c));
    }
    cyc = 24u;
    break;
  case 0x62: { // BOUND
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      int32_t idx = (int32_t)c->regs[m.reg];
      int32_t lo = (int32_t)rd32_sreg(c, m.sreg, m.off);
      int32_t hi = (int32_t)rd32_sreg(c, m.sreg, (m.off + 4u));
      if (((idx < lo) || (idx > hi))) {
        c->eip = start_eip;
        raise_int(c, 5u);
      }
    } else {
      int16_t idx = (int16_t)get_r16(c, m.reg);
      int16_t lo = (int16_t)rd16_sreg(c, m.sreg, m.off);
      int16_t hi = (int16_t)rd16_sreg(c, m.sreg, (m.off + 2u));
      if (((idx < lo) || (idx > hi))) {
        c->eip = start_eip;
        raise_int(c, 5u);
      }
    }
    break;
  }
  case 0x63: { // ARPL（リアルモード・V86 モードでは #UD: Win3.1 VMM の V86 BP）
    if (((!is_pm(c)) || is_vm86(c))) {
      c->eip = start_eip;
      raise_int(c, 6u);
    } else {
      uint16_t dst;
      uint16_t src;
      decode_modrm(c, seg_ov, ad32, (&m));
      dst = read_rm16(c, (&m));
      src = get_r16(c, m.reg);
      if (((dst & 3u) < (src & 3u))) {
        write_rm16(c, (&m), (uint16_t)((dst & 0xFFFCu) | (src & 3u)));
        set_flag(c, CPU386_ZF, true);
      } else {
        set_flag(c, CPU386_ZF, false);
      }
    }
    break;
  }
  case 0x68:
    if (op32) {
      push32(c, fetch32(c));
    } else {
      push16(c, fetch16(c));
    }
    break;
  case 0x69:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      int64_t p = (((int64_t)(int32_t)read_rm32(c, (&m)) *
                    (int64_t)(int32_t)fetch32(c)));
      c->regs[m.reg] = (uint32_t)p;
      set_flag(c, (CPU386_CF | CPU386_OF), (p != (int64_t)(int32_t)p));
    } else {
      int32_t p = (((int32_t)(int16_t)read_rm16(c, (&m)) *
                    (int32_t)(int16_t)fetch16(c)));
      set_r16(c, m.reg, (uint16_t)p);
      set_flag(c, (CPU386_CF | CPU386_OF), (p != (int32_t)(int16_t)p));
    }
    cyc = 22u;
    break;
  case 0x6A: {
    int8_t imm = (int8_t)fetch8(c);
    if (op32) {
      push32(c, (uint32_t)(int32_t)imm);
    } else {
      push16(c, (uint16_t)(int16_t)imm);
    }
    break;
  }
  case 0x6B:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      int64_t p =
          (((int64_t)(int32_t)read_rm32(c, (&m)) * (int64_t)(int8_t)fetch8(c)));
      c->regs[m.reg] = (uint32_t)p;
      set_flag(c, (CPU386_CF | CPU386_OF), (p != (int64_t)(int32_t)p));
    } else {
      int32_t p =
          (((int32_t)(int16_t)read_rm16(c, (&m)) * (int32_t)(int8_t)fetch8(c)));
      set_r16(c, m.reg, (uint16_t)p);
      set_flag(c, (CPU386_CF | CPU386_OF), (p != (int32_t)(int16_t)p));
    }
    cyc = 22u;
    break;
  case 0x6C:
  case 0x6D:
  case 0x6E:
  case 0x6F: {
    uint8_t width =
        ((((op == 0x6Cu) || (op == 0x6Eu)) ? 1u : (op32 ? 4u : 2u)));
    if ((!io_allowed(c, get_r16(c, CPU386_EDX), width))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      cyc = exec_string(c, op, seg_ov, rep, op32, ad32);
    }
    break;
  }

  // Jcc rel8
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
      c->eip = ((op32 ? (c->eip + (uint32_t)(int32_t)d)
                      : ((c->eip + (uint32_t)(int32_t)d) & 0xFFFFu)));
      cyc = 7u;
    } else {
      cyc = 3u;
    }
    break;
  }

  // Group 1 ALU (80..83)
  case 0x80:
  case 0x82: {
    uint8_t imm;
    decode_modrm(c, seg_ov, ad32, (&m));
    imm = fetch8(c);
    write_rm8(c, (&m), alu8(c, m.reg, read_rm8(c, (&m)), imm));
    break;
  }
  case 0x81:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t imm = fetch32(c);
      write_rm32(c, (&m), alu32(c, m.reg, read_rm32(c, (&m)), imm));
    } else {
      uint16_t imm = fetch16(c);
      write_rm16(c, (&m), alu16(c, m.reg, read_rm16(c, (&m)), imm));
    }
    break;
  case 0x83:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t imm = (uint32_t)(int32_t)(int8_t)fetch8(c);
      write_rm32(c, (&m), alu32(c, m.reg, read_rm32(c, (&m)), imm));
    } else {
      uint16_t imm = (uint16_t)(int16_t)(int8_t)fetch8(c);
      write_rm16(c, (&m), alu16(c, m.reg, read_rm16(c, (&m)), imm));
    }
    break;

  // TEST / XCHG / MOV / LEA
  case 0x84:
    decode_modrm(c, seg_ov, ad32, (&m));
    (void)alu8(c, 4u, read_rm8(c, (&m)), get_r8(c, m.reg));
    break;
  case 0x85:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      (void)alu32(c, 4u, read_rm32(c, (&m)), c->regs[m.reg]);
    } else {
      (void)alu16(c, 4u, read_rm16(c, (&m)), get_r16(c, m.reg));
    }
    break;
  case 0x86: {
    uint8_t a;
    uint8_t b;
    decode_modrm(c, seg_ov, ad32, (&m));
    a = read_rm8(c, (&m));
    b = get_r8(c, m.reg);
    write_rm8(c, (&m), b);
    set_r8(c, m.reg, a);
    break;
  }
  case 0x87:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t a = read_rm32(c, (&m));
      write_rm32(c, (&m), c->regs[m.reg]);
      c->regs[m.reg] = a;
    } else {
      uint16_t a = read_rm16(c, (&m));
      write_rm16(c, (&m), get_r16(c, m.reg));
      set_r16(c, m.reg, a);
    }
    break;
  case 0x88:
    decode_modrm(c, seg_ov, ad32, (&m));
    write_rm8(c, (&m), get_r8(c, m.reg));
    break;
  case 0x89:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      write_rm32(c, (&m), c->regs[m.reg]);
    } else {
      write_rm16(c, (&m), get_r16(c, m.reg));
    }
    break;
  case 0x8A:
    decode_modrm(c, seg_ov, ad32, (&m));
    set_r8(c, m.reg, read_rm8(c, (&m)));
    break;
  case 0x8B:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      c->regs[m.reg] = read_rm32(c, (&m));
    } else {
      set_r16(c, m.reg, read_rm16(c, (&m)));
    }
    break;
  case 0x8C:
    decode_modrm(c, seg_ov, ad32, (&m));
    if ((m.reg >= 6u)) {
      c->eip = start_eip;
      raise_int(c, 6u);
    } else {
      write_rm16(c, (&m), c->sregs[m.reg]);
    }
    break;
  case 0x8D: // LEA
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      c->regs[m.reg] = m.off;
    } else {
      set_r16(c, m.reg, (uint16_t)m.off);
    }
    break;
  case 0x8E:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (((m.reg == CPU386_CS) || (m.reg >= 6u))) {
      c->eip = start_eip;
      raise_int(c, 6u);
    } else if ((load_seg(c, m.reg, read_rm16(c, (&m))) &&
                (m.reg == CPU386_SS))) {
      c->int_shadow = 1u;
    }
    break;
  case 0x8F:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      write_rm32(c, (&m), pop32(c));
    } else {
      write_rm16(c, (&m), pop16(c));
    }
    break;

  // NOP / XCHG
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
    if (op32) {
      uint32_t t = c->regs[CPU386_EAX];
      c->regs[CPU386_EAX] = c->regs[r];
      c->regs[r] = t;
    } else {
      uint16_t t = get_r16(c, CPU386_EAX);
      set_r16(c, CPU386_EAX, get_r16(c, r));
      set_r16(c, r, t);
    }
    break;
  }
  case 0x98: // CBW / CWDE
    if (op32) {
      c->regs[CPU386_EAX] = (uint32_t)(int32_t)(int16_t)get_r16(c, CPU386_EAX);
    } else {
      set_r16(c, CPU386_EAX, (uint16_t)(int16_t)(int8_t)get_r8(c, 0u));
    }
    break;
  case 0x99: // CWD / CDQ
    if (op32) {
      c->regs[CPU386_EDX] =
          ((((c->regs[CPU386_EAX] & 0x80000000u) != 0u) ? 0xFFFFFFFFu : 0u));
    } else {
      set_r16(c, CPU386_EDX,
              (((get_r16(c, CPU386_EAX) & 0x8000u) != 0u) ? 0xFFFFu : 0u));
    }
    break;
  case 0x9A: { // CALL far
    uint32_t nip = ((op32 ? fetch32(c) : (uint32_t)fetch16(c)));
    uint16_t ncs = fetch16(c);
    uint16_t old_cs = c->sregs[CPU386_CS];
    uint32_t ret_eip = c->eip;
    if (c->faulted) {
      break;
    }
    if (load_seg(c, CPU386_CS, ncs)) {
      if (op32) {
        push32(c, (uint32_t)old_cs);
        push32(c, ret_eip);
      } else {
        push16(c, old_cs);
        push16(c, (uint16_t)ret_eip);
      }
      c->eip = nip;
    }
    cyc = 17u;
    break;
  }
  case 0x9B: // WAIT
    break;
  case 0x9C: // PUSHF / PUSHFD
    if ((is_vm86(c) &&
         ((c->eflags & CPU386_IOPL_MASK) != CPU386_IOPL_MASK))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else if (op32) {
      push32(c, (eflags_mask(c->eflags) & (~(CPU386_VM | CPU386_RF))));
    } else {
      push16(c, (uint16_t)eflags_mask(c->eflags));
    }
    break;
  case 0x9D: { // POPF / POPFD
    if ((is_vm86(c) &&
         ((c->eflags & CPU386_IOPL_MASK) != CPU386_IOPL_MASK))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
      break;
    }
    uint32_t nf =
        ((op32 ? pop32(c) : ((c->eflags & 0xFFFF0000u) | (uint32_t)pop16(c))));
    uint32_t keep = CPU386_VM;
    if (is_vm86(c)) {
      keep |= CPU386_IOPL_MASK;
    } else if (is_pm(c)) {
      uint8_t iopl = (uint8_t)((c->eflags >> 12) & 3u);
      if ((c->cpl > 0u)) {
        keep |= CPU386_IOPL_MASK;
      }
      if ((c->cpl > iopl)) {
        keep |= CPU386_IF;
      }
    }
    c->eflags = (((eflags_mask(nf) & (~keep)) | (c->eflags & keep)));
    break;
  }
  case 0x9E:
    c->eflags = (((c->eflags & 0xFFFFFF00u) | ((get_r8(c, 4u) & 0xD5u) | 2u)));
    break;
  case 0x9F:
    set_r8(c, 4u, (uint8_t)(eflags_mask(c->eflags) & 0xFFu));
    break;

  // MOV AL/AX/EAX, moffs
  case 0xA0: {
    uint32_t off = ((ad32 ? fetch32(c) : (uint32_t)fetch16(c)));
    set_r8(c, 0u, rd8_sreg(c, ((seg_ov >= 0) ? seg_ov : CPU386_DS), off));
    break;
  }
  case 0xA1: {
    uint32_t off = ((ad32 ? fetch32(c) : (uint32_t)fetch16(c)));
    int sr = (((seg_ov >= 0) ? seg_ov : CPU386_DS));
    if (op32) {
      c->regs[CPU386_EAX] = rd32_sreg(c, sr, off);
    } else {
      set_r16(c, CPU386_EAX, rd16_sreg(c, sr, off));
    }
    break;
  }
  case 0xA2: {
    uint32_t off = ((ad32 ? fetch32(c) : (uint32_t)fetch16(c)));
    wr8_sreg(c, ((seg_ov >= 0) ? seg_ov : CPU386_DS), off, get_r8(c, 0u));
    break;
  }
  case 0xA3: {
    uint32_t off = ((ad32 ? fetch32(c) : (uint32_t)fetch16(c)));
    int sr = (((seg_ov >= 0) ? seg_ov : CPU386_DS));
    if (op32) {
      wr32_sreg(c, sr, off, c->regs[CPU386_EAX]);
    } else {
      wr16_sreg(c, sr, off, get_r16(c, CPU386_EAX));
    }
    break;
  }

  // ストリング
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
    cyc = exec_string(c, op, seg_ov, rep, op32, ad32);
    break;

  case 0xA8:
    (void)alu8(c, 4u, get_r8(c, 0u), fetch8(c));
    break;
  case 0xA9:
    if (op32) {
      (void)alu32(c, 4u, c->regs[CPU386_EAX], fetch32(c));
    } else {
      (void)alu16(c, 4u, get_r16(c, CPU386_EAX), fetch16(c));
    }
    break;

  // MOV r8/r16/r32, imm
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
    if (op32) {
      c->regs[(op & 7u)] = fetch32(c);
    } else {
      set_r16(c, (uint8_t)(op & 7u), fetch16(c));
    }
    break;

  // シフト即値 C0 / C1
  case 0xC0: {
    uint8_t cnt;
    decode_modrm(c, seg_ov, ad32, (&m));
    cnt = fetch8(c);
    write_rm8(c, (&m), (uint8_t)shift_n(c, m.reg, read_rm8(c, (&m)), cnt, 8u));
    break;
  }
  case 0xC1: {
    uint8_t cnt;
    decode_modrm(c, seg_ov, ad32, (&m));
    cnt = fetch8(c);
    if (op32) {
      write_rm32(c, (&m), shift_n(c, m.reg, read_rm32(c, (&m)), cnt, 32u));
    } else {
      write_rm16(c, (&m),
                 (uint16_t)shift_n(c, m.reg, read_rm16(c, (&m)), cnt, 16u));
    }
    break;
  }

  // RET / LES / LDS / MOV imm / ENTER / LEAVE / RETF / INT / IRET
  case 0xC2: {
    uint16_t imm = fetch16(c);
    c->eip = ((op32 ? pop32(c) : (uint32_t)pop16(c)));
    if (is_ss32(c)) {
      c->regs[CPU386_ESP] += (uint32_t)imm;
    } else {
      set_r16(c, CPU386_ESP, (uint16_t)(get_r16(c, CPU386_ESP) + imm));
    }
    cyc = 10u;
    break;
  }
  case 0xC3:
    c->eip = ((op32 ? pop32(c) : (uint32_t)pop16(c)));
    cyc = 10u;
    break;
  case 0xC4:
  case 0xC5: {
    int sr = (((op == 0xC4u) ? CPU386_ES : CPU386_DS));
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t off = rd32_sreg(c, m.sreg, m.off);
      uint16_t sel = rd16_sreg(c, m.sreg, (m.off + 4u));
      if (load_seg(c, sr, sel)) {
        c->regs[m.reg] = off;
      }
    } else {
      uint16_t off = rd16_sreg(c, m.sreg, m.off);
      uint16_t sel = rd16_sreg(c, m.sreg, (m.off + 2u));
      if (load_seg(c, sr, sel)) {
        set_r16(c, m.reg, off);
      }
    }
    break;
  }
  case 0xC6: {
    uint8_t imm;
    decode_modrm(c, seg_ov, ad32, (&m));
    imm = fetch8(c);
    write_rm8(c, (&m), imm);
    break;
  }
  case 0xC7:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      write_rm32(c, (&m), fetch32(c));
    } else {
      write_rm16(c, (&m), fetch16(c));
    }
    break;
  case 0xC8: { // ENTER
    uint16_t alloc_sz = fetch16(c);
    uint8_t level = (uint8_t)(fetch8(c) & 0x1Fu);
    if (op32) {
      uint32_t ft;
      push32(c, c->regs[CPU386_EBP]);
      ft = c->regs[CPU386_ESP];
      if ((level > 0u)) {
        uint8_t i;
        for ((i = 1u); (i < level); (i++)) {
          c->regs[CPU386_EBP] -= 4u;
          push32(c, rd32_sreg(c, CPU386_SS, c->regs[CPU386_EBP]));
        }
        push32(c, ft);
      }
      c->regs[CPU386_EBP] = ft;
      c->regs[CPU386_ESP] -= (uint32_t)alloc_sz;
    } else {
      uint16_t ft;
      push16(c, get_r16(c, CPU386_EBP));
      ft = get_r16(c, CPU386_ESP);
      if ((level > 0u)) {
        uint8_t i;
        for ((i = 1u); (i < level); (i++)) {
          set_r16(c, CPU386_EBP, (uint16_t)(get_r16(c, CPU386_EBP) - 2u));
          push16(c, rd16_sreg(c, CPU386_SS, (uint32_t)get_r16(c, CPU386_EBP)));
        }
        push16(c, ft);
      }
      set_r16(c, CPU386_EBP, ft);
      set_r16(c, CPU386_ESP, (uint16_t)(get_r16(c, CPU386_ESP) - alloc_sz));
    }
    break;
  }
  case 0xC9: // LEAVE
    if (op32) {
      c->regs[CPU386_ESP] = c->regs[CPU386_EBP];
      c->regs[CPU386_EBP] = pop32(c);
    } else {
      set_r16(c, CPU386_ESP, get_r16(c, CPU386_EBP));
      set_r16(c, CPU386_EBP, pop16(c));
    }
    break;
  case 0xCA:
  case 0xCB: {
    uint16_t imm = (((op == 0xCAu) ? fetch16(c) : 0u));
    bool was_ss32 = is_ss32(c);
    uint32_t sp =
        ((was_ss32 ? c->regs[CPU386_ESP] : (uint32_t)get_r16(c, CPU386_ESP)));
    uint32_t nip = ((op32 ? rd32_sreg(c, CPU386_SS, sp)
                          : (uint32_t)rd16_sreg(c, CPU386_SS, sp)));
    uint16_t ncs = rd16_sreg(c, CPU386_SS, (sp + (op32 ? 4u : 2u)));
    if (c->faulted) {
      break;
    }
    if (load_seg(c, CPU386_CS, ncs)) {
      uint32_t adj = (((op32 ? 8u : 4u) + (uint32_t)imm));
      if (was_ss32) {
        c->regs[CPU386_ESP] += adj;
      } else {
        set_r16(c, CPU386_ESP, (uint16_t)(get_r16(c, CPU386_ESP) + adj));
      }
      c->eip = nip;
    }
    cyc = 18u;
    break;
  }
  case 0xCC:
    pm_soft_int(c, 3u, start_eip, false);
    cyc = 33u;
    break;
  case 0xCD: {
    uint8_t n = fetch8(c);
    pm_soft_int(c, n, start_eip, true);
    cyc = 37u;
    break;
  }
  case 0xCE:
    if (((c->eflags & CPU386_OF) != 0u)) {
      pm_soft_int(c, 4u, start_eip, false);
      cyc = 35u;
    }
    break;
  case 0xCF: { // IRET / IRETD
    if (is_vm86(c)) {
      if (((c->eflags & CPU386_IOPL_MASK) != CPU386_IOPL_MASK)) {
        c->eip = start_eip;
        raise_int_ex(c, 13u, true, 0u);
        cyc = 30u;
        break;
      }
      uint32_t nip = ((op32 ? pop32(c) : (uint32_t)pop16(c)));
      uint16_t ncs = ((op32 ? (uint16_t)pop32(c) : pop16(c)));
      uint32_t nf = ((op32 ? pop32(c)
                           : ((c->eflags & 0xFFFF0000u) | (uint32_t)pop16(c))));
      uint32_t keep = ((CPU386_VM | CPU386_IOPL_MASK));
      c->eflags = (((eflags_mask(nf) & (~keep)) | (c->eflags & keep)));
      (void)load_seg(c, CPU386_CS, ncs);
      c->eip = ((nip & 0xFFFFu));
      cyc = 22u;
      break;
    }
    uint32_t nip = ((op32 ? pop32(c) : (uint32_t)pop16(c)));
    uint16_t ncs = ((op32 ? (uint16_t)pop32(c) : pop16(c)));
    uint32_t nf =
        ((op32 ? pop32(c) : ((c->eflags & 0xFFFF0000u) | (uint32_t)pop16(c))));
    uint8_t old_cpl = c->cpl;
    uint8_t old_iopl = (uint8_t)((c->eflags >> 12) & 3u);
    if (is_pm(c)) {
      if (((op32 && (old_cpl == 0u)) && ((nf & CPU386_VM) != 0u))) {
        // ring 0 -> V86（Intel 386 仕様）: ring 0 スタックのまま残り 6 語
        // （ESP, SS, ES, DS, FS, GS）をすべてポップしてから VM=1 へ移行。
        uint32_t nsp = pop32(c);
        uint16_t nss = (uint16_t)pop32(c);
        uint16_t nes = (uint16_t)pop32(c);
        uint16_t nds = (uint16_t)pop32(c);
        uint16_t nfs = (uint16_t)pop32(c);
        uint16_t ngs = (uint16_t)pop32(c);
        c->eflags = eflags_mask(nf);
        c->cpl = 3u;
        (void)load_seg(c, CPU386_ES, nes);
        (void)load_seg(c, CPU386_DS, nds);
        (void)load_seg(c, CPU386_FS, nfs);
        (void)load_seg(c, CPU386_GS, ngs);
        (void)load_seg(c, CPU386_SS, nss);
        (void)load_seg(c, CPU386_CS, ncs);
        c->regs[CPU386_ESP] = nsp;
        c->eip = ((nip & 0xFFFFu));
        cyc = 22u;
        break;
      }
      uint32_t keep = CPU386_VM;
      if ((old_cpl > 0u)) {
        keep |= CPU386_IOPL_MASK;
      }
      if ((old_cpl > old_iopl)) {
        keep |= CPU386_IF;
      }
      if ((((uint8_t)(ncs & 3u)) > old_cpl)) {
        uint32_t nsp = ((op32 ? pop32(c) : (uint32_t)pop16(c)));
        uint16_t nss = ((op32 ? (uint16_t)pop32(c) : pop16(c)));
        if (((!load_seg(c, CPU386_SS, nss)) ||
             (!load_seg(c, CPU386_CS, ncs)))) {
          break;
        }
        if (op32) {
          c->regs[CPU386_ESP] = nsp;
        } else {
          set_r16(c, CPU386_ESP, (uint16_t)nsp);
        }
        c->eip = nip;
        c->eflags = (((eflags_mask(nf) & (~keep)) | (c->eflags & keep)));
        // 外側特権へ戻るとき、DPL < 新 CPL のデータセグメントを 0 化する
        static const int k_dsegs[4] = {CPU386_DS, CPU386_ES, CPU386_FS,
                                       CPU386_GS};
        for (int i = 0; (i < 4); (i++)) {
          int sr = k_dsegs[i];
          if (((c->sregs[sr] & 0xFFFCu) != 0u)) {
            uint8_t dpl = (uint8_t)((c->seg_access[sr] >> 5) & 3u);
            bool conf_code = (((c->seg_access[sr] & 0x1Cu) == 0x1Cu));
            if (((!conf_code) && (dpl < c->cpl))) {
              c->sregs[sr] = 0u;
              c->seg_base[sr] = 0u;
              c->seg_limit[sr] = 0u;
              c->seg_access[sr] = 0u;
              c->seg_flags[sr] = 0u;
            }
          }
        }
      } else if (load_seg(c, CPU386_CS, ncs)) {
        c->eip = nip;
        c->eflags = (((eflags_mask(nf) & (~keep)) | (c->eflags & keep)));
      }
      cyc = 22u;
      break;
    }
    if (load_seg(c, CPU386_CS, ncs)) {
      c->eip = nip;
      c->eflags = ((eflags_mask(nf) & (~CPU386_VM)));
    }
    cyc = 22u;
    break;
  }

  // シフト D0..D3
  case 0xD0:
    decode_modrm(c, seg_ov, ad32, (&m));
    write_rm8(c, (&m), (uint8_t)shift_n(c, m.reg, read_rm8(c, (&m)), 1u, 8u));
    break;
  case 0xD1:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      write_rm32(c, (&m), shift_n(c, m.reg, read_rm32(c, (&m)), 1u, 32u));
    } else {
      write_rm16(c, (&m),
                 (uint16_t)shift_n(c, m.reg, read_rm16(c, (&m)), 1u, 16u));
    }
    break;
  case 0xD2:
    decode_modrm(c, seg_ov, ad32, (&m));
    write_rm8(c, (&m),
              (uint8_t)shift_n(c, m.reg, read_rm8(c, (&m)), get_r8(c, 1u), 8u));
    break;
  case 0xD3:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      write_rm32(c, (&m),
                 shift_n(c, m.reg, read_rm32(c, (&m)), get_r8(c, 1u), 32u));
    } else {
      write_rm16(
          c, (&m),
          (uint16_t)shift_n(c, m.reg, read_rm16(c, (&m)), get_r8(c, 1u), 16u));
    }
    break;

  case 0xD4: { // AAM
    uint8_t base = fetch8(c);
    uint8_t al = get_r8(c, 0u);
    if ((base == 0u)) {
      c->eip = start_eip;
      raise_int(c, 0u);
    } else {
      set_r8(c, 4u, (uint8_t)(al / base));
      set_r8(c, 0u, (uint8_t)(al % base));
      set_szp8(c, get_r8(c, 0u));
    }
    break;
  }
  case 0xD5: { // AAD
    uint8_t base = fetch8(c);
    uint8_t al = get_r8(c, 0u);
    uint8_t ah = get_r8(c, 4u);
    uint8_t r8 = (uint8_t)(al + (uint8_t)(ah * base));
    set_r8(c, 0u, r8);
    set_r8(c, 4u, 0u);
    set_szp8(c, r8);
    break;
  }
  case 0xD6: // SALC（非公式。CF を AL に写す）
    set_r8(c, 0u, (((c->eflags & CPU386_CF) != 0u) ? 0xFFu : 0x00u));
    break;
  case 0xD7: { // XLAT
    int sr = (((seg_ov >= 0) ? seg_ov : CPU386_DS));
    uint32_t off = ((ad32 ? (c->regs[CPU386_EBX] + (uint32_t)get_r8(c, 0u))
                          : ((uint32_t)(uint16_t)(get_r16(c, CPU386_EBX) +
                                                  (uint16_t)get_r8(c, 0u)))));
    set_r8(c, 0u, rd8_sreg(c, sr, off));
    break;
  }
  case 0xD8:
  case 0xD9:
  case 0xDA:
  case 0xDB:
  case 0xDC:
  case 0xDD:
  case 0xDE:
  case 0xDF:
    // CR0.EM/TS が立っていれば #NM (INT 7) を発報し、Windows 3.1 の
    // WIN87EM などにエミュレートさせる。486DX 以降は x87 を実行する。
    if (((c->cr[0] & (CPU386_CR0_EM | CPU386_CR0_TS)) != 0u)) {
      c->eip = start_eip;
      raise_int(c, 7u);
      return 30u;
    }
    x87_exec(c, op, seg_ov, op32, ad32, start_eip);
    break;

  // LOOP / JCXZ / JECXZ
  case 0xE0:
  case 0xE1:
  case 0xE2: {
    int8_t d = (int8_t)fetch8(c);
    uint32_t cnt =
        ((ad32 ? (c->regs[CPU386_ECX] - 1u)
               : ((uint32_t)(uint16_t)(get_r16(c, CPU386_ECX) - 1u))));
    if (ad32) {
      c->regs[CPU386_ECX] = cnt;
    } else {
      set_r16(c, CPU386_ECX, (uint16_t)cnt);
    }
    bool zf = (((c->eflags & CPU386_ZF) != 0u));
    if (((cnt != 0u) && ((op == 0xE2u) || ((op == 0xE1u) ? zf : (!zf))))) {
      c->eip = ((op32 ? (c->eip + (uint32_t)(int32_t)d)
                      : ((c->eip + (uint32_t)(int32_t)d) & 0xFFFFu)));
    }
    break;
  }
  case 0xE3: {
    int8_t d = (int8_t)fetch8(c);
    uint32_t cnt =
        ((ad32 ? c->regs[CPU386_ECX] : (uint32_t)get_r16(c, CPU386_ECX)));
    if ((cnt == 0u)) {
      c->eip = ((op32 ? (c->eip + (uint32_t)(int32_t)d)
                      : ((c->eip + (uint32_t)(int32_t)d) & 0xFFFFu)));
    }
    break;
  }

  // I/O（保護モード CPL > IOPL・V86 は TSS の I/O ビットマップで #GP にする）
  case 0xE4: {
    uint16_t port = fetch8(c);
    if ((!io_allowed(c, port, 1u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      set_r8(c, 0u, io_rd8(c, port));
    }
    break;
  }
  case 0xE5: {
    uint16_t port = fetch8(c);
    if ((!io_allowed(c, port, (op32 ? 4u : 2u)))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else if (op32) {
      c->regs[CPU386_EAX] = io_rd32(c, port);
    } else {
      set_r16(c, CPU386_EAX, io_rd16(c, port));
    }
    break;
  }
  case 0xE6: {
    uint16_t port = fetch8(c);
    if ((!io_allowed(c, port, 1u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      io_wr8(c, port, get_r8(c, 0u));
    }
    break;
  }
  case 0xE7: {
    uint16_t port = fetch8(c);
    if ((!io_allowed(c, port, (op32 ? 4u : 2u)))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else if (op32) {
      io_wr32(c, port, c->regs[CPU386_EAX]);
    } else {
      io_wr16(c, port, get_r16(c, CPU386_EAX));
    }
    break;
  }
  case 0xEC: {
    uint16_t port = get_r16(c, CPU386_EDX);
    if ((!io_allowed(c, port, 1u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      set_r8(c, 0u, io_rd8(c, port));
    }
    break;
  }
  case 0xED: {
    uint16_t port = get_r16(c, CPU386_EDX);
    if ((!io_allowed(c, port, (op32 ? 4u : 2u)))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else if (op32) {
      c->regs[CPU386_EAX] = io_rd32(c, port);
    } else {
      set_r16(c, CPU386_EAX, io_rd16(c, port));
    }
    break;
  }
  case 0xEE: {
    uint16_t port = get_r16(c, CPU386_EDX);
    if ((!io_allowed(c, port, 1u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      io_wr8(c, port, get_r8(c, 0u));
    }
    break;
  }
  case 0xEF: {
    uint16_t port = get_r16(c, CPU386_EDX);
    if ((!io_allowed(c, port, (op32 ? 4u : 2u)))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else if (op32) {
      io_wr32(c, port, c->regs[CPU386_EAX]);
    } else {
      io_wr16(c, port, get_r16(c, CPU386_EAX));
    }
    break;
  }

  // CALL / JMP
  case 0xE8:
    if (op32) {
      int32_t d = (int32_t)fetch32(c);
      push32(c, c->eip);
      c->eip += (uint32_t)d;
    } else {
      int16_t d = (int16_t)fetch16(c);
      push16(c, (uint16_t)c->eip);
      c->eip = (((c->eip + (uint32_t)(int32_t)d) & 0xFFFFu));
    }
    cyc = 7u;
    break;
  case 0xE9:
    if (op32) {
      uint32_t d = fetch32(c);
      c->eip += d;
    } else {
      int16_t d = (int16_t)fetch16(c);
      c->eip = (((c->eip + (uint32_t)(int32_t)d) & 0xFFFFu));
    }
    cyc = 7u;
    break;
  case 0xEA: {
    uint32_t nip = ((op32 ? fetch32(c) : (uint32_t)fetch16(c)));
    uint16_t ncs = fetch16(c);
    if (load_seg(c, CPU386_CS, ncs)) {
      c->eip = nip;
    }
    cyc = 12u;
    break;
  }
  case 0xEB: {
    int8_t d = (int8_t)fetch8(c);
    c->eip = ((op32 ? (c->eip + (uint32_t)(int32_t)d)
                    : ((c->eip + (uint32_t)(int32_t)d) & 0xFFFFu)));
    cyc = 7u;
    break;
  }

  // 制御・フラグ
  case 0xF4:
    if ((is_pm(c) && (c->cpl != 0u))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      c->halted = true;
    }
    break;
  case 0xF5:
    c->eflags ^= CPU386_CF;
    break;
  case 0xF8:
    set_flag(c, CPU386_CF, false);
    break;
  case 0xF9:
    set_flag(c, CPU386_CF, true);
    break;
  case 0xFA: {
    uint8_t iopl = (uint8_t)((c->eflags >> 12) & 3u);
    if ((is_pm(c) && (c->cpl > iopl))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      set_flag(c, CPU386_IF, false);
    }
    break;
  }
  case 0xFB: {
    uint8_t iopl = (uint8_t)((c->eflags >> 12) & 3u);
    if ((is_pm(c) && (c->cpl > iopl))) {
      c->eip = start_eip;
      raise_int_ex(c, 13u, true, 0u);
    } else {
      set_flag(c, CPU386_IF, true);
      c->int_shadow = 1u;
    }
    break;
  }
  case 0xFC:
    set_flag(c, CPU386_DF, false);
    break;
  case 0xFD:
    set_flag(c, CPU386_DF, true);
    break;

  // Group 3 (F6 / F7)
  case 0xF6: {
    uint8_t v;
    decode_modrm(c, seg_ov, ad32, (&m));
    v = read_rm8(c, (&m));
    switch (m.reg) {
    case 0:
    case 1:
      (void)alu8(c, 4u, v, fetch8(c));
      break;
    case 2:
      write_rm8(c, (&m), (uint8_t)(~v));
      break;
    case 3:
      write_rm8(c, (&m), alu8(c, 5u, 0u, v));
      set_flag(c, CPU386_CF, (v != 0u));
      break;
    case 4: {
      uint16_t p = (uint16_t)((uint16_t)get_r8(c, 0u) * (uint16_t)v);
      set_r16(c, CPU386_EAX, p);
      set_flag(c, (CPU386_CF | CPU386_OF), ((p & 0xFF00u) != 0u));
      break;
    }
    case 5: {
      int16_t p =
          (int16_t)((int16_t)(int8_t)get_r8(c, 0u) * (int16_t)(int8_t)v);
      set_r16(c, CPU386_EAX, (uint16_t)p);
      set_flag(c, (CPU386_CF | CPU386_OF), (p != (int16_t)(int8_t)(p & 0xFF)));
      break;
    }
    case 6: {
      uint16_t num = get_r16(c, CPU386_EAX);
      if (((v == 0u) || ((num / v) > 0xFFu))) {
        c->eip = start_eip;
        raise_int(c, 0u);
      } else {
        set_r8(c, 0u, (uint8_t)(num / v));
        set_r8(c, 4u, (uint8_t)(num % v));
      }
      break;
    }
    default: {
      int16_t num = (int16_t)get_r16(c, CPU386_EAX);
      int16_t den = (int16_t)(int8_t)v;
      if ((((den == 0) || ((num / den) > 127)) || ((num / den) < -128))) {
        c->eip = start_eip;
        raise_int(c, 0u);
      } else {
        set_r8(c, 0u, (uint8_t)(int8_t)(num / den));
        set_r8(c, 4u, (uint8_t)(int8_t)(num % den));
      }
      break;
    }
    }
    break;
  }
  case 0xF7:
    decode_modrm(c, seg_ov, ad32, (&m));
    if (op32) {
      uint32_t v = read_rm32(c, (&m));
      switch (m.reg) {
      case 0:
      case 1:
        (void)alu32(c, 4u, v, fetch32(c));
        break;
      case 2:
        write_rm32(c, (&m), (~v));
        break;
      case 3:
        write_rm32(c, (&m), alu32(c, 5u, 0u, v));
        set_flag(c, CPU386_CF, (v != 0u));
        break;
      case 4: {
        uint64_t p = (((uint64_t)c->regs[CPU386_EAX] * (uint64_t)v));
        c->regs[CPU386_EAX] = (uint32_t)p;
        c->regs[CPU386_EDX] = (uint32_t)(p >> 32);
        set_flag(c, (CPU386_CF | CPU386_OF), (c->regs[CPU386_EDX] != 0u));
        break;
      }
      case 5: {
        int64_t p =
            (((int64_t)(int32_t)c->regs[CPU386_EAX] * (int64_t)(int32_t)v));
        c->regs[CPU386_EAX] = (uint32_t)p;
        c->regs[CPU386_EDX] = (uint32_t)((uint64_t)p >> 32);
        set_flag(c, (CPU386_CF | CPU386_OF), (p != (int64_t)(int32_t)p));
        break;
      }
      case 6: {
        uint64_t num = ((((uint64_t)c->regs[CPU386_EDX] << 32) |
                         (uint64_t)c->regs[CPU386_EAX]));
        if (((v == 0u) || ((num / (uint64_t)v) > 0xFFFFFFFFull))) {
          c->eip = start_eip;
          raise_int(c, 0u);
        } else {
          c->regs[CPU386_EAX] = (uint32_t)(num / (uint64_t)v);
          c->regs[CPU386_EDX] = (uint32_t)(num % (uint64_t)v);
        }
        break;
      }
      default: {
        int64_t num = (int64_t)(((uint64_t)c->regs[CPU386_EDX] << 32) |
                                (uint64_t)c->regs[CPU386_EAX]);
        int64_t den = (int64_t)(int32_t)v;
        if (((den == 0) ||
             ((num == (int64_t)0x8000000000000000ull) && (den == -1)))) {
          c->eip = start_eip;
          raise_int(c, 0u);
        } else {
          int64_t q = ((num / den));
          if (((q > 0x7FFFFFFFll) || (q < -0x80000000ll))) {
            c->eip = start_eip;
            raise_int(c, 0u);
          } else {
            c->regs[CPU386_EAX] = (uint32_t)(int32_t)q;
            c->regs[CPU386_EDX] = (uint32_t)(int32_t)(num % den);
          }
        }
        break;
      }
      }
    } else {
      uint16_t v = read_rm16(c, (&m));
      switch (m.reg) {
      case 0:
      case 1:
        (void)alu16(c, 4u, v, fetch16(c));
        break;
      case 2:
        write_rm16(c, (&m), (uint16_t)(~v));
        break;
      case 3:
        write_rm16(c, (&m), alu16(c, 5u, 0u, v));
        set_flag(c, CPU386_CF, (v != 0u));
        break;
      case 4: {
        uint32_t p = (((uint32_t)get_r16(c, CPU386_EAX) * (uint32_t)v));
        set_r16(c, CPU386_EAX, (uint16_t)p);
        set_r16(c, CPU386_EDX, (uint16_t)(p >> 16));
        set_flag(c, (CPU386_CF | CPU386_OF), (get_r16(c, CPU386_EDX) != 0u));
        break;
      }
      case 5: {
        int32_t p =
            (((int32_t)(int16_t)get_r16(c, CPU386_EAX) * (int32_t)(int16_t)v));
        set_r16(c, CPU386_EAX, (uint16_t)p);
        set_r16(c, CPU386_EDX, (uint16_t)((uint32_t)p >> 16));
        set_flag(c, (CPU386_CF | CPU386_OF), (p != (int32_t)(int16_t)p));
        break;
      }
      case 6: {
        uint32_t num = ((((uint32_t)get_r16(c, CPU386_EDX) << 16) |
                         (uint32_t)get_r16(c, CPU386_EAX)));
        if (((v == 0u) || ((num / v) > 0xFFFFu))) {
          c->eip = start_eip;
          raise_int(c, 0u);
        } else {
          set_r16(c, CPU386_EAX, (uint16_t)(num / v));
          set_r16(c, CPU386_EDX, (uint16_t)(num % v));
        }
        break;
      }
      default: {
        int32_t num = (int32_t)(((uint32_t)get_r16(c, CPU386_EDX) << 16) |
                                (uint32_t)get_r16(c, CPU386_EAX));
        int32_t den = (int32_t)(int16_t)v;
        if ((((den == 0) || ((num / den) > 32767)) || ((num / den) < -32768))) {
          c->eip = start_eip;
          raise_int(c, 0u);
        } else {
          set_r16(c, CPU386_EAX, (uint16_t)(int16_t)(num / den));
          set_r16(c, CPU386_EDX, (uint16_t)(int16_t)(num % den));
        }
        break;
      }
      }
    }
    break;

  // Group 4 (FE)
  case 0xFE: {
    uint8_t a;
    uint8_t res;
    decode_modrm(c, seg_ov, ad32, (&m));
    if ((m.reg == 0u)) {
      a = read_rm8(c, (&m));
      res = (uint8_t)(a + 1u);
      write_rm8(c, (&m), res);
      set_flag(c, CPU386_OF, (a == 0x7Fu));
      set_flag(c, CPU386_AF, ((res & 0x0Fu) == 0u));
      set_szp8(c, res);
    } else if ((m.reg == 1u)) {
      a = read_rm8(c, (&m));
      res = (uint8_t)(a - 1u);
      write_rm8(c, (&m), res);
      set_flag(c, CPU386_OF, (a == 0x80u));
      set_flag(c, CPU386_AF, ((a & 0x0Fu) == 0u));
      set_szp8(c, res);
    } else {
      c->eip = start_eip;
      raise_int(c, 6u);
    }
    break;
  }

  // Group 5 (FF)
  case 0xFF:
    decode_modrm(c, seg_ov, ad32, (&m));
    switch (m.reg) {
    case 0:
      if (op32) {
        uint32_t a = read_rm32(c, (&m));
        uint32_t res = ((a + 1u));
        write_rm32(c, (&m), res);
        set_flag(c, CPU386_OF, (a == 0x7FFFFFFFu));
        set_flag(c, CPU386_AF, ((res & 0x0Fu) == 0u));
        set_szp32(c, res);
      } else {
        uint16_t a = read_rm16(c, (&m));
        uint16_t res = (uint16_t)(a + 1u);
        write_rm16(c, (&m), res);
        set_flag(c, CPU386_OF, (a == 0x7FFFu));
        set_flag(c, CPU386_AF, ((res & 0x0Fu) == 0u));
        set_szp16(c, res);
      }
      break;
    case 1:
      if (op32) {
        uint32_t a = read_rm32(c, (&m));
        uint32_t res = ((a - 1u));
        write_rm32(c, (&m), res);
        set_flag(c, CPU386_OF, (a == 0x80000000u));
        set_flag(c, CPU386_AF, ((a & 0x0Fu) == 0u));
        set_szp32(c, res);
      } else {
        uint16_t a = read_rm16(c, (&m));
        uint16_t res = (uint16_t)(a - 1u);
        write_rm16(c, (&m), res);
        set_flag(c, CPU386_OF, (a == 0x8000u));
        set_flag(c, CPU386_AF, ((a & 0x0Fu) == 0u));
        set_szp16(c, res);
      }
      break;
    case 2:
      if (op32) {
        uint32_t dst = read_rm32(c, (&m));
        push32(c, c->eip);
        c->eip = dst;
      } else {
        uint16_t dst = read_rm16(c, (&m));
        push16(c, (uint16_t)c->eip);
        c->eip = (uint32_t)dst;
      }
      break;
    case 3: {
      uint32_t nip = ((op32 ? rd32_sreg(c, m.sreg, m.off)
                            : (uint32_t)rd16_sreg(c, m.sreg, m.off)));
      uint16_t ncs = rd16_sreg(c, m.sreg, (m.off + (op32 ? 4u : 2u)));
      uint16_t old_cs = c->sregs[CPU386_CS];
      uint32_t ret_eip = c->eip;
      if (c->faulted) {
        break;
      }
      if (load_seg(c, CPU386_CS, ncs)) {
        if (op32) {
          push32(c, (uint32_t)old_cs);
          push32(c, ret_eip);
        } else {
          push16(c, old_cs);
          push16(c, (uint16_t)ret_eip);
        }
        c->eip = nip;
      }
      break;
    }
    case 4:
      c->eip = ((op32 ? read_rm32(c, (&m)) : (uint32_t)read_rm16(c, (&m))));
      break;
    case 5: {
      uint32_t nip = ((op32 ? rd32_sreg(c, m.sreg, m.off)
                            : (uint32_t)rd16_sreg(c, m.sreg, m.off)));
      uint16_t ncs = rd16_sreg(c, m.sreg, (m.off + (op32 ? 4u : 2u)));
      if (load_seg(c, CPU386_CS, ncs)) {
        c->eip = nip;
      }
      break;
    }
    case 6:
      if (op32) {
        push32(c, read_rm32(c, (&m)));
      } else {
        push16(c, read_rm16(c, (&m)));
      }
      break;
    default:
      c->eip = start_eip;
      raise_int(c, 6u);
      break;
    }
    break;

  default:
    c->eip = start_eip;
    raise_int(c, 6u);
    cyc = 30u;
    break;
  }
  return cyc;
}

// ============================================================================
// 公開 API
// ============================================================================

void cpu386_init(cpu386_t *c, uint8_t (*rd)(void *, uint32_t),
                 void (*wr)(void *, uint32_t, uint8_t), void *ctx) {
  uint32_t i;
  cpu386_tlb_flush(c);
  memset(c->pt_map, 0, sizeof(c->pt_map));
  c->in_pt_walk = false;
  for ((i = 0u); (i < 8u); (i++)) {
    c->regs[i] = 0u;
    c->dr[i] = 0u;
  }
  for ((i = 0u); (i < 6u); (i++)) {
    c->sregs[i] = 0u;
    c->seg_base[i] = 0u;
    c->seg_limit[i] = 0xFFFFu;
    c->seg_access[i] = (((i == CPU386_CS) ? 0x9Bu : 0x93u));
    c->seg_flags[i] = 0u;
  }
  for ((i = 0u); (i < 8u); (i++)) {
    c->cr[i] = 0u;
  }
  c->model = CPU386_MODEL_386SX;
  c->cpu_id = 0x00000308u;
  c->features = 0u;
  c->tsc = 0u;
  c->sysenter_cs = 0u;
  c->sysenter_esp = 0u;
  c->sysenter_eip = 0u;
  c->cr[0] = CPU386_CR0_EM;
  c->eip = 0u;
  c->eflags = eflags_mask(0u);
  c->cycles = 0u;
  x87_init(c);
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
  c->addr_mask = 0xFFFFFFFFu;
  c->halted = false;
  c->jam = false;
  c->stop_pc_en = false;
  c->stop_pc = 0u;
  c->irq_level = false;
  c->nmi_pending = false;
  c->irq_vector = 0x08u;
  c->int_shadow = 0u;
  c->faulted = false;
  c->insn_eip = 0u;
  c->ctx = ctx;
  c->read = rd;
  c->write = wr;
  c->write16 = NULL;
  c->read16 = NULL;
  c->io_read = default_io_read;
  c->io_write = default_io_write;
  c->int_ack = 0;
  for ((i = 0u); (i < 256u); (i++)) {
    c->rd_page[i] = 0;
    c->wr_page[i] = 0;
  }
}

void cpu386_set_write16(cpu386_t *c,
                        bool (*wr16)(void *, uint32_t, uint16_t)) {
  c->write16 = wr16;
}

void cpu386_set_read16(cpu386_t *c,
                       bool (*rd16)(void *, uint32_t, uint16_t *)) {
  c->read16 = rd16;
}

void cpu386_set_io(cpu386_t *c, uint8_t (*io_rd)(void *, uint16_t),
                   void (*io_wr)(void *, uint16_t, uint8_t)) {
  c->io_read = ((io_rd ? io_rd : default_io_read));
  c->io_write = ((io_wr ? io_wr : default_io_write));
}

void cpu386_set_int_ack(cpu386_t *c, uint8_t (*ack)(void *)) {
  c->int_ack = ack;
}

void cpu386_set_a20(cpu386_t *c, bool enable) {
  uint32_t on_mask = (((c->model == CPU386_MODEL_386SX) ? 0x00FFFFFFu
                                                        : 0xFFFFFFFFu));
  c->addr_mask = ((enable ? on_mask : 0xFFFFFu));
}

// モデルごとの型番・機能・CR0 を反映する（EDX は触らない）。
static void cpu386_model_state(cpu386_t *c) {
  switch (c->model) {
  case CPU386_MODEL_486SX:
    c->cpu_id = 0x00000404u;
    c->features = 0u;
    c->cr[0] = (((c->cr[0] & (~(CPU386_CR0_EM | CPU386_CR0_ET))) |
                 (CPU386_CR0_EM | CPU386_CR0_ET)));
    break;
  case CPU386_MODEL_486DX:
    c->cpu_id = 0x00000404u;
    c->features = X86_FEAT_486DX;
    c->cr[0] = (((c->cr[0] & (~(CPU386_CR0_EM | CPU386_CR0_ET))) |
                 CPU386_CR0_ET));
    break;
  case CPU386_MODEL_PENTIUM:
    c->cpu_id = 0x00000524u;
    c->features = X86_FEAT_PENTIUM;
    c->cr[0] = (((c->cr[0] & (~(CPU386_CR0_EM | CPU386_CR0_ET))) |
                 CPU386_CR0_ET));
    break;
  case CPU386_MODEL_PENTIUM_MMX:
    c->cpu_id = 0x00000544u;
    c->features = X86_FEAT_PENTIUM_MMX;
    c->cr[0] = (((c->cr[0] & (~(CPU386_CR0_EM | CPU386_CR0_ET))) |
                 CPU386_CR0_ET));
    break;
  case CPU386_MODEL_P6:
    c->cpu_id = 0x00000619u;
    c->features = X86_FEAT_P6;
    c->cr[0] = (((c->cr[0] & (~(CPU386_CR0_EM | CPU386_CR0_ET))) |
                 CPU386_CR0_ET));
    break;
  default:
    c->model = CPU386_MODEL_386SX;
    c->cpu_id = 0x00000308u;
    c->features = 0u;
    c->cr[0] = (((c->cr[0] & (~(CPU386_CR0_EM | CPU386_CR0_ET))) |
                 CPU386_CR0_EM));
    c->cr[4] = 0u;
    break;
  }
}

void cpu386_set_model(cpu386_t *c, uint32_t model) {
  c->model = model;
  cpu386_model_state(c);
}

static void cpu386_apply_model(cpu386_t *c) {
  cpu386_model_state(c);
  c->regs[CPU386_EDX] = c->cpu_id;
}

void cpu386_reset(cpu386_t *c) {
  uint32_t i;
  cpu386_tlb_flush(c);
  memset(c->pt_map, 0, sizeof(c->pt_map));
  c->in_pt_walk = false;
  for ((i = 0u); (i < 8u); (i++)) {
    c->regs[i] = 0u;
    c->dr[i] = 0u;
  }
  for ((i = 0u); (i < 6u); (i++)) {
    c->sregs[i] = 0u;
    c->seg_base[i] = 0u;
    c->seg_limit[i] = 0xFFFFu;
    c->seg_access[i] = (((i == CPU386_CS) ? 0x9Bu : 0x93u));
    c->seg_flags[i] = 0u;
  }
  c->sregs[CPU386_CS] = 0xF000u;
  c->seg_base[CPU386_CS] = 0xFFFF0000u;
  c->eip = 0x0000FFF0u;
  c->eflags = eflags_mask(0u);
  for ((i = 0u); (i < 8u); (i++)) {
    c->cr[i] = 0u;
  }
  cpu386_apply_model(c);
  c->tsc = 0u;
  c->sysenter_cs = 0u;
  c->sysenter_esp = 0u;
  c->sysenter_eip = 0u;
  x87_init(c);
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
  c->halted = false;
  c->jam = false;
  c->nmi_pending = false;
  c->int_shadow = 0u;
  c->faulted = false;
  c->insn_eip = 0u;
}

void cpu386_set_irq(cpu386_t *c, bool level) { c->irq_level = level; }

void cpu386_irq(cpu386_t *c, uint8_t vector) {
  c->irq_vector = vector;
  c->irq_level = true;
}

void cpu386_nmi(cpu386_t *c) { c->nmi_pending = true; }

uint32_t cpu386_step(cpu386_t *c) {
  uint32_t cyc;
  bool tf_before;
  uint8_t shadow_before;
  if (c->jam) {
    return 0u;
  }
  if ((c->int_shadow == 0u)) {
    if (c->nmi_pending) {
      c->nmi_pending = false;
      raise_int(c, 2u);
      c->cycles += 50u;
      c->tsc += 50u;
      return 50u;
    }
    if (((c->irq_level) && ((c->eflags & CPU386_IF) != 0u))) {
      c->irq_level = false;
      uint8_t vec = ((c->int_ack ? c->int_ack(c->ctx) : c->irq_vector));
      raise_int(c, vec);
      c->cycles += 59u;
      c->tsc += 59u;
      return 59u;
    }
  }
  if (c->halted) {
    c->cycles += 4u;
    c->tsc += 4u;
    return 4u;
  }
  tf_before = (((c->eflags & CPU386_TF) != 0u));
  shadow_before = c->int_shadow;
  c->int_shadow = 0u;

  cyc = step_main(c);
  c->cycles += cyc;
  c->tsc += cyc;

  if (((((tf_before) && (shadow_before == 0u)) && (c->int_shadow == 0u)) &&
       (!c->faulted))) {
    raise_int(c, 1u);
    c->cycles += 50u;
    c->tsc += 50u;
    cyc += 50u;
  }
  return cyc;
}

bool cpu386_inject_far_call(cpu386_t *c, uint16_t cs, uint32_t ip,
                            uint16_t ret_cs, uint32_t ret_ip) {
  bool ss32 = (((c->seg_flags[CPU386_SS] & 0x40u) != 0u));
  if (ss32) {
    push32(c, ret_ip);
    push32(c, (uint32_t)ret_cs);
  } else {
    push16(c, (uint16_t)ret_ip);
    push16(c, ret_cs);
  }
  if ((!load_seg(c, CPU386_CS, cs))) {
    return false;
  }
  c->eip = ip;
  return true;
}

uint32_t cpu386_run(cpu386_t *c, uint32_t max_cycles) {
  uint32_t done = 0u;
  while ((done < max_cycles)) {
    if (c->jam) {
      break;
    }
    if (((c->stop_pc_en) &&
         ((c->seg_base[CPU386_CS] + c->eip) == c->stop_pc))) {
      break;
    }
    done += cpu386_step(c);
  }
  return done;
}
