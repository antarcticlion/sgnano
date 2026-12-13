// VGA エミュレーション（2026-12-06、apps/pcemu/）。
//
// 段 1: テキストモード（Mode 00h..03h、0xB8000）＋全 VGA レジスタ骨格＋
//       INT 10h VGA BIOS サービス。
// 段 2: Mode 13h（320x200x256）・Mode 12h（640x480x16 プレーナ）・CGA 描画。
#ifndef SGNANO_APPS_PCEMU_VGA_H
#define SGNANO_APPS_PCEMU_VGA_H

#include <stdbool.h>
#include <stdint.h>

#define VGA_VRAM_SIZE (256u * 1024u)

typedef struct vga_state {
  uint8_t *vram; // 256KB（4 プレーン x 64KB、呼び出し側が確保）
  uint8_t mode;  // 現在の BIOS ビデオモード（0x03=80x25 テキスト等）
  uint16_t cols;
  uint16_t rows;
  uint8_t active_page;
  uint8_t cursor_x[8];
  uint8_t cursor_y[8];
  uint8_t cursor_start;
  uint8_t cursor_end;

  // VGA ハードウェアレジスタ
  uint8_t misc_out;
  uint8_t seq_idx;
  uint8_t seq[8];
  uint8_t gc_idx;
  uint8_t gc[16];
  uint8_t crtc_idx;
  uint8_t crtc[32];
  uint8_t ac_idx;
  bool ac_flip;
  uint8_t ac[32];
  uint8_t dac_w_idx;
  uint8_t dac_w_sub;
  uint8_t dac_r_idx;
  uint8_t dac_r_sub;
  uint8_t dac[256 * 3]; // 6-bit RGB (0..63)
  uint8_t latch[4];
  uint8_t status1;

  bool dirty;
} vga_state_t;

void vga_init(vga_state_t *v, uint8_t *vram_256k);
void vga_set_mode(vga_state_t *v, uint8_t mode, bool clear_mem);
uint8_t vga_mem_read(vga_state_t *v, uint32_t addr);
void vga_mem_write(vga_state_t *v, uint32_t addr, uint8_t val);
uint8_t vga_io_read(vga_state_t *v, uint16_t port);
void vga_io_write(vga_state_t *v, uint16_t port, uint8_t val);

// テキストモード補助（INT 10h から使用）
void vga_text_put_cell(vga_state_t *v, uint8_t page, uint8_t col, uint8_t row,
                       uint8_t ch, uint8_t attr);
void vga_text_get_cell(const vga_state_t *v, uint8_t page, uint8_t col,
                       uint8_t row, uint8_t *ch, uint8_t *attr);
void vga_text_scroll_up(vga_state_t *v, uint8_t page, uint8_t lines,
                        uint8_t attr, uint8_t r0, uint8_t c0, uint8_t r1,
                        uint8_t c1);
void vga_text_scroll_down(vga_state_t *v, uint8_t page, uint8_t lines,
                          uint8_t attr, uint8_t r0, uint8_t c0, uint8_t r1,
                          uint8_t c1);
void vga_text_teletype(vga_state_t *v, uint8_t page, uint8_t ch, uint8_t attr);

#endif
