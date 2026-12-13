// VGA エミュレーション（2026-12-06、apps/pcemu/）。
#include "vga.h"

// 標準 16 色 CGA/EGA/VGA パレット（6-bit RGB 0..63）
static const uint8_t k_vga_pal16[16][3] = {
    {0, 0, 0},    {0, 0, 42},   {0, 42, 0},   {0, 42, 42},
    {42, 0, 0},   {42, 0, 42},  {42, 21, 0},  {42, 42, 42},
    {21, 21, 21}, {21, 21, 63}, {21, 63, 21}, {21, 63, 63},
    {63, 21, 21}, {63, 21, 63}, {63, 63, 21}, {63, 63, 63}};

static void vga_init_dac(vga_state_t *v) {
  uint32_t i;
  for ((i = 0u); (i < 16u); (i++)) {
    v->dac[((i * 3u) + 0u)] = k_vga_pal16[i][0];
    v->dac[((i * 3u) + 1u)] = k_vga_pal16[i][1];
    v->dac[((i * 3u) + 2u)] = k_vga_pal16[i][2];
  }
  for ((i = 16u); (i < 32u); (i++)) {
    uint8_t g = (uint8_t)(((i - 16u) * 63u) / 15u);
    v->dac[((i * 3u) + 0u)] = g;
    v->dac[((i * 3u) + 1u)] = g;
    v->dac[((i * 3u) + 2u)] = g;
  }
  for ((i = 32u); (i < 256u); (i++)) {
    uint8_t r = (uint8_t)(((i >> 5) & 7u) * 9u);
    uint8_t g = (uint8_t)(((i >> 2) & 7u) * 9u);
    uint8_t b = (uint8_t)((i & 3u) * 21u);
    v->dac[((i * 3u) + 0u)] = r;
    v->dac[((i * 3u) + 1u)] = g;
    v->dac[((i * 3u) + 2u)] = b;
  }
}

void vga_init(vga_state_t *v, uint8_t *vram_256k) {
  uint32_t i;
  v->vram = vram_256k;
  v->misc_out = 0x67u;
  v->seq_idx = 0u;
  for ((i = 0u); (i < 8u); (i++)) {
    v->seq[i] = 0u;
  }
  v->seq[2] = 0x0Fu; // Map Mask: all 4 planes
  v->seq[4] = 0x02u;
  v->gc_idx = 0u;
  for ((i = 0u); (i < 16u); (i++)) {
    v->gc[i] = 0u;
  }
  v->gc[8] = 0xFFu; // Bit Mask: all bits
  v->crtc_idx = 0u;
  for ((i = 0u); (i < 32u); (i++)) {
    v->crtc[i] = 0u;
  }
  v->ac_idx = 0u;
  v->ac_flip = false;
  for ((i = 0u); (i < 16u); (i++)) {
    v->ac[i] = (uint8_t)i;
  }
  for ((i = 16u); (i < 32u); (i++)) {
    v->ac[i] = 0u;
  }
  v->dac_w_idx = 0u;
  v->dac_w_sub = 0u;
  v->dac_r_idx = 0u;
  v->dac_r_sub = 0u;
  for ((i = 0u); (i < 4u); (i++)) {
    v->latch[i] = 0u;
  }
  v->status1 = 0u;
  vga_init_dac(v);
  vga_set_mode(v, 0x03u, true);
}

void vga_set_mode(vga_state_t *v, uint8_t mode, bool clear_mem) {
  uint32_t i;
  v->mode = (uint8_t)(mode & 0x7Fu);
  v->active_page = 0u;
  for ((i = 0u); (i < 8u); (i++)) {
    v->cursor_x[i] = 0u;
    v->cursor_y[i] = 0u;
  }
  v->cursor_start = 6u;
  v->cursor_end = 7u;
  v->seq[2] = 0x0Fu;
  v->gc[5] = 0u;
  v->gc[8] = 0xFFu;
  if (((v->mode <= 0x03u) || (v->mode == 0x07u))) {
    v->cols = (((v->mode <= 0x01u) ? 40u : 80u));
    v->rows = 25u;
    v->gc[6] = 0x0Eu; // B8000..BFFFF
    if (clear_mem) {
      for ((i = 0u); (i < 32768u); (i += 2u)) {
        v->vram[(i + 0u)] = 0x20u;
        v->vram[(i + 1u)] = 0x07u;
      }
    }
  } else if ((v->mode == 0x13u)) {
    v->cols = 40u;
    v->rows = 25u;
    v->seq[4] = 0x0Eu; // Chain-4
    v->gc[6] = 0x05u;  // A0000..AFFFF
    if (clear_mem) {
      for ((i = 0u); (i < 65536u); (i++)) {
        v->vram[i] = 0u;
      }
    }
  } else if (((((v->mode == 0x0Du) || (v->mode == 0x0Eu)) ||
               (v->mode == 0x10u)) ||
              (v->mode == 0x12u))) {
    v->cols = (((v->mode == 0x0Du) ? 40u : 80u));
    v->rows = (((v->mode == 0x12u) ? 30u : 25u));
    v->seq[4] = 0x06u; // Planar
    v->gc[6] = 0x05u;  // A0000..AFFFF
    if (clear_mem) {
      for ((i = 0u); (i < VGA_VRAM_SIZE); (i++)) {
        v->vram[i] = 0u;
      }
    }
  } else {
    // CGA 04h / 05h / 06h
    v->cols = (((v->mode == 0x06u) ? 80u : 40u));
    v->rows = 25u;
    v->gc[6] = 0x0Eu;
    if (clear_mem) {
      for ((i = 0u); (i < 16384u); (i++)) {
        v->vram[i] = 0u;
      }
    }
  }
  v->dirty = true;
}

static inline uint32_t text_page_off(const vga_state_t *v, uint8_t page) {
  uint32_t psz = (((v->cols == 40u) ? 2048u : 4096u));
  return (((uint32_t)(page & 7u) * psz));
}

void vga_text_put_cell(vga_state_t *v, uint8_t page, uint8_t col, uint8_t row,
                       uint8_t ch, uint8_t attr) {
  uint32_t off;
  if (((col >= v->cols) || (row >= v->rows))) {
    return;
  }
  off = ((text_page_off(v, page) +
          ((((uint32_t)row * (uint32_t)v->cols) + (uint32_t)col) * 2u)));
  if (((off + 1u) < 32768u)) {
    v->vram[(off + 0u)] = ch;
    v->vram[(off + 1u)] = attr;
    v->dirty = true;
  }
}

void vga_text_get_cell(const vga_state_t *v, uint8_t page, uint8_t col,
                       uint8_t row, uint8_t *ch, uint8_t *attr) {
  uint32_t off;
  if (((col >= v->cols) || (row >= v->rows))) {
    *ch = 0x20u;
    *attr = 0x07u;
    return;
  }
  off = ((text_page_off(v, page) +
          ((((uint32_t)row * (uint32_t)v->cols) + (uint32_t)col) * 2u)));
  *ch = v->vram[(off + 0u)];
  *attr = v->vram[(off + 1u)];
}

void vga_text_scroll_up(vga_state_t *v, uint8_t page, uint8_t lines,
                        uint8_t attr, uint8_t r0, uint8_t c0, uint8_t r1,
                        uint8_t c1) {
  uint8_t r;
  uint8_t c;
  if ((r1 >= v->rows)) {
    r1 = (uint8_t)(v->rows - 1u);
  }
  if ((c1 >= v->cols)) {
    c1 = (uint8_t)(v->cols - 1u);
  }
  if (((r0 > r1) || (c0 > c1))) {
    return;
  }
  if (((lines == 0u) || (lines > (uint8_t)(r1 - r0)))) {
    for ((r = r0); (r <= r1); (r++)) {
      for ((c = c0); (c <= c1); (c++)) {
        vga_text_put_cell(v, page, c, r, 0x20u, attr);
      }
    }
    return;
  }
  for ((r = r0); (r <= r1); (r++)) {
    for ((c = c0); (c <= c1); (c++)) {
      if ((((uint16_t)r + (uint16_t)lines) <= (uint16_t)r1)) {
        uint8_t ch;
        uint8_t at;
        vga_text_get_cell(v, page, c, (uint8_t)(r + lines), (&ch), (&at));
        vga_text_put_cell(v, page, c, r, ch, at);
      } else {
        vga_text_put_cell(v, page, c, r, 0x20u, attr);
      }
    }
  }
}

void vga_text_scroll_down(vga_state_t *v, uint8_t page, uint8_t lines,
                          uint8_t attr, uint8_t r0, uint8_t c0, uint8_t r1,
                          uint8_t c1) {
  int r;
  uint8_t c;
  if ((r1 >= v->rows)) {
    r1 = (uint8_t)(v->rows - 1u);
  }
  if ((c1 >= v->cols)) {
    c1 = (uint8_t)(v->cols - 1u);
  }
  if (((r0 > r1) || (c0 > c1))) {
    return;
  }
  if (((lines == 0u) || (lines > (uint8_t)(r1 - r0)))) {
    for ((r = (int)r0); (r <= (int)r1); (r++)) {
      for ((c = c0); (c <= c1); (c++)) {
        vga_text_put_cell(v, page, c, (uint8_t)r, 0x20u, attr);
      }
    }
    return;
  }
  for ((r = (int)r1); (r >= (int)r0); (r--)) {
    for ((c = c0); (c <= c1); (c++)) {
      if (((r - (int)lines) >= (int)r0)) {
        uint8_t ch;
        uint8_t at;
        vga_text_get_cell(v, page, c, (uint8_t)(r - (int)lines), (&ch), (&at));
        vga_text_put_cell(v, page, c, (uint8_t)r, ch, at);
      } else {
        vga_text_put_cell(v, page, c, (uint8_t)r, 0x20u, attr);
      }
    }
  }
}

void vga_text_teletype(vga_state_t *v, uint8_t page, uint8_t ch, uint8_t attr) {
  uint8_t p = (uint8_t)(page & 7u);
  uint8_t x = v->cursor_x[p];
  uint8_t y = v->cursor_y[p];
  if ((ch == 0x07u)) { // BEL
    return;
  }
  if ((ch == 0x08u)) { // BS
    if ((x > 0u)) {
      x--;
    }
  } else if ((ch == 0x0Du)) { // CR
    x = 0u;
  } else if ((ch == 0x0Au)) { // LF
    y++;
  } else {
    uint8_t cur_ch;
    uint8_t cur_at;
    vga_text_get_cell(v, p, x, y, (&cur_ch), (&cur_at));
    vga_text_put_cell(v, p, x, y, ch, ((attr != 0u) ? attr : cur_at));
    x++;
    if ((x >= v->cols)) {
      x = 0u;
      y++;
    }
  }
  if ((y >= v->rows)) {
    vga_text_scroll_up(v, p, 1u, 0x07u, 0u, 0u, (uint8_t)(v->rows - 1u),
                       (uint8_t)(v->cols - 1u));
    y = (uint8_t)(v->rows - 1u);
  }
  v->cursor_x[p] = x;
  v->cursor_y[p] = y;
  v->dirty = true;
}

uint8_t vga_mem_read(vga_state_t *v, uint32_t addr) {
  if (((addr >= 0xB8000u) && (addr < 0xC0000u))) {
    return v->vram[(addr - 0xB8000u)];
  }
  if (((addr >= 0xB0000u) && (addr < 0xB8000u))) {
    return v->vram[(addr - 0xB0000u)];
  }
  if (((addr >= 0xA0000u) && (addr < 0xB0000u))) {
    uint32_t off = ((addr - 0xA0000u));
    if ((v->mode == 0x13u)) {
      return v->vram[off];
    }
    // 4 プレーン読み込み（ラッチ更新）
    for (uint32_t p = 0u; (p < 4u); (p++)) {
      v->latch[p] = v->vram[((p * 65536u) + off)];
    }
    if (((v->gc[5] & 0x08u) == 0u)) { // Read Mode 0
      return v->latch[(v->gc[4] & 3u)];
    }
    // Read Mode 1 (Color Compare)
    uint8_t res = 0xFFu;
    for (uint32_t p = 0u; (p < 4u); (p++)) {
      if ((((v->gc[7] >> p) & 1u) != 0u)) {
        uint8_t want = (((((v->gc[2] >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
        res &= (uint8_t)(~(v->latch[p] ^ want));
      }
    }
    return res;
  }
  return 0xFFu;
}

void vga_mem_write(vga_state_t *v, uint32_t addr, uint8_t val) {
  if (((addr >= 0xB8000u) && (addr < 0xC0000u))) {
    v->vram[(addr - 0xB8000u)] = val;
    v->dirty = true;
    return;
  }
  if (((addr >= 0xB0000u) && (addr < 0xB8000u))) {
    v->vram[(addr - 0xB0000u)] = val;
    v->dirty = true;
    return;
  }
  if (((addr >= 0xA0000u) && (addr < 0xB0000u))) {
    uint32_t off = ((addr - 0xA0000u));
    if ((v->mode == 0x13u)) {
      v->vram[off] = val;
      v->dirty = true;
      return;
    }
    // 4 プレーン書き込み（Write Mode 0..3）
    uint8_t wmode = (uint8_t)(v->gc[5] & 3u);
    uint8_t map_mask = (uint8_t)(v->seq[2] & 0x0Fu);
    uint8_t bit_mask = v->gc[8];
    uint8_t rot = (uint8_t)(v->gc[3] & 7u);
    uint8_t alu_op = (uint8_t)((v->gc[3] >> 3) & 3u);
    uint8_t rval =
        (((rot != 0u) ? (uint8_t)((val >> rot) | (val << (8u - rot))) : val));
    for (uint32_t p = 0u; (p < 4u); (p++)) {
      if ((((map_mask >> p) & 1u) == 0u)) {
        continue;
      }
      uint8_t out;
      if ((wmode == 1u)) {
        out = v->latch[p];
      } else {
        uint8_t src;
        uint8_t bm = bit_mask;
        if ((wmode == 0u)) {
          if ((((v->gc[1] >> p) & 1u) != 0u)) {
            src = (((((v->gc[0] >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
          } else {
            src = rval;
          }
        } else if ((wmode == 2u)) {
          src = (((((val >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
        } else { // Write Mode 3
          src = (((((v->gc[0] >> p) & 1u) != 0u) ? 0xFFu : 0x00u));
          bm = (uint8_t)(bit_mask & rval);
        }
        if ((alu_op == 1u)) {
          src &= v->latch[p];
        } else if ((alu_op == 2u)) {
          src |= v->latch[p];
        } else if ((alu_op == 3u)) {
          src ^= v->latch[p];
        }
        out = (uint8_t)((src & bm) | (v->latch[p] & (~bm)));
      }
      v->vram[((p * 65536u) + off)] = out;
    }
    v->dirty = true;
  }
}

uint8_t vga_io_read(vga_state_t *v, uint16_t port) {
  switch (port) {
  case 0x3C0:
    return v->ac_idx;
  case 0x3C1:
    return v->ac[(v->ac_idx & 0x1Fu)];
  case 0x3C4:
    return v->seq_idx;
  case 0x3C5:
    return v->seq[(v->seq_idx & 7u)];
  case 0x3C9: {
    uint8_t r = v->dac[(((uint32_t)v->dac_r_idx * 3u) + v->dac_r_sub)];
    v->dac_r_sub++;
    if ((v->dac_r_sub >= 3u)) {
      v->dac_r_sub = 0u;
      v->dac_r_idx++;
    }
    return r;
  }
  case 0x3CC:
    return v->misc_out;
  case 0x3CE:
    return v->gc_idx;
  case 0x3CF:
    return v->gc[(v->gc_idx & 0x0Fu)];
  case 0x3B4:
  case 0x3D4:
    return v->crtc_idx;
  case 0x3B5:
  case 0x3D5:
    return v->crtc[(v->crtc_idx & 0x1Fu)];
  case 0x3BA:
  case 0x3DA:
    v->ac_flip = false;
    v->status1 ^= 0x09u; // VRetrace / Display Enable トグル
    return v->status1;
  default:
    return 0xFFu;
  }
}

void vga_io_write(vga_state_t *v, uint16_t port, uint8_t val) {
  switch (port) {
  case 0x3C0:
    if ((!v->ac_flip)) {
      v->ac_idx = val;
    } else {
      v->ac[(v->ac_idx & 0x1Fu)] = val;
      v->dirty = true;
    }
    v->ac_flip = (!v->ac_flip);
    break;
  case 0x3C2:
    v->misc_out = val;
    break;
  case 0x3C4:
    v->seq_idx = val;
    break;
  case 0x3C5:
    v->seq[(v->seq_idx & 7u)] = val;
    break;
  case 0x3C7:
    v->dac_r_idx = val;
    v->dac_r_sub = 0u;
    break;
  case 0x3C8:
    v->dac_w_idx = val;
    v->dac_w_sub = 0u;
    break;
  case 0x3C9:
    v->dac[(((uint32_t)v->dac_w_idx * 3u) + v->dac_w_sub)] =
        (uint8_t)(val & 0x3Fu);
    v->dac_w_sub++;
    if ((v->dac_w_sub >= 3u)) {
      v->dac_w_sub = 0u;
      v->dac_w_idx++;
      v->dirty = true;
    }
    break;
  case 0x3CE:
    v->gc_idx = val;
    break;
  case 0x3CF:
    v->gc[(v->gc_idx & 0x0Fu)] = val;
    break;
  case 0x3B4:
  case 0x3D4:
    v->crtc_idx = val;
    break;
  case 0x3B5:
  case 0x3D5:
    v->crtc[(v->crtc_idx & 0x1Fu)] = val;
    if (((v->crtc_idx == 0x0Eu) || (v->crtc_idx == 0x0Fu))) {
      uint16_t pos = (uint16_t)(((uint16_t)v->crtc[0x0Eu] << 8) |
                                (uint16_t)v->crtc[0x0Fu]);
      if ((v->cols > 0u)) {
        v->cursor_x[v->active_page] = (uint8_t)(pos % v->cols);
        v->cursor_y[v->active_page] = (uint8_t)(pos / v->cols);
        v->dirty = true;
      }
    }
    break;
  default:
    break;
  }
}
