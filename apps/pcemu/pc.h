// IBM PC/AT 互換機（486SX 既定）マシンコア（2026-12-06、apps/pcemu/）。
//
// cpu386（386SX: 24-bit 16MB 空間・A20 制御）＋最小自前 BIOS（HLE）＋
// VGA＋8259A PIC＋8253 PIT＋8042 キーボード＋CMOS/RTC＋FD/HD イメージ。
// SGX に依存しないためホストでもそのまま試験できる。
#ifndef SGNANO_APPS_PCEMU_PC_H
#define SGNANO_APPS_PCEMU_PC_H

#include "cpu386.h"
#include "vga.h"
#include <stdbool.h>
#include <stdint.h>

#define PC_MAX_DRIVES 4u // 0=FD0(0x00), 1=FD1(0x01), 2=HD0(0x80), 3=HD1(0x81)
#define PC_BIOS_TRAP_PORT 0x00F0u // 自前 BIOS トラップ用 I/O ポート
#define PC_NETDRV_TRAP_PORT 0x00F1u // ネットワークドライブ INT 2F トラップ用

typedef struct pc_drive {
  bool present;
  bool is_hd;
  bool read_only;
  uint32_t total_sectors;
  uint16_t cylinders;
  uint8_t heads;
  uint8_t sectors_per_track;
  void *ctx;
  bool (*read_sec)(void *ctx, uint32_t lba, uint8_t *buf512);
  bool (*write_sec)(void *ctx, uint32_t lba, const uint8_t *buf512);
} pc_drive_t;

typedef struct pc_pic {
  uint8_t imr;
  uint8_t irr;
  uint8_t isr;
  uint8_t vec_base;
  uint8_t icw_step;
  uint8_t icw1;
  uint8_t read_isr; // OCW3: 0=IRR 読出, 1=ISR 読出
} pc_pic_t;

typedef struct pc_machine {
  cpu386_t cpu;
  vga_state_t vga;

  uint8_t *ram;       // コンベンショナル＋拡張メモリ（呼び出し側が確保）
  uint32_t ram_size;  // 最低 1MB（0x100000）、最大 16MB（386SX）
  uint8_t rom[65536];    // F000:0000..FFFF 最小 BIOS ROM
  uint8_t vga_rom[16384]; // C000:0000..C3FF VGA BIOS ROM（識別用の最小）
  bool a20_enabled;

  pc_pic_t pic[2]; // 0=マスタ, 1=スレーブ
  uint8_t pit_ctrl[3];
  uint16_t pit_reload[3];
  uint16_t pit_count[3];
  uint8_t pit_latch_lo[3];
  uint8_t port61;

  uint8_t cmos_idx;
  uint8_t cmos[128];

  // キーボードキュー（スキャンコード＋ASCII ペア）
  uint16_t key_q[32];
  uint8_t key_head;
  uint8_t key_tail;
  uint8_t kbd_last_scan;
  uint8_t kbd_status;
  uint8_t kbd_shift; // BDA 0040:0017 相当
  bool kbd_a20_cmd;  // 8042 コマンド 0xD1 の次に来る 0x60 書き込みを A20 と解釈
  bool kbd_read_outport; // 8042 コマンド 0xD0 の次の 0x60 読み出し

  // PS/2 マウス（8042 の aux ポート、IRQ 12）
  uint8_t kbd_config;      // 8042 のコンフィグバイト（bit1 = aux IRQ）
  uint8_t kbd_aux_buf[32]; // aux の出力待ち（0x60 で読む）
  uint8_t kbd_aux_head;
  uint8_t kbd_aux_tail;
  bool kbd_out_valid;      // 8042 の応答（コンフィグ・テスト）が 0x60 にある
  bool kbd_key_pending;    // キーボードのスキャンコードが 0x60 待ち
  uint8_t kbd_key_buf[32]; // キーボードの出力（キーと 8042 の ACK）
  uint8_t kbd_key_head;
  uint8_t kbd_key_tail;
  uint8_t kbd_out_kind;    // 0=なし, 1=キー, 2=aux, 3=8042 の応答
  uint8_t kbd_out_byte;
  uint8_t kbd_cmd;         // 0=なし、0xED/0xF0/0xF3 の引数待ち
  uint8_t kbd_leds;
  uint8_t kbd_scancode_set;
  uint8_t kbd_typematic;
  bool kbd_aux_cmd;     // 0xD4 の次に来る 0x60 書き込みを aux コマンドと解釈
  bool kbd_cfg_cmd;     // 0x60（write config）の次に来る 0x60 書き込み
  bool kbd_aux_enabled; // 0xA8 で有効
  bool mouse_stream;    // 0xF4 で有効（ストリームモード）
  uint8_t mouse_expect; // 次の aux 書き込みの意味（0=なし, 1=レート, 2=解像度）
  uint8_t mouse_rate;   // サンプルレート（10..200、既定 100）
  uint8_t mouse_res;    // 解像度（0..3、既定 2 = 4/mm）
  uint8_t mouse_scale;  // 拡大率（1 = 1:1、2 = 2:1）
  int32_t mouse_rem_x;  // パケットにする残りの移動量
  int32_t mouse_rem_y;
  uint8_t mouse_btn_prev; // 前回のボタン（パケット生成用）
  uint32_t stat_int33;    // 診断: INT 33h の回数
  uint32_t stat_aux_cmd;  // 診断: aux コマンドの回数
  uint32_t stat_aux_rd;   // 診断: aux 読み出しの回数
  uint32_t stat_aux_pkt;  // 診断: パケット生成の回数
  uint32_t stat_kbd_cmd;  // 診断: キーボードへのコマンド・引数の回数
  uint32_t stat_kbd_rd;   // 診断: キーボード出力の読み出し回数
  uint32_t stat_c2;       // 診断: INT 15h AH=C2h の回数
  uint32_t stat_8042_cmd; // 診断: 8042 へのコマンドの回数
  uint32_t stat_irq[16];  // 診断: IRQ ごとの発報回数
  uint32_t stat_vec[256]; // 診断: PIC が返したベクタごとの回数

  pc_drive_t drives[PC_MAX_DRIVES];
  uint8_t last_disk_err;
  uint8_t boot_drive; // 0x00 (FD0) or 0x80 (HD0)

  // 8237 DMA (Ch2: FDC 用) + uPD765 FDC（MS-DOS 4.0 等の直接アクセス対応）
  uint16_t dma2_addr;
  uint16_t dma2_cnt;
  uint8_t dma2_page;
  bool dma_ff;
  uint8_t fdc_dor;
  uint8_t fdc_cyl[2];
  uint8_t fdc_st0;
  uint8_t fdc_cmd[10];
  uint8_t fdc_cmd_len;
  uint8_t fdc_cmd_need;
  uint8_t fdc_res[8];
  uint8_t fdc_res_len;
  uint8_t fdc_res_pos;
  bool fdc_irq_pending;

  // ネットワークドライブ（INT 2Fh AX=11xxh リダイレクタ、netdrv.c）
  void *net_ctx;
  bool (*net_trap)(struct pc_machine *pc);
  bool net_want_mount;
  bool net_mounted;
  uint16_t net_old_2f_off;
  uint16_t net_old_2f_seg;

  // 現在時刻コールバック（任意、INT 1Ah / CMOS RTC 用）
  void *time_ctx;
  void (*get_time)(void *ctx, uint16_t *year, uint8_t *mon, uint8_t *day,
                   uint8_t *hour, uint8_t *min, uint8_t *sec);

  // PS/2 互換マウス（INT 33h HLE、sgx->mouse から更新）
  bool mouse_present;
  bool mouse_visible;
  int32_t mouse_x;
  int32_t mouse_y;
  int32_t mouse_dx;
  int32_t mouse_dy;
  uint8_t mouse_buttons;      // bit0 左, bit1 右, bit2 中
  uint8_t mouse_prev_buttons;
  uint8_t mouse_press;        // 押した瞬間のビット（0x05 用）
  uint8_t mouse_release;      // 離した瞬間のビット（0x06 用）
  int32_t mouse_xmin, mouse_xmax, mouse_ymin, mouse_ymax;
  uint8_t mouse_ratio_x;      // 0x0F（既定 8）
  uint8_t mouse_ratio_y;
  uint8_t mouse_thresh_x;     // 0x13（既定 64）
  uint8_t mouse_thresh_y;
  uint16_t mouse_sub_off;     // 0x0C ユーザー定義サブルーチン
  uint16_t mouse_sub_seg;
  uint16_t mouse_sub_ds;      // サブルーチン呼び出し時の DS
  uint8_t mouse_sub_mask;     // サブルーチンを呼ぶイベントのマスク
  bool mouse_call_pending;    // ファーコール待ち
  uint8_t mouse_call_events;  // イベントの種類（AX に渡す）
  int32_t mouse_call_prev_x;  // SI に渡す前回の x
  int32_t mouse_call_prev_y;  // DI に渡す前回の y

  // 18.2Hz タイマー用サイクル蓄積
  uint64_t pit_cycle_accum;
  uint32_t cpu_hz; // 既定 16,000,000 (386SX-16 相当)
} pc_machine_t;

void pc_mouse_update(pc_machine_t *pc, int32_t dx, int32_t dy,
                     uint8_t buttons);

void pc_init(pc_machine_t *pc, uint8_t *ram, uint32_t ram_size,
             uint8_t *vram_256k);
void pc_attach_drive(pc_machine_t *pc, uint8_t bios_drv, uint32_t total_sectors,
                     bool read_only, bool (*rd)(void *, uint32_t, uint8_t *),
                     bool (*wr)(void *, uint32_t, const uint8_t *), void *ctx);
void pc_reset(pc_machine_t *pc, uint8_t boot_drive);
void pc_set_cpu_model(pc_machine_t *pc, uint32_t model);
void pc_push_key(pc_machine_t *pc, uint8_t scancode, uint8_t ascii);
void pc_set_shift(pc_machine_t *pc, uint8_t shift_flags);
void pc_raise_irq(pc_machine_t *pc, uint8_t irq);
uint32_t pc_run(pc_machine_t *pc, uint32_t max_cycles);

// BIOS 内部ハンドラ（pc.c と bios.c 間で共有）
void pc_bios_install_rom(pc_machine_t *pc);
void pc_bios_init_bda(pc_machine_t *pc);
void pc_bios_trap(pc_machine_t *pc, uint8_t vec);
void pc_bios_sync_vga_bda(pc_machine_t *pc);

#endif
