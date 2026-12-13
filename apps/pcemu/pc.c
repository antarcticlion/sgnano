// IBM PC/AT 互換機（386SX 仮定）マシンコア（2026-12-06、apps/pcemu/）。
#include "pc.h"
#include <stdio.h>

static uint8_t pc_mem_rd(void *ctx, uint32_t addr) {
  pc_machine_t *pc = (pc_machine_t *)ctx;
  uint32_t a =
      ((addr & (pc->a20_enabled ? pc->cpu.addr_mask : 0x000FFFFFu)));
  if ((a < 0xA0000u)) {
    return pc->ram[a];
  }
  if ((a < 0xC0000u)) {
    return vga_mem_read((&pc->vga), a);
  }
  if ((a < 0xC4000u)) {
    return pc->vga_rom[(a - 0xC0000u)];
  }
  if (((a >= 0xF0000u) && (a < 0x100000u))) {
    return pc->rom[(a - 0xF0000u)];
  }
  if ((((pc->cpu.model == CPU386_MODEL_386SX) && (a >= 0xFF0000u)) &&
       (a <= 0xFFFFFFu))) {
    // 386SX リセット時の最上位 64KB エイリアス（0xFF0000..0xFFFFFF -> ROM）
    return pc->rom[(a - 0xFF0000u)];
  }
  if ((a >= 0xFFFF0000u)) {
    // 486 / Pentium のリセットベース（0xFFFFFFF0）を ROM に結ぶ。
    return pc->rom[(a & 0xFFFFu)];
  }
  if (((a >= 0x100000u) && (a < pc->ram_size))) {
    return pc->ram[a];
  }
  return 0xFFu;
}

static void pc_mem_wr(void *ctx, uint32_t addr, uint8_t v) {
  pc_machine_t *pc = (pc_machine_t *)ctx;
  uint32_t a =
      ((addr & (pc->a20_enabled ? pc->cpu.addr_mask : 0x000FFFFFu)));
  if ((a < 0xA0000u)) {
    pc->ram[a] = v;
    return;
  }
  if ((a < 0xC0000u)) {
    vga_mem_write((&pc->vga), a, v);
    return;
  }
  if (((a >= 0x100000u) && (a < pc->ram_size))) {
    pc->ram[a] = v;
  }
}

static uint8_t pic_highest_bit(uint8_t mask) {
  for (uint8_t i = 0u; (i < 8u); (i++)) {
    if ((((mask >> i) & 1u) != 0u)) {
      return i;
    }
  }
  return 8u;
}

// 8042 の aux（PS/2 マウス）の出力を 1 バイト積む
// 8042 の出力は 1 バイト。キー・aux・応答のどれか 1 つだけを出し、
// そのバイトを出したときだけ対応する IRQ を上げる（2026-12-09）。
static void kbd_output_next(pc_machine_t *pc) {
  if ((pc->kbd_out_valid)) {
    pc->kbd_out_kind = 3u;
    pc->kbd_status |= 0x01u;
    return;
  }
  if ((pc->kbd_out_kind != 0u)) {
    return;
  }
  if ((pc->kbd_key_head != pc->kbd_key_tail)) {
    pc->kbd_out_kind = 1u;
    pc->kbd_status |= 0x01u;
    pc_raise_irq(pc, 1u);
    return;
  }
  if ((pc->kbd_aux_head != pc->kbd_aux_tail)) {
    pc->kbd_out_kind = 2u;
    pc->kbd_status |= 0x21u;
    if (((pc->kbd_config & 0x02u) != 0u)) {
      pc_raise_irq(pc, 12u);
    }
  }
}

// キー（と 8042 の ACK）を出力待ちへ積む。aux が詰まっていてもキーを先に出す。
static void kbd_out_key(pc_machine_t *pc, uint8_t sc) {
  uint8_t next = (uint8_t)((pc->kbd_key_tail + 1u) & 31u);
  if ((next != pc->kbd_key_head)) {
    pc->kbd_key_buf[pc->kbd_key_tail] = sc;
    pc->kbd_key_tail = next;
  }
  pc->kbd_last_scan = sc;
  pc->kbd_key_pending = true;
  pc->cpu.halted = false;
  if ((pc->kbd_out_kind == 2u)) {
    pc->kbd_out_kind = 1u;
    pc->kbd_status =
        (uint8_t)((pc->kbd_status & (uint8_t)(~0x20u)) | 0x01u);
    pc_raise_irq(pc, 1u);
  } else {
    kbd_output_next(pc);
  }
}

static void kbd_aux_push(pc_machine_t *pc, uint8_t v) {
  uint8_t next = (uint8_t)((pc->kbd_aux_tail + 1u) & 31u);
  if ((next != pc->kbd_aux_head)) {
    pc->kbd_aux_buf[pc->kbd_aux_tail] = v;
    pc->kbd_aux_tail = next;
    kbd_output_next(pc);
  }
}

// 溜めた移動量とボタンから PS/2 の 3 バイトを作る（ストリームモードのとき）
static void mouse_queue_packet(pc_machine_t *pc) {
  if (((!pc->mouse_stream) || (!pc->kbd_aux_enabled))) {
    return;
  }
  int32_t dx = pc->mouse_rem_x;
  int32_t dy = pc->mouse_rem_y;
  if ((((dx == 0) && (dy == 0)) &&
       (pc->mouse_buttons == pc->mouse_btn_prev))) {
    return;
  }
  pc->mouse_rem_x = 0;
  pc->mouse_rem_y = 0;
  pc->mouse_btn_prev = pc->mouse_buttons;
  if ((dx > 255)) {
    dx = 255;
  }
  if ((dx < -255)) {
    dx = -255;
  }
  if ((dy > 255)) {
    dy = 255;
  }
  if ((dy < -255)) {
    dy = -255;
  }
  int32_t ps2_dy = (-dy); // 画面の下 = PS/2 の負
  uint8_t b0 = (uint8_t)(0x08u | (pc->mouse_buttons & 0x07u));
  if ((dx < 0)) {
    b0 |= 0x10u;
  }
  if ((ps2_dy < 0)) {
    b0 |= 0x20u;
  }
  pc->stat_aux_pkt++;
  kbd_aux_push(pc, b0);
  kbd_aux_push(pc, (uint8_t)(dx & 0xFFu));
  kbd_aux_push(pc, (uint8_t)(ps2_dy & 0xFFu));
  pc_raise_irq(pc, 12u);
}

static void pic_update(pc_machine_t *pc) {
  uint8_t m_pend = (uint8_t)(pc->pic[0].irr & (~pc->pic[0].imr));
  uint8_t s_pend = (uint8_t)(pc->pic[1].irr & (~pc->pic[1].imr));
  if ((s_pend != 0u)) {
    uint8_t s_req = pic_highest_bit(s_pend);
    uint8_t s_in = pic_highest_bit(pc->pic[1].isr);
    if ((s_req < s_in)) {
      m_pend |= (uint8_t)(0x04u & (~pc->pic[0].imr));
    }
  }
  uint8_t m_req = pic_highest_bit(m_pend);
  uint8_t m_in = pic_highest_bit(pc->pic[0].isr);
  cpu386_set_irq((&pc->cpu), (m_req < m_in));
}

static uint8_t pc_int_ack(void *ctx) {
  pc_machine_t *pc = (pc_machine_t *)ctx;
  uint8_t m_pend = (uint8_t)(pc->pic[0].irr & (~pc->pic[0].imr));
  uint8_t s_pend = (uint8_t)(pc->pic[1].irr & (~pc->pic[1].imr));
  if (((s_pend != 0u) &&
       (pic_highest_bit(s_pend) < pic_highest_bit(pc->pic[1].isr)))) {
    m_pend |= (uint8_t)(0x04u & (~pc->pic[0].imr));
  }
  uint8_t i = pic_highest_bit(m_pend);
  if ((i < 8u)) {
    pc->pic[0].irr &= (uint8_t)(~(1u << i));
    pc->pic[0].isr |= (uint8_t)(1u << i);
    if (((i == 2u) && (s_pend != 0u))) {
      uint8_t j = pic_highest_bit(s_pend);
      if ((j < 8u)) {
        pc->pic[1].irr &= (uint8_t)(~(1u << j));
        pc->pic[1].isr |= (uint8_t)(1u << j);
        pic_update(pc);
        const uint8_t vec = (uint8_t)(pc->pic[1].vec_base + j);
        pc->stat_vec[vec]++;
        return vec;
      }
    }
    pic_update(pc);
    const uint8_t vec = (uint8_t)(pc->pic[0].vec_base + i);
    pc->stat_vec[vec]++;
    return vec;
  }
  const uint8_t vec = (uint8_t)(pc->pic[0].vec_base + 7u);
  pc->stat_vec[vec]++;
  return vec;
}

static uint8_t pic_rd(pc_pic_t *p, uint16_t off) {
  if ((off == 1u)) {
    return p->imr;
  }
  return (((p->read_isr != 0u) ? p->isr : p->irr));
}

static void pic_wr(pc_machine_t *pc, pc_pic_t *p, uint16_t off, uint8_t v) {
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
      uint8_t top = pic_highest_bit(p->isr);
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
  pic_update(pc);
}

static uint8_t pc_io_rd(void *ctx, uint16_t port) {
  pc_machine_t *pc = (pc_machine_t *)ctx;
  if (((port == 0x20u) || (port == 0x21u))) {
    return pic_rd((&pc->pic[0]), (uint16_t)(port & 1u));
  }
  if (((port == 0xA0u) || (port == 0xA1u))) {
    return pic_rd((&pc->pic[1]), (uint16_t)(port & 1u));
  }
  if (((port >= 0x40u) && (port <= 0x42u))) {
    uint8_t ch = (uint8_t)(port - 0x40u);
    uint8_t r;
    // 実際の PIT は 1.193182MHz で減る。VMM（*vtd）がカウンタを読んで
    // 時間を測ることがあるので、読んだ時点の値を返す。
    if (((ch == 0u) && (pc->pit_reload[0] != 0u))) {
      uint64_t ticks = ((((uint64_t)pc->pit_cycle_accum * 1193182u) /
                         (uint64_t)pc->cpu_hz));
      if ((ticks > (uint64_t)pc->pit_reload[0])) {
        ticks = (uint64_t)pc->pit_reload[0];
      }
      pc->pit_count[0] =
          ((uint16_t)((uint32_t)pc->pit_reload[0] - (uint32_t)ticks));
    }
    if ((pc->pit_latch_lo[ch] == 0u)) {
      r = (uint8_t)(pc->pit_count[ch] & 0xFFu);
      pc->pit_latch_lo[ch] = 1u;
    } else {
      r = (uint8_t)(pc->pit_count[ch] >> 8);
      pc->pit_latch_lo[ch] = 0u;
    }
    return r;
  }
  if ((port == 0x60u)) {
    if (pc->kbd_read_outport) {
      pc->kbd_read_outport = false;
      return (uint8_t)((pc->a20_enabled ? 0x02u : 0x00u));
    }
    if (pc->kbd_out_valid) {
      uint8_t v = pc->kbd_out_byte;
      pc->kbd_out_valid = false;
      pc->kbd_out_kind = 0u;
      pc->kbd_status &= (uint8_t)(~0x01u);
      kbd_output_next(pc);
      return v;
    }
    if ((pc->kbd_out_kind == 1u)) {
      pc->stat_kbd_rd++;
      uint8_t v = pc->kbd_key_buf[pc->kbd_key_head];
      pc->kbd_key_head = (uint8_t)((pc->kbd_key_head + 1u) & 31u);
      pc->kbd_key_pending = ((pc->kbd_key_head != pc->kbd_key_tail));
      pc->kbd_out_kind = 0u;
      pc->kbd_status &= (uint8_t)(~0x01u);
      kbd_output_next(pc);
      return v;
    }
    if ((pc->kbd_out_kind == 2u)) {
      uint8_t v = pc->kbd_aux_buf[pc->kbd_aux_head];
      pc->kbd_aux_head = (uint8_t)((pc->kbd_aux_head + 1u) & 31u);
      pc->stat_aux_rd++;
      pc->kbd_out_kind = 0u;
      pc->kbd_status &= (uint8_t)(~0x21u);
      kbd_output_next(pc);
      return v;
    }
    pc->kbd_status &= (uint8_t)(~0x01u);
    kbd_output_next(pc);
    return pc->kbd_last_scan;
  }
  if ((port == 0x61u)) {
    pc->port61 ^= 0x10u; // リフレッシュトグル
    return pc->port61;
  }
  if ((port == 0x64u)) {
    uint8_t st = (uint8_t)(pc->kbd_status & (uint8_t)(~0x21u));
    if ((pc->kbd_out_valid)) {
      st |= 0x01u;
    } else if ((pc->kbd_out_kind == 1u)) {
      st |= 0x01u;
    } else if ((pc->kbd_out_kind == 2u)) {
      st |= 0x21u;
    }
    return st;
  }
  if ((port == 0x71u)) {
    return pc->cmos[(pc->cmos_idx & 0x7Fu)];
  }
  if ((port == 0x92u)) {
    return ((pc->a20_enabled ? 0x02u : 0x00u));
  }
  if (((port >= 0x3B0u) && (port <= 0x3DFu))) {
    return vga_io_read((&pc->vga), port);
  }
  // 8237 DMA Ch2
  if ((port == 0x04u)) {
    uint8_t v = ((pc->dma_ff ? (uint8_t)(pc->dma2_addr >> 8)
                             : (uint8_t)(pc->dma2_addr & 0xFFu)));
    pc->dma_ff = (!pc->dma_ff);
    return v;
  }
  if ((port == 0x05u)) {
    uint8_t v = ((pc->dma_ff ? (uint8_t)(pc->dma2_cnt >> 8)
                             : (uint8_t)(pc->dma2_cnt & 0xFFu)));
    pc->dma_ff = (!pc->dma_ff);
    return v;
  }
  if ((port == 0x81u)) {
    return pc->dma2_page;
  }
  // uPD765 FDC (0x3F2 DOR, 0x3F4 MSR, 0x3F5 DATA, 0x3F7 DIR)
  if ((port == 0x3F2u)) {
    return pc->fdc_dor;
  }
  if ((port == 0x3F4u)) {
    uint8_t msr = 0x80u; // RQM=1
    if ((pc->fdc_res_pos < pc->fdc_res_len)) {
      msr |= 0x50u; // DIO=1 (FDC->CPU), CB=1
    } else if ((pc->fdc_cmd_len > 0u)) {
      msr |= 0x10u; // CB=1
    }
    return msr;
  }
  if ((port == 0x3F5u)) {
    if ((pc->fdc_res_pos < pc->fdc_res_len)) {
      uint8_t v = pc->fdc_res[(pc->fdc_res_pos++)];
      if ((pc->fdc_res_pos >= pc->fdc_res_len)) {
        pc->fdc_res_pos = 0u;
        pc->fdc_res_len = 0u;
      }
      return v;
    }
    return 0x00u;
  }
  if ((port == 0x3F7u)) {
    return 0x00u; // Disk not changed
  }
  return 0xFFu;
}

static void fdc_exec_cmd(pc_machine_t *pc) {
  uint8_t op = (uint8_t)(pc->fdc_cmd[0] & 0x1Fu);
  pc->fdc_res_pos = 0u;
  pc->fdc_res_len = 0u;
  if ((op == 0x03u)) { // SPECIFY
    return;
  }
  if ((op == 0x07u)) { // RECALIBRATE
    uint8_t drv = (uint8_t)(pc->fdc_cmd[1] & 1u);
    pc->fdc_cyl[drv] = 0u;
    pc->fdc_st0 = (uint8_t)(0x20u | drv);
    pc->fdc_irq_pending = true;
    pc_raise_irq(pc, 6u);
    return;
  }
  if ((op == 0x0Fu)) { // SEEK
    uint8_t drv = (uint8_t)(pc->fdc_cmd[1] & 1u);
    pc->fdc_cyl[drv] = pc->fdc_cmd[2];
    pc->fdc_st0 = (uint8_t)(0x20u | drv);
    pc->fdc_irq_pending = true;
    pc_raise_irq(pc, 6u);
    return;
  }
  if ((op == 0x08u)) { // SENSE INTERRUPT STATUS
    if (pc->fdc_irq_pending) {
      uint8_t drv = (uint8_t)(pc->fdc_st0 & 1u);
      pc->fdc_res[0] = pc->fdc_st0;
      pc->fdc_res[1] = pc->fdc_cyl[drv];
      pc->fdc_res_len = 2u;
      pc->fdc_irq_pending = false;
    } else {
      pc->fdc_res[0] = 0x80u; // Invalid command (no pending interrupt)
      pc->fdc_res_len = 1u;
    }
    return;
  }
  if ((op == 0x04u)) { // SENSE DRIVE STATUS
    uint8_t drv = (uint8_t)(pc->fdc_cmd[1] & 1u);
    pc->fdc_res[0] =
        (uint8_t)((0x20u | ((pc->fdc_cyl[drv] == 0u) ? 0x10u : 0u)) | drv);
    pc->fdc_res_len = 1u;
    return;
  }
  if (((op == 0x06u) || (op == 0x05u))) { // READ DATA (6) / WRITE DATA (5)
    uint8_t drv_idx = (uint8_t)(pc->fdc_cmd[1] & 1u);
    uint8_t cyl = pc->fdc_cmd[2];
    uint8_t head = pc->fdc_cmd[3];
    uint8_t sec = pc->fdc_cmd[4];
    uint8_t n_code = pc->fdc_cmd[5];
    pc_drive_t *d = (&pc->drives[drv_idx]);
    bool ok =
        ((((d->present && (sec >= 1u)) && (sec <= d->sectors_per_track)) &&
          (head < d->heads)));
    if (ok) {
      uint32_t dma_bytes = (((uint32_t)pc->dma2_cnt + 1u));
      uint32_t nsecs = (((dma_bytes + 511u) / 512u));
      uint32_t phys =
          ((((uint32_t)pc->dma2_page << 16) | (uint32_t)pc->dma2_addr));
      uint32_t lba =
          ((((((uint32_t)cyl * (uint32_t)d->heads) + (uint32_t)head) *
             (uint32_t)d->sectors_per_track) +
            (uint32_t)(sec - 1u)));
      uint8_t buf[512];
      for (uint32_t s = 0u; (s < nsecs); (s++)) {
        if (((lba + s) >= d->total_sectors)) {
          ok = false;
          break;
        }
        if ((op == 0x06u)) {
          if (((d->read_sec == 0) || (!d->read_sec(d->ctx, (lba + s), buf)))) {
            ok = false;
            break;
          }
          for (uint32_t k = 0u; (k < 512u); (k++)) {
            uint32_t dst_pa = (((phys + (s * 512u)) + k));
            if ((dst_pa < pc->ram_size)) {
              pc->ram[dst_pa] = buf[k];
            }
          }
        } else {
          if ((d->read_only || (d->write_sec == 0))) {
            ok = false;
            break;
          }
          for (uint32_t k = 0u; (k < 512u); (k++)) {
            uint32_t src_pa = (((phys + (s * 512u)) + k));
            buf[k] = (((src_pa < pc->ram_size) ? pc->ram[src_pa] : 0u));
          }
          if ((!d->write_sec(d->ctx, (lba + s), buf))) {
            ok = false;
            break;
          }
        }
        sec++;
        if ((sec > d->sectors_per_track)) {
          sec = 1u;
          head++;
          if ((head >= d->heads)) {
            head = 0u;
            cyl++;
          }
        }
      }
      pc->fdc_cyl[drv_idx] = cyl;
    }
    pc->fdc_res[0] =
        (uint8_t)(((ok ? 0x00u : 0x40u) | ((uint8_t)(head & 1u) << 2)) |
                  drv_idx);
    pc->fdc_res[1] = ((ok ? 0x00u : 0x04u));
    pc->fdc_res[2] = 0x00u;
    pc->fdc_res[3] = cyl;
    pc->fdc_res[4] = head;
    pc->fdc_res[5] = sec;
    pc->fdc_res[6] = n_code;
    pc->fdc_res_len = 7u;
    pc->fdc_irq_pending = true;
    pc_raise_irq(pc, 6u);
    return;
  }
  // 未知コマンド: ST0 = 0x80 (Invalid)
  pc->fdc_res[0] = 0x80u;
  pc->fdc_res_len = 1u;
}

static void fdc_write_data(pc_machine_t *pc, uint8_t v) {
  if ((pc->fdc_cmd_len == 0u)) {
    uint8_t op = (uint8_t)(v & 0x1Fu);
    pc->fdc_cmd[0] = v;
    pc->fdc_cmd_len = 1u;
    if ((op == 0x08u)) {
      pc->fdc_cmd_need = 1u;
    } else if (((op == 0x07u) || (op == 0x04u))) {
      pc->fdc_cmd_need = 2u;
    } else if (((op == 0x03u) || (op == 0x0Fu))) {
      pc->fdc_cmd_need = 3u;
    } else if (((op == 0x06u) || (op == 0x05u))) {
      pc->fdc_cmd_need = 9u;
    } else {
      pc->fdc_cmd_need = 1u;
    }
  } else if ((pc->fdc_cmd_len < 10u)) {
    pc->fdc_cmd[(pc->fdc_cmd_len++)] = v;
  }
  if ((pc->fdc_cmd_len >= pc->fdc_cmd_need)) {
    pc->fdc_cmd_len = 0u;
    pc->fdc_cmd_need = 0u;
    fdc_exec_cmd(pc);
  }
}

static void pc_io_wr(void *ctx, uint16_t port, uint8_t v) {
  pc_machine_t *pc = (pc_machine_t *)ctx;
  if ((port == PC_BIOS_TRAP_PORT)) {
    // F000:(1000 + vec*4) の `OUT 0xF0, AL` の直後 EIP = 1002 + vec*4
    if ((pc->cpu.sregs[CPU386_CS] == 0xF000u)) {
      if (((pc->cpu.eip >= 0x1002u) && (pc->cpu.eip < 0x1402u))) {
        uint8_t vec = (uint8_t)((pc->cpu.eip - 0x1002u) / 4u);
        pc_bios_trap(pc, vec);
      } else if ((pc->cpu.eip == 0xE082u)) {
        pc_bios_trap(pc, 0x08u);
      } else if ((pc->cpu.eip == 0xE092u)) {
        pc_bios_trap(pc, 0x09u);
      }
    }
    return;
  }
  if ((port == PC_NETDRV_TRAP_PORT)) {
    bool at_stub =
        (((pc->cpu.eip == 0x1902u) || (pc->cpu.eip == 0x192Fu)));
    if ((((pc->cpu.sregs[CPU386_CS] == 0xF000u)) && at_stub)) {
      if ((pc->net_trap)) {
        (void)pc->net_trap(pc);
      }
    }
    return;
  }
  if (((port == 0x20u) || (port == 0x21u))) {
    pic_wr(pc, (&pc->pic[0]), (uint16_t)(port & 1u), v);
    return;
  }
  if (((port == 0xA0u) || (port == 0xA1u))) {
    pic_wr(pc, (&pc->pic[1]), (uint16_t)(port & 1u), v);
    return;
  }
  if (((port >= 0x40u) && (port <= 0x42u))) {
    uint8_t ch = (uint8_t)(port - 0x40u);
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
  if ((port == 0x43u)) {
    uint8_t ch = (uint8_t)((v >> 6) & 3u);
    if ((ch < 3u)) {
      if (((v & 0x30u) != 0u)) {
        pc->pit_ctrl[ch] = v;
      }
      pc->pit_latch_lo[ch] = 0u;
    }
    return;
  }
  if ((port == 0x61u)) {
    pc->port61 = (uint8_t)(v & 0x0Fu);
    return;
  }
  if ((port == 0x64u)) {
    pc->stat_8042_cmd++;
    if ((v == 0xD1u)) {
      pc->kbd_a20_cmd = true;
    } else if ((v == 0xD0u)) {
      pc->kbd_read_outport = true;
    } else if ((v == 0x20u)) { // コンフィグ読み出し（8042 の応答）
      pc->kbd_out_byte = pc->kbd_config;
      pc->kbd_out_valid = true;
    } else if ((v == 0x60u)) { // コンフィグ書き込み
      pc->kbd_cfg_cmd = true;
    } else if ((v == 0xA8u)) { // aux 有効
      pc->kbd_aux_enabled = true;
      pc->kbd_config |= 0x02u;
    } else if ((v == 0xA7u)) { // aux 無効
      pc->kbd_aux_enabled = false;
  pc->kbd_out_valid = false;
      pc->kbd_config &= (uint8_t)(~0x02u);
    } else if ((v == 0xA9u)) { // aux テスト
      pc->kbd_out_byte = 0x00u;
      pc->kbd_out_valid = true;
    } else if ((v == 0xAAu)) { // 自己テスト
      pc->kbd_out_byte = 0x55u;
      pc->kbd_out_valid = true;
    } else if ((v == 0xABu)) { // キーボードテスト
      pc->kbd_out_byte = 0x00u;
      pc->kbd_out_valid = true;
    } else if ((v == 0xD4u)) { // aux へ送る
      pc->kbd_aux_cmd = true;
    }
    return;
  }
  if ((port == 0x60u)) {
    if (pc->kbd_cfg_cmd) { // コンフィグの値
      pc->kbd_cfg_cmd = false;
      pc->kbd_config = v;
      return;
    }
    if (pc->kbd_aux_cmd) { // aux（マウス）へのコマンド
      pc->kbd_aux_cmd = false;
      pc->stat_aux_cmd++;
      if ((pc->mouse_expect != 0u)) { // レート・解像度の引数
        if ((pc->mouse_expect == 1u)) {
          pc->mouse_rate = v;
        } else {
          pc->mouse_res = v;
        }
        pc->mouse_expect = 0u;
        kbd_aux_push(pc, 0xFAu);
        return;
      }
      if ((v == 0xFFu)) { // リセット
        pc->mouse_stream = false;
        kbd_aux_push(pc, 0xFAu);
        kbd_aux_push(pc, 0xAAu);
        kbd_aux_push(pc, 0x00u);
      } else if ((v == 0xF2u)) { // ID
        kbd_aux_push(pc, 0xFAu);
        kbd_aux_push(pc, 0x00u);
      } else if ((v == 0xF3u)) { // サンプルレート
        pc->mouse_expect = 1u;
        kbd_aux_push(pc, 0xFAu);
      } else if ((v == 0xF4u)) { // 有効（ストリーム）
        pc->mouse_stream = true;
        kbd_aux_push(pc, 0xFAu);
      } else if ((v == 0xF5u)) { // 無効
        pc->mouse_stream = false;
        kbd_aux_push(pc, 0xFAu);
      } else if ((v == 0xE8u)) { // 解像度
        pc->mouse_expect = 2u;
        kbd_aux_push(pc, 0xFAu);
      } else if (((v == 0xE6u) || (v == 0xE7u))) { // スケーリング
        pc->mouse_scale = (((v == 0xE7u) ? 2u : 1u));
        kbd_aux_push(pc, 0xFAu);
      } else if ((v == 0xEBu)) { // データ読み出し
        kbd_aux_push(pc, 0xFAu);
        mouse_queue_packet(pc);
      } else { // 再送など
        kbd_aux_push(pc, 0xFAu);
      }
      return;
    }
    if (pc->kbd_a20_cmd) {
      pc->kbd_a20_cmd = false;
      pc->a20_enabled = (((v & 0x02u) != 0u));
      pc->cpu.addr_mask = ((pc->a20_enabled ? 0x00FFFFFFu : 0x000FFFFFu));
      return;
    }
    pc->stat_kbd_cmd++;
    return;
  }
  if ((port == 0x70u)) {
    pc->cmos_idx = (uint8_t)(v & 0x7Fu);
    return;
  }
  if ((port == 0x71u)) {
    pc->cmos[(pc->cmos_idx & 0x7Fu)] = v;
    return;
  }
  if ((port == 0x92u)) {
    pc->a20_enabled = (((v & 0x02u) != 0u));
    pc->cpu.addr_mask = ((pc->a20_enabled ? 0x00FFFFFFu : 0x000FFFFFu));
    return;
  }
  if (((port >= 0x3B0u) && (port <= 0x3DFu))) {
    vga_io_write((&pc->vga), port, v);
    return;
  }
  // 8237 DMA Ch2
  if ((port == 0x04u)) {
    if ((!pc->dma_ff)) {
      pc->dma2_addr = (uint16_t)((pc->dma2_addr & 0xFF00u) | (uint16_t)v);
    } else {
      pc->dma2_addr =
          (uint16_t)((pc->dma2_addr & 0x00FFu) | ((uint16_t)v << 8));
    }
    pc->dma_ff = (!pc->dma_ff);
    return;
  }
  if ((port == 0x05u)) {
    if ((!pc->dma_ff)) {
      pc->dma2_cnt = (uint16_t)((pc->dma2_cnt & 0xFF00u) | (uint16_t)v);
    } else {
      pc->dma2_cnt = (uint16_t)((pc->dma2_cnt & 0x00FFu) | ((uint16_t)v << 8));
    }
    pc->dma_ff = (!pc->dma_ff);
    return;
  }
  if ((port == 0x0Cu)) {
    pc->dma_ff = false;
    return;
  }
  if ((port == 0x81u)) {
    pc->dma2_page = v;
    return;
  }
  // uPD765 FDC
  if ((port == 0x3F2u)) {
    uint8_t prev = pc->fdc_dor;
    pc->fdc_dor = v;
    if ((((prev & 0x04u) == 0u) && ((v & 0x04u) != 0u))) {
      pc->fdc_cmd_len = 0u;
      pc->fdc_res_len = 0u;
      pc->fdc_res_pos = 0u;
      pc->fdc_st0 = 0xC0u;
      pc->fdc_irq_pending = true;
      if (((v & 0x08u) != 0u)) {
        pc_raise_irq(pc, 6u);
      }
    }
    return;
  }
  if ((port == 0x3F5u)) {
    fdc_write_data(pc, v);
    return;
  }
}

void pc_init(pc_machine_t *pc, uint8_t *ram, uint32_t ram_size,
             uint8_t *vram_256k) {
  uint32_t i;
  pc->ram = ram;
  pc->ram_size = (((ram_size > 0x1000000u) ? 0x1000000u : ram_size));
  pc->a20_enabled = true;
  for ((i = 0u); (i < 2u); (i++)) {
    pc->pic[i].imr = 0u;
    pc->pic[i].irr = 0u;
    pc->pic[i].isr = 0u;
    pc->pic[i].vec_base = (((i == 0u) ? 0x08u : 0x70u));
    pc->pic[i].icw_step = 0u;
    pc->pic[i].icw1 = 0u;
    pc->pic[i].read_isr = 0u;
  }
  for ((i = 0u); (i < 3u); (i++)) {
    pc->pit_ctrl[i] = 0u;
    pc->pit_reload[i] = 0u;
    pc->pit_count[i] = 0u;
    pc->pit_latch_lo[i] = 0u;
  }
  pc->port61 = 0u;
  pc->cmos_idx = 0u;
  for ((i = 0u); (i < 128u); (i++)) {
    pc->cmos[i] = 0u;
  }
  pc->key_head = 0u;
  pc->key_tail = 0u;
  pc->kbd_last_scan = 0u;
  pc->kbd_status = 0x14u;
  pc->kbd_shift = 0u;
  for ((i = 0u); (i < PC_MAX_DRIVES); (i++)) {
    pc->drives[i].present = false;
    pc->drives[i].read_sec = 0;
    pc->drives[i].write_sec = 0;
  }
  pc->last_disk_err = 0u;
  pc->boot_drive = 0x00u;
  pc->time_ctx = 0;
  pc->get_time = 0;
  pc->pit_cycle_accum = 0u;
  pc->cpu_hz = 16000000u;

  vga_init((&pc->vga), vram_256k);
  cpu386_init((&pc->cpu), pc_mem_rd, pc_mem_wr, pc);
  cpu386_set_io((&pc->cpu), pc_io_rd, pc_io_wr);
  cpu386_set_int_ack((&pc->cpu), pc_int_ack);
  // 486SX を既定にする（486DX / Pentium は pc_set_cpu_model で選ぶ）。
  cpu386_set_model((&pc->cpu), CPU386_MODEL_486SX);
  pc->cpu.addr_mask = 0xFFFFFFFFu;
  // 先頭 640KB (4KB x 160 ページ) を直結して高速化
  for ((i = 0u); (i < 160u); (i++)) {
    pc->cpu.rd_page[i] = (&ram[(i * 4096u)]);
    pc->cpu.wr_page[i] = (&ram[(i * 4096u)]);
  }
  pc_bios_install_rom(pc);
}

void pc_attach_drive(pc_machine_t *pc, uint8_t bios_drv, uint32_t total_sectors,
                     bool read_only, bool (*rd)(void *, uint32_t, uint8_t *),
                     bool (*wr)(void *, uint32_t, const uint8_t *), void *ctx) {
  uint32_t idx;
  pc_drive_t *d;
  if ((bios_drv == 0x00u)) {
    idx = 0u;
  } else if ((bios_drv == 0x01u)) {
    idx = 1u;
  } else if ((bios_drv == 0x80u)) {
    idx = 2u;
  } else if ((bios_drv == 0x81u)) {
    idx = 3u;
  } else {
    return;
  }
  d = (&pc->drives[idx]);
  d->present = true;
  d->is_hd = ((bios_drv >= 0x80u));
  d->read_only = read_only;
  d->total_sectors = total_sectors;
  d->read_sec = rd;
  d->write_sec = wr;
  d->ctx = ctx;
  if ((!d->is_hd)) {
    if ((total_sectors <= 720u)) {
      d->cylinders = 40u;
      d->heads = 2u;
      d->sectors_per_track = 9u;
    } else if ((total_sectors <= 1440u)) {
      d->cylinders = 80u;
      d->heads = 2u;
      d->sectors_per_track = 9u;
    } else if ((total_sectors <= 2400u)) {
      d->cylinders = 80u;
      d->heads = 2u;
      d->sectors_per_track = 15u;
    } else if ((total_sectors <= 2880u)) {
      d->cylinders = 80u;
      d->heads = 2u;
      d->sectors_per_track = 18u;
    } else {
      d->cylinders = 80u;
      d->heads = 2u;
      d->sectors_per_track = 36u;
    }
  } else {
    d->heads = 16u;
    d->sectors_per_track = 63u;
    // 端数のシリンダも 1 本として数える。切り捨てると、最後の部分シリンダに
    // かかる区画（終端 CHS が最終シリンダを指すもの）が「illegal partition
    // table」になる（FreeDOS/V の古いカーネルで実際に起きた）。
    uint32_t cyls = (((total_sectors + ((16u * 63u) - 1u)) / (16u * 63u)));
    if ((cyls == 0u)) {
      cyls = 1u;
    }
    if ((cyls > 1024u)) {
      cyls = 1024u;
    }
    d->cylinders = (uint16_t)cyls;
  }
}

void pc_reset(pc_machine_t *pc, uint8_t boot_drive) {
  pc->boot_drive = boot_drive;
  pc->key_head = 0u;
  pc->key_tail = 0u;
  pc->pit_cycle_accum = 0u;
  vga_set_mode((&pc->vga), 0x03u, true);
  cpu386_reset((&pc->cpu));
  if ((pc->cpu.model == CPU386_MODEL_386SX)) {
    // 386SX は 24-bit 空間で、リセットベースは 0xFF0000。
    pc->cpu.seg_base[CPU386_CS] = 0x00FF0000u;
    pc->cpu.addr_mask = 0x00FFFFFFu;
  } else {
    // 486 / Pentium は 32-bit 空間で、リセットベースは 0xFFFF0000。
    pc->cpu.seg_base[CPU386_CS] = 0xFFFF0000u;
    pc->cpu.addr_mask = 0xFFFFFFFFu;
  }
  pc_bios_init_bda(pc);
  pc->mouse_present = true;
  pc->mouse_visible = true;
  pc->mouse_x = 320;
  pc->mouse_y = 240;
  pc->mouse_dx = 0;
  pc->mouse_dy = 0;
  pc->mouse_buttons = 0u;
  pc->mouse_prev_buttons = 0u;
  pc->mouse_press = 0u;
  pc->mouse_release = 0u;
  pc->mouse_xmin = 0;
  pc->mouse_xmax = 639;
  pc->mouse_ymin = 0;
  pc->mouse_ymax = 479;
  pc->mouse_ratio_x = 8u;
  pc->mouse_ratio_y = 8u;
  pc->mouse_thresh_x = 64u;
  pc->mouse_thresh_y = 64u;
  pc->kbd_config = 0x45u; // kbd IRQ・システム・変換あり
  pc->kbd_aux_head = 0u;
  pc->kbd_aux_tail = 0u;
  pc->kbd_aux_cmd = false;
  pc->kbd_cfg_cmd = false;
  pc->kbd_aux_enabled = false;
  pc->kbd_out_valid = false;
  pc->kbd_key_pending = false;
  pc->kbd_key_head = 0u;
  pc->kbd_key_tail = 0u;
  pc->kbd_out_kind = 0u;
  pc->kbd_cmd = 0u;
  pc->kbd_leds = 0u;
  pc->kbd_scancode_set = 1u;
  pc->kbd_typematic = 0u;
  pc->mouse_stream = false;
  pc->mouse_expect = 0u;
  pc->mouse_rate = 100u;
  pc->mouse_res = 2u;
  pc->mouse_scale = 1u;
  pc->mouse_rem_x = 0;
  pc->mouse_rem_y = 0;
  pc->mouse_btn_prev = 0u;
}

void pc_set_cpu_model(pc_machine_t *pc, uint32_t model) {
  cpu386_set_model((&pc->cpu), model);
  if ((model == CPU386_MODEL_386SX)) {
    pc->cpu.addr_mask = 0x00FFFFFFu;
  } else {
    pc->cpu.addr_mask = 0xFFFFFFFFu;
  }
}

void pc_push_key(pc_machine_t *pc, uint8_t scancode, uint8_t ascii) {
  if (((scancode & 0x80u) == 0u)) {
    // ゲストが INT 09h を自前のハンドラに差し替えているときは、そのハンドラが
    // ポート 0x60 から読んだキーを BIOS のキー・バッファ（0040:001A）へ入れる。
    // こちらでも入れると同じキーが 2 回になる（2026-12-09、DOS/V 6.2V の
    // プロンプトで、どのキーも 2 文字になった）。INT 09h が BIOS の入口
    // （F000:E090）のままのときだけ、こちらで入れる。
    const uint16_t int9_off = (uint16_t)((uint16_t)pc->ram[0x0024u] |
                                         ((uint16_t)pc->ram[0x0025u] << 8));
    const uint16_t int9_seg = (uint16_t)((uint16_t)pc->ram[0x0026u] |
                                         ((uint16_t)pc->ram[0x0027u] << 8));
    if (((int9_off == 0xE090u) && (int9_seg == 0xF000u))) {
      uint16_t start = (uint16_t)((uint16_t)pc->ram[0x0480u] |
                                  ((uint16_t)pc->ram[0x0481u] << 8));
      uint16_t end = (uint16_t)((uint16_t)pc->ram[0x0482u] |
                                ((uint16_t)pc->ram[0x0483u] << 8));
      uint16_t head = (uint16_t)((uint16_t)pc->ram[0x041Au] |
                                 ((uint16_t)pc->ram[0x041Bu] << 8));
      uint16_t tail = (uint16_t)((uint16_t)pc->ram[0x041Cu] |
                                 ((uint16_t)pc->ram[0x041Du] << 8));
      if ((((start < 0x1Eu) || (end <= start)) || (end > 0x100u))) {
        start = 0x1Eu;
        end = 0x3Eu;
        head = 0x1Eu;
        tail = 0x1Eu;
      }
      uint16_t next = (uint16_t)(tail + 2u);
      if ((next >= end)) {
        next = start;
      }
      if ((next != head)) {
        pc->ram[(0x0400u + tail)] = ascii;
        pc->ram[((0x0400u + tail) + 1u)] = scancode;
        pc->ram[0x041Cu] = (uint8_t)(next & 0xFFu);
        pc->ram[0x041Du] = (uint8_t)(next >> 8);
      }
    }
    uint8_t qnext = (uint8_t)((pc->key_tail + 1u) & 31u);
    if ((qnext != pc->key_head)) {
      pc->key_q[pc->key_tail] =
          (uint16_t)(((uint16_t)scancode << 8) | (uint16_t)ascii);
      pc->key_tail = qnext;
    }
  }
  kbd_out_key(pc, scancode);
}

void pc_set_shift(pc_machine_t *pc, uint8_t shift_flags) {
  pc->kbd_shift = shift_flags;
  pc->ram[0x0417u] = shift_flags;
}

// マウスの移動量とボタンを PC 側へ反映する（sgx->mouse の差分を渡す）
void pc_mouse_update(pc_machine_t *pc, int32_t dx, int32_t dy,
                     uint8_t buttons) {
  int32_t prev_x = pc->mouse_x;
  int32_t prev_y = pc->mouse_y;
  uint8_t press;
  uint8_t release;
  uint8_t ev = 0u;
  pc->mouse_dx += dx;
  pc->mouse_dy += dy;
  pc->mouse_x += dx;
  pc->mouse_y += dy;
  if ((pc->mouse_x < pc->mouse_xmin)) {
    pc->mouse_x = pc->mouse_xmin;
  }
  if ((pc->mouse_x > pc->mouse_xmax)) {
    pc->mouse_x = pc->mouse_xmax;
  }
  if ((pc->mouse_y < pc->mouse_ymin)) {
    pc->mouse_y = pc->mouse_ymin;
  }
  if ((pc->mouse_y > pc->mouse_ymax)) {
    pc->mouse_y = pc->mouse_ymax;
  }
  press = (uint8_t)(buttons & (~pc->mouse_prev_buttons));
  release = (uint8_t)((~buttons) & pc->mouse_prev_buttons);
  if (((dx != 0) || (dy != 0))) {
    ev |= 0x01u; // 移動
  }
  if (((press & 0x01u) != 0u)) {
    ev |= 0x02u; // 左を押した
  }
  if (((release & 0x01u) != 0u)) {
    ev |= 0x04u; // 左を離した
  }
  if (((press & 0x02u) != 0u)) {
    ev |= 0x08u; // 右を押した
  }
  if (((release & 0x02u) != 0u)) {
    ev |= 0x10u; // 右を離した
  }
  if (((press & 0x04u) != 0u)) {
    ev |= 0x20u; // 中を押した
  }
  if (((release & 0x04u) != 0u)) {
    ev |= 0x40u; // 中を離した
  }
  pc->mouse_prev_buttons = pc->mouse_buttons;
  pc->mouse_buttons = buttons;
  pc->mouse_press = press;
  pc->mouse_release = release;
  // PS/2 マウスのパケット用にためる
  pc->mouse_rem_x += dx;
  pc->mouse_rem_y += dy;
  mouse_queue_packet(pc);
  // ユーザー定義サブルーチン（INT 33h AX=0x0C）があれば呼ぶ
  if ((((pc->mouse_sub_seg != 0u) || (pc->mouse_sub_off != 0u)) &&
       (ev != 0u))) {
    pc->mouse_call_pending = true;
    pc->mouse_call_events = ev;
    pc->mouse_call_prev_x = prev_x;
    pc->mouse_call_prev_y = prev_y;
  }
}

void pc_raise_irq(pc_machine_t *pc, uint8_t irq) {
  pc->stat_irq[(irq & 15u)]++;
  if ((irq < 8u)) {
    pc->pic[0].irr |= (uint8_t)(1u << irq);
  } else if ((irq < 16u)) {
    pc->pic[1].irr |= (uint8_t)(1u << (irq - 8u));
  }
  pic_update(pc);
}

uint32_t pc_run(pc_machine_t *pc, uint32_t max_cycles) {
  uint32_t done = 0u;
  uint32_t rel =
      (((pc->pit_reload[0] != 0u) ? (uint32_t)pc->pit_reload[0] : 65536u));
  uint32_t pit_period =
      (uint32_t)(((uint64_t)pc->cpu_hz * (uint64_t)rel) / 1193182u);
  if ((pit_period < 2000u)) {
    pit_period = 2000u;
  }
  while ((done < max_cycles)) {
    if (pc->cpu.halted) {
      // HLT 中もタイマーを進め、割り込み許可なら次の 18.2Hz tick で起こす
      uint32_t rem = ((max_cycles - done));
      uint32_t to_tick = (((pc->pit_cycle_accum < pit_period)
                               ? (uint32_t)(pit_period - pc->pit_cycle_accum)
                               : 1u));
      uint32_t step = (((rem < to_tick) ? rem : to_tick));
      done += step;
      pc->pit_cycle_accum += step;
      if ((pc->pit_cycle_accum >= pit_period)) {
        pc->pit_cycle_accum -= pit_period;
        pc_raise_irq(pc, 0u);
      }
      if (((!pc->cpu.irq_level) || ((pc->cpu.eflags & CPU386_IF) == 0u))) {
        break;
      }
    }
    if (((pc->cpu.stop_pc_en) &&
         (((pc->cpu.seg_base[CPU386_CS] + pc->cpu.eip) ==
           pc->cpu.stop_pc)))) {
      break;
    }
    // INT 33h のユーザー定義サブルーチン（マウス）を注入する
    if (pc->mouse_call_pending) {
      pc->mouse_call_pending = false;
      if (cpu386_inject_far_call((&pc->cpu), pc->mouse_sub_seg,
                                 (uint32_t)pc->mouse_sub_off,
                                 pc->cpu.sregs[CPU386_CS], pc->cpu.eip)) {
        pc->cpu.regs[CPU386_EAX] = (uint32_t)pc->mouse_call_events;
        pc->cpu.regs[CPU386_EBX] = (uint32_t)pc->mouse_buttons;
        pc->cpu.regs[CPU386_ECX] = (uint32_t)pc->mouse_x;
        pc->cpu.regs[CPU386_EDX] = (uint32_t)pc->mouse_y;
        pc->cpu.regs[CPU386_ESI] = (uint32_t)pc->mouse_call_prev_x;
        pc->cpu.regs[CPU386_EDI] = (uint32_t)pc->mouse_call_prev_y;
#ifdef PCEMU_DEBUG
        {
          static uint32_t okc;
          if ((okc < 20u)) {
            okc++;
            fprintf(stderr, "MCLR ok ev=%02X sel=%04X off=%04X\n",
                    (unsigned)pc->mouse_call_events,
                    (unsigned)pc->mouse_sub_seg,
                    (unsigned)pc->mouse_sub_off);
            fflush(stderr);
          }
        }
#endif
      } else {
#ifdef PCEMU_DEBUG
        static uint32_t ngc;
        if ((ngc < 10u)) {
          ngc++;
          fprintf(stderr, "MCLR ng sel=%04X off=%04X\n",
                  (unsigned)pc->mouse_sub_seg, (unsigned)pc->mouse_sub_off);
          fflush(stderr);
        }
#endif
      }
    }
    uint32_t c = cpu386_step((&pc->cpu));
    if ((c == 0u)) {
      break;
    }
    done += c;
    pc->pit_cycle_accum += c;
    if ((pc->pit_cycle_accum >= pit_period)) {
      pc->pit_cycle_accum -= pit_period;
      pc_raise_irq(pc, 0u);
    }
  }
  return done;
}
