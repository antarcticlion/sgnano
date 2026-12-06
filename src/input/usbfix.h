// TinyUSB のホストの回避と見張り（`usbfix.c`）。統計と口を公開する。
#ifndef SGNANO_INPUT_USBFIX_H
#define SGNANO_INPUT_USBFIX_H

#include <stdint.h>

extern volatile bool
    usbfix_ctrl_busy; // 制御転送の最中（SETUP から状態の段の完了まで。2026-10-24）
void usbfix_ctrl_done(void);
void usbfix_config_skip_poll(
    void); // HID のレポート記述子が STALL したインタフェースを飛ばす（USB のタスクから）
extern volatile uint32_t usbfix_set_config_skips;
void usbfix_trace(uint8_t kind, uint8_t addr, uint8_t ep, uint16_t len,
                  uint16_t extra); // USB の出来事の記録（usbfix.c）
void usbtrace_boot(
    void); // 起動のとき: 前の起動の記録を usbtrace_prev へ                         // 打ち切り・作り直しで最中を下ろす
extern volatile uint32_t
    usbfix_enum_releases; // 列挙の assert で列挙中の印を下ろした回数
extern volatile uint32_t
    usbfix_stale_removals; // attach のときに同じポートの古い機器を外した回数（2026-11-05、積み残し 51）
extern volatile uint32_t
    usbfix_slow_reset_waits; // 1a40:0101 ハブでリセット後に 100ms 待った回数（2026-11-20）
void usbfix_enum_release_at(
    uint8_t rhport, uint8_t hub,
    uint8_t port); // 消えた機器の列挙を解放（2026-11-05）
extern volatile uint32_t
    usbfix_setup_at_us; // 最後に SETUP を出した時刻（詰まったときのログ）
extern uint8_t usbfix_setup_last
    [8]; // 最後に出した SETUP（詰まったときにログへ、2026-10-10）
extern volatile uint32_t usbfix_setups;         // SETUP を出した回数
extern volatile uint8_t usbfix_setup_last_addr; // 最後に SETUP を出した宛先
extern volatile uint32_t
    usbfix_int_out_skipped; // 使わない割り込み OUT を開かなかった回数
extern volatile uint32_t
    usbfix_setaddr_ignored; // SET_ADDRESS の状態の段が返らず、新しいアドレスで続けた回数（2026-11-30）
extern volatile uint32_t
    usbfix_hub_desc_fixes; // ハブ記述子の wValue を直した回数

void usbfix_hub_rearm_request(
    uint8_t daddr); // ハブの見張りを張り直す（0 = 見つかったハブ全部）
bool usbfix_hub_rearm_test(
    uint8_t
        daddr); // 実機の試し: 見張りを取り下げてから張り直す（0 = 先頭のハブ）
void usbfix_reset(void);

#endif
