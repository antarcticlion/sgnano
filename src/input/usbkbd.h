// USB HID キーボード（ホスト、第6段階）
//
// RP2350 のネイティブ USB ポートをホストにして、OTG ケーブル経由でキーボードを直結する。
// ハブは使わない（`tusb_config.h` の `CFG_TUH_HUB=0`）。
//
// 取り出し方は UART と同じ「1文字ずつ」。`usbkbd_getchar()` が押されたキーを返す。
// UART からの入力と同じ経路（`handle_key()`）へ流すので、どちらからでも同じ操作ができる。
#ifndef SGNANO_INPUT_USBKBD_H
#define SGNANO_INPUT_USBKBD_H

#include <stdbool.h>
#include <stdint.h>

// キー配列。記号の位置だけが変わる（英字・数字は共通）
typedef enum {
    USBKBD_LAYOUT_US = 0, // AT104（英語）
    USBKBD_LAYOUT_JIS,    // OADG109（日本語）
    USBKBD_LAYOUT_PC98,   // PC-98（日本語）
    USBKBD_LAYOUT_NICOLA, // 親指シフト（日本語）
    USBKBD_LAYOUT_FR,     // AZERTY（フランス語）
    USBKBD_LAYOUT_DE,     // QWERTZ（ドイツ語）
    USBKBD_LAYOUT_ES,     // スペイン語
    USBKBD_LAYOUT_PT,     // ポルトガル語
    USBKBD_LAYOUT_IT,     // イタリア語
} usbkbd_layout_t;

// USB ホストを開始する（stdio の後、表示を始める前に呼ぶ）
void usbkbd_init(usbkbd_layout_t layout);

// TinyUSB の処理を進める。**こまめに呼ぶこと**（アプリのループと待ちの中から）
void usbkbd_task(void);

// 押されたキーを1つ取り出す。無ければ -1
int usbkbd_getchar(void);
int usbkbd_getkey(
    int *
        rich); // 同じものを返し、*rich に修飾キーつきの形（keycode.h の KEY_MOD_*。2026-10-18）

// 制御・表示用
bool usbkbd_connected(void);
// いま押されているか（2026-10-16、Ruby の Machine.key_down?）。key はキーのコード（keycode.h。英字は大文字・小文字どちらでも、
// 記号は Shift なしの字）か、修飾キーの USBKBD_MOD_*。USB キーボードだけ（UART のキーは押している間が分からない）
#define USBKBD_MOD_SHIFT 0x100
#define USBKBD_MOD_CTRL 0x101
#define USBKBD_MOD_ALT 0x102
bool usbkbd_key_down(int key);
uint16_t usbkbd_vid(void);
uint16_t usbkbd_pid(void);
void usbkbd_set_layout(usbkbd_layout_t layout);
usbkbd_layout_t usbkbd_layout(void);
const char *
usbkbd_layout_name(usbkbd_layout_t layout); // "AT104" "OADG109" "AZERTY" など
void usbkbd_print_info(void);
// USB の線の状態（VBUS / 接続検出 / 速度 / D+D-）を出す。認識されないときの切り分け用
void usbkbd_print_usb_state(void);
// ホストのハードウェア状態（SIE・エラー記録・NAK・SOF・端点プール）を出す
void usbkbd_print_hw(void);
// つながっている全機器に制御転送を投げて届くか確かめる（バスの生死確認）
void usbkbd_probe_all(void);
// USB ホストスタックを作り直す（止まった機器を立て直す最後の手段）
// キーボードの LED（bit0=Num, bit1=Caps, bit2=Scroll, bit3=Compose, bit4=Kana）。
// ロックキーを打てば自動で反転するので、普段は呼ばなくてよい。
void usbkbd_set_leds(uint8_t mask);
uint8_t usbkbd_leds(void);

void usbkbd_restart(void);
bool usbkbd_request_restart(
    const char *why); // ドライバから頼む（間隔の下限は守る）
// RP2350 固有のエラー記録をクリアする（HCD は触っていない）
void usbkbd_clear_ep_errors(void);
// 出したまま返らない転送を TinyUSB から取り下げる（usbhw.c）
bool usbkbd_cancel_xfer(uint8_t daddr, uint8_t ep_addr);
// 【実験】バルク IN を epx で読む（usbhw.c）。受け取ったバイト数、失敗は -1
// 裏読み（2026-10-09）: 最初のパケットを出してすぐ戻り、USB の割り込みで読み進める。完了は TinyUSB のイベントで届く
void usbfix_hub_rearm_poll(
    void); // ポートの状態の読み出しに失敗したハブの見張りを張り直す（usbfix.c、2026-10-23）
extern volatile uint32_t usbfix_hub_rearms;
// NAK のときの再試行の設定（RP2350 固有の切り分け用）
void usbkbd_set_nak_poll(unsigned retry, unsigned delay_us);
void kbd_trace_mark(uint8_t src, uint8_t a,
                    uint8_t b); // 画面までの道の印（2026-11-16、切り分け）
void kbd_trace_dump(
    void); // キーボードのレポートの記録を出す（遠隔コマンド KBDTRACE、2026-11-16）
bool kbd_poll_set(
    bool
        on); // ハブ越しのロースピードのキーボードを GET_REPORT で読むか（KBDPOLL ON / OFF）
// マウントされている USB 機器の数（ハブ自身も含む）
unsigned usbkbd_device_count(void);
unsigned usbkbd_hub_count(void); // マウントされているハブの数
extern volatile bool
    usbwatch_hold_drop; // 立っている間は「機器が減った」で USB ホストを作り直さない（usbwatch.c、Doom の間）
// つながっている機器を一覧で出す（ハブも含む。ハブは mount コールバックが来ないため）
void usbkbd_print_devices(void);
// 割り込みエンドポイント i（0..14 = EP1..EP15）を 1 行で: 向き・有効・アドレス・EP 番号・間隔・機器（ファイラーの F8、2026-10-10）
void usbdiag_int_ep_line(unsigned i, char *buf, unsigned n);
// 機器が名乗っているクラス/サブクラス/プロトコルを出す（0 なら引き受け手のいない機器）
void usbkbd_dump_interfaces(uint8_t daddr);

// 統計（切り分け用）
// USB のタスクと usb_lock（2026-10-23、usbhost.c）。TinyUSB とその上の層を使う所は usb_lock を持つ（アプリのタスクはループの間ずっと持つ）
void usb_lock_init(void); // core1 のアプリのタスクで、ほかより先に
void usb_lock(void);      // 重ねて取れる
void usb_unlock(void);
unsigned
usb_unlock_all(void); // 持っている段数をすべて返して、その数を返す（待つ間に）
void usb_relock(unsigned n); // 返した段数を取り直す
void usbtask_start(void);    // usbkbd_init のあと（USB のタスクを作る）
bool usbtask_running(void); // USB のタスクが TinyUSB を回している（2026-11-16）
extern volatile bool
    usb_delay_unlock; // TinyUSB の待ちで usb_lock を手放す（起動バナーの間だけ。usbhost.c）                   // usbkbd_init のあと（USB のタスクを作る）
extern volatile uint32_t usbtask_runs;

extern volatile uint32_t usbkbd_reports;  // 受け取った HID レポート数
extern volatile uint32_t usbkbd_overflow; // 取り出しが追いつかず捨てたキー数
extern volatile uint32_t
    usbkbd_task_max_us; // tuh_task() 1回の最長所要時間（列挙中は長い）
extern volatile uint32_t
    usbkbd_reinit_count; // 列挙に失敗してホストスタックを作り直した回数
extern volatile uint32_t
    usbkbd_seq_err; // データシーケンスエラーの回数（panic させずに数える）
extern volatile uint32_t
    usbkbd_stuck_restarts; // 制御転送が詰まって作り直した回数
extern volatile uint32_t
    usbkbd_enum_stall_restarts; // 列挙が途中で止まった機器のために作り直した回数
extern volatile uint32_t
    usbkbd_usb_irqs; // USB 割り込みの発報回数（バスの生死確認）
extern volatile uint32_t usbkbd_led_sets;  // LED を送れた回数
extern volatile uint32_t usbkbd_led_fails; // LED の送信が失敗した回数
extern volatile uint32_t usbkbd_hid_rearm; // レポートが途切れて要求し直した回数
extern volatile uint32_t
    usbkbd_hid_rearm_fail; // 要求し直しても受け付けられなかった回数

#endif
