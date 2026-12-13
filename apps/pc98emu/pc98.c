// NEC PC-9801SX 互換マシンコア（386SX / EGC / YM2608B、2026-12-06）
#include "pc98.h"
#include <stdio.h>
#include <string.h>

// ---- PEGC（PC-9821 の 256色パックトピクセル、2026-12-08）----
// リニア FB は 0xF00000..0xF7FFFF の 512KB。
// 1画面（640x480）のとき、ゲストの VRAM は **1 行 1024 バイト**で並ぶ
// （640 画素 + 右 384 バイトの余白）。sgnano のモード 3 FB は
// 640 バイト/行なので、見える 640 画素だけを詰めて持つ。
// 2画面（640x400）は 1 ページ 256KB、640 バイト/行のまま。
static uint32_t pegc_compact_off(const pc98_video_t *v, uint32_t lin) {
  if ((!v->pegc_single))
    return lin;
  {
    const uint32_t y = ((lin >> 10)); // 1024 バイト/行
    const uint32_t x = ((lin & 0x3FFu));
    if (((x >= 640u) || (y >= 480u)))
      return 0xFFFFFFFFu;
    return (((y * 640u) + x));
  }
}

static uint8_t *pegc_fb_at(pc98_machine_t *pc, uint32_t lin,
                           uint32_t *off_out) {
  if (pc->vid.pegc_single) {
    const uint32_t off = (pegc_compact_off((&pc->vid), lin));
    *off_out = off;
    if ((off == 0xFFFFFFFFu))
      return NULL;
    return (pc->pegc_fb[0]);
  }
  {
    const uint32_t page = ((lin >> 18));
    if ((page > 1u)) {
      *off_out = 0xFFFFFFFFu;
      return NULL;
    }
    *off_out = ((lin & 0x3FFFFu));
    return (pc->pegc_fb[page]);
  }
}

static uint8_t pegc_vram_rd(const pc98_machine_t *pc, uint32_t off) {
  uint32_t off2;
  uint32_t page;
  if ((off >= 0x80000u))
    return 0xFFu;
  if (pc->vid.pegc_single) {
    off2 = pegc_compact_off((&pc->vid), off);
    if ((off2 == 0xFFFFFFFFu))
      return 0x00u;
    page = 0u;
  } else {
    page = ((off >> 18));
    off2 = ((off & 0x3FFFFu));
  }
  if ((pc->pegc_fb[page]))
    return pc->pegc_fb[page][off2];
  return 0xFFu;
}

static void pegc_vram_wr(pc98_machine_t *pc, uint32_t off, uint8_t v) {
  uint32_t off2;
  uint32_t page;
  if ((off >= 0x80000u))
    return;
  if (pc->vid.pegc_single) {
    off2 = pegc_compact_off((&pc->vid), off);
    if ((off2 == 0xFFFFFFFFu))
      return;
    page = 0u;
  } else {
    page = ((off >> 18));
    off2 = ((off & 0x3FFFFu));
  }
  if ((pc->pegc_fb[page]))
    pc->pegc_fb[page][off2] = v;
}

// メモリマップト I/O（0xE0000..0xE7FFF）のレジスタ。
// E0004/E0006 はバンク、E0100..E013F はバイト単位のレジスタ。
static uint8_t pegc_reg_rd(const pc98_video_t *v, uint32_t off) {
  if ((off == 0x004u))
    return v->pegc_bank_a;
  if ((off == 0x006u))
    return v->pegc_bank_b;
  if ((off == 0x100u))
    return ((v->pegc_packed ? 0u : 1u)); // bit0=0: パックト、1: プレーン
  if ((off == 0x102u))
    return ((v->pegc_linear ? 1u : 0u));
  if (((off >= 0x100u) && (off < 0x180u)))
    return v->pegc_regs[(off - 0x100u)];
  return 0u;
}

static void pegc_reg_wr(pc98_video_t *v, uint32_t off, uint8_t val) {
#ifdef PC98_PEGC_TRACE
  if (((off >= 0x100u) && (off <= 0x11Fu))) {
    printf("pegc wr %03X=%02X\n", (unsigned)off, (unsigned)val);
  } else if (((off == 0x004u) || (off == 0x006u))) {
    printf("pegc wr %03X=%02X\n", (unsigned)off, (unsigned)val);
  }
#endif
  if ((off == 0x004u)) {
    v->pegc_bank_a = (uint8_t)(val & 0x0Fu);
    return;
  }
  if ((off == 0x006u)) {
    v->pegc_bank_b = (uint8_t)(val & 0x0Fu);
    return;
  }
  if ((off == 0x100u)) {
    v->pegc_packed = (((val & 1u) == 0u)); // bit0=0: パックト、1: プレーン
    v->pegc_regs[0x00u] = val;
    return;
  }
  if ((off == 0x102u)) {
    v->pegc_linear = (((val & 1u) != 0u));
    v->pegc_regs[0x02u] = val;
    return;
  }
  if (((off >= 0x100u) && (off < 0x180u))) {
    v->pegc_regs[(off - 0x100u)] = val;
  }
}

static uint8_t pegc_io_rd(pc98_machine_t *pc, uint32_t a) {
  return pegc_reg_rd((&pc->vid), (a - 0xE0000u));
}

static void pegc_io_wr(pc98_machine_t *pc, uint32_t a, uint8_t v) {
  pegc_reg_wr((&pc->vid), (a - 0xE0000u), v);
}

// ---- PEGC プレーンモード（256色、8 ビット/ピクセルの ROP アクセス）----
// パックトピクセルの VRAM（1 バイト/ピクセル）を、16 ビットワード = 16 ピクセル
// として読み書きする。E0104 のプレーンマスク、E0108 の ROP、E010C のピクセル
// マスク、E0114/E0118 の色、E0120.. のパターンを使う。
static uint16_t pegc_planar_rop(const pc98_video_t *v);

static uint8_t pegc_planar_pattern(const pc98_video_t *v, uint32_t off) {
  uint16_t rop = pegc_planar_rop(v);
  uint32_t idx = ((off & v->pegc_pat_mask));
  uint8_t p = 0u;
  if (((rop & 0x8000u) != 0u))
    return (v->pegc_regs[(0x20u + (idx * 4u))]); // 1 パレット x 32 ピクセル
  for (uint32_t plane = 0u; (plane < 8u); (plane++)) {
    uint8_t b = v->pegc_regs[((0x20u + (plane * 4u)) + (idx / 8u))];
    if ((((b >> (idx % 8u)) & 1u) != 0u))
      p |= (uint8_t)(1u << plane);
  }
  return p;
}

static void pegc_planar_pat_update(pc98_video_t *v, uint32_t off,
                                   uint8_t pixel) {
  uint16_t rop = pegc_planar_rop(v);
  uint32_t idx = ((off & v->pegc_pat_mask));
  if (((rop & 0x8000u) != 0u)) {
    v->pegc_regs[(0x20u + (idx * 4u))] = pixel;
    return;
  }
  for (uint32_t plane = 0u; (plane < 8u); (plane++)) {
    uint32_t byte_off = (((0x20u + (plane * 4u)) + (idx / 8u)));
    uint8_t mask = (uint8_t)(1u << (idx % 8u));
    if (((pixel & (uint8_t)(1u << plane)) != 0u))
      v->pegc_regs[byte_off] |= mask;
    else
      v->pegc_regs[byte_off] &= (uint8_t)(~mask);
  }
}

static uint32_t pegc_planar_mask(const pc98_video_t *v) {
  return ((((uint32_t)v->pegc_regs[0x0Cu] |
            ((uint32_t)v->pegc_regs[0x0Du] << 8)) |
           (((uint32_t)v->pegc_regs[0x0Eu] << 16) |
            ((uint32_t)v->pegc_regs[0x0Fu] << 24))));
}

static uint16_t pegc_planar_rop(const pc98_video_t *v) {
  return (uint16_t)((uint16_t)v->pegc_regs[0x08u] |
                    ((uint16_t)v->pegc_regs[0x09u] << 8));
}

static void pegc_planar_word_wr(pc98_machine_t *pc, uint32_t lin,
                                uint16_t word) {
  pc98_video_t *v = (&pc->vid);
  uint32_t addr = lin;
  uint8_t plane_mask = v->pegc_regs[0x04u];
  uint16_t rop = pegc_planar_rop(v);
  uint32_t pixel_mask = pegc_planar_mask(v);
  uint8_t pal1 = v->pegc_regs[0x14u];
  uint8_t pal2 = v->pegc_regs[0x18u];
  bool cpu_data = (((rop & 0x0100u) != 0u));
  bool shift_dir = (((rop & 0x0200u) != 0u));
  uint8_t ropmethod = (uint8_t)((rop >> 10) & 3u);
  bool ropupdmode = (((rop & 0x1000u) != 0u));
  bool pat_update = (((rop & 0x2000u) != 0u));
  uint32_t dst_shift;
  uint32_t process_count;
  if ((v->pegc_planar_remain == 0u)) {
    v->pegc_planar_remain = (uint16_t)((((uint16_t)v->pegc_regs[0x10u] |
        ((uint16_t)v->pegc_regs[0x11u] << 8)) & 0x0FFFu) + 1u);
    v->pegc_planar_first_w = true;
    v->pegc_planar_first_r = true;
    v->pegc_planar_shift_cnt = 0u;
  }
  dst_shift = (((v->pegc_planar_first_w)
                    ? (uint32_t)(v->pegc_regs[0x13u] & 0x1Fu)
                    : 0u));
  if (cpu_data) {
    uint32_t src_shift = (((v->pegc_planar_first_w)
                               ? (uint32_t)(v->pegc_regs[0x12u] & 0x1Fu)
                               : 0u));
    uint32_t push_count =
        (((v->pegc_planar_first_w) ? (16u - src_shift) : 16u));
    for (uint32_t i = 0u; (i < push_count); (i++)) {
      if ((v->pegc_planar_shift_cnt < 64u)) {
        uint32_t orig_i = ((i + src_shift));
        uint32_t bit_idx = ((((orig_i / 8u) * 8u) + (7u - (orig_i % 8u))));
        v->pegc_planar_shift[v->pegc_planar_shift_cnt] =
            ((((word & (1u << bit_idx)) != 0u) ? 0xFFu : 0x00u));
        v->pegc_planar_shift_cnt++;
      }
    }
  }
  process_count = (((v->pegc_planar_first_w) ? (16u - dst_shift) : 16u));
  if ((process_count > (uint32_t)v->pegc_planar_remain))
    process_count = (uint32_t)v->pegc_planar_remain;
  if ((process_count > (uint32_t)v->pegc_planar_shift_cnt))
    process_count = (uint32_t)v->pegc_planar_shift_cnt;
  for (uint32_t i = 0u; (i < process_count); (i++)) {
    uint32_t tmp = (((shift_dir)
                         ? (((addr + 15u) - dst_shift) - i)
                         : ((addr + dst_shift) + i)));
    uint32_t p_idx = ((i + dst_shift));
    uint32_t mask_pos = (((1u << (((p_idx / 8u) * 8u) + (7u - (p_idx % 8u))))));
    uint32_t fb_off = 0u;
    uint8_t *fb = pegc_fb_at(pc, tmp, (&fb_off));
    if ((((pixel_mask & mask_pos) != 0u) && (fb != NULL))) {
      uint8_t src = v->pegc_planar_shift[i];
      uint8_t dst = fb[fb_off];
      if (ropupdmode) {
        uint8_t c4;
        uint8_t c8;
        uint8_t res = 0u;
        fb[fb_off] = (uint8_t)(fb[fb_off] & plane_mask);
        if ((ropmethod == 0u)) {
          c4 = pegc_planar_pattern(v, tmp);
          c8 = c4;
        } else if ((ropmethod == 1u)) {
          c4 = pal2;
          c8 = pal2;
        } else if ((ropmethod == 2u)) {
          c4 = pal1;
          c8 = pal1;
        } else {
          c4 = pal1;
          c8 = pal2;
        }
        if (((rop & 0x80u) != 0u))
          res |= (uint8_t)((src & dst) & c4);
        if (((rop & 0x40u) != 0u))
          res |= (uint8_t)((src & dst) & (uint8_t)(~c4));
        if (((rop & 0x20u) != 0u))
          res |= (uint8_t)((src & (uint8_t)(~dst)) & c4);
        if (((rop & 0x10u) != 0u))
          res |= (uint8_t)((src & (uint8_t)(~dst)) & (uint8_t)(~c4));
        if (((rop & 0x08u) != 0u))
          res |= (uint8_t)(((uint8_t)(~src) & dst) & c8);
        if (((rop & 0x04u) != 0u))
          res |= (uint8_t)(((uint8_t)(~src) & dst) & (uint8_t)(~c8));
        if (((rop & 0x02u) != 0u))
          res |= (uint8_t)(((uint8_t)(~src) & (uint8_t)(~dst)) & c8);
        if (((rop & 0x01u) != 0u))
          res |= (uint8_t)(((uint8_t)(~src) & (uint8_t)(~dst)) &
                           (uint8_t)(~c8));
        fb[fb_off] = (uint8_t)(fb[fb_off] |
                               (uint8_t)(res & (uint8_t)(~plane_mask)));
      } else {
        uint8_t res = 0u;
        for (uint32_t j = 0u; (j < 8u); (j++)) {
          uint8_t bit = (uint8_t)(1u << j);
          if (((src & bit) != 0u))
            res |= (uint8_t)(((uint8_t)(~plane_mask) | dst) & bit);
          else
            res |= (uint8_t)((plane_mask & dst) & bit);
        }
        fb[fb_off] = res;
      }
      if (pat_update)
        pegc_planar_pat_update(v, tmp, dst);
    }
    if ((v->pegc_planar_remain != 0u))
      v->pegc_planar_remain--;
  }
  if ((v->pegc_planar_remain == 0u)) {
    v->pegc_planar_first_w = true;
    v->pegc_planar_first_r = true;
    v->pegc_planar_shift_cnt = 0u;
  } else {
    uint32_t remaining =
        ((((uint32_t)v->pegc_planar_shift_cnt - process_count)));
    v->pegc_planar_first_w = false;
    for (uint32_t i = 0u; (i < remaining); (i++))
      v->pegc_planar_shift[i] = v->pegc_planar_shift[(i + process_count)];
    v->pegc_planar_shift_cnt = (uint8_t)remaining;
  }
}

static uint16_t pegc_planar_word_rd(pc98_machine_t *pc, uint32_t lin) {
  pc98_video_t *v = (&pc->vid);
  uint32_t addr = lin;
  uint8_t plane_mask = v->pegc_regs[0x04u];
  uint16_t rop = pegc_planar_rop(v);
  uint8_t pal1 = v->pegc_regs[0x14u];
  bool cpu_data = (((rop & 0x0100u) != 0u));
  bool shift_dir = (((rop & 0x0200u) != 0u));
  bool pat_update = (((rop & 0x2000u) != 0u));
  uint16_t ret = 0u;
  for (uint32_t i = 0u; (i < 16u); (i++)) {
    uint32_t tmp = (((shift_dir) ? ((addr + 15u) - i) : (addr + i)));
    uint32_t fb_off = 0u;
    uint8_t *fb = pegc_fb_at(pc, tmp, (&fb_off));
    uint8_t pixel = (((fb != NULL) ? fb[fb_off] : 0u));
    if ((((pixel ^ pal1) & (uint8_t)(~plane_mask)) == 0u))
      ret |= (uint16_t)(1u << i);
    if ((pat_update && (fb != NULL)))
      pegc_planar_pat_update(v, tmp, pixel);
  }
  if ((!cpu_data)) {
    if ((v->pegc_planar_remain == 0u)) {
      v->pegc_planar_remain = (uint16_t)((((uint16_t)v->pegc_regs[0x10u] |
          ((uint16_t)v->pegc_regs[0x11u] << 8)) & 0x0FFFu) + 1u);
      v->pegc_planar_first_w = true;
      v->pegc_planar_first_r = true;
      v->pegc_planar_shift_cnt = 0u;
    }
    {
      uint32_t src_shift = (((v->pegc_planar_first_r)
                                 ? (uint32_t)(v->pegc_regs[0x12u] & 0x1Fu)
                                 : 0u));
      uint32_t read_count =
          (((v->pegc_planar_first_r) ? (16u - src_shift) : 16u));
      for (uint32_t i = 0u; (i < read_count); (i++)) {
        uint32_t tmp = (((shift_dir)
                             ? (((addr + 15u) - src_shift) - i)
                             : ((addr + src_shift) + i)));
        uint32_t fb_off = 0u;
        uint8_t *fb = pegc_fb_at(pc, tmp, (&fb_off));
        if ((v->pegc_planar_shift_cnt < 64u)) {
          v->pegc_planar_shift[v->pegc_planar_shift_cnt] =
              (((fb != NULL) ? fb[fb_off] : 0u));
          v->pegc_planar_shift_cnt++;
        }
      }
      v->pegc_planar_first_r = false;
    }
  }
  return ret;
}

static uint8_t pegc_planar_rd(pc98_machine_t *pc, uint32_t a) {
  uint8_t win = (((a < 0xB0000u) ? 0u : 1u));
  uint16_t word_off = (uint16_t)(((a & 0x7FFFu) >> 1));
  uint32_t lin = ((((win != 0u) ? 0x40000u : 0u) +
                   ((uint32_t)word_off * 16u)));
  if (((a & 1u) == 0u)) {
    uint16_t w = pegc_planar_word_rd(pc, lin);
    pc->vid.pegc_planar_rd[win] = w;
    pc->vid.pegc_planar_rd_off[win] = word_off;
    pc->vid.pegc_planar_rd_valid[win] = true;
    return (uint8_t)(w & 0xFFu);
  }
  if ((pc->vid.pegc_planar_rd_valid[win] &&
       (pc->vid.pegc_planar_rd_off[win] == word_off))) {
    return (uint8_t)(pc->vid.pegc_planar_rd[win] >> 8);
  }
  {
    uint16_t w = pegc_planar_word_rd(pc, lin);
    pc->vid.pegc_planar_rd[win] = w;
    pc->vid.pegc_planar_rd_off[win] = word_off;
    pc->vid.pegc_planar_rd_valid[win] = true;
    return (uint8_t)(w >> 8);
  }
}

static void pegc_planar_wr(pc98_machine_t *pc, uint32_t a, uint8_t v) {
  uint8_t win = (((a < 0xB0000u) ? 0u : 1u));
  uint16_t word_off = (uint16_t)(((a & 0x7FFFu) >> 1));
  uint32_t lin = ((((win != 0u) ? 0x40000u : 0u) +
                   ((uint32_t)word_off * 16u)));
  if (((a & 1u) == 0u)) {
    pc->vid.pegc_planar_lo[win] = v;
    pc->vid.pegc_planar_off[win] = word_off;
    pc->vid.pegc_planar_valid[win] = true;
    return;
  }
  {
    uint16_t lo = 0u;
    if ((pc->vid.pegc_planar_valid[win] &&
         (pc->vid.pegc_planar_off[win] == word_off))) {
      lo = pc->vid.pegc_planar_lo[win];
    }
    pegc_planar_word_wr(pc, lin, (uint16_t)(lo | ((uint16_t)v << 8)));
    pc->vid.pegc_planar_valid[win] = false;
  }
}

static uint8_t pc98_mem_rd(void *ctx, uint32_t addr) {
  pc98_machine_t *pc = (pc98_machine_t *)ctx;
  uint32_t a = ((addr & (pc->a20_enabled ? 0x00FFFFFFu : 0x000FFFFFu)));
  // PEGC: リニア FB（0xF00000..0xF7FFFF）と 256色モードの窓（2026-12-08）
  if ((((pc->vid.pegc_256) && (pc->vid.pegc_linear)) &&
       ((a >= 0xF00000u) && (a < 0xF80000u)))) {
    return pegc_vram_rd(pc, (a - 0xF00000u));
  }
  // sgnano ネイティブ 256色の窓（0xC00000..0xC4AFFF、描画ページ）
  if (((pc->vid.native_256) &&
       ((a >= 0xC00000u) && (a < 0xC4B000u)))) {
    const uint8_t *fb = pc->pegc_fb[(pc->vid.draw_bank & 1u)];
    const uint32_t off = ((a - 0xC00000u));
    if (fb)
      return fb[off];
    return 0xFFu;
  }
  if ((pc->vid.pegc_256)) {
    if (((a >= 0xE0000u) && (a < 0xE8000u)))
      return pegc_io_rd(pc, a);
    if (((!pc->vid.pegc_packed) &&
         (((a >= 0xA8000u) && (a < 0xB0000u)) ||
          ((a >= 0xB0000u) && (a < 0xB8000u))))) {
      return pegc_planar_rd(pc, a);
    }
    if (((pc->vid.pegc_packed) &&
         (((a >= 0xA8000u) && (a < 0xB0000u)) ||
          ((a >= 0xB0000u) && (a < 0xB8000u))))) {
      const uint32_t base = (((a < 0xB0000u) ? 0xA8000u : 0xB0000u));
      const uint8_t bank =
          (((a < 0xB0000u) ? pc->vid.pegc_bank_a : pc->vid.pegc_bank_b));
      return pegc_vram_rd(pc, (((uint32_t)bank * 0x8000u) + (a - base)));
    }
  }
  if ((a < 0xA0000u)) {
    return pc->ram[a];
  }
  if (((a < 0xC0000u) || ((a >= 0xE0000u) && (a < 0xE8000u)))) {
    return pc98_vid_mem_rd((&pc->vid), a);
  }
  if (((a >= 0xE8000u) && (a < 0x100000u))) {
    return pc->rom[(a - 0xE8000u)];
  }
  if (((a >= 0xFE8000u) && (a <= 0xFFFFFFu))) {
    // 386SX リセット時の最上位 96KB エイリアス
    return pc->rom[(a - 0xFE8000u)];
  }
  if (((a >= 0x100000u) && (a < pc->ram_size))) {
    if ((pc->ram2 && (a >= pc->ram_split))) {
      return pc->ram2[(a - pc->ram_split)];
    }
    return pc->ram[a];
  }
  return 0xFFu;
}

static void pc98_mem_wr(void *ctx, uint32_t addr, uint8_t v) {
  pc98_machine_t *pc = (pc98_machine_t *)ctx;
  uint32_t a = ((addr & (pc->a20_enabled ? 0x00FFFFFFu : 0x000FFFFFu)));
  // PEGC: リニア FB と 256色モードの窓（2026-12-08）
  if ((((pc->vid.pegc_256) && (pc->vid.pegc_linear)) &&
       ((a >= 0xF00000u) && (a < 0xF80000u)))) {
    pegc_vram_wr(pc, (a - 0xF00000u), v);
    return;
  }
  // sgnano ネイティブ 256色の窓（0xC00000..0xC4AFFF、描画ページ）
  if (((pc->vid.native_256) &&
       ((a >= 0xC00000u) && (a < 0xC4B000u)))) {
    uint8_t *fb = pc->pegc_fb[(pc->vid.draw_bank & 1u)];
    const uint32_t off = ((a - 0xC00000u));
    if (fb)
      fb[off] = v;
    return;
  }
  if ((pc->vid.pegc_256)) {
    if (((a >= 0xE0000u) && (a < 0xE8000u))) {
      pegc_io_wr(pc, a, v);
      return;
    }
    if (((!pc->vid.pegc_packed) &&
         (((a >= 0xA8000u) && (a < 0xB0000u)) ||
          ((a >= 0xB0000u) && (a < 0xB8000u))))) {
      pegc_planar_wr(pc, a, v);
      return;
    }
    if (((pc->vid.pegc_packed) &&
         (((a >= 0xA8000u) && (a < 0xB0000u)) ||
          ((a >= 0xB0000u) && (a < 0xB8000u))))) {
      const uint32_t base = (((a < 0xB0000u) ? 0xA8000u : 0xB0000u));
      const uint8_t bank =
          (((a < 0xB0000u) ? pc->vid.pegc_bank_a : pc->vid.pegc_bank_b));
      pegc_vram_wr(pc, (((uint32_t)bank * 0x8000u) + (a - base)), v);
      return;
    }
  }
  // 最頻パス: GRCG TDW / RMW による A8000..BFFFF 4 プレーン同時書き込み
  if (((((a >= 0xA8000u) && (a < 0xC0000u)) &&
        ((pc->vid.grcg_mode & 0x80u) != 0u)) &&
       (!pc->vid.egc_on))) {
    uint32_t off = ((a & 0x7FFFu));
    uint8_t bank = pc->vid.draw_bank;
    uint8_t *gv = ((pc->vid.gvram + ((uint32_t)bank * PC98_GVRAM_BANK_SIZE)));
    pc->vid.dirty_blk[bank][(off >> 9)] |= ((1u << ((off >> 4) & 31u)));
    uint8_t gm = pc->vid.grcg_mode;
    if (((gm & 0x40u) == 0u)) {
      if (((gm & 0x01u) == 0u)) {
        gv[off] = pc->vid.grcg_tile[0];
      }
      if (((gm & 0x02u) == 0u)) {
        gv[(32768u + off)] = pc->vid.grcg_tile[1];
      }
      if (((gm & 0x04u) == 0u)) {
        gv[(65536u + off)] = pc->vid.grcg_tile[2];
      }
      if (((gm & 0x08u) == 0u)) {
        gv[(98304u + off)] = pc->vid.grcg_tile[3];
      }
    } else {
      uint8_t nv = (uint8_t)(~v);
      if (((gm & 0x01u) == 0u)) {
        gv[off] = (uint8_t)((gv[off] & nv) | (pc->vid.grcg_tile[0] & v));
      }
      if (((gm & 0x02u) == 0u)) {
        gv[(32768u + off)] =
            (uint8_t)((gv[(32768u + off)] & nv) | (pc->vid.grcg_tile[1] & v));
      }
      if (((gm & 0x04u) == 0u)) {
        gv[(65536u + off)] =
            (uint8_t)((gv[(65536u + off)] & nv) | (pc->vid.grcg_tile[2] & v));
      }
      if (((gm & 0x08u) == 0u)) {
        gv[(98304u + off)] =
            (uint8_t)((gv[(98304u + off)] & nv) | (pc->vid.grcg_tile[3] & v));
      }
    }
    return;
  }
  if ((a < 0xA0000u)) {
    pc->ram[a] = v;
    return;
  }
  // 直接 GVRAM 書き込み（!egc_on && GRCG OFF）: 変化時のみ dirty_blk を立てる
  if (((((a >= 0xA8000u) && (a < 0xC0000u)) ||
        ((a >= 0xE0000u) && (a < 0xE8000u))) &&
       ((!pc->vid.egc_on) && ((pc->vid.grcg_mode & 0x80u) == 0u)))) {
    uint32_t off = ((a & 0x7FFFu));
    uint32_t pl = ((((a >= 0xE0000u) ? 3u : ((a - 0xA8000u) >> 15))));
    uint8_t bank = pc->vid.draw_bank;
    uint8_t *gv = ((pc->vid.gvram + ((uint32_t)bank * PC98_GVRAM_BANK_SIZE)));
    uint8_t *dst = ((gv + ((pl << 15) + off)));
    if (((*dst) != v)) {
      (*dst) = v;
      pc->vid.dirty_blk[bank][(off >> 9)] |= ((1u << ((off >> 4) & 31u)));
    }
    return;
  }
  if ((a < 0xA4000u)) {
    uint32_t off = ((a - 0xA0000u));
    if ((pc->vid.tvram[off] != v)) {
      pc->vid.tvram[off] = v;
      uint32_t row = (((off & 0x1FFFu) / 160u));
      if ((row < 25u)) {
        pc->vid.tvram_dirty_rows |= ((1u << row));
        pc->vid.text_dirty = true;
      }
    }
    return;
  }
  if (((a < 0xC0000u) || ((a >= 0xE0000u) && (a < 0xE8000u)))) {
    pc98_vid_mem_wr((&pc->vid), a, v);
    return;
  }
  if (((a >= 0x100000u) && (a < pc->ram_size))) {
    if ((pc->ram2 && (a >= pc->ram_split))) {
      pc->ram2[(a - pc->ram_split)] = v;
    } else {
      pc->ram[a] = v;
    }
  }
}

// 16bit の書き込み。EGC の GVRAM なら word のシフト経路へ、ほかは 2 回の 8bit。
static bool pc98_mem_wr16(void *ctx, uint32_t addr, uint16_t v) {
  pc98_machine_t *pc = (pc98_machine_t *)ctx;
  uint32_t a = ((addr & (pc->a20_enabled ? 0x00FFFFFFu : 0x000FFFFFu)));
  return pc98_egc_word_wr((&pc->vid), a, v);
}

static bool pc98_mem_rd16(void *ctx, uint32_t addr, uint16_t *out) {
  pc98_machine_t *pc = (pc98_machine_t *)ctx;
  uint32_t a = ((addr & (pc->a20_enabled ? 0x00FFFFFFu : 0x000FFFFFu)));
  return pc98_egc_word_rd((&pc->vid), a, out);
}

// ホスト試験用のバス読み書き（CPU と同じ経路を通す）
uint8_t pc98_bus_rd(pc98_machine_t *pc, uint32_t addr) {
  return pc98_mem_rd(pc, addr);
}

void pc98_bus_wr(pc98_machine_t *pc, uint32_t addr, uint8_t v) {
  pc98_mem_wr(pc, addr, v);
}

static uint8_t pic98_highest_bit(uint8_t mask) {
  for (uint8_t i = 0u; (i < 8u); (i++)) {
    if ((((mask >> i) & 1u) != 0u)) {
      return i;
    }
  }
  return 8u;
}

static void pic98_update(pc98_machine_t *pc) {
  uint8_t m_pend = (uint8_t)(pc->pic[0].irr & (~pc->pic[0].imr));
  uint8_t s_pend = (uint8_t)(pc->pic[1].irr & (~pc->pic[1].imr));
  if ((s_pend != 0u)) {
    uint8_t s_req = pic98_highest_bit(s_pend);
    uint8_t s_in = pic98_highest_bit(pc->pic[1].isr);
    if ((s_req < s_in)) {
      m_pend |= (uint8_t)(0x80u & (~pc->pic[0].imr)); // PC-98 スレーブは IRQ 7
    }
  }
  uint8_t m_req = pic98_highest_bit(m_pend);
  uint8_t m_in = pic98_highest_bit(pc->pic[0].isr);
  cpu386_set_irq((&pc->cpu), (m_req < m_in));
}

static uint8_t pc98_int_ack(void *ctx) {
  pc98_machine_t *pc = (pc98_machine_t *)ctx;
  uint8_t m_pend = (uint8_t)(pc->pic[0].irr & (~pc->pic[0].imr));
  uint8_t s_pend = (uint8_t)(pc->pic[1].irr & (~pc->pic[1].imr));
  if ((s_pend != 0u)) {
    uint8_t s_req = pic98_highest_bit(s_pend);
    uint8_t s_in = pic98_highest_bit(pc->pic[1].isr);
    if ((s_req < s_in)) {
      m_pend |= (uint8_t)(0x80u & (~pc->pic[0].imr));
    }
  }
  uint8_t i = pic98_highest_bit(m_pend);
  if ((i < 8u)) {
    pc->pic[0].irr &= (uint8_t)(~(1u << i));
    pc->pic[0].isr |= (uint8_t)(1u << i);
    if (((i == 7u) && (s_pend != 0u))) {
      uint8_t j = pic98_highest_bit(s_pend);
      if ((j < 8u)) {
        pc->pic[1].irr &= (uint8_t)(~(1u << j));
        pc->pic[1].isr |= (uint8_t)(1u << j);
        pic98_update(pc);
        return (uint8_t)(pc->pic[1].vec_base + j);
      }
    }
    pic98_update(pc);
    return (uint8_t)(pc->pic[0].vec_base + i);
  }
  return (uint8_t)(pc->pic[0].vec_base + 7u);
}

static uint8_t pic98_rd(pc98_pic_t *p, uint16_t off) {
  if ((off != 0u)) {
    return p->imr;
  }
  return (((p->read_isr != 0u) ? p->isr : p->irr));
}

static void pic98_wr(pc98_machine_t *pc, pc98_pic_t *p, uint16_t off,
                     uint8_t v) {
  if ((off == 0u)) {
    if (((v & 0x10u) != 0u)) { // ICW1
      p->icw1 = v;
      p->icw_step = 1u;
      p->imr = 0u;
      p->isr = 0u;
      p->read_isr = 0u;
    } else if (((v & 0x18u) == 0x08u)) { // OCW3
      if (((v & 0x02u) != 0u)) {
        p->read_isr = (uint8_t)(v & 0x01u);
      }
    } else if (((v & 0xE0u) == 0x20u)) { // Non-specific EOI
      uint8_t top = pic98_highest_bit(p->isr);
      if ((top < 8u)) {
        p->isr &= (uint8_t)(~(1u << top));
      }
    } else if (((v & 0xE0u) == 0x60u)) { // Specific EOI
      p->isr &= (uint8_t)(~(1u << (v & 7u)));
    }
  } else {
    if ((p->icw_step == 1u)) {
      p->vec_base = (uint8_t)(v & 0xF8u);
      p->icw_step = ((((p->icw1 & 2u) == 0u) ? 2u : 3u));
    } else if ((p->icw_step == 2u)) {
      p->icw_step = ((((p->icw1 & 1u) != 0u) ? 3u : 0u));
    } else if ((p->icw_step == 3u)) {
      p->icw_step = 0u;
    } else {
      p->imr = v;
    }
  }
  pic98_update(pc);
}

static void pc98_update_gvram_pages(pc98_machine_t *pc) {
  bool direct = (((!pc->vid.egc_on) && ((pc->vid.grcg_mode & 0x80u) == 0u)));
  uint8_t bank = pc->vid.draw_bank;
  if (((direct == pc->gvram_direct) &&
       ((!direct) || (bank == pc->gvram_mapped_bank)))) {
    return;
  }
  pc->gvram_direct = direct;
  pc->gvram_mapped_bank = bank;
  // rd_page のみ直結し、wr_page は常に NULL にして pc98_mem_wr で厳密に
  // dirty_blk を追跡する（変化の無い行の FB 再変換を完全に省くため）
  uint8_t *gv = ((pc->vid.gvram + ((uint32_t)bank * PC98_GVRAM_BANK_SIZE)));
  for (uint32_t i = 0u; (i < 8u); (i++)) {
    uint32_t off = ((i * 4096u));
    pc->cpu.rd_page[(0xA8u + i)] = ((direct ? (&gv[(0u + off)]) : NULL));
    pc->cpu.wr_page[(0xA8u + i)] = NULL;
    pc->cpu.rd_page[(0xB0u + i)] = ((direct ? (&gv[(32768u + off)]) : NULL));
    pc->cpu.wr_page[(0xB0u + i)] = NULL;
    pc->cpu.rd_page[(0xB8u + i)] = ((direct ? (&gv[(65536u + off)]) : NULL));
    pc->cpu.wr_page[(0xB8u + i)] = NULL;
    pc->cpu.rd_page[(0xE0u + i)] = ((direct ? (&gv[(98304u + off)]) : NULL));
    pc->cpu.wr_page[(0xE0u + i)] = NULL;
  }
}

#ifdef PC98_IO_TRACE
static bool trace_io_port(uint16_t port) {
  return (((((((((port >= 0x60u) && (port <= 0x6Fu)) ||
                ((port >= 0x7Cu) && (port <= 0x7Fu))) ||
               ((port >= 0x80u) && (port <= 0x8Fu))) ||
              ((port >= 0xA0u) && (port <= 0xAFu))) ||
             ((port >= 0x430u) && (port <= 0x43Fu))) ||
            ((port >= 0x4A0u) && (port <= 0x4AFu))) ||
           (((port >= 0x640u) && (port <= 0x64Fu)) ||
            ((port >= 0x740u) && (port <= 0x74Fu)))));
}
#endif

static uint8_t pc98_io_rd(void *ctx, uint16_t port) {
  pc98_machine_t *pc = (pc98_machine_t *)ctx;
#ifdef PC98_IO_TRACE
  if (trace_io_port(port)) {
    printf("io rd %03X\n", (unsigned)port);
  }
#endif
  // PIC マスタ (0x00/0x02), スレーブ (0x08/0x0A)
  if (((port == 0x00u) || (port == 0x02u))) {
    return pic98_rd((&pc->pic[0]), (uint16_t)(port & 2u));
  }
  if (((port == 0x08u) || (port == 0x0Au))) {
    return pic98_rd((&pc->pic[1]), (uint16_t)(port & 2u));
  }
  // 8255 PPI システムポート (0x31=SW2, 0x33=PortB, 0x35=PortC)
  if ((port == 0x31u)) {
    return 0x63u; // DIP SW2: 80桁, 25行, GDC 2.5MHz, メモリスイッチ
  }
  if ((port == 0x33u)) {
    return 0x80u; // Port B: bit7=1 (通常), bit5=CD, bit4=0
  }
  if ((port == 0x35u)) {
    return pc->ppi_port_c;
  }
  // キーボード 8251 (0x41=DATA, 0x43=STATUS)
  if ((port == 0x41u)) {
    pc->kbd_status &= (uint8_t)(~0x02u);
    return pc->kbd_last_scan;
  }
  if ((port == 0x43u)) {
    return (uint8_t)(0x85u | (pc->kbd_status & 0x02u));
  }
  // 8253 PIT (0x71/0x73/0x75)
  if ((((port == 0x71u) || (port == 0x73u)) || (port == 0x75u))) {
    uint8_t ch = (uint8_t)((port - 0x71u) >> 1);
    uint16_t v = pc->pit_count[ch];
    pc->pit_count[ch] = (uint16_t)(v - 13u);
    if ((pc->pit_latch_lo[ch] == 0u)) {
      pc->pit_latch_lo[ch] = 1u;
      return (uint8_t)(v & 0xFFu);
    }
    pc->pit_latch_lo[ch] = 0u;
    return (uint8_t)(v >> 8);
  }
  // A20 ポート (0xF2 / 0xF6)
  if ((port == 0xF2u)) {
    return ((pc->a20_enabled ? 0x00u : 0x01u));
  }
  if ((port == 0xF6u)) {
    return ((pc->a20_enabled ? 0x02u : 0x03u));
  }
  if ((port == 0x43Bu)) {
    return pc->mem_16m_ctrl; // 16MB 空間制御（bit2=1: 通常メモリ）
  }
  // GDC / CGROM / パレット (0xA4..0xAE) / PEGC 走査線 (0x9A0, 0x9A8)
  if ((((((port == 0x60u) || (port == 0x62u)) ||
         ((port == 0x68u) || (port == 0x6Au))) ||
        ((port == 0xA0u) || (port == 0xA2u))) ||
       (((port >= 0xA4u) && (port <= 0xAEu)) ||
        (((port == 0x9A0u) || (port == 0x9A2u)) ||
         (port == 0x9A8u))))) {
    return pc98_vid_io_rd((&pc->vid), port);
  }
  // PC-98 バスマウス 8255 (0x7FD9=PortA, 0x7FDB=PortB, 0x7FDD=PortC)
  if ((port == 0x7FD9u)) {
    uint8_t hi = 0xE0u;
    if (pc->mouse_enabled) {
      if (((pc->mouse_btn & 0x01u) != 0u)) {
        hi &= (uint8_t)(~0x80u); // 左ボタン (負論理)
      }
      if (((pc->mouse_btn & 0x04u) != 0u)) {
        hi &= (uint8_t)(~0x40u); // 中ボタン (負論理)
      }
      if (((pc->mouse_btn & 0x02u) != 0u)) {
        hi &= (uint8_t)(~0x20u); // 右ボタン (負論理)
      }
    }
    int8_t v =
        ((((pc->mouse_port_c & 0x40u) != 0u) ? (int8_t)pc->mouse_lat_y
                                             : (int8_t)pc->mouse_lat_x));
    uint8_t nib = ((((pc->mouse_port_c & 0x20u) != 0u)
                        ? (uint8_t)(((uint8_t)v >> 4) & 0x0Fu)
                        : (uint8_t)((uint8_t)v & 0x0Fu)));
    return (uint8_t)(hi | nib);
  }
  if ((port == 0x7FDBu)) {
    return 0x00u;
  }
  if ((port == 0x7FDDu)) {
    return pc->mouse_port_c;
  }
  // YM2608B / YM2203 + PC-9801-86 PCM 音源
  if (((((port == 0x188u) || (port == 0x18Au)) ||
        ((port == 0x18Cu) || (port == 0x18Eu))) ||
       ((((port == 0xA460u) || (port == 0xA466u)) ||
         ((port == 0xA468u) || (port == 0xA46Au))) ||
        (port == 0xA46Cu)))) {
    return pc98_opna_io_rd((&pc->opna), port);
  }
  return 0xFFu;
}

static void pc98_io_wr(void *ctx, uint16_t port, uint8_t v) {
  pc98_machine_t *pc = (pc98_machine_t *)ctx;
#ifdef PC98_IO_TRACE
  if (trace_io_port(port)) {
    printf("io wr %03X %02X\n", (unsigned)port, (unsigned)v);
  }
#endif
  // 最頻パス: GRCG タイル (0x7E) / モード (0x7C)
  if ((port == 0x7Eu)) {
    pc->vid.grcg_tile[(pc->vid.grcg_tile_idx & 3u)] = v;
    pc->vid.grcg_tile_idx = (uint8_t)((pc->vid.grcg_tile_idx + 1u) & 3u);
    return;
  }
  if ((port == 0x7Cu)) {
    pc->vid.grcg_mode = v;
    pc->vid.grcg_tile_idx = 0u;
    pc98_update_gvram_pages(pc);
    return;
  }
  if ((port == PC98_BIOS_TRAP_PORT)) {
    if ((pc->cpu.sregs[CPU386_CS] == 0xF800u)) {
      if (((pc->cpu.eip >= 0x1002u) && (pc->cpu.eip < 0x1402u))) {
        uint8_t vec = (uint8_t)((pc->cpu.eip - 0x1002u) / 4u);
        pc98_bios_trap(pc, vec);
      }
    }
    return;
  }
  if ((port == PC98_NETDRV_TRAP_PORT)) {
    if (((pc->cpu.sregs[CPU386_CS] == 0xF800u) && pc->net_trap)) {
      (void)pc->net_trap(pc);
    }
    return;
  }
  // PIC
  if (((port == 0x00u) || (port == 0x02u))) {
    pic98_wr(pc, (&pc->pic[0]), (uint16_t)(port & 2u), v);
    return;
  }
  if (((port == 0x08u) || (port == 0x0Au))) {
    pic98_wr(pc, (&pc->pic[1]), (uint16_t)(port & 2u), v);
    return;
  }
  // PPI
  if ((port == 0x35u)) {
    pc->ppi_port_c = v;
    pc->beep_on = (uint8_t)(((v & 0x08u) == 0u) ? 1u : 0u);
    return;
  }
  if ((port == 0x37u)) {
    if (((v & 0x80u) == 0u)) {
      uint8_t bit = (uint8_t)((v >> 1) & 7u);
      if (((v & 1u) != 0u)) {
        pc->ppi_port_c |= (uint8_t)(1u << bit);
      } else {
        pc->ppi_port_c &= (uint8_t)(~(1u << bit));
      }
      pc->beep_on = (uint8_t)(((pc->ppi_port_c & 0x08u) == 0u) ? 1u : 0u);
    }
    return;
  }
  // 8253 PIT (0x71/0x73/0x75/0x77)
  if ((port == 0x77u)) {
    uint8_t ch = (uint8_t)((v >> 6) & 3u);
    if ((ch < 3u)) {
      pc->pit_ctrl[ch] = v;
      pc->pit_latch_lo[ch] = 0u;
    }
    return;
  }
  if ((((port == 0x71u) || (port == 0x73u)) || (port == 0x75u))) {
    uint8_t ch = (uint8_t)((port - 0x71u) >> 1);
    if ((pc->pit_latch_lo[ch] == 0u)) {
      pc->pit_reload[ch] =
          (uint16_t)((pc->pit_reload[ch] & 0xFF00u) | (uint16_t)v);
      pc->pit_latch_lo[ch] = 1u;
    } else {
      pc->pit_reload[ch] =
          (uint16_t)((pc->pit_reload[ch] & 0x00FFu) | ((uint16_t)v << 8));
      pc->pit_count[ch] = pc->pit_reload[ch];
      pc->pit_latch_lo[ch] = 0u;
    }
    return;
  }
  // A20 制御 (0xF2: 書き込みで解除, 0xF6: 02=解除, 03=マスク)
  if ((port == 0xF2u)) {
    pc->a20_enabled = true;
    cpu386_set_a20((&pc->cpu), true);
    return;
  }
  if ((port == 0xF6u)) {
    if ((v == 0x02u)) {
      pc->a20_enabled = true;
      cpu386_set_a20((&pc->cpu), true);
    } else if ((v == 0x03u)) {
      pc->a20_enabled = false;
      cpu386_set_a20((&pc->cpu), false);
    }
    return;
  }
  // EGC 16bit ポート（8bit アクセスも下位/上位で受ける）
  if (((port >= 0x04A0u) && (port <= 0x04AFu))) {
    uint16_t base = (uint16_t)(port & 0xFFFEu);
    uint16_t cur = 0u;
    switch (base) {
    case 0x04A0:
      cur = pc->vid.egc_access;
      break;
    case 0x04A2:
      cur = pc->vid.egc_fgbg;
      break;
    case 0x04A4:
      cur = pc->vid.egc_ope;
      break;
    case 0x04A6:
      cur = pc->vid.egc_fgc;
      break;
    case 0x04A8:
      cur = pc->vid.egc_mask;
      break;
    case 0x04AA:
      cur = pc->vid.egc_bgc;
      break;
    case 0x04AC:
      cur = pc->vid.egc_sft;
      break;
    case 0x04AE:
      cur = pc->vid.egc_leng;
      break;
    default:
      break;
    }
    if (((port & 1u) == 0u)) {
      cur = (uint16_t)((cur & 0xFF00u) | (uint16_t)v);
    } else {
      cur = (uint16_t)((cur & 0x00FFu) | ((uint16_t)v << 8));
    }
    pc98_egc_io_wr16((&pc->vid), base, cur);
    return;
  }
  // GDC VSYNC 割り込み許可 (ポート 0x64 書き込みで IRQ 2 を 1 回武装)
  if ((port == 0x64u)) {
    pc->vsync_armed = true;
    return;
  }
  // sgnano ネイティブ 256色モード（2026-12-08）: 0xE004 = 1 で有効。
  // 0xC00000..0xC4AFFF の 300KB の窓がモード 3 の FB（描画ページ）に直結する。
  if ((port == 0xE004u)) {
    pc->vid.native_256 = ((v != 0u));
    return;
  }
  if ((port == 0x43Bu)) {
    pc->mem_16m_ctrl = (uint8_t)(v & 0x04u);
    return;
  }
  // GDC / パレット / GRCG / CGROM / PEGC 走査線
  if ((((((port == 0x60u) || (port == 0x62u)) ||
         ((port == 0x68u) || (port == 0x6Au))) ||
        ((port == 0x7Cu) || (port == 0x7Eu))) ||
       (((port >= 0xA0u) && (port <= 0xAEu)) ||
        (((port == 0x9A0u) || (port == 0x9A2u)) ||
         (port == 0x9A8u))))) {
    pc98_vid_io_wr((&pc->vid), port, v);
    if ((((port == 0x6Au) || (port == 0x7Cu)) || (port == 0xA6u))) {
      pc98_update_gvram_pages(pc);
    }
    return;
  }
  // PC-98 バスマウス 8255 (0x7FDD/0x7FDF) + タイマー周波数 (0xBFDB)
  if (((port == 0x7FDDu) || (port == 0x7FDFu))) {
    uint8_t old_c = pc->mouse_port_c;
    if ((port == 0x7FDDu)) {
      pc->mouse_port_c = v;
    } else if (((v & 0x80u) == 0u)) {
      uint8_t bit = (uint8_t)((v >> 1) & 7u);
      if (((v & 1u) != 0u)) {
        pc->mouse_port_c |= (uint8_t)(1u << bit);
      } else {
        pc->mouse_port_c &= (uint8_t)(~(1u << bit));
      }
    }
    // HC (bit7): 0->1 で移動量を 8bit 符号付きラッチ、1->0 でカウンタクリア
    bool old_hc = (((old_c & 0x80u) != 0u));
    bool new_hc = (((pc->mouse_port_c & 0x80u) != 0u));
    if (((!old_hc) && new_hc)) {
      int32_t lx = pc->mouse_acc_x;
      int32_t ly = pc->mouse_acc_y;
      if ((lx > 127)) {
        lx = 127;
      } else if ((lx < -128)) {
        lx = -128;
      }
      if ((ly > 127)) {
        ly = 127;
      } else if ((ly < -128)) {
        ly = -128;
      }
      pc->mouse_lat_x = (int16_t)lx;
      pc->mouse_lat_y = (int16_t)ly;
      pc->mouse_acc_x -= lx;
      pc->mouse_acc_y -= ly;
    } else if ((old_hc && (!new_hc))) {
      pc->mouse_acc_x = 0;
      pc->mouse_acc_y = 0;
    }
    return;
  }
  if ((port == 0xBFDBu)) {
    pc->mouse_rate = (uint8_t)(v & 3u);
    return;
  }
  // YM2608B / YM2203 + PC-9801-86 PCM 音源
  if (((((port == 0x188u) || (port == 0x18Au)) ||
        ((port == 0x18Cu) || (port == 0x18Eu))) ||
       ((((port == 0xA460u) || (port == 0xA466u)) ||
         ((port == 0xA468u) || (port == 0xA46Au))) ||
        (port == 0xA46Cu)))) {
    pc98_opna_io_wr((&pc->opna), port, v);
    return;
  }
}

void pc98_init(pc98_machine_t *pc, uint8_t *ram, uint32_t ram_size,
               uint8_t *tvram_16k, uint8_t *gvram_256k, uint8_t *rom_96k,
               uint8_t *pcm86_32k, bool is_opna) {
  memset(pc, 0, sizeof(*pc));
  pc->ram = ram;
  pc->ram_size = ram_size;
  pc->rom = rom_96k;
  pc->a20_enabled = true;
  pc->pic[0].vec_base = 0x08u;
  pc->pic[1].vec_base = 0x10u;
  pc->ppi_port_c = 0x38u;   // BEEP OFF
  pc->mouse_port_c = 0x10u; // マウスタイマー IRQ 13 初期禁止
  pc->mouse_rate = 0u;      // 120Hz 既定
  pc->mouse_enabled = true;
  pc->boot_daua = 0x90u;
  pc->cpu_hz = 16000000u;

  pc98_vid_init((&pc->vid), tvram_16k, gvram_256k);
  pc98_opna_init((&pc->opna), pcm86_32k, is_opna);
  cpu386_init((&pc->cpu), pc98_mem_rd, pc98_mem_wr, pc);
  cpu386_set_write16((&pc->cpu), pc98_mem_wr16);
  cpu386_set_read16((&pc->cpu), pc98_mem_rd16);
  cpu386_set_io((&pc->cpu), pc98_io_rd, pc98_io_wr);
  cpu386_set_int_ack((&pc->cpu), pc98_int_ack);
  pc->cpu.addr_mask = 0x00FFFFFFu;
  // 先頭 640KB (4KB x 160 ページ) を直結して高速化
  for (uint32_t i = 0u; (i < 160u); (i++)) {
    pc->cpu.rd_page[i] = (&ram[(i * 4096u)]);
    pc->cpu.wr_page[i] = (&ram[(i * 4096u)]);
  }
  // テキスト VRAM 読み出し (0xA0..0xA3) と BIOS ROM (0xE8..0xFF) を直結
  for (uint32_t i = 0u; (i < 4u); (i++)) {
    pc->cpu.rd_page[(0xA0u + i)] = (&tvram_16k[(i * 4096u)]);
  }
  for (uint32_t i = 0u; (i < 24u); (i++)) {
    pc->cpu.rd_page[(0xE8u + i)] = (&pc->rom[(i * 4096u)]);
  }
  pc->gvram_direct = false;
  pc->gvram_mapped_bank = 0xFFu;
  pc98_update_gvram_pages(pc);
  pc98_bios_install_rom(pc);
}

// RAM の上の部分を別のブロックにする（2026-12-09、実機の 4MB）。
// ゲストから見た番地は 1 つのまま。split は 1MB 以上・4KB の倍数だけを受ける。
void pc98_set_ram_split(pc98_machine_t *pc, uint8_t *ram2, uint32_t split) {
  if (((!pc) || (!ram2))) {
    return;
  }
  if ((((split < 0x100000u) || (split >= pc->ram_size)) ||
       (((split & 0xFFFu) != 0u)))) {
    return;
  }
  pc->ram2 = ram2;
  pc->ram_split = split;
}

void pc98_attach_drive(pc98_machine_t *pc, uint8_t da_ua, uint16_t sec_size,
                       uint32_t total_sectors, bool read_only,
                       bool (*rd)(void *, uint32_t, uint8_t *, uint16_t),
                       bool (*wr)(void *, uint32_t, const uint8_t *, uint16_t),
                       void *ctx) {
  uint32_t idx;
  if ((((da_ua & 0xF0u) == 0x90u) || ((da_ua & 0xF0u) == 0x30u))) {
    idx = (uint32_t)(da_ua & 1u);
  } else if (((da_ua & 0xF0u) == 0x80u)) {
    idx = (uint32_t)(2u + (da_ua & 1u));
  } else {
    return;
  }
  pc98_drive_t *d = (&pc->drives[idx]);
  d->present = true;
  d->is_hd = (((da_ua & 0xF0u) == 0x80u));
  d->read_only = read_only;
  d->da_ua = da_ua;
  d->sec_size = sec_size;
  d->total_sectors = total_sectors;
  d->read_sec = rd;
  d->write_sec = wr;
  d->ctx = ctx;
  if ((!d->is_hd)) {
    if ((sec_size == 1024u)) {
      d->cylinders = 77u;
      d->heads = 2u;
      d->sectors_per_track = 8u;
    } else if ((total_sectors >= 2880u)) {
      d->cylinders = 80u;
      d->heads = 2u;
      d->sectors_per_track = 18u;
    } else {
      d->cylinders = 80u;
      d->heads = 2u;
      d->sectors_per_track = 9u;
    }
  } else {
    d->heads = 8u;
    d->sectors_per_track = 17u;
    d->cylinders = (uint16_t)(total_sectors / (8u * 17u));
    if ((d->cylinders == 0u)) {
      d->cylinders = 1u;
    }
  }
}

void pc98_attach_hdd(pc98_machine_t *pc, uint8_t da_ua, uint16_t sec_size,
                     uint16_t cylinders, uint8_t heads, uint8_t spt,
                     uint32_t total_sectors, bool read_only,
                     bool (*rd)(void *, uint32_t, uint8_t *, uint16_t),
                     bool (*wr)(void *, uint32_t, const uint8_t *, uint16_t),
                     void *ctx) {
  pc98_attach_drive(pc, da_ua, sec_size, total_sectors, read_only, rd, wr, ctx);
  if (((da_ua & 0xF0u) == 0x80u)) {
    uint32_t idx = ((2u + (uint32_t)(da_ua & 1u)));
    pc->drives[idx].cylinders = (((cylinders > 0u) ? cylinders : 1u));
    pc->drives[idx].heads = (((heads > 0u) ? heads : 8u));
    pc->drives[idx].sectors_per_track = (((spt > 0u) ? spt : 17u));
  }
}

void pc98_reset(pc98_machine_t *pc, uint8_t boot_daua) {
  pc->boot_daua = boot_daua;
  pc->key_head = 0u;
  pc->key_tail = 0u;
  pc->pit_cycle_accum = 0u;
  pc98_tvram_clear((&pc->vid), 0xE1u);
  cpu386_reset((&pc->cpu));
  // PC-9821 相当として 387 互換 FPU を搭載する。CR0.EM を落として
  // Windows 3.1 の WIN386 が FPU を検出できるようにする。
  pc->cpu.cr[0] &= (~CPU386_CR0_EM);
  // 386SX ID + 24bit リセットベース 0xFF0000
  pc->cpu.regs[CPU386_EDX] = 0x00002308u;
  pc->cpu.seg_base[CPU386_CS] = 0x00FF0000u;
  pc->cpu.addr_mask = 0x00FFFFFFu;
  pc98_bios_init_work(pc);
}

void pc98_push_key(pc98_machine_t *pc, uint8_t scancode, uint8_t ascii) {
  // PC-98 BIOS ワークエリアのキーバッファ (0502..0521, head=0524, tail=0526,
  // cnt=0528)
  uint8_t cnt = pc->ram[0x0528u];
  uint16_t tail = (uint16_t)((uint16_t)pc->ram[0x0526u] |
                             ((uint16_t)pc->ram[0x0527u] << 8));
  if (((tail < 0x0502u) || (tail >= 0x0522u))) {
    tail = 0x0502u;
  }
  if ((cnt < 16u)) {
    pc->ram[tail] = ascii;
    pc->ram[(tail + 1u)] = scancode;
    tail = (uint16_t)(tail + 2u);
    if ((tail >= 0x0522u)) {
      tail = 0x0502u;
    }
    pc->ram[0x0526u] = (uint8_t)(tail & 0xFFu);
    pc->ram[0x0527u] = (uint8_t)(tail >> 8);
    pc->ram[0x0528u] = (uint8_t)(cnt + 1u);
  }
  uint8_t next = (uint8_t)((pc->key_tail + 1u) & 31u);
  if ((next != pc->key_head)) {
    pc->key_q[pc->key_tail] =
        (uint16_t)(((uint16_t)scancode << 8) | (uint16_t)ascii);
    pc->key_tail = next;
  }
  pc->kbd_last_scan = scancode;
  pc->kbd_status |= 0x02u;
  pc->cpu.halted = false;
  pc98_raise_irq(pc, 1u);
}

void pc98_raise_irq(pc98_machine_t *pc, uint8_t irq) {
  if ((irq < 8u)) {
    pc->pic[0].irr |= (uint8_t)(1u << irq);
  } else if ((irq < 16u)) {
    pc->pic[1].irr |= (uint8_t)(1u << (irq - 8u));
  }
  pic98_update(pc);
}

void pc98_vsync_irq(pc98_machine_t *pc) {
  if (pc->vsync_armed) {
    pc->vsync_armed = false;
    pc98_raise_irq(pc, 2u);
  }
}

uint32_t pc98_mouse_hz(const pc98_machine_t *pc) {
  static const uint32_t k_rates[4] = {120u, 60u, 30u, 15u};
  return k_rates[(pc->mouse_rate & 3u)];
}

void pc98_mouse_irq(pc98_machine_t *pc) {
  if (((pc->mouse_port_c & 0x10u) == 0u)) {
    pc98_raise_irq(pc, 13u);
  }
}

void pc98_mouse_update(pc98_machine_t *pc, int32_t dx, int32_t dy,
                       uint8_t buttons) {
  if ((!pc->mouse_enabled)) {
    return;
  }
  pc->mouse_acc_x += dx;
  pc->mouse_acc_y += dy;
  pc->mouse_btn = buttons;
}

uint32_t pc98_pit0_hz(const pc98_machine_t *pc) {
  uint32_t rel =
      (((pc->pit_reload[0] != 0u) ? (uint32_t)pc->pit_reload[0] : 65536u));
  // BIOS 0000:0501 bit7=0 (8MHz系: 2.4576 MHz) に合わせる
  uint32_t hz = ((2457600u / rel));
  if ((hz < 1u)) {
    hz = 1u;
  }
  if ((hz > 2000u)) {
    hz = 2000u;
  }
  return hz;
}

static uint32_t (*g_fast_runner)(pc98_machine_t *, uint32_t) = pc98_run_fast;

void pc98_set_fast_runner(uint32_t (*fn)(pc98_machine_t *, uint32_t)) {
  g_fast_runner = ((fn ? fn : pc98_run_fast));
}

#if defined(__GNUC__)
#define PC98_FAST_INLINE static inline __attribute__((always_inline))
#else
#define PC98_FAST_INLINE static inline
#endif

PC98_FAST_INLINE uint32_t fast_szp8(uint32_t f, uint8_t v) {
  uint32_t r = ((f & (~0x08D5u)));
  if ((v == 0u)) {
    r |= CPU386_ZF;
  }
  if (((v & 0x80u) != 0u)) {
    r |= CPU386_SF;
  }
  if ((((0x6996u >> ((v ^ (v >> 4)) & 0xFu)) & 1u) == 0u)) {
    r |= CPU386_PF;
  }
  return r;
}

PC98_FAST_INLINE uint32_t fast_szp16(uint32_t f, uint16_t v) {
  uint32_t r = ((f & (~0x08D5u)));
  if ((v == 0u)) {
    r |= CPU386_ZF;
  }
  if (((v & 0x8000u) != 0u)) {
    r |= CPU386_SF;
  }
  if ((((0x6996u >> ((v ^ (v >> 4)) & 0xFu)) & 1u) == 0u)) {
    r |= CPU386_PF;
  }
  return r;
}

PC98_FAST_INLINE uint32_t fast_sub8_fl(uint32_t f, uint32_t a, uint32_t b,
                                       uint32_t res) {
  uint8_t r8 = (uint8_t)res;
  uint32_t fl = fast_szp8(f, r8);
  if ((a < b)) {
    fl |= CPU386_CF;
  }
  if (((((a ^ b) & (a ^ res)) & 0x80u) != 0u)) {
    fl |= CPU386_OF;
  }
  if (((((a ^ b) ^ res) & 0x10u) != 0u)) {
    fl |= CPU386_AF;
  }
  return fl;
}

PC98_FAST_INLINE uint32_t fast_add16_fl(uint32_t f, uint32_t a, uint32_t b,
                                        uint32_t res) {
  uint16_t r16 = (uint16_t)res;
  uint32_t fl = fast_szp16(f, r16);
  if (((res & 0x10000u) != 0u)) {
    fl |= CPU386_CF;
  }
  if ((((((a ^ b) ^ 0x8000u) & (a ^ res)) & 0x8000u) != 0u)) {
    fl |= CPU386_OF;
  }
  if (((((a ^ b) ^ res) & 0x10u) != 0u)) {
    fl |= CPU386_AF;
  }
  return fl;
}

PC98_FAST_INLINE uint32_t fast_sub16_fl(uint32_t f, uint32_t a, uint32_t b,
                                        uint32_t res) {
  uint16_t r16 = (uint16_t)res;
  uint32_t fl = fast_szp16(f, r16);
  if ((a < b)) {
    fl |= CPU386_CF;
  }
  if (((((a ^ b) & (a ^ res)) & 0x8000u) != 0u)) {
    fl |= CPU386_OF;
  }
  if (((((a ^ b) ^ res) & 0x10u) != 0u)) {
    fl |= CPU386_AF;
  }
  return fl;
}

PC98_FAST_INLINE uint8_t fast_rd_r8(const uint32_t *r, uint8_t idx) {
  return ((((idx & 4u) != 0u) ? (uint8_t)(r[(idx & 3u)] >> 8)
                              : (uint8_t)(r[(idx & 3u)] & 0xFFu)));
}

PC98_FAST_INLINE void fast_wr_r8(uint32_t *r, uint8_t idx, uint8_t v) {
  if (((idx & 4u) != 0u)) {
    r[(idx & 3u)] = (((r[(idx & 3u)] & 0xFFFF00FFu) | ((uint32_t)v << 8)));
  } else {
    r[(idx & 3u)] = (((r[(idx & 3u)] & 0xFFFFFF00u) | (uint32_t)v));
  }
}

// 16bit リアルモード + GRCG 最頻命令の純粋リーフ高速実行エンジン。
// 外部関数・グローバル変数に一切依存しないため、ARM では SRAM へコピーして
// ゼロウェイト実行できる。未対応命令は即座に返り cpu386_step() へ渡す。
#if defined(__GNUC__)
__attribute__((noinline, section(".text.pc98_sram_fast"),
               optimize("O3", "no-jump-tables")))
#endif
uint32_t pc98_run_fast(pc98_machine_t *pc, uint32_t max_cycles) {
  cpu386_t *c = (&pc->cpu);
  if (((((c->cr[0] & CPU386_CR0_PE) != 0u) || c->halted) ||
       (c->faulted || c->nmi_pending))) {
    return 0u;
  }
  if (((c->irq_level && ((c->eflags & CPU386_IF) != 0u)) ||
       (c->int_shadow != 0u))) {
    return 0u;
  }
  if (((((c->eflags & CPU386_DF) != 0u) || pc->vid.egc_on) ||
       (((c->seg_base[CPU386_CS] >= 0x90000u) ||
         (c->seg_base[CPU386_DS] >= 0x90000u)) ||
        (c->seg_base[CPU386_SS] >= 0x90000u)))) {
    return 0u;
  }

  uint8_t *ram = pc->ram;
  uint8_t *cs_ptr = ((ram + c->seg_base[CPU386_CS]));
  uint32_t ds_base = c->seg_base[CPU386_DS];
  uint16_t ds_sel = c->sregs[CPU386_DS];
  uint8_t *ds_ptr = ((ram + ds_base));
  uint8_t *ss_ptr = ((ram + c->seg_base[CPU386_SS]));
  uint32_t es_base = c->seg_base[CPU386_ES];
  uint16_t es_sel = c->sregs[CPU386_ES];
  uint8_t bank = pc->vid.draw_bank;
  uint8_t *gv = ((pc->vid.gvram + ((uint32_t)bank * PC98_GVRAM_BANK_SIZE)));
  uint32_t *dblk = pc->vid.dirty_blk[bank];
  uint32_t *r = c->regs;
  uint32_t ip = ((c->eip & 0xFFFFu));
  uint32_t eflags = c->eflags;
  uint8_t gm = pc->vid.grcg_mode;
  uint8_t t0 = pc->vid.grcg_tile[0];
  uint8_t t1 = pc->vid.grcg_tile[1];
  uint8_t t2 = pc->vid.grcg_tile[2];
  uint8_t t3 = pc->vid.grcg_tile[3];
  uint8_t tidx = pc->vid.grcg_tile_idx;
  uint32_t done = 0u;

  while (((done < max_cycles) && (ip < 0xFFF0u))) {
    uint8_t op = cs_ptr[ip];
    if ((op == 0xAAu)) {
      // STOSB (ES:[DI++] = AL)
      uint32_t di = ((r[7] & 0xFFFFu));
      uint32_t ea = ((es_base + di));
      if ((((ea >= 0xA8000u) && (ea < 0xC0000u)) && ((gm & 0x80u) != 0u))) {
        uint32_t off = ((ea & 0x7FFFu));
        dblk[(off >> 9)] |= ((1u << ((off >> 4) & 31u)));
        if (((gm & 0x40u) == 0u)) {
          if (((gm & 0x01u) == 0u)) {
            gv[off] = t0;
          }
          if (((gm & 0x02u) == 0u)) {
            gv[(32768u + off)] = t1;
          }
          if (((gm & 0x04u) == 0u)) {
            gv[(65536u + off)] = t2;
          }
          if (((gm & 0x08u) == 0u)) {
            gv[(98304u + off)] = t3;
          }
        } else {
          uint8_t al = (uint8_t)(r[0] & 0xFFu);
          uint8_t nal = (uint8_t)(~al);
          if (((gm & 0x01u) == 0u)) {
            gv[off] = (uint8_t)((gv[off] & nal) | (t0 & al));
          }
          if (((gm & 0x02u) == 0u)) {
            gv[(32768u + off)] =
                (uint8_t)((gv[(32768u + off)] & nal) | (t1 & al));
          }
          if (((gm & 0x04u) == 0u)) {
            gv[(65536u + off)] =
                (uint8_t)((gv[(65536u + off)] & nal) | (t2 & al));
          }
          if (((gm & 0x08u) == 0u)) {
            gv[(98304u + off)] =
                (uint8_t)((gv[(98304u + off)] & nal) | (t3 & al));
          }
        }
        r[7] = (((r[7] & 0xFFFF0000u) | ((di + 1u) & 0xFFFFu)));
        ip++;
        done += 4u;
        continue;
      }
      if (((((ea >= 0xA8000u) && (ea < 0xC0000u)) ||
            ((ea >= 0xE0000u) && (ea < 0xE8000u))) &&
           ((gm & 0x80u) == 0u))) {
        uint32_t off = ((ea & 0x7FFFu));
        uint32_t pl = (((ea >= 0xE0000u) ? 3u : ((ea - 0xA8000u) >> 15)));
        uint8_t al = (uint8_t)(r[0] & 0xFFu);
        uint8_t *dst = ((gv + ((pl << 15) + off)));
        if (((*dst) != al)) {
          (*dst) = al;
          dblk[(off >> 9)] |= ((1u << ((off >> 4) & 31u)));
        }
        r[7] = (((r[7] & 0xFFFF0000u) | ((di + 1u) & 0xFFFFu)));
        ip++;
        done += 4u;
        continue;
      }
      break;
    }
    if (((op & 0xF0u) == 0x50u)) {
      // PUSH r16 (50..57) / POP r16 (58..5F), SP (4) は除外
      uint8_t reg = ((op & 7u));
      uint32_t sp = ((r[4] & 0xFFFFu));
      if ((((reg != 4u) && (sp >= 4u)) && (sp <= 0xFFFCu))) {
        if (((op & 8u) == 0u)) {
          uint32_t nsp = ((sp - 2u));
          uint16_t v = (uint16_t)(r[reg] & 0xFFFFu);
          ss_ptr[nsp] = (uint8_t)(v & 0xFFu);
          ss_ptr[(nsp + 1u)] = (uint8_t)(v >> 8);
          r[4] = (((r[4] & 0xFFFF0000u) | nsp));
          ip++;
          done += 2u;
          continue;
        }
        uint16_t v = (uint16_t)((uint16_t)ss_ptr[sp] |
                                ((uint16_t)ss_ptr[(sp + 1u)] << 8));
        r[reg] = (((r[reg] & 0xFFFF0000u) | (uint32_t)v));
        r[4] = (((r[4] & 0xFFFF0000u) | (sp + 2u)));
        ip++;
        done += 2u;
        continue;
      }
      break;
    }
    if (((op & 0xF0u) == 0x40u)) {
      // INC r16 (40..47) / DEC r16 (48..4F): CF 保存
      uint8_t reg = ((op & 7u));
      uint32_t a = ((r[reg] & 0xFFFFu));
      uint32_t cf_save = ((eflags & CPU386_CF));
      if (((op & 8u) == 0u)) {
        uint16_t r16 = (uint16_t)(a + 1u);
        r[reg] = (((r[reg] & 0xFFFF0000u) | (uint32_t)r16));
        uint32_t fl = ((fast_szp16(eflags, r16) | cf_save));
        if ((r16 == 0x8000u)) {
          fl |= CPU386_OF;
        }
        if (((r16 & 0x0Fu) == 0u)) {
          fl |= CPU386_AF;
        }
        eflags = fl;
      } else {
        uint16_t r16 = (uint16_t)(a - 1u);
        r[reg] = (((r[reg] & 0xFFFF0000u) | (uint32_t)r16));
        uint32_t fl = ((fast_szp16(eflags, r16) | cf_save));
        if ((r16 == 0x7FFFu)) {
          fl |= CPU386_OF;
        }
        if (((r16 & 0x0Fu) == 0x0Fu)) {
          fl |= CPU386_AF;
        }
        eflags = fl;
      }
      ip++;
      done += 2u;
      continue;
    }
    if (((op & 0xF0u) == 0xB0u)) {
      // MOV r8, imm8 (B0..B7) / MOV r16, imm16 (B8..BF)
      uint8_t reg = ((op & 7u));
      if (((op & 8u) == 0u)) {
        fast_wr_r8(r, reg, cs_ptr[(ip + 1u)]);
        ip += 2u;
      } else {
        uint16_t w = (uint16_t)((uint16_t)cs_ptr[(ip + 1u)] |
                                ((uint16_t)cs_ptr[(ip + 2u)] << 8));
        r[reg] = (((r[reg] & 0xFFFF0000u) | (uint32_t)w));
        ip += 3u;
      }
      done += 2u;
      continue;
    }
    if (((op == 0x88u) || (op == 0x8Au))) {
      // MOV r8, r8 (88/8A) および MOV r8, [DS:disp16/BX/SI/DI] (8A)
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t a_r = (uint8_t)((modrm >> 3) & 7u);
        uint8_t b_r = ((modrm & 7u));
        uint8_t dst = (((op == 0x8Au) ? a_r : b_r));
        uint8_t src = (((op == 0x8Au) ? b_r : a_r));
        fast_wr_r8(r, dst, fast_rd_r8(r, src));
        ip += 2u;
        done += 2u;
        continue;
      }
      if (((op == 0x8Au) && ((modrm & 0xC7u) == 0x06u))) {
        uint8_t reg = (uint8_t)((modrm >> 3) & 7u);
        uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 2u)] |
                                   ((uint16_t)cs_ptr[(ip + 3u)] << 8));
        fast_wr_r8(r, reg, ds_ptr[disp]);
        ip += 4u;
        done += 3u;
        continue;
      }
      break;
    }
    if (((op == 0x89u) || (op == 0x8Bu))) {
      // MOV r16, r16 (89/8B) および MOV [DS:disp16] <-> r16
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t a_r = (uint8_t)((modrm >> 3) & 7u);
        uint8_t b_r = ((modrm & 7u));
        uint8_t dst = (((op == 0x8Bu) ? a_r : b_r));
        uint8_t src = (((op == 0x8Bu) ? b_r : a_r));
        r[dst] = (((r[dst] & 0xFFFF0000u) | (r[src] & 0xFFFFu)));
        ip += 2u;
        done += 2u;
        continue;
      }
      if (((modrm & 0xC7u) == 0x06u)) {
        uint8_t reg = (uint8_t)((modrm >> 3) & 7u);
        uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 2u)] |
                                   ((uint16_t)cs_ptr[(ip + 3u)] << 8));
        if ((disp < 0xFFFFu)) {
          if ((op == 0x8Bu)) {
            uint16_t w = (uint16_t)((uint16_t)ds_ptr[disp] |
                                    ((uint16_t)ds_ptr[(disp + 1u)] << 8));
            r[reg] = (((r[reg] & 0xFFFF0000u) | (uint32_t)w));
          } else {
            uint16_t w = (uint16_t)(r[reg] & 0xFFFFu);
            ds_ptr[disp] = (uint8_t)(w & 0xFFu);
            ds_ptr[(disp + 1u)] = (uint8_t)(w >> 8);
          }
          ip += 4u;
          done += 3u;
          continue;
        }
      }
      break;
    }
    if ((op == 0x80u)) {
      // CMP [DS:disp16], imm8 (80 3E) および CMP/AND/OR/XOR r8, imm8
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm == 0x3Eu)) {
        uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 2u)] |
                                   ((uint16_t)cs_ptr[(ip + 3u)] << 8));
        uint32_t a = (uint32_t)ds_ptr[disp];
        uint32_t b = (uint32_t)cs_ptr[(ip + 4u)];
        eflags = fast_sub8_fl(eflags, a, b, (a - b));
        ip += 5u;
        done += 4u;
        continue;
      }
      if ((modrm >= 0xC0u)) {
        uint8_t subop = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm = ((modrm & 7u));
        uint32_t a = (uint32_t)fast_rd_r8(r, rm);
        uint32_t b = (uint32_t)cs_ptr[(ip + 2u)];
        if ((subop == 7u)) {
          eflags = fast_sub8_fl(eflags, a, b, (a - b));
          ip += 3u;
          done += 2u;
          continue;
        }
        if ((subop == 4u)) {
          uint8_t v = (uint8_t)(a & b);
          fast_wr_r8(r, rm, v);
          eflags = fast_szp8(eflags, v);
          ip += 3u;
          done += 2u;
          continue;
        }
        if ((subop == 1u)) {
          uint8_t v = (uint8_t)(a | b);
          fast_wr_r8(r, rm, v);
          eflags = fast_szp8(eflags, v);
          ip += 3u;
          done += 2u;
          continue;
        }
        if ((subop == 6u)) {
          uint8_t v = (uint8_t)(a ^ b);
          fast_wr_r8(r, rm, v);
          eflags = fast_szp8(eflags, v);
          ip += 3u;
          done += 2u;
          continue;
        }
      }
      break;
    }
    if ((op == 0x83u)) {
      // ADD (0) / SUB (5) / CMP (7) r16, simm8 および CMP [DS:disp16], simm8
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t subop = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm = ((modrm & 7u));
        uint32_t a = ((r[rm] & 0xFFFFu));
        uint32_t b = (uint32_t)(uint16_t)(int16_t)(int8_t)cs_ptr[(ip + 2u)];
        if ((subop == 0u)) {
          uint32_t res = ((a + b));
          r[rm] = (((r[rm] & 0xFFFF0000u) | (res & 0xFFFFu)));
          eflags = fast_add16_fl(eflags, a, b, res);
          ip += 3u;
          done += 2u;
          continue;
        }
        if (((subop == 5u) || (subop == 7u))) {
          uint32_t res = ((a - b));
          if ((subop == 5u)) {
            r[rm] = (((r[rm] & 0xFFFF0000u) | (res & 0xFFFFu)));
          }
          eflags = fast_sub16_fl(eflags, a, b, res);
          ip += 3u;
          done += 2u;
          continue;
        }
      }
      if ((modrm == 0x3Eu)) {
        uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 2u)] |
                                   ((uint16_t)cs_ptr[(ip + 3u)] << 8));
        if ((disp < 0xFFFFu)) {
          uint32_t a = (uint32_t)((uint16_t)ds_ptr[disp] |
                                  ((uint16_t)ds_ptr[(disp + 1u)] << 8));
          uint32_t b = (uint32_t)(uint16_t)(int16_t)(int8_t)cs_ptr[(ip + 4u)];
          eflags = fast_sub16_fl(eflags, a, b, (a - b));
          ip += 5u;
          done += 4u;
          continue;
        }
      }
      break;
    }
    if ((op == 0x81u)) {
      // ADD(0) / OR(1) / AND(4) / SUB(5) / XOR(6) / CMP(7) r16, imm16
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t subop = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm = ((modrm & 7u));
        uint32_t a = ((r[rm] & 0xFFFFu));
        uint32_t b = (uint32_t)((uint16_t)cs_ptr[(ip + 2u)] |
                                ((uint16_t)cs_ptr[(ip + 3u)] << 8));
        if ((subop == 0u)) {
          uint32_t res = ((a + b));
          r[rm] = (((r[rm] & 0xFFFF0000u) | (res & 0xFFFFu)));
          eflags = fast_add16_fl(eflags, a, b, res);
          ip += 4u;
          done += 2u;
          continue;
        }
        if (((subop == 5u) || (subop == 7u))) {
          uint32_t res = ((a - b));
          if ((subop == 5u)) {
            r[rm] = (((r[rm] & 0xFFFF0000u) | (res & 0xFFFFu)));
          }
          eflags = fast_sub16_fl(eflags, a, b, res);
          ip += 4u;
          done += 2u;
          continue;
        }
        if (((subop == 1u) || ((subop == 4u) || (subop == 6u)))) {
          uint16_t v = (uint16_t)(((subop == 1u)   ? (a | b)
                                   : ((subop == 4u) ? (a & b) : (a ^ b))));
          r[rm] = (((r[rm] & 0xFFFF0000u) | (uint32_t)v));
          eflags = fast_szp16(eflags, v);
          ip += 4u;
          done += 2u;
          continue;
        }
      }
      break;
    }
    if ((op == 0x8Eu)) {
      // MOV ES, r16 (8E C0..C7)
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if (((modrm >= 0xC0u) && (modrm <= 0xC7u))) {
        es_sel = (uint16_t)(r[(modrm & 7u)] & 0xFFFFu);
        es_base = (((uint32_t)es_sel << 4));
        ip += 2u;
        done += 2u;
        continue;
      }
      break;
    }
    if ((op == 0x26u)) {
      // ES: TEST BYTE PTR [ES:BX], imm8 (26 F6 07 imm8)
      if ((((cs_ptr[(ip + 1u)] == 0xF6u) && (cs_ptr[(ip + 2u)] == 0x07u)) &&
           (es_base < 0x90000u))) {
        uint32_t ea = ((es_base + (r[3] & 0xFFFFu)));
        uint8_t v = (uint8_t)(ram[ea] & cs_ptr[(ip + 3u)]);
        eflags = fast_szp8(eflags, v);
        ip += 4u;
        done += 4u;
        continue;
      }
      break;
    }
    if ((op == 0x24u)) {
      // AND AL, imm8
      uint8_t v = (uint8_t)((r[0] & 0xFFu) & (uint32_t)cs_ptr[(ip + 1u)]);
      r[0] = (((r[0] & 0xFFFFFF00u) | (uint32_t)v));
      eflags = fast_szp8(eflags, v);
      ip += 2u;
      done += 2u;
      continue;
    }
    if ((op == 0xF6u)) {
      // TEST r8, imm8 (F6 C0..C7)
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if (((modrm >= 0xC0u) && (modrm <= 0xC7u))) {
        uint8_t v =
            (uint8_t)(fast_rd_r8(r, (modrm & 7u)) & cs_ptr[(ip + 2u)]);
        eflags = fast_szp8(eflags, v);
        ip += 3u;
        done += 2u;
        continue;
      }
      break;
    }
    if ((op == 0x1Au)) {
      // SBB r8, r8 (1A C0..FF)
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t dst = (uint8_t)((modrm >> 3) & 7u);
        uint8_t src = ((modrm & 7u));
        uint32_t a = (uint32_t)fast_rd_r8(r, dst);
        uint32_t b = (uint32_t)fast_rd_r8(r, src);
        uint32_t cf = ((((eflags & CPU386_CF) != 0u) ? 1u : 0u));
        uint32_t res = ((a - (b + cf)));
        fast_wr_r8(r, dst, (uint8_t)res);
        uint32_t fl = fast_szp8(eflags, (uint8_t)res);
        if ((a < (b + cf))) {
          fl |= CPU386_CF;
        }
        if (((((a ^ b) & (a ^ res)) & 0x80u) != 0u)) {
          fl |= CPU386_OF;
        }
        if (((((a ^ b) ^ res) & 0x10u) != 0u)) {
          fl |= CPU386_AF;
        }
        eflags = fl;
        ip += 2u;
        done += 2u;
        continue;
      }
      break;
    }
    if ((((op == 0x05u) || (op == 0x2Du)) || (op == 0x3Du))) {
      // ADD / SUB / CMP AX, imm16
      uint32_t a = ((r[0] & 0xFFFFu));
      uint32_t b = (uint32_t)((uint16_t)cs_ptr[(ip + 1u)] |
                              ((uint16_t)cs_ptr[(ip + 2u)] << 8));
      if ((op == 0x05u)) {
        uint32_t res = ((a + b));
        r[0] = (((r[0] & 0xFFFF0000u) | (res & 0xFFFFu)));
        eflags = fast_add16_fl(eflags, a, b, res);
      } else {
        uint32_t res = ((a - b));
        if ((op == 0x2Du)) {
          r[0] = (((r[0] & 0xFFFF0000u) | (res & 0xFFFFu)));
        }
        eflags = fast_sub16_fl(eflags, a, b, res);
      }
      ip += 3u;
      done += 2u;
      continue;
    }
    if ((op == 0x98u)) {
      // CBW
      uint16_t v = (uint16_t)(int16_t)(int8_t)(r[0] & 0xFFu);
      r[0] = (((r[0] & 0xFFFF0000u) | (uint32_t)v));
      ip++;
      done += 2u;
      continue;
    }
    if ((op == 0x99u)) {
      // CWD
      uint16_t v = ((((r[0] & 0x8000u) != 0u) ? 0xFFFFu : 0x0000u));
      r[2] = (((r[2] & 0xFFFF0000u) | (uint32_t)v));
      ip++;
      done += 2u;
      continue;
    }
    if ((((op == 0x32u) || (op == 0x0Au)) ||
         ((op == 0x22u) || (op == 0x84u)))) {
      // XOR / OR / AND / TEST r8, r8
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t dst = (uint8_t)((modrm >> 3) & 7u);
        uint8_t src = ((modrm & 7u));
        uint8_t a = fast_rd_r8(r, dst);
        uint8_t b = fast_rd_r8(r, src);
        uint8_t v = 0u;
        if ((op == 0x32u)) {
          v = (uint8_t)(a ^ b);
          fast_wr_r8(r, dst, v);
        } else if ((op == 0x0Au)) {
          v = (uint8_t)(a | b);
          fast_wr_r8(r, dst, v);
        } else if ((op == 0x22u)) {
          v = (uint8_t)(a & b);
          fast_wr_r8(r, dst, v);
        } else {
          v = (uint8_t)(a & b);
        }
        eflags = fast_szp8(eflags, v);
        ip += 2u;
        done += 2u;
        continue;
      }
      break;
    }
    if ((((op == 0x33u) || (op == 0x0Bu)) ||
         ((op == 0x23u) || (op == 0x85u)))) {
      // XOR / OR / AND / TEST r16, r16
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t dst = (uint8_t)((modrm >> 3) & 7u);
        uint8_t src = ((modrm & 7u));
        uint16_t a = (uint16_t)(r[dst] & 0xFFFFu);
        uint16_t b = (uint16_t)(r[src] & 0xFFFFu);
        uint16_t v = 0u;
        if ((op == 0x33u)) {
          v = (uint16_t)(a ^ b);
          r[dst] = (((r[dst] & 0xFFFF0000u) | (uint32_t)v));
        } else if ((op == 0x0Bu)) {
          v = (uint16_t)(a | b);
          r[dst] = (((r[dst] & 0xFFFF0000u) | (uint32_t)v));
        } else if ((op == 0x23u)) {
          v = (uint16_t)(a & b);
          r[dst] = (((r[dst] & 0xFFFF0000u) | (uint32_t)v));
        } else {
          v = (uint16_t)(a & b);
        }
        eflags = fast_szp16(eflags, v);
        ip += 2u;
        done += 2u;
        continue;
      }
      break;
    }
    if (((op == 0x03u) || (op == 0x3Bu))) {
      // ADD / CMP r16, r16
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t dst = (uint8_t)((modrm >> 3) & 7u);
        uint8_t src = ((modrm & 7u));
        uint32_t a = ((r[dst] & 0xFFFFu));
        uint32_t b = ((r[src] & 0xFFFFu));
        if ((op == 0x03u)) {
          uint32_t res = ((a + b));
          r[dst] = (((r[dst] & 0xFFFF0000u) | (res & 0xFFFFu)));
          eflags = fast_add16_fl(eflags, a, b, res);
        } else {
          eflags = fast_sub16_fl(eflags, a, b, (a - b));
        }
        ip += 2u;
        done += 2u;
        continue;
      }
      break;
    }
    if (((op >= 0x72u) && (op <= 0x7Fu))) {
      // Jcc rel8 (72..7F: JC/JNC/JZ/JNZ/JBE/JA/JS/JNS/JP/JNP/JL/JGE/JLE/JG)
      int8_t d = (int8_t)cs_ptr[(ip + 1u)];
      bool cond = false;
      uint8_t cc = ((op & 0x0Eu));
      if ((cc == 0x02u)) {
        cond = (((eflags & CPU386_CF) != 0u));
      } else if ((cc == 0x04u)) {
        cond = (((eflags & CPU386_ZF) != 0u));
      } else if ((cc == 0x06u)) {
        cond = (((eflags & (CPU386_CF | CPU386_ZF)) != 0u));
      } else if ((cc == 0x08u)) {
        cond = (((eflags & CPU386_SF) != 0u));
      } else if ((cc == 0x0Au)) {
        cond = (((eflags & CPU386_PF) != 0u));
      } else if ((cc == 0x0Cu)) {
        cond = ((((eflags & CPU386_SF) != 0u) != ((eflags & CPU386_OF) != 0u)));
      } else {
        cond = ((((eflags & CPU386_ZF) != 0u) ||
                 (((eflags & CPU386_SF) != 0u) !=
                  ((eflags & CPU386_OF) != 0u))));
      }
      ip += 2u;
      if ((((op & 1u) == 0u) ? cond : (!cond))) {
        ip = (((ip + (uint32_t)(int32_t)d) & 0xFFFFu));
      }
      done += 3u;
      continue;
    }
    if ((op == 0xEBu)) {
      // JMP rel8
      int8_t d = (int8_t)cs_ptr[(ip + 1u)];
      ip = ((((ip + 2u) + (uint32_t)(int32_t)d) & 0xFFFFu));
      done += 3u;
      continue;
    }
    if ((op == 0xE9u)) {
      // JMP rel16
      int16_t d = (int16_t)(uint16_t)((uint16_t)cs_ptr[(ip + 1u)] |
                                      ((uint16_t)cs_ptr[(ip + 2u)] << 8));
      ip = ((((ip + 3u) + (uint32_t)(int32_t)d) & 0xFFFFu));
      done += 4u;
      continue;
    }
    if ((op == 0xE8u)) {
      // CALL rel16
      uint32_t sp = ((r[4] & 0xFFFFu));
      if ((sp >= 4u)) {
        int16_t d = (int16_t)(uint16_t)((uint16_t)cs_ptr[(ip + 1u)] |
                                        ((uint16_t)cs_ptr[(ip + 2u)] << 8));
        uint16_t ret_ip = (uint16_t)((ip + 3u) & 0xFFFFu);
        uint32_t nsp = ((sp - 2u));
        ss_ptr[nsp] = (uint8_t)(ret_ip & 0xFFu);
        ss_ptr[(nsp + 1u)] = (uint8_t)(ret_ip >> 8);
        r[4] = (((r[4] & 0xFFFF0000u) | nsp));
        ip = ((((uint32_t)ret_ip + (uint32_t)(int32_t)d) & 0xFFFFu));
        done += 5u;
        continue;
      }
      break;
    }
    if ((op == 0xC3u)) {
      // RET (near)
      uint32_t sp = ((r[4] & 0xFFFFu));
      if ((sp <= 0xFFFCu)) {
        ip = (uint32_t)((uint16_t)ss_ptr[sp] |
                        ((uint16_t)ss_ptr[(sp + 1u)] << 8));
        r[4] = (((r[4] & 0xFFFF0000u) | (sp + 2u)));
        done += 5u;
        continue;
      }
      break;
    }
    if ((op == 0xE6u)) {
      // OUT imm8, AL (0x7E / 0x7C)
      uint8_t port = cs_ptr[(ip + 1u)];
      uint8_t al = (uint8_t)(r[0] & 0xFFu);
      if ((port == 0x7Eu)) {
        if ((tidx == 0u)) {
          t0 = al;
        } else if ((tidx == 1u)) {
          t1 = al;
        } else if ((tidx == 2u)) {
          t2 = al;
        } else {
          t3 = al;
        }
        tidx = (uint8_t)((tidx + 1u) & 3u);
        ip += 2u;
        done += 4u;
        continue;
      }
      if ((port == 0x7Cu)) {
        gm = al;
        tidx = 0u;
        ip += 2u;
        done += 4u;
        continue;
      }
      break;
    }
    if ((op == 0xEEu)) {
      // OUT DX, AL (0xA46C 86 PCM FIFO / 0x7E / 0x7C GRCG)
      uint16_t port = (uint16_t)(r[2] & 0xFFFFu);
      uint8_t al = (uint8_t)(r[0] & 0xFFu);
      if ((port == 0xA46Cu)) {
        if ((((pc->opna.is_opna && ((pc->opna.pcm86_ctrl & 0x40u) == 0u)) &&
              (pc->opna.pcm86_used < PC98_PCM86_FIFO_SIZE)) &&
             (pc->opna.pcm86_fifo != NULL))) {
          pc->opna.pcm86_fifo[pc->opna.pcm86_wr] = al;
          pc->opna.pcm86_wr =
              (((pc->opna.pcm86_wr + 1u) & PC98_PCM86_FIFO_MASK));
          pc->opna.pcm86_used++;
        }
        ip++;
        done += 4u;
        continue;
      }
      if ((port == 0x7Eu)) {
        if ((tidx == 0u)) {
          t0 = al;
        } else if ((tidx == 1u)) {
          t1 = al;
        } else if ((tidx == 2u)) {
          t2 = al;
        } else {
          t3 = al;
        }
        tidx = (uint8_t)((tidx + 1u) & 3u);
        ip++;
        done += 4u;
        continue;
      }
      if ((port == 0x7Cu)) {
        gm = al;
        tidx = 0u;
        ip++;
        done += 4u;
        continue;
      }
      break;
    }
    if ((op == 0xACu)) {
      // LODSB
      uint32_t si = ((r[6] & 0xFFFFu));
      r[0] = (((r[0] & 0xFFFFFF00u) | (uint32_t)ds_ptr[si]));
      r[6] = (((r[6] & 0xFFFF0000u) | ((si + 1u) & 0xFFFFu)));
      ip++;
      done += 4u;
      continue;
    }
    if ((op == 0xADu)) {
      // LODSW
      uint32_t si = ((r[6] & 0xFFFFu));
      if ((si < 0xFFFFu)) {
        uint16_t w = (uint16_t)((uint16_t)ds_ptr[si] |
                                ((uint16_t)ds_ptr[(si + 1u)] << 8));
        r[0] = (((r[0] & 0xFFFF0000u) | (uint32_t)w));
        r[6] = (((r[6] & 0xFFFF0000u) | ((si + 2u) & 0xFFFFu)));
        ip++;
        done += 4u;
        continue;
      }
      break;
    }
    if ((op == 0xD0u)) {
      // ROR(1) / SHL(4) / SHR(5) r8, 1
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t subop = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm = ((modrm & 7u));
        uint8_t v = fast_rd_r8(r, rm);
        if ((subop == 1u)) {
          uint8_t cf = ((v & 1u));
          uint8_t res = (uint8_t)((v >> 1) | (cf << 7));
          fast_wr_r8(r, rm, res);
          uint32_t fl = ((eflags & (~(CPU386_CF | CPU386_OF))));
          if ((cf != 0u)) {
            fl |= CPU386_CF;
          }
          if (((((res >> 7) ^ (res >> 6)) & 1u) != 0u)) {
            fl |= CPU386_OF;
          }
          eflags = fl;
          ip += 2u;
          done += 2u;
          continue;
        }
        if ((subop == 4u)) {
          uint8_t cf = (((v >> 7) & 1u));
          uint8_t res = (uint8_t)(v << 1);
          fast_wr_r8(r, rm, res);
          uint32_t fl = fast_szp8(eflags, res);
          if ((cf != 0u)) {
            fl |= CPU386_CF;
          }
          if (((cf ^ ((res >> 7) & 1u)) != 0u)) {
            fl |= CPU386_OF;
          }
          eflags = fl;
          ip += 2u;
          done += 2u;
          continue;
        }
        if ((subop == 5u)) {
          uint8_t cf = ((v & 1u));
          uint8_t res = (uint8_t)(v >> 1);
          fast_wr_r8(r, rm, res);
          uint32_t fl = fast_szp8(eflags, res);
          if ((cf != 0u)) {
            fl |= CPU386_CF;
          }
          if (((v & 0x80u) != 0u)) {
            fl |= CPU386_OF;
          }
          eflags = fl;
          ip += 2u;
          done += 2u;
          continue;
        }
      }
      break;
    }
    if ((op == 0xD1u)) {
      // SHL(4) / SHR(5) r16, 1
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if ((modrm >= 0xC0u)) {
        uint8_t subop = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm = ((modrm & 7u));
        uint32_t v = ((r[rm] & 0xFFFFu));
        if ((subop == 4u)) {
          uint16_t res = (uint16_t)(v << 1);
          r[rm] = (((r[rm] & 0xFFFF0000u) | (uint32_t)res));
          uint32_t fl = fast_szp16(eflags, res);
          uint32_t cf = (((v >> 15) & 1u));
          if ((cf != 0u)) {
            fl |= CPU386_CF;
          }
          if (((cf ^ ((uint32_t)(res >> 15) & 1u)) != 0u)) {
            fl |= CPU386_OF;
          }
          eflags = fl;
          ip += 2u;
          done += 2u;
          continue;
        }
        if ((subop == 5u)) {
          uint16_t res = (uint16_t)(v >> 1);
          r[rm] = (((r[rm] & 0xFFFF0000u) | (uint32_t)res));
          uint32_t fl = fast_szp16(eflags, res);
          if (((v & 1u) != 0u)) {
            fl |= CPU386_CF;
          }
          if (((v & 0x8000u) != 0u)) {
            fl |= CPU386_OF;
          }
          eflags = fl;
          ip += 2u;
          done += 2u;
          continue;
        }
      }
      break;
    }
    if ((op == 0xFFu)) {
      // JMP r16
      uint8_t modrm = cs_ptr[(ip + 1u)];
      if (((modrm & 0xF8u) == 0xE0u)) {
        ip = ((r[(modrm & 7u)] & 0xFFFFu));
        done += 4u;
        continue;
      }
      break;
    }
    if ((op == 0xE2u)) {
      // LOOP rel8
      int8_t d = (int8_t)cs_ptr[(ip + 1u)];
      uint16_t cx = (uint16_t)((r[1] - 1u) & 0xFFFFu);
      r[1] = (((r[1] & 0xFFFF0000u) | (uint32_t)cx));
      ip += 2u;
      if ((cx != 0u)) {
        ip = (((ip + (uint32_t)(int32_t)d) & 0xFFFFu));
      }
      done += 5u;
      continue;
    }
    if ((op == 0x3Eu)) {
      // DS: MOV r8, [DS:BP+disp8] (3E 8A 46/4E/56/5E/66/6E/76/7E disp8)
      if ((cs_ptr[(ip + 1u)] == 0x8Au)) {
        uint8_t modrm = cs_ptr[(ip + 2u)];
        if (((modrm & 0xC7u) == 0x46u)) {
          uint8_t reg = (uint8_t)((modrm >> 3) & 7u);
          int8_t d = (int8_t)cs_ptr[(ip + 3u)];
          uint32_t ea = (((r[5] + (uint32_t)(int32_t)d) & 0xFFFFu));
          fast_wr_r8(r, reg, ds_ptr[ea]);
          ip += 4u;
          done += 4u;
          continue;
        }
      }
      break;
    }
    if ((op == 0x2Eu)) {
      // CS: MOV AX,[CS:disp16] / MOV DS|ES,[CS:disp16] / INC|DEC [CS:disp16] /
      //     MOV r16,[CS:BP/BX+disp16] / JMP [CS:BX+disp16]
      uint8_t op2 = cs_ptr[(ip + 1u)];
      if ((op2 == 0xA1u)) {
        uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 2u)] |
                                   ((uint16_t)cs_ptr[(ip + 3u)] << 8));
        if ((disp < 0xFFFFu)) {
          uint16_t w = (uint16_t)((uint16_t)cs_ptr[disp] |
                                  ((uint16_t)cs_ptr[(disp + 1u)] << 8));
          r[0] = (((r[0] & 0xFFFF0000u) | (uint32_t)w));
          ip += 4u;
          done += 4u;
          continue;
        }
      } else if ((op2 == 0x8Eu)) {
        uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 3u)] |
                                   ((uint16_t)cs_ptr[(ip + 4u)] << 8));
        if ((disp < 0xFFFFu)) {
          uint8_t modrm = cs_ptr[(ip + 2u)];
          uint16_t w = (uint16_t)((uint16_t)cs_ptr[disp] |
                                  ((uint16_t)cs_ptr[(disp + 1u)] << 8));
          if ((modrm == 0x1Eu)) {
            uint32_t nb = (((uint32_t)w << 4));
            if ((nb < 0x90000u)) {
              ds_sel = w;
              ds_base = nb;
              ds_ptr = ((ram + nb));
              ip += 5u;
              done += 4u;
              continue;
            }
          } else if ((modrm == 0x06u)) {
            es_sel = w;
            es_base = (((uint32_t)w << 4));
            ip += 5u;
            done += 4u;
            continue;
          }
        }
      } else if ((op2 == 0x8Bu)) {
        uint8_t modrm = cs_ptr[(ip + 2u)];
        uint8_t m = ((modrm & 0xC7u));
        if (((m == 0x86u) || (m == 0x87u))) {
          uint8_t reg = (uint8_t)((modrm >> 3) & 7u);
          uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 3u)] |
                                     ((uint16_t)cs_ptr[(ip + 4u)] << 8));
          uint32_t base_r = (((m == 0x86u) ? r[5] : r[3]));
          uint32_t ea = (((base_r + (uint32_t)disp) & 0xFFFFu));
          if ((ea < 0xFFFFu)) {
            uint16_t w = (uint16_t)((uint16_t)cs_ptr[ea] |
                                    ((uint16_t)cs_ptr[(ea + 1u)] << 8));
            r[reg] = (((r[reg] & 0xFFFF0000u) | (uint32_t)w));
            ip += 5u;
            done += 4u;
            continue;
          }
        }
      } else if ((op2 == 0xFFu)) {
        uint8_t modrm = cs_ptr[(ip + 2u)];
        if (((modrm == 0x06u) || (modrm == 0x0Eu))) {
          uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 3u)] |
                                     ((uint16_t)cs_ptr[(ip + 4u)] << 8));
          if ((disp < 0xFFFFu)) {
            uint16_t v = (uint16_t)((uint16_t)cs_ptr[disp] |
                                    ((uint16_t)cs_ptr[(disp + 1u)] << 8));
            uint32_t cf_save = ((eflags & CPU386_CF));
            if ((modrm == 0x06u)) {
              uint16_t r16 = (uint16_t)(v + 1u);
              cs_ptr[disp] = (uint8_t)(r16 & 0xFFu);
              cs_ptr[(disp + 1u)] = (uint8_t)(r16 >> 8);
              uint32_t fl = ((fast_szp16(eflags, r16) | cf_save));
              if ((r16 == 0x8000u)) {
                fl |= CPU386_OF;
              }
              if (((r16 & 0x0Fu) == 0u)) {
                fl |= CPU386_AF;
              }
              eflags = fl;
            } else {
              uint16_t r16 = (uint16_t)(v - 1u);
              cs_ptr[disp] = (uint8_t)(r16 & 0xFFu);
              cs_ptr[(disp + 1u)] = (uint8_t)(r16 >> 8);
              uint32_t fl = ((fast_szp16(eflags, r16) | cf_save));
              if ((r16 == 0x7FFFu)) {
                fl |= CPU386_OF;
              }
              if (((r16 & 0x0Fu) == 0x0Fu)) {
                fl |= CPU386_AF;
              }
              eflags = fl;
            }
            ip += 5u;
            done += 6u;
            continue;
          }
        } else if ((modrm == 0xA7u)) {
          uint16_t disp = (uint16_t)((uint16_t)cs_ptr[(ip + 3u)] |
                                     ((uint16_t)cs_ptr[(ip + 4u)] << 8));
          uint32_t ea = (((r[3] + (uint32_t)disp) & 0xFFFFu));
          if ((ea < 0xFFFFu)) {
            ip = (uint32_t)((uint16_t)cs_ptr[ea] |
                            ((uint16_t)cs_ptr[(ea + 1u)] << 8));
            done += 6u;
            continue;
          }
        }
      }
      break;
    }
    if ((op == 0x90u)) {
      ip++;
      done += 1u;
      continue;
    }
    break;
  }

  c->eip = ip;
  c->eflags = eflags;
  c->sregs[CPU386_DS] = ds_sel;
  c->seg_base[CPU386_DS] = ds_base;
  c->sregs[CPU386_ES] = es_sel;
  c->seg_base[CPU386_ES] = es_base;
  pc->vid.grcg_mode = gm;
  pc->vid.grcg_tile[0] = t0;
  pc->vid.grcg_tile[1] = t1;
  pc->vid.grcg_tile[2] = t2;
  pc->vid.grcg_tile[3] = t3;
  pc->vid.grcg_tile_idx = tidx;
  return done;
}

#if defined(__GNUC__)
__attribute__((noinline, used, section(".text.pc98_sram_fast")))
#endif
static void pc98_run_fast_sentinel(void) {}

uint32_t pc98_run_fast_size(void) {
  uintptr_t a = (((uintptr_t)pc98_run_fast & (~(uintptr_t)1u)));
  uintptr_t b = (((uintptr_t)pc98_run_fast_sentinel & (~(uintptr_t)1u)));
  if (((b > a) && ((b - a) <= 16384u))) {
    return (uint32_t)(b - a);
  }
  return 0u;
}

uint32_t pc98_run(pc98_machine_t *pc, uint32_t max_cycles) {
  uint32_t done = 0u;
  // 実機外部タイマーモード専用の最速パス（毎命令の PIT/VSYNC 分岐を省く）
  if ((pc->pit_external && pc->vsync_external)) {
    while ((done < max_cycles)) {
      if (pc->cpu.halted) {
        if (((!pc->cpu.irq_level) || ((pc->cpu.eflags & CPU386_IF) == 0u))) {
          return max_cycles;
        }
      }
      if ((!pc->vid.egc_on)) {
        uint32_t fd = g_fast_runner(pc, (max_cycles - done));
        if ((fd > 0u)) {
          if ((((pc->vid.grcg_mode & 0x80u) == 0u) != pc->gvram_direct)) {
            pc98_update_gvram_pages(pc);
          }
          done += fd;
          if ((done >= max_cycles)) {
            break;
          }
        }
      }
      uint32_t c = cpu386_step((&pc->cpu));
      if ((c == 0u)) {
        break;
      }
      done += c;
    }
    if (((!pc->opna_external) && ((pc->opna.timer_ctrl & 3u) != 0u))) {
      pc98_opna_tick(pc, done);
    }
    return done;
  }
  // PC-98 PIT クロック: 2.4576 MHz (8MHz 系)
  uint32_t rel =
      (((pc->pit_reload[0] != 0u) ? (uint32_t)pc->pit_reload[0] : 65536u));
  uint32_t pit_period =
      (uint32_t)(((uint64_t)pc->cpu_hz * (uint64_t)rel) / 2457600u);
  if ((pit_period < 4000u)) {
    pit_period = 4000u;
  }
  uint32_t vsync_period = ((pc->cpu_hz / 56u));
  while ((done < max_cycles)) {
    if (pc->cpu.halted) {
      uint32_t rem = ((max_cycles - done));
      uint32_t to_tick = (((pc->pit_cycle_accum < pit_period)
                               ? (uint32_t)(pit_period - pc->pit_cycle_accum)
                               : 1u));
      uint32_t step = (((rem < to_tick) ? rem : to_tick));
      done += step;
      if ((!pc->pit_external)) {
        pc->pit_cycle_accum += step;
        if ((pc->pit_cycle_accum >= pit_period)) {
          pc->pit_cycle_accum -= pit_period;
          pc98_raise_irq(pc, 0u);
        }
      }
      if ((!pc->vsync_external)) {
        pc->vsync_cycle_accum += step;
        if ((pc->vsync_cycle_accum >= vsync_period)) {
          pc->vsync_cycle_accum -= vsync_period;
          pc98_vsync_irq(pc);
        }
      }
      if (((!pc->cpu.irq_level) || ((pc->cpu.eflags & CPU386_IF) == 0u))) {
        break;
      }
    }
    if ((!pc->vid.egc_on)) {
      uint32_t fbudget = ((max_cycles - done));
      if (((!pc->pit_external) && (fbudget > 512u))) {
        fbudget = 512u;
      }
      uint32_t fd = g_fast_runner(pc, fbudget);
      if ((fd > 0u)) {
        if ((((pc->vid.grcg_mode & 0x80u) == 0u) != pc->gvram_direct)) {
          pc98_update_gvram_pages(pc);
        }
        done += fd;
        if ((!pc->pit_external)) {
          pc->pit_cycle_accum += fd;
          if ((pc->pit_cycle_accum >= pit_period)) {
            pc->pit_cycle_accum -= pit_period;
            pc98_raise_irq(pc, 0u);
          }
        }
        if ((!pc->vsync_external)) {
          pc->vsync_cycle_accum += fd;
          if ((pc->vsync_cycle_accum >= vsync_period)) {
            pc->vsync_cycle_accum -= vsync_period;
            pc98_vsync_irq(pc);
          }
        }
        if ((done >= max_cycles)) {
          break;
        }
      }
    }
    uint32_t c = cpu386_step((&pc->cpu));
    if ((c == 0u)) {
      break;
    }
    done += c;
    if ((!pc->pit_external)) {
      pc->pit_cycle_accum += c;
      if ((pc->pit_cycle_accum >= pit_period)) {
        pc->pit_cycle_accum -= pit_period;
        pc98_raise_irq(pc, 0u);
      }
    }
    if ((!pc->vsync_external)) {
      pc->vsync_cycle_accum += c;
      if ((pc->vsync_cycle_accum >= vsync_period)) {
        pc->vsync_cycle_accum -= vsync_period;
        pc98_vsync_irq(pc);
      }
    }
  }
  if (((!pc->opna_external) && ((pc->opna.timer_ctrl & 3u) != 0u))) {
    pc98_opna_tick(pc, done);
  }
  return done;
}
