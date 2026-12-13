// NEC PC-9801SX 互換 自前最小 HLE BIOS（2026-12-06、apps/pc98emu/）
// 外部 BIOS ROM や GPL/LGPL 部品を使わず、F800:1000+vec*4 の OUT 0xF0, AL; IRET
// トラップ経由で IPL・INT 18h/1Bh/1Ch/1Fh を処理する。
#include "pc98.h"
#include <stdio.h>
#include <string.h>

static inline uint16_t get_ax(const pc98_machine_t *pc) {
  return (uint16_t)(pc->cpu.regs[CPU386_EAX] & 0xFFFFu);
}

static inline uint8_t get_al(const pc98_machine_t *pc) {
  return (uint8_t)(pc->cpu.regs[CPU386_EAX] & 0xFFu);
}

static inline uint8_t get_ah(const pc98_machine_t *pc) {
  return (uint8_t)((pc->cpu.regs[CPU386_EAX] >> 8) & 0xFFu);
}

static inline void set_ax(pc98_machine_t *pc, uint16_t v) {
  pc->cpu.regs[CPU386_EAX] =
      (((pc->cpu.regs[CPU386_EAX] & 0xFFFF0000u) | (uint32_t)v));
}

static inline void set_al(pc98_machine_t *pc, uint8_t v) {
  pc->cpu.regs[CPU386_EAX] =
      (((pc->cpu.regs[CPU386_EAX] & 0xFFFFFF00u) | (uint32_t)v));
}

static inline void set_ah(pc98_machine_t *pc, uint8_t v) {
  pc->cpu.regs[CPU386_EAX] =
      (((pc->cpu.regs[CPU386_EAX] & 0xFFFF00FFu) | ((uint32_t)v << 8)));
}

static inline uint16_t get_r16(const pc98_machine_t *pc, int r) {
  return (uint16_t)(pc->cpu.regs[r] & 0xFFFFu);
}

static inline void set_r16(pc98_machine_t *pc, int r, uint16_t v) {
  pc->cpu.regs[r] = (((pc->cpu.regs[r] & 0xFFFF0000u) | (uint32_t)v));
}

static void set_iret_flag(pc98_machine_t *pc, uint16_t mask, bool on) {
  uint32_t sp_lin =
      ((pc->cpu.seg_base[CPU386_SS] + (pc->cpu.regs[CPU386_ESP] & 0xFFFFu)));
  uint32_t fl_lin = ((sp_lin + 4u));
  uint16_t f =
      (uint16_t)((uint16_t)cpu386_rd_lin((&pc->cpu), fl_lin) |
                 ((uint16_t)cpu386_rd_lin((&pc->cpu), (fl_lin + 1u)) << 8));
  if (on) {
    f |= mask;
  } else {
    f = (uint16_t)(f & (~mask));
  }
  cpu386_wr_lin((&pc->cpu), fl_lin, (uint8_t)(f & 0xFFu));
  cpu386_wr_lin((&pc->cpu), (fl_lin + 1u), (uint8_t)(f >> 8));
}

static uint8_t to_bcd(uint8_t v) {
  return (uint8_t)(((v / 10u) << 4) | (v % 10u));
}

void pc98_bios_install_rom(pc98_machine_t *pc) {
  // pc->rom[0..98303] は 0xE8000..0xFFFFF（F800:0000 はオフセット 0x10000）
  memset(pc->rom, 0xCF, PC98_BIOS_ROM_SIZE); // IRET で埋める
  // F800:1000 + vec*4 (rom offset 0x11000 + vec*4)
  for (uint32_t i = 0u; (i < 256u); (i++)) {
    uint32_t off = ((0x11000u + (i * 4u)));
    pc->rom[(off + 0u)] = 0xE6u;
    pc->rom[(off + 1u)] = (uint8_t)PC98_BIOS_TRAP_PORT;
    pc->rom[(off + 2u)] = 0xCFu;
    pc->rom[(off + 3u)] = 0x90u;
  }
  // F800:1900 / F800:1910 (rom 0x11900 / 0x11910): IRQ0/IRQ1 の EOI スタブ
  //   OUT 0xF0,AL (trap); PUSH AX; MOV AL,20h; OUT 00h,AL; POP AX; IRET
  // V86 の Windows が PIC の EOI を観測できるよう、実機 BIOS と同じく
  // x86 命令で OUT 00h,20h を発行する。
  static const uint8_t k_eoi_stub[] = {
      0xE6u, (uint8_t)PC98_BIOS_TRAP_PORT, // OUT 0xF0, AL
      0x50u,                               // PUSH AX
      0xB0u, 0x20u,                        // MOV AL, 20h
      0xE6u, 0x00u,                        // OUT 00h, AL
      0x58u,                               // POP AX
      0xCFu,                               // IRET
  };
  memcpy((pc->rom + 0x11900u), k_eoi_stub, sizeof(k_eoi_stub));
  memcpy((pc->rom + 0x11910u), k_eoi_stub, sizeof(k_eoi_stub));
  // F800:1800 (rom 0x11800): ネットワークドライブ INT 2Fh トラップ
  pc->rom[0x11800u] = 0xE6u;
  pc->rom[0x11801u] = (uint8_t)PC98_NETDRV_TRAP_PORT;
  pc->rom[0x11802u] = 0xCFu;
  // F800:1810 (rom 0x11810): DOS 起動直後に自動実行する CDS/SDA 取得スタブ
  //   PUSH AX..ES / MOV AH,52h; INT 21h / PUSH ES; PUSH BX /
  //   MOV AX,5D06h; INT 21h / POP BX; POP ES / MOV AX,FF00h; OUT 0xF1,AL /
  //   POP ES..AX / IRET
  static const uint8_t k_mount_stub[] = {
      0x50u, 0x53u, 0x51u, 0x52u, 0x56u, 0x57u, 0x1Eu, 0x06u, // PUSH regs
      0xB4u, 0x52u, 0xCDu, 0x21u,                             // INT 21h AH=52h
      0x06u, 0x53u,                                           // PUSH ES; BX
      0xB8u, 0x06u, 0x5Du, 0xCDu, 0x21u,                      // INT 21h AX=5D06
      0x5Bu, 0x07u,                                           // POP BX; ES
      0xB8u, 0x00u, 0xFFu, 0xE6u, 0xF1u,                      // OUT 0xF1, AL
      0x07u, 0x1Fu, 0x5Fu, 0x5Eu, 0x5Au, 0x59u, 0x5Bu, 0x58u, // POP regs
      0xCFu,                                                  // IRET
  };
  memcpy((pc->rom + 0x11810u), k_mount_stub, sizeof(k_mount_stub));
  // F800:605B (rom offset 0x1605B = 0xFE05B): STI; INT 19h (IPL); HLT; JMP -2
  pc->rom[0x1605Bu] = 0xFBu;
  pc->rom[0x1605Cu] = 0xCDu;
  pc->rom[0x1605Du] = 0x19u;
  pc->rom[0x1605Eu] = 0xF4u;
  pc->rom[0x1605Fu] = 0xEBu;
  pc->rom[0x16060u] = 0xFEu;
  // FFFF:0000 (rom offset 0x17FF0 = 0xFFFF0): JMP FAR F800:605B
  pc->rom[0x17FF0u] = 0xEAu;
  pc->rom[0x17FF1u] = 0x5Bu;
  pc->rom[0x17FF2u] = 0x60u;
  pc->rom[0x17FF3u] = 0x00u;
  pc->rom[0x17FF4u] = 0xF8u;
}

void pc98_bios_init_work(pc98_machine_t *pc) {
  // IVT (0000:0000..03FF) -> F800:(1000 + vec*4)
  for (uint32_t i = 0u; (i < 256u); (i++)) {
    uint16_t off = (uint16_t)(0x1000u + (i * 4u));
    pc->ram[((i * 4u) + 0u)] = (uint8_t)(off & 0xFFu);
    pc->ram[((i * 4u) + 1u)] = (uint8_t)(off >> 8);
    pc->ram[((i * 4u) + 2u)] = 0x00u;
    pc->ram[((i * 4u) + 3u)] = 0xF8u;
  }
  // IVT[0x08]/[0x09] -> F800:1900/1910 (EOI スタブ)
  pc->ram[((0x08u * 4u) + 0u)] = 0x00u;
  pc->ram[((0x08u * 4u) + 1u)] = 0x19u;
  pc->ram[((0x08u * 4u) + 2u)] = 0x00u;
  pc->ram[((0x08u * 4u) + 3u)] = 0xF8u;
  pc->ram[((0x09u * 4u) + 0u)] = 0x10u;
  pc->ram[((0x09u * 4u) + 1u)] = 0x19u;
  pc->ram[((0x09u * 4u) + 2u)] = 0x00u;
  pc->ram[((0x09u * 4u) + 3u)] = 0xF8u;
  // PC-98 BIOS ワークエリア (0000:0400..05FF)
  memset((pc->ram + 0x0400u), 0, 0x0200u);
  // 0000:0401: 拡張メモリサイズ (1MB 超の 128KB 単位)
  uint32_t ext128 = (((pc->ram_size > 0x100000u)
                          ? ((pc->ram_size - 0x100000u) / 0x20000u)
                          : 0u));
  if ((ext128 > 120u)) {
    ext128 = 120u;
  }
  pc->ram[0x0401u] = (uint8_t)ext128;
  // 0000:0500: システムフラグ (bit5=8MHz系, bit6=PC-9801VX/SX 相当)
  pc->ram[0x0500u] = 0x62u;
  // 0000:0501: メモリサイズ 4 (640KB) + 通常 CRT (bit3=0)
  pc->ram[0x0501u] = 0x04u;
  // 0000:0524..0528: PC-98 キーボードリングバッファ (0502..0521)
  pc->ram[0x0524u] = 0x02u;
  pc->ram[0x0525u] = 0x05u;
  pc->ram[0x0526u] = 0x02u;
  pc->ram[0x0527u] = 0x05u;
  pc->ram[0x0528u] = 0x00u;
  // 0000:053C: CRT モード (80x25)
  pc->ram[0x053Cu] = 0x00u;
  // 0000:054C: GDC / EGC フラグ (bit6=EGC 搭載)
  pc->ram[0x054Cu] = 0x40u;
  // 0000:055C..055D: ディスク装備フラグ (bit0=FD0 1MB 2HD)
  uint16_t eq = 0u;
  if (pc->drives[0].present) {
    eq |= 0x0001u;
  }
  if (pc->drives[1].present) {
    eq |= 0x0002u;
  }
  if (pc->drives[2].present) {
    eq |= 0x0100u;
  }
  if (pc->drives[3].present) {
    eq |= 0x0200u;
  }
  pc->ram[0x055Cu] = (uint8_t)(eq & 0xFFu);
  pc->ram[0x055Du] = (uint8_t)(eq >> 8);
  // 0000:0584: ブートデバイスの DA/UA
  pc->ram[0x0584u] = pc->boot_daua;
}

static pc98_drive_t *find_drive98(pc98_machine_t *pc, uint8_t daua) {
  uint8_t kind = (uint8_t)(daua & 0xF0u);
  uint8_t unit = (uint8_t)(daua & 0x0Fu);
  if (((((kind == 0x90u) || (kind == 0x30u)) || (kind == 0x10u)) ||
       (kind == 0x70u))) {
    if ((unit < 2u)) {
      return (&pc->drives[unit]);
    }
  } else if ((kind == 0x80u)) {
    if ((unit < 2u)) {
      return (&pc->drives[(2u + unit)]);
    }
  } else if ((kind == 0x00u)) {
    // NEC 固定ディスク起動メニューは、AH=84h の AL を 0x7F でマスクした
    // 値（HDD は 0x00、FDD は 0x10）を読み出しの DA/UA に使う。
    if (((unit < 2u) && pc->drives[(2u + unit)].present)) {
      return (&pc->drives[(2u + unit)]);
    }
  } else if ((kind == 0x10u)) {
    if (((unit < 2u) && pc->drives[unit].present)) {
      return (&pc->drives[unit]);
    }
  }
  return 0;
}

static void bios98_ipl(pc98_machine_t *pc) {
  pc98_drive_t *drv = find_drive98(pc, pc->boot_daua);
  uint8_t buf[1024];
  if ((((!drv) || (!drv->present)) || (!drv->read_sec))) {
    const char *msg = "PC-98: No bootable disk.\r\n";
    for (int i = 0; (msg[i] != '\0'); (i++)) {
      pc98_tvram_putc((&pc->vid), (uint8_t)msg[i], 0xE1u);
    }
    pc->cpu.halted = true;
    return;
  }
  memset(buf, 0, sizeof(buf));
  if (drv->is_hd) {
    // PC-98 SASI/IDE HDD IPL: 先頭 1024B を 1FC0:0000 へロード
    uint32_t nsec = (((drv->sec_size == 256u) ? 4u : 2u));
    for (uint32_t s = 0u; (s < nsec); (s++)) {
      if ((!drv->read_sec(drv->ctx, s, (buf + (s * (uint32_t)drv->sec_size)),
                          drv->sec_size))) {
        pc->cpu.halted = true;
        return;
      }
    }
    memcpy((pc->ram + 0x1FC00u), buf, 1024u);
    pc->cpu.sregs[CPU386_CS] = 0x1FC0u;
    pc->cpu.seg_base[CPU386_CS] = 0x1FC00u;
  } else if ((drv->sec_size == 1024u)) {
    if ((!drv->read_sec(drv->ctx, 0u, buf, 1024u))) {
      pc->cpu.halted = true;
      return;
    }
    memcpy((pc->ram + 0x1FC00u), buf, 1024u);
    pc->cpu.sregs[CPU386_CS] = 0x1FC0u;
    pc->cpu.seg_base[CPU386_CS] = 0x1FC00u;
  } else {
    // 1.44MB / 512B セクタ: セクタ 0 を 1FE0:0000 へ
    if ((!drv->read_sec(drv->ctx, 0u, buf, 512u))) {
      pc->cpu.halted = true;
      return;
    }
    memcpy((pc->ram + 0x1FE00u), buf, 512u);
    pc->cpu.sregs[CPU386_CS] = 0x1FE0u;
    pc->cpu.seg_base[CPU386_CS] = 0x1FE00u;
  }
  pc->ram[0x0584u] = pc->boot_daua;
  pc->cpu.sregs[CPU386_DS] = 0x0000u;
  pc->cpu.seg_base[CPU386_DS] = 0x00000u;
  pc->cpu.sregs[CPU386_ES] = 0x0000u;
  pc->cpu.seg_base[CPU386_ES] = 0x00000u;
  pc->cpu.sregs[CPU386_SS] = 0x0000u;
  pc->cpu.seg_base[CPU386_SS] = 0x00000u;
  pc->cpu.regs[CPU386_ESP] = 0x0400u;
  pc->cpu.regs[CPU386_EAX] = 0u;
  pc->cpu.regs[CPU386_EDX] = (uint32_t)pc->boot_daua;
  pc->cpu.eip = 0x0000u;
  pc->cpu.eflags |= CPU386_IF;
}

static void bios98_int18(pc98_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  uint8_t al = get_al(pc);
  uint16_t dx = get_r16(pc, CPU386_EDX);
  switch (ah) {
  case 0x00: { // キー入力待ち
    // DOS 起動完了後の初回キー待ちでネットワークドライブを自動マウント
    if ((pc->net_want_mount && (!pc->net_mounted))) {
      uint16_t i21_seg = (uint16_t)(((uint16_t)pc->ram[((0x21u * 4u) + 2u)] |
                                     ((uint16_t)pc->ram[((0x21u * 4u) + 3u)]
                                      << 8)));
      if (((i21_seg != 0u) && (i21_seg < 0xC000u))) {
        // IRET フレームを再利用せず、現在の INT 18h 呼び出しを再実行させるため
        // F800:1810 へ割り込みスタックを積んでジャンプする
        pc->net_mounted = true;
        uint16_t sp = (uint16_t)((pc->cpu.regs[CPU386_ESP] - 6u) & 0xFFFFu);
        pc->cpu.regs[CPU386_ESP] =
            (((pc->cpu.regs[CPU386_ESP] & 0xFFFF0000u) | (uint32_t)sp));
        uint32_t sp_lin = ((pc->cpu.seg_base[CPU386_SS] + (uint32_t)sp));
        uint16_t ret_ip = (uint16_t)((pc->cpu.eip - 2u) & 0xFFFFu);
        uint16_t ret_cs = pc->cpu.sregs[CPU386_CS];
        uint16_t ret_fl = (uint16_t)(pc->cpu.eflags & 0xFFFFu);
        cpu386_wr_lin((&pc->cpu), (sp_lin + 0u), (uint8_t)(ret_ip & 0xFFu));
        cpu386_wr_lin((&pc->cpu), (sp_lin + 1u), (uint8_t)(ret_ip >> 8));
        cpu386_wr_lin((&pc->cpu), (sp_lin + 2u), (uint8_t)(ret_cs & 0xFFu));
        cpu386_wr_lin((&pc->cpu), (sp_lin + 3u), (uint8_t)(ret_cs >> 8));
        cpu386_wr_lin((&pc->cpu), (sp_lin + 4u), (uint8_t)(ret_fl & 0xFFu));
        cpu386_wr_lin((&pc->cpu), (sp_lin + 5u), (uint8_t)(ret_fl >> 8));
        pc->cpu.eip = 0x1810u;
        return;
      }
    }
    uint8_t cnt = pc->ram[0x0528u];
    if ((cnt == 0u)) {
      pc->cpu.eip = (((pc->cpu.eip - 2u) & 0xFFFFu));
      pc->cpu.halted = true;
      return;
    }
    uint16_t head = (uint16_t)((uint16_t)pc->ram[0x0524u] |
                               ((uint16_t)pc->ram[0x0525u] << 8));
    if (((head < 0x0502u) || (head >= 0x0522u))) {
      head = 0x0502u;
    }
    uint16_t kv = (uint16_t)((uint16_t)pc->ram[head] |
                             ((uint16_t)pc->ram[(head + 1u)] << 8));
    head = (uint16_t)(head + 2u);
    if ((head >= 0x0522u)) {
      head = 0x0502u;
    }
    pc->ram[0x0524u] = (uint8_t)(head & 0xFFu);
    pc->ram[0x0525u] = (uint8_t)(head >> 8);
    pc->ram[0x0528u] = (uint8_t)(cnt - 1u);
    set_ax(pc, kv);
    break;
  }
  case 0x01: { // キーバッファ先読み
    uint8_t cnt = pc->ram[0x0528u];
    if ((cnt == 0u)) {
      set_r16(pc, CPU386_EBX, (uint16_t)(get_r16(pc, CPU386_EBX) & 0x00FFu));
    } else {
      uint16_t head = (uint16_t)((uint16_t)pc->ram[0x0524u] |
                                 ((uint16_t)pc->ram[0x0525u] << 8));
      if (((head < 0x0502u) || (head >= 0x0522u))) {
        head = 0x0502u;
      }
      uint16_t kv = (uint16_t)((uint16_t)pc->ram[head] |
                               ((uint16_t)pc->ram[(head + 1u)] << 8));
      set_ax(pc, kv);
      set_r16(pc, CPU386_EBX,
              (uint16_t)((get_r16(pc, CPU386_EBX) & 0x00FFu) | 0x0100u));
    }
    break;
  }
  case 0x02: // シフト状態取得
    set_al(pc, pc->kbd_shift);
    break;
  case 0x03: // キーボード初期化
    pc->key_head = 0u;
    pc->key_tail = 0u;
    pc->ram[0x0524u] = 0x02u;
    pc->ram[0x0525u] = 0x05u;
    pc->ram[0x0526u] = 0x02u;
    pc->ram[0x0527u] = 0x05u;
    pc->ram[0x0528u] = 0x00u;
    break;
  case 0x04: // キー状態センス
    set_ah(pc, 0u);
    break;
  case 0x0A: // CRT モード設定
    pc->vid.lines_mode = (uint8_t)(al & 1u);
    pc->ram[0x053Cu] = al;
    pc->vid.tvram_dirty_rows = 0x01FFFFFFu;
    pc->vid.text_dirty = true;
    break;
  case 0x0B: // CRT モード取得
    set_al(pc, pc->ram[0x053Cu]);
    break;
  case 0x0C: // テキスト表示 ON
    if ((!pc->vid.text_on)) {
      pc->vid.text_on = true;
      pc->vid.tvram_dirty_rows = 0x01FFFFFFu;
      pc->vid.text_dirty = true;
    }
    break;
  case 0x0D: // テキスト表示 OFF
    if (pc->vid.text_on) {
      pc->vid.text_on = false;
      pc->vid.tvram_dirty_rows = 0x01FFFFFFu;
      pc->vid.text_dirty = true;
    }
    break;
  case 0x11: // カーソル表示 ON
    if ((!pc->vid.cur_visible)) {
      pc->vid.cur_visible = true;
      if ((pc->vid.cur_y < 25u)) {
        pc->vid.tvram_dirty_rows |= ((1u << pc->vid.cur_y));
      }
      pc->vid.text_dirty = true;
    }
    break;
  case 0x12: // カーソル表示 OFF
    if (pc->vid.cur_visible) {
      pc->vid.cur_visible = false;
      if ((pc->vid.cur_y < 25u)) {
        pc->vid.tvram_dirty_rows |= ((1u << pc->vid.cur_y));
      }
      pc->vid.text_dirty = true;
    }
    break;
  case 0x13: { // カーソル位置設定 (DX = VRAM バイトオフセット)
    uint8_t old_y = pc->vid.cur_y;
    uint16_t cell = (uint16_t)(dx >> 1);
    uint8_t nx = (uint8_t)(cell % 80u);
    uint8_t ny = (uint8_t)(cell / 80u);
    if (((nx != pc->vid.cur_x) || (ny != old_y))) {
      if ((old_y < 25u)) {
        pc->vid.tvram_dirty_rows |= ((1u << old_y));
      }
      pc->vid.cur_x = nx;
      pc->vid.cur_y = ny;
      if ((ny < 25u)) {
        pc->vid.tvram_dirty_rows |= ((1u << ny));
      }
      pc->vid.text_dirty = true;
    }
    break;
  }
  case 0x16: // テキスト VRAM 初期化
    pc98_tvram_clear((&pc->vid), (uint8_t)(dx >> 8));
    break;
  case 0x30: { // CRT モード設定（PC-98 BIOS）
    // PEGCV8.DRV は BH=0x21（640x400 256色）/ 0x31（640x480 256色）で
    // 呼び、そのあと 0x6A のモード F/F を書く。BH の bit5 が PEGC 256色。
    uint8_t bh =
        (uint8_t)((get_r16(pc, CPU386_EBX) >> 8) & 0xFFu);
    if (((bh & 0x20u) != 0u)) {
      pc->vid.pegc_256 = true;
      pc->vid.analog_16 = false;
      pc->vid.egc_on = false;
      pc->vid.pegc_packed = true;
      pc->vid.pegc_line = ((((bh & 0x0Fu) == 3u) ? 1u : 0u));
      pc->vid.pegc_single = true;
      pc->vid.pegc_linear = true;
    } else if ((bh != 0u)) {
      pc->vid.pegc_256 = false;
      pc->vid.analog_16 = true;
      pc->vid.egc_on = true;
    }
    pc->ram[0x053Cu] = al;
    pc->vid.gfx_dirty = true;
    pc->vid.text_dirty = true;
    break;
  }
  case 0x40: // グラフィック表示 ON
    pc->vid.gfx_on = true;
    pc->vid.gfx_dirty = true;
    break;
  case 0x41: // グラフィック表示 OFF
    pc->vid.gfx_on = false;
    pc->vid.gfx_dirty = true;
    break;
  default:
    break;
  }
}

static void bios98_int1b(pc98_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  uint8_t al = get_al(pc); // DA/UA
  uint8_t fn = (uint8_t)(ah & 0x0Fu);
#ifdef PC98_BIOS_TRACE
  printf("int1b ah=%02X al=%02X bx=%04X cx=%04X dx=%04X bp=%04X\n",
         (unsigned)ah, (unsigned)al, (unsigned)get_r16(pc, CPU386_EBX),
         (unsigned)get_r16(pc, CPU386_ECX),
         (unsigned)get_r16(pc, CPU386_EDX),
         (unsigned)get_r16(pc, CPU386_EBP));
#endif
  pc98_drive_t *drv = find_drive98(pc, al);

  if (((!drv) || (!drv->present))) {
    set_ah(pc, 0x60u); // Not Ready
    set_iret_flag(pc, CPU386_CF, true);
    return;
  }
  if (((fn == 0x03u) || (fn == 0x07u))) { // Initialize / Recalibrate
    set_ah(pc, 0x00u);
    set_iret_flag(pc, CPU386_CF, false);
    return;
  }
  if ((fn == 0x04u)) { // Sense
    if ((ah == 0x84u)) {
      if (drv->is_hd) {
        set_r16(pc, CPU386_EBX, drv->sec_size);
        set_r16(pc, CPU386_ECX, drv->cylinders);
        set_r16(pc, CPU386_EDX,
                (uint16_t)(((uint16_t)drv->heads << 8) |
                           (uint16_t)drv->sectors_per_track));
      }
    }
    // 2HD 準備完了 (0x00)
    set_ah(pc, 0x00u);
    set_iret_flag(pc, CPU386_CF, false);
    return;
  }
  if (((fn == 0x06u) || (fn == 0x05u))) { // Read (6) / Write (5)
    uint16_t req_bytes = get_r16(pc, CPU386_EBX);
    uint16_t cx = get_r16(pc, CPU386_ECX);
    uint16_t dx = get_r16(pc, CPU386_EDX);
    uint16_t bp = get_r16(pc, CPU386_EBP);
    uint32_t dst = ((pc->cpu.seg_base[CPU386_ES] + (uint32_t)bp));
    uint32_t lba;
    if (drv->is_hd) {
      if (((al & 0x80u) != 0u)) {
        // HD (DA/UA 0x80/0x81): CX=シリンダ, DH=ヘッド, DL=セクタ(0-based)
        lba = ((((((uint32_t)cx * (uint32_t)drv->heads) +
                   (uint32_t)(dx >> 8)) *
                  (uint32_t)drv->sectors_per_track) +
                 (uint32_t)(dx & 0xFFu)));
      } else {
        // NEC 起動メニューが AH=84h の AL を 0x7F でマスクしたあとの
        // 読み出しは、CX:DX をリニアセクタとして扱う（DOS のブート
        // セクタがルートディレクトリを 294 で読む）。
        lba = (((uint32_t)cx | ((uint32_t)dx << 16)));
      }
    } else {
      // FD: CL=シリンダ, DH=ヘッド, DL=セクタ(1-based)
      uint8_t cyl = (uint8_t)(cx & 0xFFu);
      uint8_t head = (uint8_t)(dx >> 8);
      uint8_t sec = (uint8_t)(dx & 0xFFu);
      if ((((sec == 0u) || (sec > drv->sectors_per_track)) ||
           (head >= drv->heads))) {
        set_ah(pc, 0x40u); // Equipment / Seek Error
        set_iret_flag(pc, CPU386_CF, true);
        return;
      }
      lba = ((((((uint32_t)cyl * (uint32_t)drv->heads) + (uint32_t)head) *
               (uint32_t)drv->sectors_per_track) +
              (uint32_t)(sec - 1u)));
    }
    uint32_t ssz = (uint32_t)drv->sec_size;
    uint32_t nsecs = ((((uint32_t)req_bytes + (ssz - 1u)) / ssz));
    if ((nsecs == 0u)) {
      nsecs = 1u;
    }
    uint8_t buf[1024];
    for (uint32_t s = 0u; (s < nsecs); (s++)) {
      if (((lba + s) >= drv->total_sectors)) {
#ifdef PC98_BIOS_TRACE
        printf("int1b read range lba=%lu total=%lu\n",
               (unsigned long)(lba + s), (unsigned long)drv->total_sectors);
#endif
        set_ah(pc, 0x40u);
        set_iret_flag(pc, CPU386_CF, true);
        return;
      }
      if ((fn == 0x06u)) {
        if (((!drv->read_sec) ||
             (!drv->read_sec(drv->ctx, (lba + s), buf, drv->sec_size)))) {
#ifdef PC98_BIOS_TRACE
          printf("int1b read fail lba=%lu ssz=%u\n",
                 (unsigned long)(lba + s), (unsigned)drv->sec_size);
#endif
          set_ah(pc, 0x60u);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
        uint32_t cp =
            (((((s + 1u) * ssz) <= req_bytes)
                  ? ssz
                  : ((req_bytes > (s * ssz)) ? (req_bytes - (s * ssz)) : 0u)));
        for (uint32_t k = 0u; (k < cp); (k++)) {
          cpu386_wr_lin((&pc->cpu), ((dst + (s * ssz)) + k), buf[k]);
          if (pc->cpu.faulted) {
            return;
          }
        }
      } else {
        if ((drv->read_only || (!drv->write_sec))) {
          set_ah(pc, 0x70u); // Write Protect
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
        memset(buf, 0, ssz);
        uint32_t cp =
            (((((s + 1u) * ssz) <= req_bytes)
                  ? ssz
                  : ((req_bytes > (s * ssz)) ? (req_bytes - (s * ssz)) : 0u)));
        for (uint32_t k = 0u; (k < cp); (k++)) {
          buf[k] = cpu386_rd_lin((&pc->cpu), ((dst + (s * ssz)) + k));
          if (pc->cpu.faulted) {
            return;
          }
        }
        if ((!drv->write_sec(drv->ctx, (lba + s), buf, drv->sec_size))) {
          set_ah(pc, 0x60u);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
      }
    }
    set_ah(pc, 0x00u);
    set_iret_flag(pc, CPU386_CF, false);
    return;
  }
  set_ah(pc, 0x00u);
  set_iret_flag(pc, CPU386_CF, false);
}

static void bios98_int1c(pc98_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  if ((ah == 0x00u)) { // Get RTC (6 bytes BCD to ES:BX)
    uint16_t year = 2026u;
    uint8_t mon = 12u;
    uint8_t day = 6u;
    uint8_t hour = 17u;
    uint8_t min = 30u;
    uint8_t sec = 0u;
    if (pc->get_time) {
      pc->get_time(pc->time_ctx, (&year), (&mon), (&day), (&hour), (&min),
                   (&sec));
    }
    uint32_t dst =
        ((pc->cpu.seg_base[CPU386_ES] + (uint32_t)get_r16(pc, CPU386_EBX)));
    cpu386_wr_lin((&pc->cpu), (dst + 0u), to_bcd((uint8_t)(year % 100u)));
    cpu386_wr_lin((&pc->cpu), (dst + 1u), (uint8_t)(mon << 4));
    cpu386_wr_lin((&pc->cpu), (dst + 2u), to_bcd(day));
    cpu386_wr_lin((&pc->cpu), (dst + 3u), to_bcd(hour));
    cpu386_wr_lin((&pc->cpu), (dst + 4u), to_bcd(min));
    cpu386_wr_lin((&pc->cpu), (dst + 5u), to_bcd(sec));
  }
}

static void bios98_int1f(pc98_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  if ((ah == 0x90u)) {
    // PC-98 拡張メモリブロック転送: ES:BX=GDT, CX=バイト数
    uint32_t gdt =
        ((pc->cpu.seg_base[CPU386_ES] + (uint32_t)get_r16(pc, CPU386_EBX)));
    uint32_t src = ((((uint32_t)cpu386_rd_lin((&pc->cpu), (gdt + 0x12u)) |
                      ((uint32_t)cpu386_rd_lin((&pc->cpu), (gdt + 0x13u))
                       << 8)) |
                     ((uint32_t)cpu386_rd_lin((&pc->cpu), (gdt + 0x14u))
                      << 16)));
    uint32_t dst = ((((uint32_t)cpu386_rd_lin((&pc->cpu), (gdt + 0x1Au)) |
                      ((uint32_t)cpu386_rd_lin((&pc->cpu), (gdt + 0x1Bu))
                       << 8)) |
                     ((uint32_t)cpu386_rd_lin((&pc->cpu), (gdt + 0x1Cu))
                      << 16)));
    uint32_t len = (uint32_t)get_r16(pc, CPU386_ECX);
    bool prev_a20 = pc->a20_enabled;
    pc->a20_enabled = true;
    cpu386_set_a20((&pc->cpu), true);
    for (uint32_t i = 0u; (i < len); (i++)) {
      uint8_t b = cpu386_rd_lin((&pc->cpu), (src + i));
      cpu386_wr_lin((&pc->cpu), (dst + i), b);
      if (pc->cpu.faulted) {
        break;
      }
    }
    pc->a20_enabled = prev_a20;
    cpu386_set_a20((&pc->cpu), prev_a20);
    set_ah(pc, 0x00u);
    set_iret_flag(pc, CPU386_CF, false);
    set_iret_flag(pc, CPU386_ZF, true);
  }
}

void pc98_bios_trap(pc98_machine_t *pc, uint8_t vec) {
#ifdef PC98_BIOS_TRACE
  printf("bios trap vec=%02X ax=%04X bx=%04X cx=%04X dx=%04X\n",
         (unsigned)vec, (unsigned)get_ax(pc),
         (unsigned)get_r16(pc, CPU386_EBX),
         (unsigned)get_r16(pc, CPU386_ECX),
         (unsigned)get_r16(pc, CPU386_EDX));
#endif
  switch (vec) {
  case 0x08: // IRQ 0 タイマー (EOI は F800:1900 の OUT 00h,20h)
    break;
  case 0x09: // IRQ 1 キーボード (EOI は F800:1910 の OUT 00h,20h)
    break;
  case 0x14: // IRQ 12 サウンド (YM2608B/YM2203)
    pc->pic[1].isr &= (uint8_t)(~0x10u);
    pc->pic[0].isr &= (uint8_t)(~0x80u);
    break;
  case 0x18:
    bios98_int18(pc);
    break;
  case 0x19:
    bios98_ipl(pc);
    break;
  case 0x1A: // プリンタ
    set_ah(pc, 0x01u);
    break;
  case 0x1B:
    bios98_int1b(pc);
    break;
  case 0x1C:
    bios98_int1c(pc);
    break;
  case 0x1F:
    bios98_int1f(pc);
    break;
  default:
    break;
  }
}
