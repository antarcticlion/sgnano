// USB MIDI ホスト（2026-11-11）。TinyUSB 0.18 には MIDI ホストクラスが無いので、
// アプリ独自のクラスドライバとして usbufi.c の app_drivers[] に登録する。
// Audio Control + MIDI Streaming の 2 インターフェースを 1 つとして扱い、bulk IN/OUT を開く。
// 受け取った USB-MIDI の 4 バイトパケットは midi_usb_rx_byte() へ、送信は 4 バイトパケットへ
// 詰め替えて bulk OUT へ流す。DIN の midi.c と同じ環を共有する。
#ifndef SGNANO_MIDI_USB_HOST_H
#define SGNANO_MIDI_USB_HOST_H

#include <stdbool.h>
#include <stdint.h>
#include "tusb.h"

bool midi_usb_host_mounted(void);
unsigned midi_usb_host_write(const uint8_t *buf, unsigned len);
void midi_usb_host_task(
    void); // USB タスク（core0）から tuh_task() のあとに呼ぶ

// クラスドライバの受け口。登録は usbufi.c の app_drivers[] にまとめる（2026-11-18）。
// ここで usbh_app_driver_get_cb を定義すると、usbufi.c の UFI / ECM と重なり、
// リンカがどちらか一方だけを採る（MIDI を足したとき LAN が載らなくなった）。
bool midih_init(void);
bool midih_deinit(void);
uint16_t midih_open(uint8_t rhport, uint8_t daddr,
                    const tusb_desc_interface_t *itf_desc, uint16_t max_len);
bool midih_set_config(uint8_t daddr, uint8_t itf_num);
bool midih_xfer_cb(uint8_t daddr, uint8_t ep_addr, xfer_result_t result,
                   uint32_t xferred_bytes);
void midih_close(uint8_t daddr);

void midi_usb_host_stat(char *buf,
                        unsigned n); // 切り分け用の数（遠隔コマンド MIDISTAT）

#endif
