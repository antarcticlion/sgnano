// USB ゲームパッド（HID、2026-09-25）
//
// パッドは**ブートプロトコルを持たない**（`tuh_hid_interface_protocol()` が NONE を返す）ので、
// キーボードやマウスのように決まった並びで届かない。**レポート記述子を解釈して**
// 軸・ハットスイッチ・ボタンの位置を求める。
//
// 対応する範囲:
//   - Generic Desktop の X(0x30) Y(0x31) Z(0x32) Rx(0x33) Ry(0x34) Rz(0x35)、Hat switch(0x39)
//   - Button ページ(0x09)のボタン（最大32個）
//   - レポートID あり・なしの両方
// ボタンは F310 の D モードの並び（X A B Y LB RB LT RT BACK START LS RS）に正規化する。
// DS3・Switch Pro は記述子のボタン順が違うので、機種ごとの対応表で変換する。
// 独自形式のパッド（PS3 の DualShock など）は、これだけでは正しく読めないことがある。
// そのときは生レポートを見て個別に対応する（`U` キーで出せる）。
#ifndef SGNANO_INPUT_USBPAD_H
#define SGNANO_INPUT_USBPAD_H

#include <stdbool.h>
#include <stdint.h>

#define USBPAD_MAX 4  // 同時に扱うパッドの数（画面は26..29行目に1台1行）
#define USBPAD_AXES 6 // X, Y, Z, Rx, Ry, Rz

typedef struct {
    bool connected;
    uint16_t vid, pid;
    uint8_t daddr, inst;
    // 解釈できた内容
    bool has_axis[USBPAD_AXES];
    bool has_hat;
    uint8_t buttons_n; // ボタンの数（0 = 無し）
    // いまの値
    int16_t axis[USBPAD_AXES]; // -127..127 に正規化した値
    uint8_t hat;               // 0..7 = 方向（0=上、時計回り）、8以上 = 中立
    uint32_t buttons;     // bit0 = ボタン1。DS3/Switch は F310 の並びに正規化
    uint32_t buttons_raw; // 記述子の宣言順の生ビット（DS3/Switch は生のボタン）
    uint8_t layout;       // USBPAD_LAYOUT_*
    // 診断用
    uint32_t reports;
    uint8_t raw[16];
    uint8_t raw_n;
} usbpad_t;

enum {
    USBPAD_LAYOUT_GENERIC = 0,
    USBPAD_LAYOUT_F310,
    USBPAD_LAYOUT_DS3,
    USBPAD_LAYOUT_SWITCH
};

// `usbkbd.c` から呼ぶ。パッドとして引き受けたら true
bool usbpad_mount(uint8_t daddr, uint8_t instance, const uint8_t *desc_report,
                  uint16_t desc_len);
void usbpad_umount(uint8_t daddr, uint8_t instance);
bool usbpad_report(uint8_t daddr, uint8_t instance, const uint8_t *report,
                   uint16_t len);
void usbpad_reset(void);

// アプリから使う
unsigned usbpad_count(void);            // つながっている数
const usbpad_t *usbpad_get(unsigned i); // i 番目（0..USBPAD_MAX-1）
void usbpad_print_info(void);
// 定期的に呼ぶ（DualShock 3 の有効化の面倒を見る）
void usbpad_task(void);
// 制御転送で現在の状態を1回読む（インタラプトが黙っているときの切り分け）
void usbpad_get_report_once(unsigned idx);
// 応答しないパッドを揺さぶる試し
// DualShock 3 の有効化をやり直す / 振動を止める
void usbpad_ds3_init(void);
// 振動を設定する（right = 小さいモーターのオン/オフ、left = 大きいモーターの強さ 0..255）
void usbpad_ds3_rumble(uint8_t right_on, uint8_t left_force);
// LED を切り替える（出力レポートが反映されているかの確認用）
void usbpad_ds3_leds(uint8_t mask);
// 振動のデモ（間に停止を挟みながら段階的に鳴らす）
void usbpad_ds3_rumble_demo(void);
// 画面表示用: いまの振動の設定と、デモで鳴らしている段階
void usbpad_ds3_rumble_get(uint8_t *right, uint8_t *left);
const char *usbpad_ds3_demo_what(void);
bool usbpad_ds3_present(void);
// 指定したアドレスのパッドが入力レポートを出しているか（張り直しの要否の判断用）
bool usbpad_has_reports(uint8_t daddr);
// このアドレス・インスタンスがパッドか / パッドの入力レポートの長さ（張り直し用）
bool usbpad_is_pad(uint8_t daddr, uint8_t inst);
uint16_t usbpad_report_len(uint8_t daddr);
bool usbpad_rumble(unsigned i, uint8_t weak, uint8_t strong);
bool usbpad_port_status(unsigned i); // 親ハブのポートの状態を出す（suspend か）
bool usbpad_reset_port(
    unsigned
        i); // 親ハブのポートをリセットする   // DS3 だけ対応（weak 0/1、strong 0..255）
// 以下 3 つは番号を確かめる（ハブ用の番地で載っている・ポート 1〜15。2026-12-04、監査 H3）。範囲外は false
// ハブのポート状態を番号で直接読む（診断、2026-11-29）
bool usbhub_port_status(unsigned hub, unsigned port);
// ハブのポートをリセットして列挙をやり直す（診断、2026-11-29）
bool usbhub_port_reset(unsigned hub, unsigned port);
// ハブのポートの電源を入れ直す（診断、2026-11-30）。前の入れ直しの途中なら false
bool usbhub_port_power_cycle(unsigned hub, unsigned port);
void usbdiag_poll(void); // 上の電源の入れ直しの待ちを進める（USB のタスクから）
// そのパッドのレポート数（増えているかで張り直しの要否を決める）
uint32_t usbpad_reports_of(uint8_t daddr);
// この DS3 はまだ有効化待ち（レポートが0件でも異常ではない）
bool usbpad_waiting_for_enable(uint8_t daddr);
// この機器は DualShock 3 か（張り直しを入れてはいけない相手）
bool usbpad_is_ds3(uint8_t daddr);
// 手順（有効化・ハンドシェイク）を踏まないと喋らない機器か（張り直し禁止の相手）
bool usbpad_needs_setup(uint8_t daddr);
// 出力レポートを割り込み OUT から出すか、制御転送から出すかを切り替える
bool usbpad_toggle_int_out(void);
// HID の SET_PROTOCOL(report) を生の制御転送で送る（切り分け用）
void usbpad_set_protocol_report(unsigned idx);
// 機器に現在の設定値を聞く / 設定を入れ直す
void usbpad_get_configuration(void);
// 要求長を変えて制御 IN を投げる（短い転送が壊れていないかの切り分け）
void usbpad_ctrl_in_len(void);
// パッドの EP0 を正しいサイズで開き直す（epx 共用の使い回し対策）
void usbpad_reopen_ep0(unsigned size);
void usbpad_set_configuration(void);
void usbpad_set_report_done(uint8_t daddr, uint8_t idx, uint16_t len);
void usbpad_set_idle(unsigned idx,
                     uint8_t duration); // 単位 4ms、0 = 変化時のみ
void usbpad_get_report_done(uint8_t daddr, uint8_t idx, uint16_t len);
const char *usbpad_axis_name(unsigned a);

#endif
