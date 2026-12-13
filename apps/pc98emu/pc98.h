// NEC PC-9801SX 互換（386SX / EGC 16色 /
// YM2608B・YM2203）エミュレータコア（2026-12-06） 自前最小 HLE BIOS により
// GPL/LGPL や実機 ROM なしで FreeDOS(98) 等を起動可能。
#ifndef SGNANO_PC98EMU_PC98_H
#define SGNANO_PC98EMU_PC98_H

#include "cpu386.h"
#include <stdbool.h>
#include <stdint.h>

#define PC98_BIOS_TRAP_PORT 0x00F0u
#define PC98_NETDRV_TRAP_PORT 0x00F1u
#define PC98_MAX_DRIVES                                                        \
  4u // 0=FD0(90h/30h), 1=FD1(91h/31h), 2=HD0(80h), 3=HD1(81h)
#define PC98_TVRAM_SIZE 16384u // A0000..A3FFF (テキスト文字 8KB + 属性 8KB)
#define PC98_GVRAM_BANK_SIZE (32768u * 4u) // 1 バンク: 640x400 4プレーン 128KB
#define PC98_GVRAM_SIZE (PC98_GVRAM_BANK_SIZE * 2u) // 2 バンク (256KB)
#define PC98_BIOS_ROM_SIZE 98304u                   // BIOS ROM (96KB)
#define PC98_PCM86_FIFO_SIZE 32768u                 // 86 PCM FIFO (32KB)
#define PC98_PCM86_FIFO_MASK 32767u

typedef struct {
  bool present;
  bool is_hd;
  bool read_only;
  uint8_t da_ua;     // 0x90 (1MB 2HD), 0x30 (1.44MB), 0x80 (SASI/IDE HD)
  uint16_t sec_size; // 1024 (2HD) or 512 (1.44MB / HD)
  uint16_t cylinders;
  uint8_t heads;
  uint8_t sectors_per_track;
  uint32_t total_sectors;
  void *ctx;
  bool (*read_sec)(void *ctx, uint32_t lba, uint8_t *buf, uint16_t sec_size);
  bool (*write_sec)(void *ctx, uint32_t lba, const uint8_t *buf,
                    uint16_t sec_size);
} pc98_drive_t;

typedef struct {
  uint8_t irr;
  uint8_t isr;
  uint8_t imr;
  uint8_t vec_base;
  uint8_t icw_step;
  uint8_t icw1;
  uint8_t read_isr; // OCW3: 0=IRR 読み出し, 1=ISR 読み出し
} pc98_pic_t;

// uPD7220 GDC (テキスト / グラフィック) コマンド・パラメータ状態
typedef struct {
  uint8_t cmd;
  uint8_t param[16];
  uint8_t param_cnt;
  uint8_t rd_buf[16];
  uint8_t rd_pos;
  uint8_t rd_len;
  uint32_t ead;   // VRAM ワードアドレス (18bit)
  uint8_t dot;    // ワード内ビット位置 (0..15)
  uint8_t pitch;  // 1 行ワード数 (既定 40 = 80 バイト)
  uint16_t mask;  // 16bit 描画マスク (既定 0xFFFF)
  uint8_t zoom;   // ズーム倍率
  uint8_t v_dir;  // VECTW 方向 (0..7)
  uint8_t v_fig;  // VECTW 図形種別
  uint16_t v_dc;  // VECTW ドット数
  int16_t v_d;
  int16_t v_d1;
  int16_t v_d2;
  uint16_t scroll_addr; // SCROLL パーティション先頭ワードアドレス
} pc98_gdc_t;

// EGC (Enhanced Graphic Charger) + GRCG + uPD7220 GDC + VRAM
typedef struct {
  uint8_t *tvram; // 16KB (A0000..A3FFF)
  uint8_t *gvram; // 256KB (2 banks x 4 planes x 32KB: 0=B, 1=R, 2=G, 3=I)
  uint32_t dirty_blk[2][64]; // 16B ブロック更新ビットマップ (2048bit/bank)
  uint32_t tvram_dirty_rows; // テキスト行 (bit0..24) の更新ビットマップ
  pc98_gdc_t gdc_t;          // マスタ GDC (テキスト 0x60/0x62)
  pc98_gdc_t gdc_g;          // スレーブ GDC (グラフィック 0xA0/0xA2)
  uint8_t disp_bank; // ポート 0xA4 (0 or 1)
  uint8_t draw_bank; // ポート 0xA6 (0 or 1)
  bool text_dirty;
  bool gfx_dirty;
  bool text_on;
  bool gfx_on;
  bool analog_16; // ポート 0x6A bit0: 1=アナログ16色
  bool egc_on;    // ポート 0x6A bit4 (0x07 で拡張)
  uint8_t pal_idx;
  uint8_t pal_rgb[16][3]; // 4-bit (0..15) R, G, B
  uint8_t grcg_mode;      // ポート 0x7C
  uint8_t grcg_tile[4];   // ポート 0x7E
  uint8_t grcg_tile_idx;
  // EGC レジスタ (0x04A0..0x04AE)
  uint16_t egc_access; // 04A0
  uint16_t egc_fgbg;   // 04A2
  uint16_t egc_ope;    // 04A4
  uint16_t egc_fgc;    // 04A6
  uint16_t egc_mask;   // 04A8
  uint16_t egc_bgc;    // 04AA
  uint16_t egc_sft;    // 04AC
  uint16_t egc_leng;   // 04AE
  uint16_t egc_lastvram[4];
  uint16_t egc_patreg[4];
  // PEGC (PC-9821 の 256色パックトピクセル。2026-12-08)
  bool pegc_256;    // ポート 0x6A = 0x21 (256色) / 0x20 (16色)
  bool pegc_single; // 0x69 (1画面) / 0x68 (2画面)
  bool pegc_packed; // E0100 bit0: 0 = パックトピクセル, 1 = プレーン
  bool pegc_linear; // E0102 bit0: リニア FB を出す
  bool pegc_pal_dirty; // sgnano のパレットへ反映する必要あり
  uint8_t pegc_bank_a; // E0004: A8000 窓の 32KB バンク
  uint8_t pegc_bank_b; // E0006: B0000 窓の 32KB バンク
  uint8_t pegc_regs[0x80]; // E0100..E017F (バイト単位のレジスタ)
  uint8_t pegc_pat_mask;   // パターンの範囲 (15/31)
  // プレーンモードの 16 ビットアクセス用ラッチ（ページ 0/1）
  uint16_t pegc_planar_lo[2];
  uint16_t pegc_planar_off[2];
  bool pegc_planar_valid[2];
  uint16_t pegc_planar_rd[2];
  uint16_t pegc_planar_rd_off[2];
  bool pegc_planar_rd_valid[2];
  // E0110 のブロック長、E0112/E0113 のシフト、VRAM-to-VRAM の作業バッファ
  uint16_t pegc_planar_remain;
  bool pegc_planar_first_w;
  bool pegc_planar_first_r;
  uint8_t pegc_planar_shift[64];
  uint8_t pegc_planar_shift_cnt;
  uint8_t pegc_pal_idx;  // 0xA8 (0..255)
  uint8_t pegc_pal[256][3]; // 8-bit R, G, B
  uint8_t pegc_line; // 0x9A8: 0 = 400ライン (24kHz), 1 = 480ライン (31kHz)
  // 0x9A0 の読み出しステータス選択と、0x68/0x6A のモード F/F 状態
  uint8_t status_sel;
  uint8_t ff68[8];   // 0x68: F/F 番号 0..7 の状態
  uint8_t ff6a[0x80]; // 0x6A: F/F 番号 0..0x7F の状態
  uint8_t dpms;       // 0x9A2: DPMS コントロール（PC-9821）
  bool display_off;   // 0x68 0x0E/0x0F: 全画面の表示 OFF
  // sgnano ネイティブの 256色（モード 3）ドライバ用（2026-12-08）。
  // ポート 0xE004 = 1 で有効。0xC00000..0xC4AFFF の 300KB の窓が
  // モード 3 の FB（描画ページ）に直結する。PEGC より軽い経路。
  bool native_256;
  // カーソル・GDC 状態
  uint8_t cur_x;
  uint8_t cur_y;
  bool cur_visible;
  uint8_t lines_mode; // 0=25行, 1=20行
  uint8_t gdc_vsync_cnt;
  uint8_t cg_code_lo;
  uint8_t cg_code_hi;
  uint8_t cg_line;
} pc98_video_t;

// YM2608B (OPNA) / YM2203 (OPN) + PC-9801-86 PCM FIFO 音源状態
typedef struct {
  bool is_opna;      // true=YM2608B (86), false=YM2203 (26K)
  uint8_t addr_lo;   // 0x188
  uint8_t addr_hi;   // 0x18C
  uint8_t regs[512]; // 0..255 (OPN/SSG/FM0..2), 256..511 (FM3..5/ADPCM)
  uint8_t status;    // Timer A/B flags (bit0=TA, bit1=TB)
  uint16_t timer_a_reload;
  uint8_t timer_b_reload;
  uint32_t timer_a_cnt;
  uint32_t timer_b_cnt;
  uint8_t timer_ctrl; // Reg 0x27
  // 簡易リアルタイム合成状態（ホスト試験向けフォールバック）
  uint32_t ssg_phase[3];
  uint32_t ssg_noise_phase;
  uint32_t ssg_lfsr;
  uint32_t fm_phase[6];
  uint8_t fm_keyon; // bit 0..5
  uint8_t s86_id;   // ポート 0xA460 (0x40=86, 0x00=26K)
  // PC-9801-86 PCM FIFO (0xA466 / 0xA468 / 0xA46A / 0xA46C)
  uint8_t *pcm86_fifo; // 外部 32KB バッファ（PSRAM アリーナ配置）
  uint32_t pcm86_rd;
  uint32_t pcm86_wr;
  uint32_t pcm86_used;
  uint32_t pcm86_phase; // Q16 リサンプル位相
  int16_t pcm86_cur_l;
  int16_t pcm86_cur_r;
  uint16_t pcm86_irq_wm; // IRQ 発報しきい値（バイト数）
  uint8_t pcm86_ctrl;    // 0xA468 制御レジスタ（bit4 除く）
  uint8_t pcm86_dac;     // 0xA46A DAC 形式（bit6=8bit, bit5=L, bit4=R）
  uint8_t pcm86_vol[8];  // 0xA466 各系統音量 (0=最大..15=無音)
  uint8_t pcm86_lr_clk;  // 0xA466 bit0 L/R クロック
  bool pcm86_irq_flag;   // 0xA468 bit4 割り込みフラグ (0 書きでクリア)
  bool pcm86_irq_pending;
  // 外部本格音源バックエンド（ymfm YM2608B/YM2203）フック
  void *synth_ctx;
  void (*synth_write)(void *ctx, uint8_t bank, uint8_t reg, uint8_t val);
  void (*synth_mix)(void *ctx, int32_t *mix_lr, uint32_t frames,
                    uint32_t sample_rate);
  bool (*synth_active)(void *ctx);
} pc98_opna_t;

typedef struct pc98_machine {
  cpu386_t cpu;
  uint8_t *ram;
  uint32_t ram_size;
  // PSRAM の連続した空きが 1 つに取れないとき、RAM を 2 つのブロックに分ける
  // （2026-12-09、実機の 4MB）。ram2 は線形アドレス ram_split から。
  uint8_t *ram2;
  uint32_t ram_split;
  uint8_t *rom; // E8000..FFFFF (96KB 外部バッファ、PSRAM アリーナ配置)
  bool a20_enabled;
  uint8_t mem_16m_ctrl; // I/O 0x43B: bit2=1 で 16MB 空間を通常メモリに

  pc98_pic_t pic[2];
  uint8_t pit_ctrl[3];
  uint16_t pit_reload[3];
  uint16_t pit_count[3];
  uint8_t pit_latch_lo[3];
  uint8_t ppi_port_c;
  uint8_t beep_on;
  uint8_t mouse_port_c; // 0x7FDD (bit4=0 でマウスタイマー IRQ 13 許可)
  uint8_t mouse_rate;   // 0xBFDB (0=120Hz, 1=60Hz, 2=30Hz, 3=15Hz)
  int32_t mouse_acc_x;  // PC-98 バスマウス累積移動量 X
  int32_t mouse_acc_y;  // PC-98 バスマウス累積移動量 Y
  int16_t mouse_lat_x;  // HC ラッチ値 X (-128..127)
  int16_t mouse_lat_y;  // HC ラッチ値 Y (-128..127)
  uint8_t mouse_btn;    // bit0=左, bit1=右, bit2=中
  bool mouse_enabled;   // バスマウス有効フラグ

  // キーボードキュー（上位 8bit = PC-98 スキャンコード, 下位 8bit = ASCII）
  uint16_t key_q[32];
  uint8_t key_head;
  uint8_t key_tail;
  uint8_t kbd_last_scan;
  uint8_t kbd_status;
  uint8_t kbd_shift; // SHIFT/CAPS/KANA/GRPH/CTRL

  pc98_video_t vid;
  pc98_opna_t opna;
  pc98_drive_t drives[PC98_MAX_DRIVES];
  uint8_t boot_daua;

  void *time_ctx;
  void (*get_time)(void *ctx, uint16_t *year, uint8_t *mon, uint8_t *day,
                   uint8_t *hour, uint8_t *min, uint8_t *sec);

  uint64_t pit_cycle_accum;
  uint32_t vsync_cycle_accum;
  uint32_t cpu_hz; // 16,000,000 (386SX-16)
  bool vsync_armed;
  bool vsync_external;
  bool pit_external;
  bool opna_external;
  bool gvram_direct;
  uint8_t gvram_mapped_bank;
  // PEGC のリニア FB（sgnano のモード 3 のページ 0/1。2026-12-08）
  uint8_t *pegc_fb[2];
  // ネットワークドライブ (DOS INT 2Fh リダイレクタ) フック
  void *net_ctx;
  bool (*net_trap)(struct pc98_machine *pc);
  bool net_want_mount;
  bool net_mounted;
  uint16_t net_old_2f_off;
  uint16_t net_old_2f_seg;
} pc98_machine_t;

// マシン API
void pc98_init(pc98_machine_t *pc, uint8_t *ram, uint32_t ram_size,
               uint8_t *tvram_16k, uint8_t *gvram_256k, uint8_t *rom_96k,
               uint8_t *pcm86_32k, bool is_opna);
// RAM の上の部分を別のブロックにする（split は 1MB 以上・4KB の倍数）。
// ram2 が NULL なら 1 ブロックのまま。
void pc98_set_ram_split(pc98_machine_t *pc, uint8_t *ram2, uint32_t split);
void pc98_attach_drive(pc98_machine_t *pc, uint8_t da_ua, uint16_t sec_size,
                       uint32_t total_sectors, bool read_only,
                       bool (*rd)(void *, uint32_t, uint8_t *, uint16_t),
                       bool (*wr)(void *, uint32_t, const uint8_t *, uint16_t),
                       void *ctx);
void pc98_attach_hdd(pc98_machine_t *pc, uint8_t da_ua, uint16_t sec_size,
                     uint16_t cylinders, uint8_t heads, uint8_t spt,
                     uint32_t total_sectors, bool read_only,
                     bool (*rd)(void *, uint32_t, uint8_t *, uint16_t),
                     bool (*wr)(void *, uint32_t, const uint8_t *, uint16_t),
                     void *ctx);
void pc98_reset(pc98_machine_t *pc, uint8_t boot_daua);
void pc98_push_key(pc98_machine_t *pc, uint8_t scancode, uint8_t ascii);
void pc98_raise_irq(pc98_machine_t *pc, uint8_t irq);
void pc98_vsync_irq(pc98_machine_t *pc);
uint32_t pc98_mouse_hz(const pc98_machine_t *pc);
void pc98_mouse_irq(pc98_machine_t *pc);
void pc98_mouse_update(pc98_machine_t *pc, int32_t dx, int32_t dy,
                       uint8_t buttons);
uint32_t pc98_pit0_hz(const pc98_machine_t *pc);
uint32_t pc98_run(pc98_machine_t *pc, uint32_t max_cycles);
uint32_t pc98_run_fast(pc98_machine_t *pc, uint32_t max_cycles);
uint32_t pc98_run_fast_size(void);
void pc98_set_fast_runner(uint32_t (*fn)(pc98_machine_t *, uint32_t));

// ビデオ・EGC (egc.c)
void pc98_vid_init(pc98_video_t *v, uint8_t *tvram_16k, uint8_t *gvram_128k);
uint8_t pc98_bus_rd(pc98_machine_t *pc, uint32_t addr);
void pc98_bus_wr(pc98_machine_t *pc, uint32_t addr, uint8_t val);
uint8_t pc98_vid_mem_rd(pc98_video_t *v, uint32_t addr);
void pc98_vid_mem_wr(pc98_video_t *v, uint32_t addr, uint8_t val);
bool pc98_egc_word_wr(pc98_video_t *v, uint32_t addr, uint16_t value);
bool pc98_egc_word_rd(pc98_video_t *v, uint32_t addr, uint16_t *out);
uint8_t pc98_vid_io_rd(pc98_video_t *v, uint16_t port);
void pc98_vid_io_wr(pc98_video_t *v, uint16_t port, uint8_t val);
void pc98_egc_io_wr16(pc98_video_t *v, uint16_t port, uint16_t val);
void pc98_tvram_clear(pc98_video_t *v, uint8_t attr);
void pc98_tvram_putc(pc98_video_t *v, uint16_t ch, uint8_t attr);

// YM2608B / YM2203 + 86 PCM (opna.c)
void pc98_opna_init(pc98_opna_t *o, uint8_t *pcm86_32k, bool is_opna);
uint8_t pc98_opna_io_rd(pc98_opna_t *o, uint16_t port);
void pc98_opna_io_wr(pc98_opna_t *o, uint16_t port, uint8_t val);
void pc98_opna_tick(pc98_machine_t *pc, uint32_t cycles);
void pc98_opna_tick_us(pc98_machine_t *pc, uint32_t dt_us);
uint32_t pc98_opna_samples_to_next_irq(const pc98_opna_t *o,
                                       uint32_t sample_rate);
bool pc98_opna_tick_samples(pc98_machine_t *pc, uint32_t samples,
                            uint32_t sample_rate);
bool pc98_opna_audio_active(const pc98_opna_t *o);
void pc98_opna_mix(pc98_opna_t *o, int16_t *stereo_out, uint32_t frames,
                   uint32_t sample_rate);

// 自前最小 BIOS (bios98.c)
void pc98_bios_install_rom(pc98_machine_t *pc);
void pc98_bios_init_work(pc98_machine_t *pc);
void pc98_bios_trap(pc98_machine_t *pc, uint8_t vec);

#endif
