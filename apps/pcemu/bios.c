// 最小 IBM PC/AT 自前 BIOS（HLE、2026-12-06、apps/pcemu/）。
//
// F000:1000 + vec*4 に `OUT 0xF0, AL; IRET`（3 バイト）を配置し、
// ポート 0xF0 への出力時に CS:EIP からベクタ番号を判定して C で処理する。
// 外部 BIOS ROM・GPL 部品は一切使わない。
#include "pc.h"
#include <stdio.h>

static inline uint16_t get_ax(const pc_machine_t *pc) {
  return (uint16_t)(pc->cpu.regs[CPU386_EAX] & 0xFFFFu);
}

static inline uint8_t get_al(const pc_machine_t *pc) {
  return (uint8_t)(pc->cpu.regs[CPU386_EAX] & 0xFFu);
}

static inline uint8_t get_ah(const pc_machine_t *pc) {
  return (uint8_t)((pc->cpu.regs[CPU386_EAX] >> 8) & 0xFFu);
}

static inline void set_ax(pc_machine_t *pc, uint16_t v) {
  pc->cpu.regs[CPU386_EAX] =
      (((pc->cpu.regs[CPU386_EAX] & 0xFFFF0000u) | (uint32_t)v));
}

static inline void set_al(pc_machine_t *pc, uint8_t v) {
  pc->cpu.regs[CPU386_EAX] =
      (((pc->cpu.regs[CPU386_EAX] & 0xFFFFFF00u) | (uint32_t)v));
}

static inline void set_ah(pc_machine_t *pc, uint8_t v) {
  pc->cpu.regs[CPU386_EAX] =
      (((pc->cpu.regs[CPU386_EAX] & 0xFFFF00FFu) | ((uint32_t)v << 8)));
}

static inline uint8_t get_bh(const pc_machine_t *pc) {
  return (uint8_t)((pc->cpu.regs[CPU386_EBX] >> 8) & 0xFFu);
}

static inline void set_bh(pc_machine_t *pc, uint8_t v) {
  pc->cpu.regs[CPU386_EBX] =
      (((pc->cpu.regs[CPU386_EBX] & 0xFFFF00FFu) | ((uint32_t)v << 8)));
}

static inline void set_bl(pc_machine_t *pc, uint8_t v) {
  pc->cpu.regs[CPU386_EBX] =
      (((pc->cpu.regs[CPU386_EBX] & 0xFFFFFF00u) | (uint32_t)v));
}

static inline void set_cl(pc_machine_t *pc, uint8_t v) {
  pc->cpu.regs[CPU386_ECX] =
      (((pc->cpu.regs[CPU386_ECX] & 0xFFFFFF00u) | (uint32_t)v));
}

static inline uint16_t get_r16(const pc_machine_t *pc, int r) {
  return (uint16_t)(pc->cpu.regs[r] & 0xFFFFu);
}

static inline void set_r16(pc_machine_t *pc, int r, uint16_t v) {
  pc->cpu.regs[r] = (((pc->cpu.regs[r] & 0xFFFF0000u) | (uint32_t)v));
}

static inline void wr_bda8(pc_machine_t *pc, uint16_t off, uint8_t v) {
  pc->ram[(0x0400u + off)] = v;
}

static inline void wr_bda16(pc_machine_t *pc, uint16_t off, uint16_t v) {
  pc->ram[((0x0400u + off) + 0u)] = (uint8_t)(v & 0xFFu);
  pc->ram[((0x0400u + off) + 1u)] = (uint8_t)(v >> 8);
}

static inline void wr_bda32(pc_machine_t *pc, uint16_t off, uint32_t v) {
  wr_bda16(pc, off, (uint16_t)(v & 0xFFFFu));
  wr_bda16(pc, (uint16_t)(off + 2u), (uint16_t)(v >> 16));
}

static inline uint16_t rd_bda16(const pc_machine_t *pc, uint16_t off) {
  return (uint16_t)((uint16_t)pc->ram[(0x0400u + off)] |
                    ((uint16_t)pc->ram[((0x0400u + off) + 1u)] << 8));
}

static inline uint32_t rd_bda32(const pc_machine_t *pc, uint16_t off) {
  return (((uint32_t)rd_bda16(pc, off) |
           ((uint32_t)rd_bda16(pc, (uint16_t)(off + 2u)) << 16)));
}


static inline uint16_t rd16_lin(pc_machine_t *pc, uint32_t a) {
  return (uint16_t)((uint16_t)cpu386_rd_lin((&pc->cpu), a) |
                    ((uint16_t)cpu386_rd_lin((&pc->cpu), (a + 1u)) << 8));
}

static inline uint32_t rd32_lin(pc_machine_t *pc, uint32_t a) {
  return (((uint32_t)rd16_lin(pc, a) |
           ((uint32_t)rd16_lin(pc, (a + 2u)) << 16)));
}

static inline uint32_t rd24_lin(pc_machine_t *pc, uint32_t a) {
  return (((uint32_t)rd16_lin(pc, a) |
           ((uint32_t)cpu386_rd_lin((&pc->cpu), (a + 2u)) << 16)));
}

static void wr16_lin(pc_machine_t *pc, uint32_t a, uint16_t v) {
  cpu386_wr_lin((&pc->cpu), a, (uint8_t)(v & 0xFFu));
  cpu386_wr_lin((&pc->cpu), (a + 1u), (uint8_t)(v >> 8));
}

static void wr32_lin(pc_machine_t *pc, uint32_t a, uint32_t v) {
  cpu386_wr_lin((&pc->cpu), a, (uint8_t)(v & 0xFFu));
  cpu386_wr_lin((&pc->cpu), (a + 1u), (uint8_t)((v >> 8) & 0xFFu));
  cpu386_wr_lin((&pc->cpu), (a + 2u), (uint8_t)((v >> 16) & 0xFFu));
  cpu386_wr_lin((&pc->cpu), (a + 3u), (uint8_t)((v >> 24) & 0xFFu));
}

// スタック上に積まれた IRET 用の FLAGS を書き換える（CF/ZF の返却用）
static void set_iret_flag(pc_machine_t *pc, uint16_t mask, bool on) {
  uint32_t sp_lin =
      ((pc->cpu.seg_base[CPU386_SS] + (pc->cpu.regs[CPU386_ESP] & 0xFFFFu)));
  uint32_t fl_lin = ((sp_lin + 4u));
  uint16_t f = rd16_lin(pc, fl_lin);
  if (on) {
    f |= mask;
  } else {
    f = (uint16_t)(f & (~mask));
  }
  wr16_lin(pc, fl_lin, f);
}

static uint8_t to_bcd(uint8_t v) {
  return (uint8_t)(((v / 10u) << 4) | (v % 10u));
}

void pc_bios_sync_vga_bda(pc_machine_t *pc) {
  uint8_t i;
  wr_bda8(pc, 0x49u, pc->vga.mode);
  wr_bda16(pc, 0x4Au, pc->vga.cols);
  wr_bda16(pc, 0x4Cu, ((pc->vga.cols == 40u) ? 2048u : 4096u));
  wr_bda16(pc, 0x4Eu, 0u);
  for ((i = 0u); (i < 8u); (i++)) {
    wr_bda8(pc, (uint16_t)(0x50u + (i * 2u)), pc->vga.cursor_x[i]);
    wr_bda8(pc, (uint16_t)(0x51u + (i * 2u)), pc->vga.cursor_y[i]);
  }
  wr_bda8(pc, 0x60u, pc->vga.cursor_end);
  wr_bda8(pc, 0x61u, pc->vga.cursor_start);
  wr_bda8(pc, 0x62u, pc->vga.active_page);
  wr_bda16(pc, 0x63u, 0x03D4u); // CRTC base port
  wr_bda8(pc, 0x84u, (uint8_t)(pc->vga.rows - 1u));
  wr_bda16(pc, 0x85u, 16u); // 16 scanlines per char
}

void pc_bios_install_rom(pc_machine_t *pc) {
  uint32_t i;
  // Dallas DS12C887 RTC/CMOS の時刻・状態レジスタ（DOS/V や Win3.1 が読む）
  pc->cmos[0x00u] = 0x00u; // 秒 (BCD)
  pc->cmos[0x02u] = 0x00u; // 分 (BCD)
  pc->cmos[0x04u] = 0x12u; // 時 (BCD, 24時間)
  pc->cmos[0x06u] = 0x01u; // 曜日
  pc->cmos[0x07u] = 0x08u; // 日 (BCD)
  pc->cmos[0x08u] = 0x12u; // 月 (BCD)
  pc->cmos[0x09u] = 0x26u; // 年 (BCD, 2026)
  pc->cmos[0x0Au] = 0x26u; // レジスタA（UIP=0, DV=010, RS=0110）
  pc->cmos[0x0Bu] = 0x02u; // レジスタB（24時間, BCD, 割り込みなし）
  pc->cmos[0x0Cu] = 0x00u; // レジスタC
  pc->cmos[0x0Du] = 0x80u; // レジスタD（VRT=1: RAM/時刻が有効）
  pc->cmos[0x32u] = 0x20u; // 世紀 (BCD, 20xx)
  for ((i = 0u); (i < 65536u); (i++)) {
    pc->rom[i] = 0xCFu; // IRET
  }
  // C000:0000 の VGA BIOS ROM。Windows 3.1 の VGA ドライバがアダプタを
  // 識別できるように、署名と INT 10h へ渡すだけの入口を置く。
  for ((i = 0u); (i < 16384u); (i++)) {
    pc->vga_rom[i] = 0x00u;
  }
  pc->vga_rom[0] = 0x55u;
  pc->vga_rom[1] = 0xAAu;
  pc->vga_rom[2] = 0x20u; // 16KB
  pc->vga_rom[3] = 0xE9u; // JMP +0x1A -> 0x20
  pc->vga_rom[4] = 0x1Au;
  pc->vga_rom[5] = 0x00u;
  pc->vga_rom[0x20] = 0xCDu; // INT 10h
  pc->vga_rom[0x21] = 0x10u;
  pc->vga_rom[0x22] = 0xCBu; // RETF
  {
    uint8_t sum = 0u;
    for ((i = 0u); (i < 0x3FFFu); (i++)) {
      sum = (uint8_t)(sum + pc->vga_rom[i]);
    }
    pc->vga_rom[0x3FFFu] = (uint8_t)(0u - sum); // 16KB のチェックサム
  }
  // F000:1000 + vec*4: OUT 0xF0, AL (E6 F0); IRET (CF); NOP (90)
  for ((i = 0u); (i < 256u); (i++)) {
    uint32_t off = ((0x1000u + (i * 4u)));
    pc->rom[(off + 0u)] = 0xE6u;
    pc->rom[(off + 1u)] = (uint8_t)PC_BIOS_TRAP_PORT;
    pc->rom[(off + 2u)] = 0xCFu;
    pc->rom[(off + 3u)] = 0x90u;
  }
  // F000:E05B: STI (FB); INT 19h (CD 19); HLT (F4); JMP -2 (EB FE)
  pc->rom[0xE05Bu] = 0xFBu;
  pc->rom[0xE05Cu] = 0xCDu;
  pc->rom[0xE05Du] = 0x19u;
  pc->rom[0xE05Eu] = 0xF4u;
  pc->rom[0xE05Fu] = 0xEBu;
  pc->rom[0xE060u] = 0xFEu;
  // F000:E080: INT 08h スタブ:
  //   OUT 0xF0, AL (E6 F0); PUSH AX (50); MOV AL, 20h (B0 20);
  //   OUT 20h, AL (E6 20); POP AX (58); INT 1Ch (CD 1C); IRET (CF)
  // V86 下の VPICD が仮想 EOI を観測できるよう、実機 BIOS と同じく x86 命令で
  // OUT 20h, 20h を発行する。
  pc->rom[0xE080u] = 0xE6u;
  pc->rom[0xE081u] = (uint8_t)PC_BIOS_TRAP_PORT;
  pc->rom[0xE082u] = 0x50u;
  pc->rom[0xE083u] = 0xB0u;
  pc->rom[0xE084u] = 0x20u;
  pc->rom[0xE085u] = 0xE6u;
  pc->rom[0xE086u] = 0x20u;
  pc->rom[0xE087u] = 0x58u;
  pc->rom[0xE088u] = 0xCDu;
  pc->rom[0xE089u] = 0x1Cu;
  pc->rom[0xE08Au] = 0xCFu;
  // F000:E090: INT 09h スタブ:
  //   OUT 0xF0, AL (E6 F0); PUSH AX (50); MOV AL, 20h (B0 20);
  //   OUT 20h, AL (E6 20); POP AX (58); IRET (CF)
  pc->rom[0xE090u] = 0xE6u;
  pc->rom[0xE091u] = (uint8_t)PC_BIOS_TRAP_PORT;
  pc->rom[0xE092u] = 0x50u;
  pc->rom[0xE093u] = 0xB0u;
  pc->rom[0xE094u] = 0x20u;
  pc->rom[0xE095u] = 0xE6u;
  pc->rom[0xE096u] = 0x20u;
  pc->rom[0xE097u] = 0x58u;
  pc->rom[0xE098u] = 0xCFu;
  // F000:1900: ネットワークドライブ INT 2Fh トラップ (OUT 0xF1, AL; IRET)
  pc->rom[0x1900u] = 0xE6u;
  pc->rom[0x1901u] = (uint8_t)PC_NETDRV_TRAP_PORT;
  pc->rom[0x1902u] = 0xCFu;
  // F000:1910: DOS 起動直後に自動実行する LoL/SDA 取得スタブ
  //   PUSH AX..ES / MOV AH,52h; INT 21h / PUSH ES; PUSH BX /
  //   MOV AX,5D06h; INT 21h / POP BX; POP ES / MOV AX,FF00h; OUT 0xF1,AL /
  //   POP ES..AX / IRET
  {
    static const uint8_t k_net_stub[] = {
        0x50u, 0x53u, 0x51u, 0x52u, 0x56u, 0x57u, 0x1Eu, 0x06u,
        0xB4u, 0x30u, 0xCDu, 0x21u,
        0x50u,
        0xB4u, 0x52u, 0xCDu, 0x21u,
        0x06u, 0x53u,
        0xB8u, 0x06u, 0x5Du, 0xCDu, 0x21u,
        0x5Bu, 0x07u,
        0x58u,
        0xB4u, 0xFFu,
        0xE6u, 0xF1u,
        0x07u, 0x1Fu, 0x5Fu, 0x5Eu, 0x5Au, 0x59u, 0x5Bu, 0x58u,
        0xCFu,
    };
    for (uint32_t k = 0u; (k < sizeof(k_net_stub)); (k++)) {
      pc->rom[(0x1910u + k)] = k_net_stub[k];
    }
  }
  // F000:EFC7: Diskette Parameter Table (11 bytes, INT 1Eh)
  {
    static const uint8_t k_dpt[11] = {0xDFu, 0x02u, 0x25u, 0x02u, 0x12u, 0x1Bu,
                                      0xFFu, 0x54u, 0xF6u, 0x0Fu, 0x08u};
    for ((i = 0u); (i < 11u); (i++)) {
      pc->rom[(0xEFC7u + i)] = k_dpt[i];
    }
  }
  // F000:FFF0 リセットベクタ: JMP FAR F000:E05B
  pc->rom[0xFFF0u] = 0xEAu;
  pc->rom[0xFFF1u] = 0x5Bu;
  pc->rom[0xFFF2u] = 0xE0u;
  pc->rom[0xFFF3u] = 0x00u;
  pc->rom[0xFFF4u] = 0xF0u;
  // モデルバイト F000:FFFE = 0xFC (IBM PC/AT)
  pc->rom[0xFFFEu] = 0xFCu;
  pc->rom[0xFFFFu] = 0x00u;
  // INT 15h AH=C0h システム設定テーブル F000:E6F5
  pc->rom[0xE6F5u] = 0x08u; // 長さ 8
  pc->rom[0xE6F6u] = 0x00u;
  pc->rom[0xE6F7u] = 0xFCu; // AT
  pc->rom[0xE6F8u] = 0x01u;
  pc->rom[0xE6F9u] = 0x00u;
  pc->rom[0xE6FAu] = 0x70u; // PIC2 + RTC + INT 15/4F
}

void pc_bios_init_bda(pc_machine_t *pc) {
  uint32_t i;
  uint8_t hd_cnt = 0u;
  // IVT (0000:0000..03FF) を F000:(1000 + vec*4) に設定
  for ((i = 0u); (i < 256u); (i++)) {
    uint16_t off = (uint16_t)(0x1000u + (i * 4u));
    pc->ram[((i * 4u) + 0u)] = (uint8_t)(off & 0xFFu);
    pc->ram[((i * 4u) + 1u)] = (uint8_t)(off >> 8);
    pc->ram[((i * 4u) + 2u)] = 0x00u;
    pc->ram[((i * 4u) + 3u)] = 0xF0u;
  }
  // IVT[0x08] -> F000:E080 (INT 08h -> EOI -> INT 1Ch)
  pc->ram[((0x08u * 4u) + 0u)] = 0x80u;
  pc->ram[((0x08u * 4u) + 1u)] = 0xE0u;
  pc->ram[((0x08u * 4u) + 2u)] = 0x00u;
  pc->ram[((0x08u * 4u) + 3u)] = 0xF0u;
  // IVT[0x09] -> F000:E090 (INT 09h -> EOI)
  pc->ram[((0x09u * 4u) + 0u)] = 0x90u;
  pc->ram[((0x09u * 4u) + 1u)] = 0xE0u;
  pc->ram[((0x09u * 4u) + 2u)] = 0x00u;
  pc->ram[((0x09u * 4u) + 3u)] = 0xF0u;
  // IVT[0x1E] -> F000:EFC7 (Diskette Parameter Table)
  pc->ram[((0x1Eu * 4u) + 0u)] = 0xC7u;
  pc->ram[((0x1Eu * 4u) + 1u)] = 0xEFu;
  pc->ram[((0x1Eu * 4u) + 2u)] = 0x00u;
  pc->ram[((0x1Eu * 4u) + 3u)] = 0xF0u;
  // 固定ディスクのパラメータ・テーブル（INT 41h）。IBM DOS 4.0 などは
  // CMOS のタイプ 47 とこの表から C: を認識する。IVT[0x41] の既定値
  // （F000:1104）がこの表を指す。
  if (((pc->drives[2].present) && (pc->drives[2].cylinders > 0u))) {
    uint32_t dpt = 0x1104u;
    uint16_t cyls = pc->drives[2].cylinders;
    uint16_t land = (uint16_t)(cyls - 1u);
    pc->rom[(dpt + 0x0u)] = (uint8_t)(cyls & 0xFFu);
    pc->rom[(dpt + 0x1u)] = (uint8_t)(cyls >> 8);
    pc->rom[(dpt + 0x2u)] = pc->drives[2].heads;
    pc->rom[(dpt + 0x3u)] = 0xFFu; // reduced write current: なし
    pc->rom[(dpt + 0x4u)] = 0xFFu;
    pc->rom[(dpt + 0x5u)] = 0xFFu; // write precomp: なし
    pc->rom[(dpt + 0x6u)] = 0xFFu;
    pc->rom[(dpt + 0x7u)] = 0x00u; // ECC burst length
    pc->rom[(dpt + 0x8u)] = 0x00u; // control byte
    pc->rom[(dpt + 0x9u)] = (uint8_t)(land & 0xFFu); // landing zone
    pc->rom[(dpt + 0xAu)] = (uint8_t)(land >> 8);
    pc->rom[(dpt + 0xBu)] = pc->drives[2].sectors_per_track;
    pc->rom[(dpt + 0xCu)] = 0x00u;
    pc->rom[(dpt + 0xDu)] = 0x00u;
    pc->rom[(dpt + 0xEu)] = 0x00u;
    pc->rom[(dpt + 0xFu)] = 0x00u;
    // ユーザー定義タイプ 47。IBM DOS 4.0 はこのタイプで INT 41h を見る。
    pc->cmos[0x12u] = 0x2Fu;
    pc->cmos[0x19u] = 0x2Fu;
  }
  // BDA (0040:0000..00FF) を 0 クリアして基本値を設定
  for ((i = 0u); (i < 256u); (i++)) {
    pc->ram[(0x0400u + i)] = 0u;
  }
  // 機器リスト (0040:0010): FD あり + 80x25 カラー VGA。
  // bit6-7 = フロッピーの台数 - 1（2 台なら 0x40）。1 台のままだと DOS が
  // A:/B: を同じ物理ドライブとみなし、B: で「ディスクを入れ替えて」と聞く。
  wr_bda16(pc, 0x10u,
           (uint16_t)(0x0025u | (pc->drives[1].present ? 0x0040u : 0u)));
  // コンベンショナルメモリ: 640KB
  wr_bda16(pc, 0x13u, 640u);
  // キーボードバッファポインタ (0040:001A, 001C, 0080, 0082)
  wr_bda16(pc, 0x1Au, 0x001Eu);
  wr_bda16(pc, 0x1Cu, 0x001Eu);
  wr_bda16(pc, 0x80u, 0x001Eu);
  wr_bda16(pc, 0x82u, 0x003Eu);
  // ハードディスク台数 (0040:0075)
  if (pc->drives[2].present) {
    hd_cnt++;
  }
  if (pc->drives[3].present) {
    hd_cnt++;
  }
  wr_bda8(pc, 0x75u, hd_cnt);
  pc_bios_sync_vga_bda(pc);
}

static pc_drive_t *find_drive(pc_machine_t *pc, uint8_t dl) {
  if ((dl == 0x00u)) {
    return (&pc->drives[0]);
  }
  if ((dl == 0x01u)) {
    return (&pc->drives[1]);
  }
  if ((dl == 0x80u)) {
    return (&pc->drives[2]);
  }
  if ((dl == 0x81u)) {
    return (&pc->drives[3]);
  }
  return 0;
}

static void bios_int10(pc_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  uint8_t al = get_al(pc);
  uint16_t bx = get_r16(pc, CPU386_EBX);
  uint16_t cx = get_r16(pc, CPU386_ECX);
  uint16_t dx = get_r16(pc, CPU386_EDX);
  uint8_t bh = (uint8_t)(bx >> 8);
  uint8_t bl = (uint8_t)(bx & 0xFFu);
  uint8_t ch = (uint8_t)(cx >> 8);
  uint8_t cl = (uint8_t)(cx & 0xFFu);
  uint8_t dh = (uint8_t)(dx >> 8);
  uint8_t dl = (uint8_t)(dx & 0xFFu);

  switch (ah) {
  case 0x00: // Set Video Mode
    vga_set_mode((&pc->vga), al, ((al & 0x80u) == 0u));
    pc_bios_sync_vga_bda(pc);
    break;
  case 0x01: // Set Cursor Shape
    pc->vga.cursor_start = (uint8_t)(ch & 0x1Fu);
    pc->vga.cursor_end = (uint8_t)(cl & 0x1Fu);
    pc_bios_sync_vga_bda(pc);
    break;
  case 0x02: // Set Cursor Position
    pc->vga.cursor_x[(bh & 7u)] = dl;
    pc->vga.cursor_y[(bh & 7u)] = dh;
    pc->vga.dirty = true;
    pc_bios_sync_vga_bda(pc);
    break;
  case 0x03: // Get Cursor Position
    set_r16(pc, CPU386_ECX,
            (uint16_t)(((uint16_t)pc->vga.cursor_start << 8) |
                       (uint16_t)pc->vga.cursor_end));
    set_r16(pc, CPU386_EDX,
            (uint16_t)(((uint16_t)pc->vga.cursor_y[(bh & 7u)] << 8) |
                       (uint16_t)pc->vga.cursor_x[(bh & 7u)]));
    break;
  case 0x05: // Select Active Display Page
    pc->vga.active_page = (uint8_t)(al & 7u);
    pc->vga.dirty = true;
    pc_bios_sync_vga_bda(pc);
    break;
  case 0x06: // Scroll Up
    vga_text_scroll_up((&pc->vga), pc->vga.active_page, al, bh, ch, cl, dh, dl);
    break;
  case 0x07: // Scroll Down
    vga_text_scroll_down((&pc->vga), pc->vga.active_page, al, bh, ch, cl, dh,
                         dl);
    break;
  case 0x08: { // Read Char and Attr at Cursor
    uint8_t rch;
    uint8_t rat;
    uint8_t p = (uint8_t)(bh & 7u);
    vga_text_get_cell((&pc->vga), p, pc->vga.cursor_x[p], pc->vga.cursor_y[p],
                      (&rch), (&rat));
    set_ax(pc, (uint16_t)(((uint16_t)rat << 8) | (uint16_t)rch));
    break;
  }
  case 0x09:
  case 0x0A: { // Write Char (and Attr) at Cursor
    uint8_t p = (uint8_t)(bh & 7u);
    uint16_t x = pc->vga.cursor_x[p];
    uint16_t y = pc->vga.cursor_y[p];
    uint16_t i;
    for ((i = 0u); (i < cx); (i++)) {
      uint8_t cur_c;
      uint8_t cur_a;
      vga_text_get_cell((&pc->vga), p, (uint8_t)x, (uint8_t)y, (&cur_c),
                        (&cur_a));
      vga_text_put_cell((&pc->vga), p, (uint8_t)x, (uint8_t)y, al,
                        ((ah == 0x09u) ? bl : cur_a));
      x++;
      if ((x >= pc->vga.cols)) {
        x = 0u;
        y++;
        if ((y >= pc->vga.rows)) {
          break;
        }
      }
    }
    break;
  }
  case 0x0E: // Teletype Output
    vga_text_teletype((&pc->vga), pc->vga.active_page, al, 0u);
    pc_bios_sync_vga_bda(pc);
    break;
  case 0x0F: // Get Current Video Mode
    set_ax(pc,
           (uint16_t)(((uint16_t)pc->vga.cols << 8) | (uint16_t)pc->vga.mode));
    set_r16(pc, CPU386_EBX,
            (uint16_t)(((uint16_t)pc->vga.active_page << 8) | (uint16_t)bl));
    break;
  case 0x10:             // Palette / DAC
    if ((al == 0x10u)) { // Set single DAC register
      uint16_t idx = (uint16_t)(bx & 0xFFu);
      pc->vga.dac[((idx * 3u) + 0u)] = (uint8_t)(dh & 0x3Fu);
      pc->vga.dac[((idx * 3u) + 1u)] = (uint8_t)(ch & 0x3Fu);
      pc->vga.dac[((idx * 3u) + 2u)] = (uint8_t)(cl & 0x3Fu);
      pc->vga.dirty = true;
    } else if ((al == 0x15u)) { // Get single DAC register
      uint16_t idx = (uint16_t)(bx & 0xFFu);
      set_r16(pc, CPU386_EDX,
              (uint16_t)(((uint16_t)pc->vga.dac[((idx * 3u) + 0u)] << 8) |
                         (uint16_t)dl));
      set_r16(pc, CPU386_ECX,
              (uint16_t)(((uint16_t)pc->vga.dac[((idx * 3u) + 1u)] << 8) |
                         (uint16_t)pc->vga.dac[((idx * 3u) + 2u)]));
    }
    break;
  case 0x12: // Alternate Function Select (VGA 存在報告)
    if ((bl == 0x10u)) {
      set_r16(pc, CPU386_EBX, 0x0003u); // Color, 256KB
      set_r16(pc, CPU386_ECX, 0x0009u);
    }
    break;
  case 0x13: { // Write String (ES:BP, CX chars)
    uint32_t base =
        ((pc->cpu.seg_base[CPU386_ES] + (uint32_t)get_r16(pc, CPU386_EBP)));
    uint8_t p = (uint8_t)(bh & 7u);
    uint8_t ox = pc->vga.cursor_x[p];
    uint8_t oy = pc->vga.cursor_y[p];
    uint16_t i;
    pc->vga.cursor_x[p] = dl;
    pc->vga.cursor_y[p] = dh;
    for ((i = 0u); (i < cx); (i++)) {
      uint8_t chr;
      uint8_t at = bl;
      if (((al & 2u) != 0u)) {
        chr = cpu386_rd_lin((&pc->cpu), (base + ((uint32_t)i * 2u)));
        at = cpu386_rd_lin((&pc->cpu), ((base + ((uint32_t)i * 2u)) + 1u));
      } else {
        chr = cpu386_rd_lin((&pc->cpu), (base + (uint32_t)i));
      }
      vga_text_teletype((&pc->vga), p, chr, at);
    }
    if (((al & 1u) == 0u)) {
      pc->vga.cursor_x[p] = ox;
      pc->vga.cursor_y[p] = oy;
    }
    pc_bios_sync_vga_bda(pc);
    break;
  }
  case 0x1A: // Display Combination Code
    if ((al == 0x00u)) {
      set_al(pc, 0x1Au);
      set_r16(pc, CPU386_EBX, 0x0008u); // VGA Color active
    }
    break;
  case 0x1B: // VGA の状態保存/復元: 必要なバッファの大きさ
    if ((al == 0x00u)) {
      set_al(pc, 0x1Bu);
      set_r16(pc, CPU386_EBX, 0x0000u); // 状態は保存しない（大きさ 0）
      set_r16(pc, CPU386_ECX, 0x0007u); // ハードウェア/BIOS/DAC に対応
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
    }
    break;
  case 0x1C: // VGA の状態保存/復元（何もしないが成功を返す）
    set_al(pc, 0x1Cu);
    set_ah(pc, 0x00u);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  default:
    break;
  }
}

static void bios_int13(pc_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  uint8_t al = get_al(pc);
  uint16_t bx = get_r16(pc, CPU386_EBX);
  uint16_t cx = get_r16(pc, CPU386_ECX);
  uint16_t dx = get_r16(pc, CPU386_EDX);
  uint8_t dl = (uint8_t)(dx & 0xFFu);
  uint8_t dh = (uint8_t)(dx >> 8);
  pc_drive_t *drv = find_drive(pc, dl);

  if ((ah == 0x00u)) { // Reset Disk System
    pc->last_disk_err = 0u;
    set_ah(pc, 0u);
    set_iret_flag(pc, CPU386_CF, false);
    return;
  }
  if ((ah == 0x01u)) { // Get Status
    set_ah(pc, pc->last_disk_err);
    set_iret_flag(pc, CPU386_CF, (pc->last_disk_err != 0u));
    return;
  }
  if (((drv == 0) || (!drv->present))) {
    pc->last_disk_err = 0x80u; // timeout / not ready
    set_ah(pc, 0x80u);
    set_iret_flag(pc, CPU386_CF, true);
    return;
  }
  if ((((ah == 0x09u) || (ah == 0x0Cu)) || (ah == 0x0Du))) {
    // Initialize Drive Parameters / Seek / Reset Hard Disk。
    // IBM DOS 4.0 は HDD の初期化でこれらを呼ぶ。成功を返す。
    pc->last_disk_err = 0u;
    set_ah(pc, 0u);
    set_iret_flag(pc, CPU386_CF, false);
    return;
  }
  switch (ah) {
  case 0x02:
  case 0x03:
  case 0x04: { // Read / Write / Verify Sectors
    uint16_t cyl =
        (uint16_t)((uint16_t)(cx >> 8) | (((uint16_t)(cx & 0xC0u)) << 2));
    uint8_t sec = (uint8_t)(cx & 0x3Fu);
    uint32_t lba;
    uint32_t dst = ((pc->cpu.seg_base[CPU386_ES] + (uint32_t)bx));
    uint8_t done = 0u;
    uint8_t buf[512];
    if ((((sec == 0u) || (sec > drv->sectors_per_track)) ||
         (dh >= drv->heads))) {
      pc->last_disk_err = 0x04u;
      set_ah(pc, 0x04u);
      set_iret_flag(pc, CPU386_CF, true);
      return;
    }
    lba = ((((((uint32_t)cyl * (uint32_t)drv->heads) + (uint32_t)dh) *
             (uint32_t)drv->sectors_per_track) +
            (uint32_t)(sec - 1u)));
    for ((done = 0u); (done < al); (done++)) {
      if (((lba + done) >= drv->total_sectors)) {
        pc->last_disk_err = 0x04u;
        set_ah(pc, 0x04u);
        set_al(pc, done);
        set_iret_flag(pc, CPU386_CF, true);
        return;
      }
      if ((ah == 0x02u)) {
        if (((drv->read_sec == 0) ||
             (!drv->read_sec(drv->ctx, (lba + done), buf)))) {
          pc->last_disk_err = 0x20u;
          set_ah(pc, 0x20u);
          set_al(pc, done);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
        for (uint32_t k = 0u; (k < 512u); (k++)) {
          cpu386_wr_lin((&pc->cpu), ((dst + ((uint32_t)done * 512u)) + k),
                        buf[k]);
          if (pc->cpu.faulted) {
            return;
          }
        }
      } else if ((ah == 0x03u)) {
        if ((drv->read_only || (drv->write_sec == 0))) {
          pc->last_disk_err = 0x03u;
          set_ah(pc, 0x03u);
          set_al(pc, done);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
        for (uint32_t k = 0u; (k < 512u); (k++)) {
          buf[k] =
              cpu386_rd_lin((&pc->cpu), ((dst + ((uint32_t)done * 512u)) + k));
          if (pc->cpu.faulted) {
            return;
          }
        }
        if ((!drv->write_sec(drv->ctx, (lba + done), buf))) {
          pc->last_disk_err = 0x20u;
          set_ah(pc, 0x20u);
          set_al(pc, done);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
      }
    }
    pc->last_disk_err = 0u;
    set_ah(pc, 0u);
    set_al(pc, done);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  }
  case 0x08: { // Get Drive Parameters
    uint16_t max_cyl =
        (((drv->cylinders > 0u) ? (uint16_t)(drv->cylinders - 1u) : 0u));
    uint8_t max_hd = (((drv->heads > 0u) ? (uint8_t)(drv->heads - 1u) : 0u));
    uint8_t n_drv = 0u;
    if (drv->is_hd) {
      if (pc->drives[2].present) {
        n_drv++;
      }
      if (pc->drives[3].present) {
        n_drv++;
      }
      set_r16(pc, CPU386_EBX, 0u);
      // ES:DI は書き換えない（2026-12-08）。DOS 7.10 の区画走査は
      // ES:DI を自分の構造体ポインタとして使い続けるため、ここで
      // DPT（F000:1104）を返すと、次の EDD 読み出しの LBA を ROM の
      // トラップスタブ（E6 F0 CF 90）から読んでしまい、C: が
      // Invalid drive specification になる。DPT は INT 41h の
      // ベクタ（F000:1104）から取れる。
    } else {
      if (pc->drives[0].present) {
        n_drv++;
      }
      if (pc->drives[1].present) {
        n_drv++;
      }
      uint8_t dtype =
          (((drv->total_sectors >= 2880u)
                ? 0x04u
                : ((drv->total_sectors >= 2400u)
                       ? 0x02u
                       : ((drv->total_sectors >= 1440u) ? 0x03u : 0x01u))));
      set_r16(pc, CPU386_EBX, (uint16_t)dtype);
      pc->cpu.sregs[CPU386_ES] = 0xF000u;
      pc->cpu.seg_base[CPU386_ES] = 0xF0000u;
      set_r16(pc, CPU386_EDI, 0xEFC7u);
    }
    set_r16(
        pc, CPU386_ECX,
        (uint16_t)((((max_cyl & 0xFFu) << 8) | (((max_cyl >> 8) & 3u) << 6)) |
                   (drv->sectors_per_track & 0x3Fu)));
    set_r16(pc, CPU386_EDX,
            (uint16_t)(((uint16_t)max_hd << 8) | (uint16_t)n_drv));
    set_ah(pc, 0u);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  }
  case 0x41: { // Check Extensions Present
    if ((bx == 0x55AAu)) {
      set_r16(pc, CPU386_EBX, 0xAA55u);
      set_ah(pc, 0x30u); // EDD 3.0
      set_r16(pc, CPU386_ECX, 0x0007u); // CHS + EDD + 固定ディスク
      set_iret_flag(pc, CPU386_CF, false);
    } else {
      set_ah(pc, 0x01u);
      set_iret_flag(pc, CPU386_CF, true);
    }
    break;
  }
  case 0x42: // Extended Read
  case 0x43: { // Extended Write
    uint32_t dap =
        ((pc->cpu.seg_base[CPU386_DS] + (uint32_t)get_r16(pc, CPU386_ESI)));
    uint16_t count = rd16_lin(pc, (dap + 2u));
    // DAP のバッファは「オフセット:セグメント」の far ポインタ。リニアとして
    // 読むと、セグメントが 0 でない OS（FreeDOS/V の古いカーネルなど）で
    // 別の場所へ書いてしまい、MBR の 55AA が見つからなくなる。
    uint32_t buf = ((((uint32_t)rd16_lin(pc, (dap + 6u)) << 4) +
                     (uint32_t)rd16_lin(pc, (dap + 4u))));
    uint32_t lba = rd32_lin(pc, (dap + 8u));
    uint8_t tmp[512];
    for (uint16_t s = 0u; (s < count); (s++)) {
      if ((ah == 0x42u)) {
        if (((drv->read_sec == 0) ||
             (!drv->read_sec(drv->ctx, (lba + s), tmp)))) {
          pc->last_disk_err = 0x20u;
          set_ah(pc, 0x20u);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
        for (uint32_t k = 0u; (k < 512u); (k++)) {
          uint32_t dst = (((buf + ((uint32_t)s * 512u)) + k));
          cpu386_wr_lin((&pc->cpu), dst, tmp[k]);
          if (pc->cpu.faulted) {
            return;
          }
        }
      } else {
        if ((drv->read_only || (drv->write_sec == 0))) {
          pc->last_disk_err = 0x03u;
          set_ah(pc, 0x03u);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
        for (uint32_t k = 0u; (k < 512u); (k++)) {
          uint32_t src = (((buf + ((uint32_t)s * 512u)) + k));
          tmp[k] = cpu386_rd_lin((&pc->cpu), src);
          if (pc->cpu.faulted) {
            return;
          }
        }
        if ((!drv->write_sec(drv->ctx, (lba + s), tmp))) {
          pc->last_disk_err = 0x20u;
          set_ah(pc, 0x20u);
          set_iret_flag(pc, CPU386_CF, true);
          return;
        }
      }
    }
    pc->last_disk_err = 0u;
    set_ah(pc, 0u);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  }
  case 0x48: { // Extended Get Drive Parameters
    uint32_t buf =
        ((pc->cpu.seg_base[CPU386_DS] + (uint32_t)get_r16(pc, CPU386_ESI)));
    uint16_t size = rd16_lin(pc, buf);
    if ((size < 26u)) {
      set_ah(pc, 0x01u);
      set_iret_flag(pc, CPU386_CF, true);
      return;
    }
    wr32_lin(pc, buf, 0x0002001Au); // size=26, flags=CHS+EDD
    wr32_lin(pc, (buf + 4u), (uint32_t)drv->cylinders);
    wr32_lin(pc, (buf + 8u), (uint32_t)drv->heads);
    wr32_lin(pc, (buf + 12u), (uint32_t)drv->sectors_per_track);
    wr32_lin(pc, (buf + 16u), drv->total_sectors);
    wr32_lin(pc, (buf + 20u), 0u);
    wr16_lin(pc, (buf + 24u), 512u); // 512 B/セクタ
    set_ah(pc, 0u);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  }
  case 0x15: // Get Disk Type (DASD)
    if (drv->is_hd) {
      set_ah(pc, 0x03u); // Fixed disk
      set_r16(pc, CPU386_ECX, (uint16_t)(drv->total_sectors >> 16));
      set_r16(pc, CPU386_EDX, (uint16_t)(drv->total_sectors & 0xFFFFu));
    } else {
      set_ah(pc, 0x02u); // Floppy with change-line
    }
    set_iret_flag(pc, CPU386_CF, false);
    break;
  case 0x16:           // Detect Disk Change
    set_ah(pc, 0x00u); // No change
    set_iret_flag(pc, CPU386_CF, false);
    break;
  default:
    set_ah(pc, 0x01u);
    set_iret_flag(pc, CPU386_CF, true);
    break;
  }
}

static void bios_int15(pc_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  switch (ah) {
  case 0x87: { // Move Block (HIMEM.SYS 用。ES:SI の GDT で src/dst を指す)
    uint16_t words = get_r16(pc, CPU386_ECX);
    uint32_t gdt =
        ((pc->cpu.seg_base[CPU386_ES] + (uint32_t)get_r16(pc, CPU386_ESI)));
    uint32_t src = rd24_lin(pc, (gdt + 0x0Au));
    uint32_t dst = rd24_lin(pc, (gdt + 0x12u));
    for (uint32_t i = 0u; (i < ((uint32_t)words * 2u)); (i++)) {
      uint8_t b = cpu386_rd_phys((&pc->cpu), (src + i));
      cpu386_wr_phys((&pc->cpu), (dst + i), b);
    }
    set_ah(pc, 0x00u);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  }
  case 0x88: { // Get Extended Memory Size (KB above 1MB)
    uint32_t ext_kb =
        (((pc->ram_size > 0x100000u) ? ((pc->ram_size - 0x100000u) / 1024u)
                                     : 0u));
    if ((ext_kb > 0xFFFFu)) {
      ext_kb = 0xFFFFu;
    }
    set_ax(pc, (uint16_t)ext_kb);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  }
  case 0xC0: // Get System Configuration
    pc->cpu.sregs[CPU386_ES] = 0xF000u;
    pc->cpu.seg_base[CPU386_ES] = 0xF0000u;
    set_r16(pc, CPU386_EBX, 0xE6F5u);
    set_ah(pc, 0x00u);
    set_iret_flag(pc, CPU386_CF, false);
    break;
  case 0xC2: { // PS/2 ポインティングデバイス（Microsoft Mouse 8.x が使う）
    const uint8_t al = get_al(pc);
    pc->stat_c2++;
    switch (al) {
    case 0x00: // 有効
      pc->kbd_aux_enabled = true;
      pc->kbd_config |= 0x02u;
      pc->mouse_stream = true;
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    case 0x01: // 無効
      pc->mouse_stream = false;
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    case 0x02: // 状態（BH=ボタン, BL=解像度, CL=レート）
      set_bh(pc, (uint8_t)(pc->mouse_buttons & 0x07u));
      set_bl(pc, pc->mouse_res);
      set_cl(pc, pc->mouse_rate);
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    case 0x03: // リセット（既定値へ）
      pc->mouse_stream = false;
      pc->mouse_rate = 100u;
      pc->mouse_res = 2u;
      pc->mouse_scale = 1u;
      set_bh(pc, 0x00u); // デバイス ID
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    case 0x04: // サンプルレート
      pc->mouse_rate = get_bh(pc);
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    case 0x05: // 初期化（パケット長 3）
      set_bh(pc, 0x03u);
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    case 0x06: // 解像度
      pc->mouse_res = get_bh(pc);
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    case 0x07: // 拡大率
      pc->mouse_scale = get_bh(pc);
      set_ah(pc, 0x00u);
      set_iret_flag(pc, CPU386_CF, false);
      break;
    default:
      set_ah(pc, 0x01u);
      set_iret_flag(pc, CPU386_CF, true);
      break;
    }
    break;
  }
  default:
    set_ah(pc, 0x86u);
    set_iret_flag(pc, CPU386_CF, true);
    break;
  }
}

static void bios_int16(pc_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  uint16_t start = rd_bda16(pc, 0x80u);
  uint16_t end = rd_bda16(pc, 0x82u);
  uint16_t head = rd_bda16(pc, 0x1Au);
  uint16_t tail = rd_bda16(pc, 0x1Cu);
  if ((((start < 0x1Eu) || (end <= start)) || (end > 0x100u))) {
    start = 0x1Eu;
    end = 0x3Eu;
    head = 0x1Eu;
    tail = 0x1Eu;
  }
  switch (ah) {
  case 0x00:
  case 0x10: { // Wait and Read Key
    // DOS 起動完了後の初回キー待ちでネットワークドライブを自動マウント
    if ((pc->net_want_mount && (!pc->net_mounted))) {
      uint16_t i21_seg = (uint16_t)((uint16_t)pc->ram[0x0086u] |
                                    ((uint16_t)pc->ram[0x0087u] << 8));
      if (((i21_seg != 0u) && (i21_seg < 0xC000u))) {
        pc->net_mounted = true;
        uint16_t sp = (uint16_t)((pc->cpu.regs[CPU386_ESP] - 6u) & 0xFFFFu);
        pc->cpu.regs[CPU386_ESP] =
            (((pc->cpu.regs[CPU386_ESP] & 0xFFFF0000u) | (uint32_t)sp));
        uint32_t sp_lin = ((pc->cpu.seg_base[CPU386_SS] + (uint32_t)sp));
        uint16_t ret_ip = (uint16_t)((pc->cpu.eip - 2u) & 0xFFFFu);
        uint16_t ret_cs = pc->cpu.sregs[CPU386_CS];
        uint16_t ret_fl = (uint16_t)(pc->cpu.eflags & 0xFFFFu);
        wr16_lin(pc, (sp_lin + 0u), ret_ip);
        wr16_lin(pc, (sp_lin + 2u), ret_cs);
        wr16_lin(pc, (sp_lin + 4u), ret_fl);
        pc->cpu.eip = 0x1910u;
        return;
      }
    }
    if ((head == tail)) {
      // キーが無ければ OUT 0xF0, AL を再実行する位置へ戻して HLT 待機
      pc->cpu.eip = (((pc->cpu.eip - 2u) & 0xFFFFu));
      pc->cpu.halted = true;
      return;
    }
    set_ax(pc, rd_bda16(pc, head));
    head = (uint16_t)(head + 2u);
    if ((head >= end)) {
      head = start;
    }
    wr_bda16(pc, 0x1Au, head);
    break;
  }
  case 0x01:
  case 0x11: // Check Keystroke
    if ((head == tail)) {
      set_iret_flag(pc, CPU386_ZF, true);
    } else {
      set_ax(pc, rd_bda16(pc, head));
      set_iret_flag(pc, CPU386_ZF, false);
    }
    break;
  case 0x02:
  case 0x12: // Get Shift Flags
    set_al(pc, pc->kbd_shift);
    if ((ah == 0x12u)) {
      set_ah(pc, 0u);
    }
    break;
  default:
    break;
  }
}

static void bios_int19(pc_machine_t *pc) {
  pc_drive_t *drv = find_drive(pc, pc->boot_drive);
  uint8_t buf[512];
  if (((((drv == 0) || (!drv->present)) || (drv->read_sec == 0)) ||
       (!drv->read_sec(drv->ctx, 0u, buf)))) {
    const char *msg = "No bootable disk.\r\n";
    for (int i = 0; (msg[i] != '\0'); (i++)) {
      vga_text_teletype((&pc->vga), 0u, (uint8_t)msg[i], 0x07u);
    }
    pc_bios_sync_vga_bda(pc);
    pc->cpu.halted = true;
    return;
  }
  for (uint32_t i = 0u; (i < 512u); (i++)) {
    pc->ram[(0x7C00u + i)] = buf[i];
  }
  // スタックを捨てて 0000:7C00 へ直接ジャンプ（DL = boot_drive）
  pc->cpu.sregs[CPU386_CS] = 0x0000u;
  pc->cpu.seg_base[CPU386_CS] = 0x00000u;
  pc->cpu.sregs[CPU386_DS] = 0x0000u;
  pc->cpu.seg_base[CPU386_DS] = 0x00000u;
  pc->cpu.sregs[CPU386_ES] = 0x0000u;
  pc->cpu.seg_base[CPU386_ES] = 0x00000u;
  pc->cpu.sregs[CPU386_SS] = 0x0000u;
  pc->cpu.seg_base[CPU386_SS] = 0x00000u;
  pc->cpu.regs[CPU386_ESP] = 0x7C00u;
  pc->cpu.regs[CPU386_EDX] = (uint32_t)pc->boot_drive;
  pc->cpu.eip = 0x7C00u;
  pc->cpu.eflags |= CPU386_IF;
}

static void bios_int1a(pc_machine_t *pc) {
  uint8_t ah = get_ah(pc);
  uint16_t year = 2026u;
  uint8_t mon = 12u;
  uint8_t day = 6u;
  uint8_t hour = 12u;
  uint8_t min = 0u;
  uint8_t sec = 0u;
  if ((pc->get_time != 0)) {
    pc->get_time(pc->time_ctx, (&year), (&mon), (&day), (&hour), (&min),
                 (&sec));
  }
  switch (ah) {
  case 0x00: { // Get System Time (ticks)
    uint32_t t = rd_bda32(pc, 0x6Cu);
    set_r16(pc, CPU386_ECX, (uint16_t)(t >> 16));
    set_r16(pc, CPU386_EDX, (uint16_t)(t & 0xFFFFu));
    set_al(pc, pc->ram[0x0470u]);
    wr_bda8(pc, 0x70u, 0u);
    break;
  }
  case 0x01: { // Set System Time (ticks)
    uint32_t t = ((((uint32_t)get_r16(pc, CPU386_ECX) << 16) |
                   (uint32_t)get_r16(pc, CPU386_EDX)));
    wr_bda32(pc, 0x6Cu, t);
    wr_bda8(pc, 0x70u, 0u);
    break;
  }
  case 0x02: // Get RTC Time (BCD)
    set_r16(pc, CPU386_ECX,
            (uint16_t)(((uint16_t)to_bcd(hour) << 8) | (uint16_t)to_bcd(min)));
    set_r16(pc, CPU386_EDX, (uint16_t)((uint16_t)to_bcd(sec) << 8));
    set_iret_flag(pc, CPU386_CF, false);
    break;
  case 0x04: // Get RTC Date (BCD)
    set_r16(pc, CPU386_ECX,
            (uint16_t)(((uint16_t)to_bcd((uint8_t)(year / 100u)) << 8) |
                       (uint16_t)to_bcd((uint8_t)(year % 100u))));
    set_r16(pc, CPU386_EDX,
            (uint16_t)(((uint16_t)to_bcd(mon) << 8) | (uint16_t)to_bcd(day)));
    set_iret_flag(pc, CPU386_CF, false);
    break;
  default:
    set_iret_flag(pc, CPU386_CF, false);
    break;
  }
}

// INT 33h: マウスドライバ（HLE）。差分は pc_mouse_update が受ける。
static void bios_int33(pc_machine_t *pc) {
  uint8_t fn = get_al(pc);
  pc->stat_int33++;
#ifdef PCEMU_DEBUG
  {
    static uint32_t cnt;
    if ((cnt < 120u)) {
      cnt++;
      fprintf(stderr,
              "INT33 AX=%04X BX=%04X CX=%04X DX=%04X ES=%04X DS=%04X\n",
              (unsigned)get_ax(pc), (unsigned)get_r16(pc, CPU386_EBX),
              (unsigned)get_r16(pc, CPU386_ECX),
              (unsigned)get_r16(pc, CPU386_EDX),
              (unsigned)get_r16(pc, CPU386_ES),
              (unsigned)get_r16(pc, CPU386_DS));
      fflush(stderr);
    }
  }
#endif
  switch (fn) {
  case 0x00: { // リセット（マウスあり: AX=0xFFFF）
    pc->mouse_x = 320;
    pc->mouse_y = 240;
    pc->mouse_dx = 0;
    pc->mouse_dy = 0;
    pc->mouse_buttons = 0u;
    pc->mouse_prev_buttons = 0u;
    pc->mouse_press = 0u;
    pc->mouse_release = 0u;
    pc->mouse_visible = true;
    pc->mouse_xmin = 0;
    pc->mouse_xmax = 639;
    pc->mouse_ymin = 0;
    pc->mouse_ymax = 479;
    pc->mouse_ratio_x = 8u;
    pc->mouse_ratio_y = 8u;
    pc->mouse_thresh_x = 64u;
    pc->mouse_thresh_y = 64u;
    pc->mouse_sub_off = 0u;
    pc->mouse_sub_seg = 0u;
    pc->mouse_sub_mask = 0u;
    set_ax(pc, (uint16_t)(pc->mouse_present ? 0xFFFFu : 0u));
    set_r16(pc, CPU386_EBX, pc->mouse_buttons);
    break;
  }
  case 0x01: // カーソル表示
    pc->mouse_visible = true;
    break;
  case 0x02: // カーソル非表示
    pc->mouse_visible = false;
    break;
  case 0x03: // 位置とボタン
    set_r16(pc, CPU386_ECX, (uint16_t)pc->mouse_x);
    set_r16(pc, CPU386_EDX, (uint16_t)pc->mouse_y);
    set_r16(pc, CPU386_EBX, pc->mouse_buttons);
    break;
  case 0x04: // 位置設定
    pc->mouse_x = (int32_t)get_r16(pc, CPU386_ECX);
    pc->mouse_y = (int32_t)get_r16(pc, CPU386_EDX);
    break;
  case 0x05: // 押したボタン（読んだら消す）
    set_ax(pc, pc->mouse_press);
    set_r16(pc, CPU386_EBX, 1u);
    set_r16(pc, CPU386_ECX, (uint16_t)pc->mouse_x);
    set_r16(pc, CPU386_EDX, (uint16_t)pc->mouse_y);
    pc->mouse_press = 0u;
    break;
  case 0x06: // 離したボタン（読んだら消す）
    set_ax(pc, pc->mouse_release);
    set_r16(pc, CPU386_EBX, 1u);
    set_r16(pc, CPU386_ECX, (uint16_t)pc->mouse_x);
    set_r16(pc, CPU386_EDX, (uint16_t)pc->mouse_y);
    pc->mouse_release = 0u;
    break;
  case 0x07: // 横の範囲
    pc->mouse_xmin = (int32_t)get_r16(pc, CPU386_ECX);
    pc->mouse_xmax = (int32_t)get_r16(pc, CPU386_EDX);
    break;
  case 0x08: // 縦の範囲
    pc->mouse_ymin = (int32_t)get_r16(pc, CPU386_ECX);
    pc->mouse_ymax = (int32_t)get_r16(pc, CPU386_EDX);
    break;
  case 0x0B: // 移動量（読んだら消す）
    set_r16(pc, CPU386_ECX, (uint16_t)(int16_t)pc->mouse_dx);
    set_r16(pc, CPU386_EDX, (uint16_t)(int16_t)pc->mouse_dy);
    pc->mouse_dx = 0;
    pc->mouse_dy = 0;
    break;
  case 0x0C: // ユーザー定義サブルーチン（ES:DX）
    pc->mouse_sub_off = get_r16(pc, CPU386_EDX);
    pc->mouse_sub_seg = get_r16(pc, CPU386_ES);
    pc->mouse_sub_ds = get_r16(pc, CPU386_DS);
    if (((pc->mouse_sub_seg == 0u) && (pc->mouse_sub_off == 0u))) {
      pc->mouse_sub_mask = 0u;
    } else if ((pc->mouse_sub_mask == 0u)) {
      pc->mouse_sub_mask = 0xFFu; // 全イベント
    }
    break;
  case 0x0F: // ミッキー/ピクセル比
    pc->mouse_ratio_x = (uint8_t)get_r16(pc, CPU386_ECX);
    pc->mouse_ratio_y = (uint8_t)get_r16(pc, CPU386_EDX);
    break;
  case 0x13: // 倍速しきい値
    pc->mouse_thresh_x = (uint8_t)get_r16(pc, CPU386_EDX);
    pc->mouse_thresh_y = (uint8_t)get_r16(pc, CPU386_EDX);
    break;
  case 0x14: // ボタン入れ替え（未対応）
    break;
  case 0x1A: // 感度（未対応）
    break;
  case 0x1B: // バージョン・IRQ・種類
    set_ax(pc, 0x0000u);
    set_r16(pc, CPU386_EBX, 0u);
    set_r16(pc, CPU386_ECX, 7u); // 7 = PS/2 相当
    break;
  case 0x24: // ドライバの版と種類（BH=版, BL=副版, CH=種類, CL=IRQ）
    set_r16(pc, CPU386_EBX, 0x0814u); // 8.20
    set_r16(pc, CPU386_ECX, 0x0400u); // 4 = PS/2, IRQ 0
    set_ax(pc, 0x0000u);
    break;
  default:
    break;
  }
}

void pc_bios_trap(pc_machine_t *pc, uint8_t vec) {
#ifdef PCEMU_DEBUG
  {
    // 診断: どの割り込みが来たか（各ベクタの初回と INT 33h の先頭 60 件）
    static uint8_t seen[256];
    static uint32_t cnt33;
    if ((seen[vec] == 0u)) {
      seen[vec] = 1u;
      fprintf(stderr, "BIOSTRAP first vec=%02X AX=%04X\n", (unsigned)vec,
              (unsigned)get_ax(pc));
      fflush(stderr);
    } else if (((vec == 0x33u) && (cnt33 < 60u))) {
      cnt33++;
      fprintf(stderr, "BIOSTRAP int33 AX=%04X BX=%04X CX=%04X DX=%04X\n",
              (unsigned)get_ax(pc), (unsigned)get_r16(pc, CPU386_EBX),
              (unsigned)get_r16(pc, CPU386_ECX),
              (unsigned)get_r16(pc, CPU386_EDX));
      fflush(stderr);
    }
  }
#endif
  switch (vec) {
  case 0x08: { // IRQ 0 タイマー tick (18.2Hz、EOI は F000:E080 の OUT 20h,20h)
    uint32_t t = ((rd_bda32(pc, 0x6Cu) + 1u));
    if ((t >= 0x001800B0u)) {
      t = 0u;
      wr_bda8(pc, 0x70u, 1u);
    }
    wr_bda32(pc, 0x6Cu, t);
    break;
  }
  case 0x09: // IRQ 1 キーボード（EOI は F000:E090 の OUT 20h,20h）
    break;
  case 0x10:
    bios_int10(pc);
    break;
  case 0x11: // Equipment List
    set_ax(pc, rd_bda16(pc, 0x10u));
    break;
  case 0x12: // Conventional Memory Size (KB)
    set_ax(pc, rd_bda16(pc, 0x13u));
    break;
  case 0x13:
    bios_int13(pc);
    break;
  case 0x14: // Serial (not present)
    set_ax(pc, 0u);
    break;
  case 0x15:
    bios_int15(pc);
    break;
  case 0x16:
    bios_int16(pc);
    break;
  case 0x17: // Printer (not present)
    set_ah(pc, 0x01u);
    break;
  case 0x19:
    bios_int19(pc);
    break;
  case 0x1A:
    bios_int1a(pc);
    break;
  case 0x33:
    bios_int33(pc);
    break;
  default:
    break;
  }
}
