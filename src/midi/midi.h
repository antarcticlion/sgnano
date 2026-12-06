// MIDI の低レベル（2026-11-11）。C ボードだけ UART1 GP42(TX)/GP43(RX)、31250 baud、8N1。
// F ボードでは midi_available() が false で、読み書きは 0（GP42/43 はユーザー GPIO）。
// MIDI IN は TLP2361 フォトカプラ（3.3V、非反転）から UART1 RX へ。RX は IRQ で 256 バイトの環へ。
// MIDI OUT は UART1 TX から 3.3V の MIDI OUT 回路へ（まずは blocking）。
// USB MIDI ホスト（midi_usb_host.c）も同じ環と経路を使う。既定は DIN + USB。
#ifndef SGNANO_MIDI_MIDI_H
#define SGNANO_MIDI_MIDI_H

#include <stdbool.h>
#include <stdint.h>

#define MIDI_ROUTE_DIN 0x1u
#define MIDI_ROUTE_USB 0x2u

void midi_init(void);                           // 起動時に 1 回（C ボードだけ）
bool midi_available(void);                      // DIN MIDI が使える（C のみ）
unsigned midi_read(uint8_t *buf, unsigned max); // 受け取ったバイトを読む
unsigned midi_write(const uint8_t *buf,
                    unsigned len);   // MIDI OUT へ書く（選んだ経路へ）
unsigned midi_available_bytes(void); // 読めるバイト数
bool midi_usb_available(void);
uint8_t midi_usb_daddr(
    void); // 引き受けている USB MIDI の機器の番地（無ければ 0）                          // USB MIDI ホストが接続中
void midi_set_route(unsigned in_mask,
                    unsigned out_mask); // bit0 = DIN, bit1 = USB
unsigned midi_input_route(void);
unsigned midi_output_route(void);

// USB MIDI のドライバから受け取ったバイトを環へ入れる
void midi_usb_rx_byte(uint8_t b);
// USB MIDI へ書く（4 バイトパケットに詰め替えて送信リングへ）
unsigned midi_usb_write(const uint8_t *buf, unsigned len);

#endif
