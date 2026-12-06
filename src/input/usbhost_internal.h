// USB ホストの内部で共有するもの（2026-10-03 のリファクタリングで usbkbd.c を分けたとき）
//
// 公開の API は従来どおり `usbkbd.h`（呼び出し側は変わらない）。ここはファイル間の受け渡しだけ。
//   usbkbd.c   … キーボード本体（キーのリング、配列、LED、NKRO、リピート）
//   usbhost.c  … ホストの中核（初期化・タスク、TinyUSB からの呼び出しの振り分け、レポートの再要求、張り直し）
//   usbwatch.c … ホストの見張りと作り直し（列挙の失敗・機器の減少・無入力・制御転送の詰まり）
//   usbhw.c    … 診断の道具（割り込み EP のレジスタ操作、epx の実験、ハードの状態表示）
//   usbdiag.c  … 機器の素性・一覧・状態の表示、生存確認
#ifndef SGNANO_INPUT_USBHOST_INTERNAL_H
#define SGNANO_INPUT_USBHOST_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include "tusb.h"
#include "input/usbkbd.h"

// ---- usbhost.c ----
extern bool usbhost_mount_seen[]; // [addr] マウントの通知が来た（usbhost.c）
extern unsigned
    usbhost_mounted_n; // マウントされている機器の数（ハブ自身も含む）
extern uint8_t usbhost_hid_daddr
    [CFG_TUH_HID]; // HID インタフェースごとの機器アドレス（0 = 未使用）
extern uint32_t usbhost_hid_last_ms[CFG_TUH_HID]; // 最後にレポートが来た時刻
void usbhost_disable_seq_error_panic(void);

// ---- usbkbd.c（キーボード本体）----
void kbd_init(usbkbd_layout_t layout);
void kbd_reset(void); // ホストを作り直したとき（つながり・リング・NKRO を戻す）
void kbd_hid_mount(
    uint8_t daddr,
    uint8_t inst); // ブートプロトコルのキーボードがマウントされた
void kbd_hid_umount(uint8_t daddr, uint8_t inst);
bool kbd_is_keyboard(uint8_t daddr); // 使っているキーボードのアドレスか
void kbd_boot_report(const uint8_t *report, uint16_t len);
void kbd_nkro_report(uint8_t inst, const uint8_t *report, uint16_t len);
void kbd_set_report_done(uint8_t daddr, uint8_t idx, uint16_t len);
void kbd_task(void); // リピートと LED（usbkbd_task から）
void kbd_poll_start(
    uint8_t daddr,
    uint8_t
        inst); // ハブ越しのロースピードのキーボードを GET_REPORT で読む（2026-11-16）
void kbd_poll_stop(uint8_t daddr, uint8_t inst);
bool kbd_polling(
    uint8_t daddr,
    uint8_t inst); // GET_REPORT で読めている（割り込みのレポートは捨てる）
void kbd_poll_task(void);
void kbd_get_report_done(uint8_t daddr, uint8_t idx, uint16_t len);
void kbd_trace_int(const uint8_t *report,
                   uint16_t len); // 切り分けの記録（KBDTRACE）
void kbd_print_info(void);
#define NKRO_REPORT_ID 0x04

// ---- usbwatch.c ----
extern volatile uint32_t
    usbwatch_host_restarts; // ホストを作り直した回数（原因はログの restarting the USB host stack 行）
void usbwatch_drop_check(void);
void usbwatch_abort_check(
    void); // 列挙を打ち切った機器を、ホストを作り直して拾い直す（2026-10-24）
void usbwatch_stuck_check(void);
void usbwatch_idle_check(void);
void usbwatch_reinit_check(void);
void usbwatch_enum_stall_check(
    void); // 覚えた機器がいない・列挙が止まったら作り直す（2026-10-04）
void usbwatch_on_mount(
    uint32_t vidpid); // tuh_mount_cb から: アドレスと機器の対応を覚える
void usbwatch_on_hid_mount(
    uint8_t
        daddr); // tuh_hid_mount_cb から: 入力機器として覚える（見張りの対象）
void usbwatch_on_dev_mount(
    uint8_t
        daddr); // tuh_mount_cb から: 親ハブのポートの作り直しを取りやめる（2026-10-28）
void usbwatch_on_umount(
    uint8_t daddr); // tuh_umount_cb から: 利用者が抜いたなら忘れる

#endif
