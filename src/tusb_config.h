// TinyUSB の設定（USB HID ホスト専用、第6段階）
//
// RP2350 のネイティブ USB ポートを**ホスト**として使う
// 【訂正 2026-12-04】いまはハブ 4 台・機器 11 台・HID / MSC / UFI / ECM / MIDI（app driver）。
// TinyUSB は外部のマスター（scripts/tinyusb_patch.sh）。以下の「第6段階」の説明は経緯。
// （OTG ケーブル経由でキーボード直結）。ハブは使わない前提。
// デバイス側（USB-CDC）は使わない。コンソールは UART(GP44/45) に移した。
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C" {
#endif

// ---- 共通 ----
#ifndef CFG_TUSB_MCU
#error "CFG_TUSB_MCU が未定義（pico-sdk の tinyusb_common が定義するはず）"
#endif
#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS OPT_OS_NONE
#endif
// 列挙がうまくいかないときは CMake で -DSGNANO_USB_DEBUG=1（または2）にすると
// TinyUSB が経過を出す。既定は 0（出さない）。
#ifndef CFG_TUSB_DEBUG
#ifdef SGNANO_USB_DEBUG
#define CFG_TUSB_DEBUG SGNANO_USB_DEBUG
#else
#define CFG_TUSB_DEBUG 0
#endif
#endif

// ログの出力先を RAM の環状バッファへ差し替える
// （`-DSGNANO_USB_LOG_RAM=ON` のとき）。UART へ直接出すと待ち時間で
// 列挙のタイミングが変わり、失敗が再現しなくなるため。
#if SGNANO_USB_LOG_RAM
#define CFG_TUSB_DEBUG_PRINTF sgnano_usb_log
#endif

// DMA を使う転送バッファの置き場所と境界
#ifndef CFG_TUH_MEM_SECTION
#define CFG_TUH_MEM_SECTION
#endif
#ifndef CFG_TUH_MEM_ALIGN
#define CFG_TUH_MEM_ALIGN __attribute__((aligned(4)))
#endif

// ---- ホスト ----
#define CFG_TUH_ENABLED 1
#define CFG_TUH_MAX_SPEED OPT_MODE_FULL_SPEED // ネイティブ USB は Full Speed
#define BOARD_TUH_RHPORT 0

// ハブ対応。**ハブを4台まで**（段数ではなく台数。ハブ用のアドレスが
// この数だけある）。
// 【2026-10-03】3 だと、ドック + ハブ2台 + 光学ドライブ（中にハブを
// 持つ複合機）で4台になり、後から列挙されたハブが
// `enum_request_set_addr` の assert（アドレスが尽きた）で止まって、
// その先のキーボードが載らなかった（リセット10回中3回。どのハブが
// 先に来るかで変わる）。
// ハブは CFG_TUH_DEVICE_MAX より後ろのアドレスを使う
// （usbh.c: TOTAL_DEVICES = CFG_TUH_DEVICE_MAX + CFG_TUH_HUB）。
// ハブ経由のロースピード機器には PRE パケットが要るが、rp2040/rp2350 の
// ドライバが面倒を見る。
#define CFG_TUH_HUB 4
// 目標構成: キーボード + マウス + パッド2 + USBメモリ2 = 6台。
// 2026-11-07: USB 機器を 11 台まで載せられるようにする
// （ユーザー指示。はじめ 12 台にしたが、ハブ 4 台と合わせて 16 になり
// 番地が 4 ビットの 15 を 1 つ溢れるので、11 台 + ハブ 4 台 = 15 にした）。
// usbh.c の TOTAL_DEVICES = DEVICE_MAX + HUB なので、**ハブはアドレス
// 12〜15** を使う。
// 【訂正 2026-12-04】マスターでは端点は HCD の ep_pool（CFG_TUH_RP2_EP_POOL 48 枠、
// EP0 も 1 枠）から取る。以前の「割り込み EP の枠 15 本」は 0.18.0 のときのもの。
#define CFG_TUH_DEVICE_MAX 11

// 【2026-11-30】TinyUSB マスター（外部チェックアウト）の RP2 ホストは、
// EP0 も含めて機器ごとに 1 枠使うソフトの ep_pool を持つ
// （1 枠 24 バイト）。既定は USB_MAX_ENDPOINTS（16、EPX 用の 1 を引いて
// 15 枠）で、ハブ 3 + 機器 4 でもう満杯になり、次の機器の EP0 が開けない
// （2 段目のハブの先のパッドが列挙できなかった）。
// ホストは全端点が EPX の 64 バイトを共用するので、枠を増やしても
// DPRAM は食わない。48 枠で 1.15 KB。
#define CFG_TUH_RP2_EP_POOL 48

#define CFG_TUH_CDC 0
// USB メモリ（マスストレージ）。バルク転送なので
// 【訂正 2026-12-04】マスターでは ep_pool から 2 枠使う（以前の「8 本の枠は使わない」は 0.18.0）。
#define CFG_TUH_MSC 4 // 同時に4台まで（USBメモリ4本の構成に合わせる）
// 0.21.0 の内蔵 MIDI ホストは使わない（midih_open 等が自前と衝突）。
// 自前は SGNANO_MIDI_USB_HOST で有効にする。
#define CFG_TUH_MIDI 0
// 自前の USB MIDI ホスト（src/midi/midi_usb_host.c、2026-11-11。
// 2026-11-30 に再開）。
#define SGNANO_MIDI_USB_HOST 1
#define CFG_TUH_VENDOR 0

// キーボードは HID インタフェースを複数持つことがある（キー用と
// コンシューマキー用など）。キーボード2 + マウス2 + パッド2台ぶんで
// 足りるよう 10 にしてある（1本あたり約130バイト）。
#define CFG_TUH_HID 10
#define CFG_TUH_HID_EPIN_BUFSIZE 64
#define CFG_TUH_HID_EPOUT_BUFSIZE 64

// 列挙で構成記述子を丸ごと読むバッファ。
// 【2026-10-04】512 にしてみたら悪くなったので 256 のまま。
// 256 では起動時にときどき `process_enumeration 1496: ASSERT FAILED`
// （構成記述子がこれより長い。ドックの 2109:8817 らしい）で、その機器の
// 列挙が打ち切られる（usbfix.c が解放して先へ進む）。512 にすると
// assert は消えたが、その長い記述子を読む制御転送が返らず tuh_task() が
// 抜けなくなり、ウォッチドッグの再起動の連鎖が W 20回で6回起きた
// （256 では0回）。打ち切りがかえって身を守っている。
#define CFG_TUH_ENUMERATION_BUFSIZE 256

#ifdef __cplusplus
}
#endif

#endif
