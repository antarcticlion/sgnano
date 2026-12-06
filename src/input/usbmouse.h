// USB HID マウス（ホスト、第6段階の追加・2026-09-25）
//
// キーボードと同じネイティブ USB ポートにぶら下げる。**ブートプロトコル**で受けるので、
// レポートは `{ボタン, X, Y}`（3バイト）固定。ホイールを載せる機器は4バイト目に入れてくる。
// TinyUSB が `_hidh_default_protocol = HID_PROTOCOL_BOOT` で自動的にブートに切り替えるため、
// レポート記述子を解釈する必要はない（キーボードと同じ考え方）。
//
// TinyUSB の HID コールバックは1組しかないので、`usbkbd.c` が受けて種類ごとにここへ渡す。
#ifndef SGNANO_INPUT_USBMOUSE_H
#define SGNANO_INPUT_USBMOUSE_H

#include <stdbool.h>
#include <stdint.h>

// ボタン（TinyUSB の MOUSE_BUTTON_* と同じ並び）
#define USBMOUSE_BTN_LEFT 0x01
#define USBMOUSE_BTN_RIGHT 0x02
#define USBMOUSE_BTN_MIDDLE 0x04

typedef struct {
    bool connected;
    uint16_t vid, pid;
    int32_t x, y, wheel;     // 起動（または接続）からの累計移動量
    int8_t last_dx, last_dy; // 直前のレポートの移動量
    int8_t last_wheel;
    bool has_wheel;   // レポート記述子にホイールがあった
    bool report_mode; // レポートプロトコルで受けている（ブートではない）
    bool poll_ctrl;   // インタラプトではなく制御転送(GET_REPORT)で読んでいる
    uint32_t poll_ok, poll_fail;
    uint8_t buttons;  // いま押されているボタン
    uint32_t reports; // 受け取ったレポート数
    uint8_t
        last_len;  // 直前のレポートのバイト数（3=ブート、4=レポートプロトコル）
    bool used_map; // 直前のレポートを記述子どおりに読んだか
    uint8_t raw[8]; // 直前のレポートの生データ
    uint8_t raw_n;
    uint8_t raw_w[8]; // ホイールが0でなかった最後のレポート（生データ）
    uint8_t raw_w_n;
    uint32_t wheel_events; // ホイールが動いたレポートの数
    uint8_t byte_active;   // 値が0以外になったことのあるバイト位置（bit0=先頭）
    uint8_t len_seen; // 見たレポート長の種類（bit3=3バイト, bit4=4バイト…）
} usbmouse_state_t;

// `usbkbd.c` から呼ぶ
void usbmouse_reset(void); // 状態を初期化する
void usbmouse_mount(uint8_t daddr, uint8_t instance, const uint8_t *desc_report,
                    uint16_t desc_len,
                    bool low_speed_behind_hub); // マウスの HID が生えた
void usbmouse_task(void);                       // 制御転送での読み取りを進める
void usbmouse_umount(uint8_t daddr, uint8_t instance); // 抜けた
void usbmouse_report(const uint8_t *report,
                     uint16_t len); // ブートレポートが届いた

// アプリから使う
bool usbmouse_connected(void);
uint8_t usbmouse_addr(void);        // 使っているマウスのアドレス（0xFF = 無し）
unsigned usbmouse_report_len(void); // 期待するレポート長（記述子から。既定4）
// レポートが届いたアドレスへ乗り換える（二重登録対策）。乗り換えたら true
bool usbmouse_rebind(uint8_t daddr, uint8_t instance);
const usbmouse_state_t *usbmouse_state(void);
void usbmouse_raw_dump(
    void); // GET_REPORT の生のレポートの環をログへ出して空にする（切り分け用、2026-11-07）
void usbmouse_print_info(void);
void usbmouse_probe(void);           // 制御転送が生きているか確かめる
void usbmouse_get_report_once(void); // GET_REPORT を1回投げて結果を見る
// GET_REPORT の完了（usbkbd.c のコールバックから振り分けられる）
void usbmouse_get_report_done(uint8_t daddr, uint8_t idx, uint8_t report_id,
                              uint8_t report_type, uint16_t len);
void usbmouse_clear_travel(void); // 累計移動量を0に戻す

#endif
