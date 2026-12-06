// USB HID キーボード（ホスト、第6段階）
//
// ---- 方針 ----
// * **ブートプロトコル**で受ける（レポート記述子を解釈しない）。キーボードなら必ず対応していて、
//   レポートは 8バイト固定 {修飾キー, 予約, キーコード x6} と決まっているため扱いが簡単。
// * 前回のレポートと比べて「新しく押されたキー」だけを文字にしてリングへ積む。
// * 押しっぱなしのリピートは自前で行う（USB 側はリピートしない）。
// * 取り出し方は UART と同じ1文字ずつ。`main.c` の `handle_key()` へ同じ経路で流す。

//
// 【2026-10-03】ホストの中核・見張り・診断の道具は usbhost.c / usbwatch.c / usbhw.c / usbdiag.c へ分けた。
// ここはキーボード本体だけ。公開の API（usbkbd.h）は変えていない。

#include "input/usbkbd.h"
#include "input/usbhost_internal.h"
#include "input/keycode.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"
#include "class/hid/hid.h"

volatile uint32_t usbkbd_overflow;

// ---- 押されたキーのリング ----
#define KEY_RING 32u
static uint8_t ring[KEY_RING];
static uint16_t ring_rich
    [KEY_RING]; // 修飾キーつきの形（keycode.h の KEY_MOD_*。2026-10-18）
static volatile uint8_t ring_w, ring_r;

static void push_key(uint8_t c, uint16_t rich) {
    const uint8_t n = (uint8_t)((ring_w + 1u) % KEY_RING);
    if ((n == ring_r)) {
        usbkbd_overflow++;
        return;
    } // いっぱい。古いものは残す
    ring[ring_w] = c;
    ring_rich[ring_w] = rich;
    ring_w = n;
}

int usbkbd_getkey(int *rich) {
    if ((ring_r == ring_w))
        return -1;
    const uint8_t c = ring[ring_r];
    *rich = ring_rich[ring_r];
    ring_r = (uint8_t)((ring_r + 1u) % KEY_RING);
    return c;
}
int usbkbd_getchar(void) {
    int r;
    return usbkbd_getkey((&r));
}

// ---- 状態 ----
static uint8_t dev_addr_kbd =
    0xFF; // つながっているキーボードのアドレス（0xFF = なし）
static uint8_t inst_kbd;
static uint16_t dev_vid, dev_pid;
static usbkbd_layout_t cur_layout = USBKBD_LAYOUT_US;

static hid_keyboard_report_t
    prev;                   // 前回のレポート（新しく押されたキーを見るため）
static uint8_t repeat_code; // リピート中のキーコード（0 = なし）
static uint32_t repeat_at_ms;
#define REPEAT_DELAY_MS 400u // 押してからリピートが始まるまで
#define REPEAT_RATE_MS 40u   // リピートの間隔

bool usbkbd_connected(void) {
    return ((dev_addr_kbd != 0xFF));
}
uint16_t usbkbd_vid(void) {
    return dev_vid;
}
uint16_t usbkbd_pid(void) {
    return dev_pid;
}
usbkbd_layout_t usbkbd_layout(void) {
    return cur_layout;
}
void usbkbd_set_layout(usbkbd_layout_t l) {
    cur_layout = l;
}
const char *usbkbd_layout_name(usbkbd_layout_t l) {
    switch (l) {
    case USBKBD_LAYOUT_JIS:
        return "OADG109";
    case USBKBD_LAYOUT_PC98:
        return "PC98";
    case USBKBD_LAYOUT_NICOLA:
        return "親指シフト";
    case USBKBD_LAYOUT_FR:
        return "AZERTY";
    case USBKBD_LAYOUT_DE:
        return "QWERTZ";
    case USBKBD_LAYOUT_ES:
        return "Español";
    case USBKBD_LAYOUT_PT:
        return "Português";
    case USBKBD_LAYOUT_IT:
        return "Italiano";
    default:
        return "AT104";
    }
}

// ---- キーコード -> 文字 ----
// US 配列は TinyUSB の表をそのまま使う（[キーコード][シフトの有無]）
// 【2026-10-03】文字の表は**フラッシュに置く**（キーを押したときだけ読む。SRAM を空けるため）
static const uint8_t __in_flash("kbd") us_tbl[128][2] = {HID_KEYCODE_TO_ASCII};

// JIS 配列で US と違うところだけ。キーコードは同じで、刻印と記号の位置が違う。
typedef struct {
    uint8_t code, plain, shift;
} keydiff_t;
static const keydiff_t jis_diff[] __in_flash("kbd") = {
    {HID_KEY_2, '2', '"'},
    {HID_KEY_6, '6', '&'},
    {HID_KEY_7, '7', '\''},
    {HID_KEY_8, '8', '('},
    {HID_KEY_9, '9', ')'},
    {HID_KEY_0, '0', 0}, // JIS の 0 にシフト記号は無い
    {HID_KEY_MINUS, '-', '='},
    {HID_KEY_EQUAL, '^', '~'},
    {HID_KEY_BRACKET_LEFT, '@', '`'},
    {HID_KEY_BRACKET_RIGHT, '[', '{'},
    {HID_KEY_BACKSLASH, ']', '}'},
    {HID_KEY_SEMICOLON, ';', '+'},
    {HID_KEY_APOSTROPHE, ':', '*'},
    {HID_KEY_GRAVE, KEY_IME,
     KEY_IME}, // 半角/全角（漢字）: IME のオン・オフ（Ctrl+Space と同じ。2026-11-16、ユーザー指示）
    {HID_KEY_EUROPE_2, ']', '}'},           // 一部のキーボードはこちらを使う
    {0x87 /* International1 */, '\\', '_'}, // ろ
    {0x89 /* International3 */, '\\', '|'}, // ¥
};

// PC-98（NEC）の配列。OADG109 と違うのは、= の段の ^ と `、[ の段の @ と ~、\ の位置。
static const keydiff_t pc98_diff[] __in_flash("kbd") = {
    {0x1f, '2', '"'},         {0x23, '6', '&'},  {0x24, '7', '\''},
    {0x25, '8', '('},         {0x26, '9', ')'},  {0x27, '0', 0},
    {0x2d, '-', '='},         {0x2e, '^', '`'},  {0x2f, '@', '~'},
    {0x30, '[', '{'},         {0x33, ';', '+'},  {0x34, ':', '*'},
    {0x35, KEY_IME, KEY_IME}, // 半角/全角: IME のオン・オフ（2026-11-16）
    {0x87, '\\', '_'},        {0x89, '\\', '|'},
};

// 親指シフト（NICOLA）の配列。XKB の jp(nicola_f_bs) の割り当てを移した。
static const keydiff_t nicola_diff[] __in_flash("kbd") = {
    {0x1f, '2', '"'}, {0x23, '6', '&'},   {0x24, '7', '\''},
    {0x25, '8', '('}, {0x26, '9', ')'},   {0x27, '0', '_'},
    {0x2a, ']', '}'}, {0x2d, '-', '='},   {0x2e, '^', '~'},
    {0x2f, ':', '*'}, {0x30, '[', '{'},   {0x31, 0x1b, 0x1b},
    {0x33, ';', '+'}, {0x34, 0x08, 0x08}, {0x35, KEY_IME, KEY_IME},
    {0x64, '@', '`'}, {0x87, '\\', '_'},  {0x89, '\\', '|'},
};

// ヨーロッパの配列（XKB の latin(type4) と各国の basic から作った差分）
static const keydiff_t fr_diff[] __in_flash("kbd") = {
    {0x04, 'q', 'Q'},  {0x10, ',', '?'}, {0x14, 'a', 'A'}, {0x1a, 'z', 'Z'},
    {0x1d, 'w', 'W'},  {0x1e, '&', '1'}, {0x1f, 0, '2'},   {0x20, '"', '3'},
    {0x21, '\'', '4'}, {0x22, '(', '5'}, {0x23, '-', '6'}, {0x24, 0, '7'},
    {0x25, '_', '8'},  {0x26, 0, '9'},   {0x27, 0, '0'},   {0x2d, ')', 0},
    {0x2f, 0, 0},      {0x30, '$', 0},   {0x31, '*', 0},   {0x33, 'm', 'M'},
    {0x34, 0, '%'},    {0x35, 0, '~'},   {0x36, ';', '.'}, {0x37, ':', '/'},
    {0x38, '!', 0},
};
static const keydiff_t de_diff[] __in_flash("kbd") = {
    {0x1c, 'z', 'Z'},  {0x1d, 'y', 'Y'}, {0x1f, '2', '"'}, {0x20, '3', 0},
    {0x23, '6', '&'},  {0x24, '7', '/'}, {0x25, '8', '('}, {0x26, '9', ')'},
    {0x27, '0', '='},  {0x2e, 0, 0},     {0x2f, 0, 0},     {0x30, '+', '*'},
    {0x31, '#', '\''}, {0x32, '<', '>'}, {0x33, 0, 0},     {0x34, 0, 0},
    {0x35, 0, 0},      {0x36, ',', ';'}, {0x37, '.', ':'}, {0x38, '-', '_'},
};
static const keydiff_t es_diff[] __in_flash("kbd") = {
    {0x1f, '2', '"'}, {0x20, '3', 0},   {0x23, '6', '&'}, {0x24, '7', '/'},
    {0x25, '8', '('}, {0x26, '9', ')'}, {0x27, '0', '='}, {0x2d, '\'', '?'},
    {0x2e, 0, 0},     {0x2f, 0, 0},     {0x30, '+', '*'}, {0x31, 0, 0},
    {0x33, 0, 0},     {0x34, 0, 0},     {0x35, 0, 0},     {0x36, ',', ';'},
    {0x37, '.', ':'}, {0x38, '-', '_'},
};
static const keydiff_t pt_diff[] __in_flash("kbd") = {
    {0x1f, '2', '"'}, {0x23, '6', '&'}, {0x24, '7', '/'},  {0x25, '8', '('},
    {0x26, '9', ')'}, {0x27, '0', '='}, {0x2d, '\'', '?'}, {0x2e, 0, 0},
    {0x2f, '+', '*'}, {0x30, 0, 0},     {0x31, 0, 0},      {0x32, '<', '>'},
    {0x33, 0, 0},     {0x34, 0, 0},     {0x35, '\\', '|'}, {0x36, ',', ';'},
    {0x37, '.', ':'}, {0x38, '-', '_'},
};
static const keydiff_t it_diff[] __in_flash("kbd") = {
    {0x1f, '2', '"'}, {0x20, '3', 0},   {0x23, '6', '&'}, {0x24, '7', '/'},
    {0x25, '8', '('}, {0x26, '9', ')'}, {0x27, '0', '='}, {0x2d, '\'', '?'},
    {0x2e, 0, '^'},   {0x2f, 0, 0},     {0x30, '+', '*'}, {0x31, 0, 0},
    {0x32, '<', '>'}, {0x33, 0, 0},     {0x34, 0, 0},     {0x35, '\\', '|'},
    {0x36, ',', ';'}, {0x37, '.', ':'}, {0x38, '-', '_'},
};

// 文字にならないキー（F1..F12・矢印・PgUp/PgDn・Home/End・Ins・Del）-> keycode.h のコード（2026-10-05）
static uint8_t special_key(uint8_t code) {
    if (((code >= HID_KEY_F1) && (code <= HID_KEY_F12)))
        return (uint8_t)KEY_F(((code - HID_KEY_F1) + 1));
    switch (code) {
    case HID_KEY_ARROW_UP:
        return KEY_UP;
    case HID_KEY_ARROW_DOWN:
        return KEY_DOWN;
    case HID_KEY_ARROW_LEFT:
        return KEY_LEFT;
    case HID_KEY_ARROW_RIGHT:
        return KEY_RIGHT;
    case HID_KEY_PAGE_UP:
        return KEY_PGUP;
    case HID_KEY_PAGE_DOWN:
        return KEY_PGDN;
    case HID_KEY_HOME:
        return KEY_HOME;
    case HID_KEY_END:
        return KEY_END;
    case HID_KEY_INSERT:
        return KEY_INS;
    case HID_KEY_APPLICATION:
        return KEY_MENU; // メニューキー（2026-11-14）
    case HID_KEY_DELETE:
        return KEY_DEL; // TinyUSB の文字表は 0x4C を {0,0} にしている（2026-10-28）
    case HID_KEY_PRINT_SCREEN:
        return KEY_PRINT_SCREEN; // 2026-10-29
    default:
        return 0;
    }
}

static const keydiff_t *layout_diff(usbkbd_layout_t l, unsigned *n) {
    switch (l) {
    case USBKBD_LAYOUT_JIS:
        *n = count_of(jis_diff);
        return jis_diff;
    case USBKBD_LAYOUT_PC98:
        *n = count_of(pc98_diff);
        return pc98_diff;
    case USBKBD_LAYOUT_NICOLA:
        *n = count_of(nicola_diff);
        return nicola_diff;
    case USBKBD_LAYOUT_FR:
        *n = count_of(fr_diff);
        return fr_diff;
    case USBKBD_LAYOUT_DE:
        *n = count_of(de_diff);
        return de_diff;
    case USBKBD_LAYOUT_ES:
        *n = count_of(es_diff);
        return es_diff;
    case USBKBD_LAYOUT_PT:
        *n = count_of(pt_diff);
        return pt_diff;
    case USBKBD_LAYOUT_IT:
        *n = count_of(it_diff);
        return it_diff;
    default:
        *n = 0;
        return NULL;
    }
}

// 配列の差分を引く。見つからなければ *found = false
static uint8_t diff_char(uint8_t code, bool shift, bool *found) {
    unsigned n = 0;
    const keydiff_t *d = layout_diff(cur_layout, (&n));
    *found = false;
    for (unsigned i = 0; (i < n); (i++)) {
        if ((d[i].code != code))
            continue;
        *found = true;
        return ((shift ? d[i].shift : d[i].plain));
    }
    return 0;
}

static uint8_t keycode_to_ascii(uint8_t code, bool shift) {
    bool found = false;
    const uint8_t d = diff_char(code, shift, (&found));
    if (found)
        return d; // 0 も「その配列では文字を出さない」
    if ((code >= 128))
        return 0;
    const uint8_t c = us_tbl[code][(shift ? 1 : 0)];
    return ((c ? c : special_key(code)));
}

// ---- レポートの処理 ----
static bool was_pressed(const hid_keyboard_report_t *r, uint8_t code) {
    for (unsigned i = 0; (i < 6); (i++))
        if ((r->keycode[i] == code))
            return true;
    return false;
}

// ---- キーボードの LED（Num / Caps / Scroll）----
//
// LED は HID の **OUTPUT レポート1バイト**で指示する（bit0=Num, bit1=Caps, bit2=Scroll,
// bit3=Compose, bit4=Kana）。制御転送なので、他の転送と競合したら次の機会に送り直す。
// ロックキーが押されたら該当ビットを反転する（ホスト側が状態を持つのが USB の決まり。
// キーボードは自分では LED を変えない）。
static uint8_t leds_want; // こうしたい状態
// 【重要・2026-09-25】**マウント直後に勝手に SET_REPORT を出さない。**
// 0xFF（未送信）で始めると、列挙が終わった直後に制御転送を1本投げることになり、
// ハブ2段カスケードでその後バスが黙る現象と相関した（LED を入れる前は動いていた）。
// ロックキーが押されるまでは何も送らないよう、最初から一致させておく。
static uint8_t leds_sent; // 実際に送れた状態
static uint8_t leds_buf;  // 転送中も生きている必要があるのでファイルスコープ
static bool leds_busy;
static uint32_t leds_retry_ms;
volatile uint32_t usbkbd_led_sets, usbkbd_led_fails;

void usbkbd_set_leds(uint8_t mask) {
    leds_want = (uint8_t)(mask & 0x1F);
}
uint8_t usbkbd_leds(void) {
    return leds_want;
}

static void leds_task(void) {
    if ((dev_addr_kbd == 0xFF)) {
        leds_sent = leds_want;
        return;
    } // つながっていない
    if ((leds_busy || (leds_want == leds_sent)))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (((int32_t)(now - leds_retry_ms) < 0))
        return;
    leds_retry_ms = ((now + 50)); // 出せなかったときの再試行間隔
    leds_buf = leds_want;
    leds_busy = true;
    if ((!tuh_hid_set_report(dev_addr_kbd, inst_kbd, 0, HID_REPORT_TYPE_OUTPUT,
                             (&leds_buf), 1)))
        leds_busy = false; // 制御転送が塞がっている。次の機会に
}

// SET_REPORT の完了（usbhost.c の tuh_hid_set_report_complete_cb から）
void kbd_set_report_done(uint8_t daddr, uint8_t idx, uint16_t len) {
    if (((daddr != dev_addr_kbd) || (idx != inst_kbd)))
        return;
    leds_busy = false;
    if (len) {
        leds_sent = leds_buf;
        usbkbd_led_sets++;
    } else {
        usbkbd_led_fails++;
    } // STALL 等。次の機会に送り直す
}

// ロックキーが新しく押されたら LED を反転する。ロックキーだったら（文字にしないので）true
//
// **Caps Lock は Shift と一緒に押されたときだけ反転する**（日本語配列の作法。
// 単独では何も起きない）。Num Lock と Scroll Lock は単独で反転する。
static bool lock_key(uint8_t code, bool shift) {
    switch (code) {
    case HID_KEY_NUM_LOCK:
        leds_want ^= KEYBOARD_LED_NUMLOCK;
        break;
    case HID_KEY_SCROLL_LOCK:
        leds_want ^= KEYBOARD_LED_SCROLLLOCK;
        break;
    case HID_KEY_CAPS_LOCK:
        if ((!shift))
            return true; // Shift 無しの Caps Lock は無視する
        leds_want ^= KEYBOARD_LED_CAPSLOCK;
        break;
    default:
        return false;
    }
    printf("[kbd] leds -> %c%c%c\n",
           ((leds_want & KEYBOARD_LED_NUMLOCK) ? 'N' : '-'),
           ((leds_want & KEYBOARD_LED_CAPSLOCK) ? 'C' : '-'),
           ((leds_want & KEYBOARD_LED_SCROLLLOCK) ? 'S' : '-'));
    return true;
}

// ---- N キーロールオーバー（2026-09-26） ----
//
// ブートプロトコルのレポートは仕様で「修飾キー + 予約 + キーコード6個」と決まっており、
// **同時に6キーまで**しか取れない。多くのキーボードは2本目の HID インタフェースに
// 「全キーのビットマップ」を持っていて、そちらなら同時押しの数に制限がない。
//
// 実機（`258A:0016`）の2本目の記述子から読み取った並び:
//   85 04          レポートID 4
//   05 07          Usage Page (Keyboard)
//   19 04 29 70    Usage Minimum 0x04 .. Maximum 0x70
//   75 01 95 78    1ビット x 120
//   81 02          Input (Data,Var,Abs)
// つまり **[0]=0x04、[1..15] が 120 ビットのビットマップ**で、
// ビット i が Usage `0x04 + i` に対応する（1バイト目の bit0 が 0x04 = 'a'）。
//
// 【重要】このビットマップに**修飾キーは含まれない**（0xE0〜0xE7 は 0x70 より外）。
// Shift/Ctrl はブート側のレポートから借りる。両方のインタフェースが同時に報告するので、
// **NKRO を一度でも見たら、ブート側のキーは使わない**（二重入力になるため）。
#define NKRO_BYTES 15 // 120 ビット
#define NKRO_FIRST_USAGE 0x04

static uint8_t nkro_prev[NKRO_BYTES];
static bool nkro_active; // NKRO のレポートを見た
// 直近のブートレポートの修飾キー（NKRO のときも修飾キーはブート側から取る）。
// リピートもこれを使うので、押しっぱなしの途中で Shift / Ctrl を足したり離したりすると、次のリピートから変わる
static uint8_t cur_mod;
static uint8_t nkro_inst = 0xFF; // NKRO が来るインタフェース
volatile uint32_t usbkbd_nkro_reports;
volatile uint32_t usbkbd_nkro_max_keys; // 同時に押されていた最大数

static bool nkro_is_down(uint8_t code) {
    if ((code < NKRO_FIRST_USAGE))
        return false;
    const unsigned bit = (unsigned)(code - NKRO_FIRST_USAGE);
    if ((bit >= (NKRO_BYTES * 8)))
        return false;
    return (((nkro_prev[(bit >> 3)] >> (bit & 7)) & 1u));
}

// いま押されているか（2026-10-16）。HID の Usage を順に、その字（Shift なし・あり）がキーのコードと同じかで探す。フラッシュ（Ruby から）
__attribute__((section(".text.flashcold.usbkbd"))) bool
usbkbd_key_down(int key) {
    if ((dev_addr_kbd == 0xFF))
        return false;
    if ((key == USBKBD_MOD_SHIFT))
        return (((cur_mod & (KEYBOARD_MODIFIER_LEFTSHIFT |
                             KEYBOARD_MODIFIER_RIGHTSHIFT)) != 0));
    if ((key == USBKBD_MOD_CTRL))
        return (((cur_mod & (KEYBOARD_MODIFIER_LEFTCTRL |
                             KEYBOARD_MODIFIER_RIGHTCTRL)) != 0));
    if ((key == USBKBD_MOD_ALT))
        return (((cur_mod & (KEYBOARD_MODIFIER_LEFTALT |
                             KEYBOARD_MODIFIER_RIGHTALT)) != 0));
    if (((key >= 'A') && (key <= 'Z')))
        key += 32; // 英字は小文字で探す
    // 熱い経路の部品（keycode_to_ascii・nkro_is_down）は呼ばない（呼ぶと SRAM の側の展開が変わって 0.3KB 増えた）。表を直接引く
    for (uint8_t code = 0x04; (code < 0x74); (code++)) {
        bool found = false;
        uint8_t c = diff_char(code, false, (&found));
        if ((!found))
            c = us_tbl[code][0];
        if ((!c))
            c = special_key(code);
        if ((c != key))
            continue;
        const unsigned bit = (unsigned)(code - NKRO_FIRST_USAGE);
        if (nkro_active) {
            if (((nkro_prev[(bit >> 3)] >> (bit & 7)) & 1u))
                return true;
        } else
            for (unsigned i = 0; (i < 6); (i++))
                if ((prev.keycode[i] == code))
                    return true;
    }
    return false;
}

// ---- 押されたキーの共通処理 ----
// 修飾キーから Shift / Ctrl を見て、キーコードを文字にする（Ctrl+英字は 0x01..0x1A）
static uint8_t key_char(uint8_t code, uint8_t mod) {
    const bool shift = (((mod & (KEYBOARD_MODIFIER_LEFTSHIFT |
                                 KEYBOARD_MODIFIER_RIGHTSHIFT)) != 0));
    const bool ctrl =
        (((mod & (KEYBOARD_MODIFIER_LEFTCTRL | KEYBOARD_MODIFIER_RIGHTCTRL)) !=
          0));
    uint8_t c = keycode_to_ascii(code, shift);
    if (((shift && (code >= HID_KEY_F1)) && (code <= HID_KEY_F12)))
        c = (uint8_t)KEY_SHIFT_F(((code - HID_KEY_F1) + 1)); // Shift+F1..F12
    if (((ctrl && (c >= 'a')) && (c <= 'z')))
        c = (uint8_t)((c - 'a') + 1); // Ctrl-A..Z
    else if (((ctrl && (c >= 'A')) && (c <= 'Z')))
        c = (uint8_t)((c - 'A') + 1);
    else if ((ctrl && (c == ' ')))
        c = KEY_IME; // Ctrl+Space: IME のオン・オフ（2026-10-10）
    return c;
}

// 新しく押されたキーを1つ処理する。ロックキーなら LED を反転するだけで false
// （ロックキーはリピートの対象にしない）
// 修飾キーつきの形（2026-10-18）: Shift を押さないときの文字（英字は小文字）か特殊キーのコードに、押している修飾キーの印を足す
static uint16_t key_rich(uint8_t code, uint8_t mod) {
    const uint8_t base = keycode_to_ascii(code, false);
    if ((!base))
        return 0;
    uint16_t r = base;
    if ((mod & (KEYBOARD_MODIFIER_LEFTSHIFT | KEYBOARD_MODIFIER_RIGHTSHIFT)))
        r |= KEY_MOD_SHIFT;
    if ((mod & (KEYBOARD_MODIFIER_LEFTCTRL | KEYBOARD_MODIFIER_RIGHTCTRL)))
        r |= KEY_MOD_CTRL;
    if ((mod & (KEYBOARD_MODIFIER_LEFTALT | KEYBOARD_MODIFIER_RIGHTALT)))
        r |= KEY_MOD_ALT;
    return r;
}

static bool key_pressed(uint8_t code, uint8_t mod) {
    const bool shift = (((mod & (KEYBOARD_MODIFIER_LEFTSHIFT |
                                 KEYBOARD_MODIFIER_RIGHTSHIFT)) != 0));
    if (lock_key(code, shift))
        return false;
    const uint8_t c = key_char(code, mod);
    if (c)
        push_key(c, key_rich(code, mod));
    return true;
}

// いちばん新しく押されたキーをリピート対象にする
static void repeat_start(uint8_t code) {
    repeat_code = code;
    repeat_at_ms = ((to_ms_since_boot(get_absolute_time()) + REPEAT_DELAY_MS));
}

// ビットマップの1バイトぶん: 新しく立ったビットを押されたキーとして処理し、
// いちばん新しいキーを返す（無ければ 0）
static uint8_t nkro_rising(unsigned b, uint8_t rising) {
    uint8_t newest = 0;
    while (rising) {
        const unsigned k = (unsigned)__builtin_ctz(rising);
        rising &= (uint8_t)(rising - 1);
        const uint8_t code = (uint8_t)((NKRO_FIRST_USAGE + (b * 8)) + k);
        if (key_pressed(code, cur_mod))
            newest = code; // ロックキーは LED を反転するだけ
    }
    return newest;
}

// 同時に押されていた最大数を更新したときだけビットマップを出す。こうしておけば、押した瞬間に
// こちらが記録していなくても、あとから何ビット立っていたか分かる。
static void nkro_note_max(const uint8_t *bm, unsigned n, unsigned down) {
    if ((down <= usbkbd_nkro_max_keys))
        return;
    usbkbd_nkro_max_keys = down;
    printf("[kbd] NKRO: %u keys held at once, bitmap:", down);
    for (unsigned b = 0; (b < n); (b++))
        printf(" %02x", bm[b]);
    printf("  usages:");
    for (unsigned b = 0; (b < n); (b++))
        for (unsigned k = 0; (k < 8); (k++))
            if ((bm[b] & (1u << k)))
                printf(" %02x", ((NKRO_FIRST_USAGE + (b * 8)) + k));
    printf("\n");
}

static void handle_nkro(const uint8_t *r, uint16_t len) {
    const uint8_t *bm = ((r + 1));
    unsigned n = (((len > 1) ? (unsigned)(len - 1) : 0));
    if ((n > NKRO_BYTES))
        n = NKRO_BYTES;

    unsigned down = 0;
    uint8_t newest = 0;
    for (unsigned b = 0; (b < n); (b++)) {
        down += (unsigned)__builtin_popcount(bm[b]);
        const uint8_t k = nkro_rising(b, (uint8_t)(bm[b] & (~nkro_prev[b])));
        if (k)
            newest = k;
    }
    memcpy(nkro_prev, bm, n);
    if ((n < NKRO_BYTES))
        memset((nkro_prev + n), 0, (NKRO_BYTES - n));

    usbkbd_nkro_reports++;
    nkro_note_max(bm, n, down);

    if (newest)
        repeat_start(newest); // いちばん新しいキーをリピート対象に
    else if ((repeat_code && (!nkro_is_down(repeat_code))))
        repeat_code = 0; // 離された
}

static void handle_report(const hid_keyboard_report_t *r) {
    // 左右の GUI キー（Windows キー）は修飾キーなので文字にならない。押した瞬間をキーとして届ける（2026-11-15、SGCALC のメニュー）
    const uint8_t gui_new =
        (uint8_t)((r->modifier & (~cur_mod)) &
                  (KEYBOARD_MODIFIER_LEFTGUI | KEYBOARD_MODIFIER_RIGHTGUI));
    cur_mod = r->modifier; // 修飾キーは常にブート側から取る
    if ((gui_new & KEYBOARD_MODIFIER_LEFTGUI))
        push_key(KEY_GUI_L, KEY_GUI_L);
    if ((gui_new & KEYBOARD_MODIFIER_RIGHTGUI))
        push_key(KEY_GUI_R, KEY_GUI_R);
    if (nkro_active) {
        prev = (*r);
        return;
    } // キーは NKRO 側で拾う（二重入力を避ける）

    uint8_t newest = 0;
    for (unsigned i = 0; (i < 6); (i++)) {
        const uint8_t code = r->keycode[i];
        if (((!code) || (code == 1)) /* ErrorRollOver */)
            continue;
        if (was_pressed((&prev), code))
            continue; // 押しっぱなしは無視（リピートで出す）
        if (key_pressed(code, r->modifier))
            newest = code; // ロックキーは LED を反転するだけ
    }
    if (newest)
        repeat_start(newest); // いちばん新しいキーをリピート対象にする
    else if ((repeat_code && (!was_pressed(r, repeat_code))))
        repeat_code = 0; // 離された
    prev = (*r);
}

// 自動リピートを打ち切るまでの時間。
// 【実測・2026-09-25】ハブ2段のカスケードで、**キーを離したレポートが届かないまま**
// リピートが止まらなくなった（90秒たっても毎秒26回 '1' を出し続けた）。
// USB キーボードは状態が変わったときだけレポートを送るので、押しっぱなしでも
// レポートは来ない。つまり「離した」を取りこぼすと、こちらは永久に打ち続ける。
// → **新しいレポートが一定時間来なければリピートを止める。**
// 本当に押しっぱなしでも止まるが、そのときは押し直せばよい。取りこぼしより害が小さい。
#ifndef SGNANO_KEY_REPEAT_MAX_MS
#define SGNANO_KEY_REPEAT_MAX_MS 5000
#endif

static void repeat_tick(void) {
    if ((!repeat_code))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    // 【重要】NKRO のときはレポートが**2本目のインタフェース**から来るので、
    // ブート側の到着時刻だけで見ると「来ていない」と誤判定してリピートを切ってしまう。
    uint32_t last = 0;
    if (((inst_kbd < CFG_TUH_HID) && usbhost_hid_daddr[inst_kbd]))
        last = usbhost_hid_last_ms[inst_kbd];
    if ((((nkro_active && (nkro_inst < CFG_TUH_HID)) &&
          usbhost_hid_daddr[nkro_inst]) &&
         ((int32_t)(usbhost_hid_last_ms[nkro_inst] - last) > 0)))
        last = usbhost_hid_last_ms[nkro_inst];
    if ((last && ((int32_t)(now - last) > SGNANO_KEY_REPEAT_MAX_MS))) {
        printf(
            "[kbd] no report for %u ms -- stopping the auto repeat of 0x%02x\n",
            (unsigned)SGNANO_KEY_REPEAT_MAX_MS, repeat_code);
        repeat_code = 0;
        return;
    }
    if (((int32_t)(now - repeat_at_ms) < 0))
        return;
    repeat_at_ms = ((now + REPEAT_RATE_MS));
    // 【2026-10-04、積み残し 5b】押した瞬間と同じ key_char() で文字にする。以前はここだけ別に書いていて、
    // Ctrl+Shift+英字（大文字）のリピートが制御文字にならず、英大文字のまま出ていた。
    // 修飾キーは**いまの**もの（cur_mod）を使う。押した瞬間の値を覚えて使い続けると、押しっぱなしの途中で
    // Ctrl を足しても英字のままリピートが続いた（実機で確認、2026-10-04。パソコンでは次のリピートから変わる）
    const uint8_t c = key_char(repeat_code, cur_mod);
    if (c)
        push_key(c, key_rich(repeat_code, cur_mod));
}

// ============================ usbhost.c から呼ばれるもの ============================

void kbd_init(usbkbd_layout_t layout) {
    cur_layout = layout;
    dev_addr_kbd = 0xFF;
    ring_w = ((ring_r = 0));
}

// ホストを作り直したとき。NKRO もマウントし直しで判定し直す
static void kpoll_off(
    void); // GET_REPORT で読むのをやめる（下の「ハブ越しのロースピードのキーボード」）
void kbd_reset(void) {
    kpoll_off();
    nkro_active = false;
    nkro_inst = 0xFF;
    memset(nkro_prev, 0, sizeof nkro_prev);
    dev_addr_kbd = 0xFF;
    ring_w = ((ring_r = 0));
}

void kbd_hid_mount(uint8_t dev_addr, uint8_t instance) {
    if ((dev_addr_kbd != 0xFF))
        return;
    dev_addr_kbd = dev_addr;
    inst_kbd = instance;
    tuh_vid_pid_get(dev_addr, (&dev_vid), (&dev_pid));
    memset((&prev), 0, sizeof prev);
    repeat_code = 0;
    leds_sent = leds_want; // つながり直しても、勝手には送らない
    printf("[kbd] keyboard ready: VID=%04X PID=%04X, layout=%s\n", dev_vid,
           dev_pid, usbkbd_layout_name(cur_layout));
}

void kbd_hid_umount(uint8_t dev_addr, uint8_t instance) {
    if (((dev_addr == dev_addr_kbd) && (instance == inst_kbd))) {
        dev_addr_kbd = 0xFF;
        repeat_code = 0;
    }
}

bool kbd_is_keyboard(uint8_t daddr) {
    return ((daddr == dev_addr_kbd));
}

void kbd_boot_report(const uint8_t *report, uint16_t len) {
    if ((len >= sizeof(hid_keyboard_report_t)))
        handle_report((const hid_keyboard_report_t *)report);
}

// ---- ハブ越しのロースピードのキーボードは GET_REPORT で読む（2026-11-16、ユーザー指示: 109 キーボード 04F3:0103 + ハブ 1A40:0101 で
// キーの反応と修飾キーの表示が遅かった）。このホストではハブ越しのロースピードの割り込み転送が数レポートで止まる（マウスと同じ。
// usbmouse.c の SGNANO_MOUSE_CTRL_POLL）。キーボードのレポートは「いま押している状態」そのものなので、制御転送の GET_REPORT(Input) を
// 8ms ごとに読んで handle_report に渡せばよい（同じ中身は was_pressed で二重に数えない）。読めている間は割り込みのレポートを捨てる
// （古いレポートが後から届いて押し直しにならないように）。GET_REPORT を断る機器なら、続けて失敗したら割り込みの道に戻す ----
// 【2026-11-17】既定は切る。1 秒に 2 回の見張りでも、exFAT の A: から 96kHz/24bit の WAV を読む間に途切れが 12 秒で 7〜10 回増えた
// （切ると増えない。ハブ越しのロースピードの制御転送が USB の口を長く占め、USB メモリの裏読みが中断される）。この 109 キーボードは
// 割り込み転送で届いていた（「もっさり」の原因はドライブ文字の表だった）。止まるキーボードに出会ったら遠隔コマンド KBDPOLL ON で試す
#ifndef SGNANO_KBD_CTRL_POLL
#define SGNANO_KBD_CTRL_POLL 0
#endif
#define KPOLL_MS                                                               \
    8u // 約 125Hz（マウスと同じ）。割り込み転送が止まったと分かってから
#define KPOLL_WATCH_MS                                                         \
    500u // 普段の見張りの間隔（2026-11-17: 8ms ごとに読むと、exFAT の 96kHz/24bit の WAV の読み出しと
        // 制御転送が取り合い、負荷が 17% -> 40%（ユーザーの実機では 500%）に上がった）
#define KPOLL_STALL_MS                                                         \
    200u // 割り込みのレポートがこれだけ来ず、GET_REPORT の中身が違えば、止まったとみなす
#define KPOLL_TIMEOUT_MS 200u // 返ってこないときの打ち切り
#define KPOLL_FAIL_MAX 20u    // 続けてこれだけ失敗したら割り込みの道に戻す
static struct {
    bool on, busy,
        fast; // fast = 割り込み転送が止まったので、8ms ごとに読んでキーの処理に使う
    uint8_t daddr, inst;
    uint16_t fail;
    uint32_t next_ms, started_ms, ok,
        int_ms; // int_ms: 割り込みのレポートが最後に来た時刻
    hid_keyboard_report_t buf;
} kp;

// 切り分けの記録（2026-11-16）: 割り込みの道と GET_REPORT の道のレポートを、中身が変わったときだけ時刻つきで残す（遠隔コマンド KBDTRACE）。
// 押した瞬間がどちらの道で先に見えるかで、GET_REPORT が古い中身を返していないかが分かる
#define KTRACE_N 256u
static struct {
    uint32_t ms;
    uint8_t src, mod, k0, k1;
} ktr[KTRACE_N];
static uint32_t ktr_head;
static uint8_t ktr_last[2][3];
static void ktrace(unsigned src, const hid_keyboard_report_t *r) {
    const uint8_t v[3] = {r->modifier, r->keycode[0], r->keycode[1]};
    if ((!memcmp(ktr_last[src], v, 3)))
        return;
    memcpy(ktr_last[src], v, 3);
    const unsigned k = (((ktr_head++) % KTRACE_N));
    ktr[k].ms = to_ms_since_boot(get_absolute_time());
    ktr[k].src = (uint8_t)src;
    ktr[k].mod = v[0];
    ktr[k].k0 = v[1];
    ktr[k].k1 = v[2];
}
// 画面までの道の印（2026-11-16）: 2 = 監督がキーを取った、3 = ファイラーがキーを処理した、4 = 修飾キーの表示を描いた、
// 5 = カーソルの移動を描いた、6 = ファイラーが usb_lock を待った（a = ms）。a・b は印ごとの値（キーのコード・アプリ時間の残り /10us など）
void kbd_trace_mark(uint8_t src, uint8_t a, uint8_t b) {
    const unsigned k = (((ktr_head++) % KTRACE_N));
    ktr[k].ms = to_ms_since_boot(get_absolute_time());
    ktr[k].src = src;
    ktr[k].mod = a;
    ktr[k].k0 = b;
    ktr[k].k1 = 0;
}
void kbd_trace_int(const uint8_t *report, uint16_t len) {
    kp.int_ms = to_ms_since_boot(get_absolute_time());
    if ((len >= sizeof(hid_keyboard_report_t)))
        ktrace(0, (const hid_keyboard_report_t *)report);
}
void kbd_trace_dump(void) {
    const uint32_t n = (((ktr_head < KTRACE_N) ? ktr_head : KTRACE_N));
    printf(
        "[kbd] trace: %lu changes (int = interrupt report, get = GET_REPORT), polling %s ok=%lu fail=%u\n",
        (unsigned long)n,
        (kp.on ? (kp.fast ? "on (every 8 ms)" : "on (watching every 500 ms)")
               : "off"),
        (unsigned long)kp.ok, (unsigned)kp.fail);
    for (uint32_t i = (ktr_head - n); (i != ktr_head); (i++)) {
        const unsigned k = ((i % KTRACE_N));
        static const char *const nm[] = {
            "int",       "get",         "app-key",      "filer-key",
            "draw-mods", "draw-cursor", "usb-lock-wait"};
        printf("[kbd] trace %lu %s %02x %02x %02x\n", (unsigned long)ktr[k].ms,
               ((ktr[k].src < 7u) ? nm[ktr[k].src] : "?"), ktr[k].mod,
               ktr[k].k0, ktr[k].k1);
    }
    ktr_head = 0;
}
static bool kpoll_allowed =
    SGNANO_KBD_CTRL_POLL; // 遠隔コマンド KBDPOLL ON / OFF で切り替える（比べるため）
static uint8_t kpoll_daddr = 0xFF,
               kpoll_inst; // 覚えておく（OFF -> ON で読み直しを始めるため）
bool kbd_poll_set(bool on) {
    kpoll_allowed = on;
    if ((!on)) {
        kp.on = false;
        kp.busy = false;
        return true;
    }
    if (((kpoll_daddr != 0xFF) && (dev_addr_kbd == kpoll_daddr)))
        kbd_poll_start(kpoll_daddr, kpoll_inst);
    return kp.on;
}

void kbd_poll_start(uint8_t daddr, uint8_t inst) {
    kpoll_daddr = daddr;
    kpoll_inst = inst;
    if ((!kpoll_allowed))
        return;
    memset((&kp), 0, sizeof kp);
    kp.on = true;
    kp.daddr = daddr;
    kp.inst = inst;
    kp.next_ms = to_ms_since_boot(get_absolute_time());
    kp.int_ms = kp.next_ms;
    printf(
        "[kbd] low speed behind a hub -- watching the interrupt reports with GET_REPORT every %u ms\n",
        (unsigned)KPOLL_WATCH_MS);
}

bool kbd_polling(uint8_t daddr, uint8_t inst) {
    return (((((kp.on && kp.fast) && kp.ok) && (kp.daddr == daddr)) &&
             (kp.inst == inst)));
}

void kbd_poll_task(void) {
    if ((!kp.on))
        return;
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    if (kp.busy) {
        if (((int32_t)(now - kp.started_ms) < (int32_t)KPOLL_TIMEOUT_MS))
            return;
        kp.busy = false;
        kp.fail++; // 返ってこない: 取り下げる
    }
    if ((kp.fail >= KPOLL_FAIL_MAX)) {
        kp.on = false;
        printf(
            "[kbd] GET_REPORT failed %u times -- back to the interrupt reports\n",
            (unsigned)kp.fail);
        return;
    }
    if (((int32_t)(now - kp.next_ms) < 0))
        return;
    kp.next_ms = ((now + (kp.fast ? KPOLL_MS : KPOLL_WATCH_MS)));
    if (leds_busy)
        return; // LED の SET_REPORT が先（制御転送は 1 本）
    kp.started_ms = now;
    kp.busy = true;
    if ((!tuh_hid_get_report(kp.daddr, kp.inst, 0, HID_REPORT_TYPE_INPUT,
                             (&kp.buf), sizeof kp.buf)))
        kp.busy =
            false; // ほかの制御転送が使用中: 次の機会に（失敗には数えない）
}

void kbd_get_report_done(uint8_t daddr, uint8_t idx, uint16_t len) {
    if (((((!kp.on) || (!kp.busy)) || (daddr != kp.daddr)) || (idx != kp.inst)))
        return;
    kp.busy = false;
    if ((len < sizeof kp.buf)) {
        kp.fail++;
        return;
    }
    kp.fail = 0;
    kp.ok++;
    ktrace(1, (&kp.buf));
    if ((!kp.fast)) { // 見張り: 割り込みの道で受け取った状態（prev）と比べるだけ
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        const bool same =
            (((kp.buf.modifier == prev.modifier) &&
              (!memcmp(kp.buf.keycode, prev.keycode, sizeof prev.keycode))));
        if ((same || ((int32_t)(now - kp.int_ms) < (int32_t)KPOLL_STALL_MS)))
            return;
        kp.fast =
            true; // 割り込み転送が止まっている: ここから GET_REPORT で読む
        printf(
            "[kbd] the interrupt reports stopped -- reading the keyboard with GET_REPORT every %u ms\n",
            (unsigned)KPOLL_MS);
    }
    if ((idx < CFG_TUH_HID))
        usbhost_hid_last_ms[idx] = to_ms_since_boot(
            get_absolute_time()); // リピートの見張り（repeat_tick）が見る
    usbkbd_reports++;
    handle_report((&kp.buf));
}

static void kpoll_off(void) {
    kp.on = false;
    kp.busy = false;
}

void kbd_poll_stop(uint8_t daddr, uint8_t inst) {
    if (((kp.on && (kp.daddr == daddr)) && (kp.inst == inst))) {
        kp.on = false;
        kp.busy = false;
    }
}

// NKRO のビットマップ（レポートID 0x04）
void kbd_nkro_report(uint8_t instance, const uint8_t *report, uint16_t len) {
    // 【重要・2026-09-27】**空のビットマップで切り替えてはいけない。**
    // NKRO 側を使うと決めた時点でブート側のキーを捨てるので（二重入力を避けるため）、
    // 「接続直後に来る全ビット0のレポート」で切り替えると、
    // その後 NKRO 側が黙ったときに**キーが1つも入らなくなる**。
    // 実機で起きた（`max keys held at once=0` のまま反応なし）。
    // **実際にキーが押されているレポートを見て初めて**切り替える。
    if ((!nkro_active)) {
        bool any = false;
        for (unsigned b = 1; ((b < len) && (!any)); (b++))
            any = ((report[b] != 0));
        if (any) {
            nkro_active = true;
            nkro_inst = instance;
            printf("[kbd] N-key rollover: using the bitmap report on inst=%u"
                   " (no 6-key limit)\n",
                   instance);
        }
    }
    handle_nkro(report, len);
}

void kbd_task(void) {
    repeat_tick();
    leds_task();
}

void kbd_print_info(void) {
    if (usbkbd_connected())
        printf(
            "[kbd] connected: VID=%04X PID=%04X, layout=%s, reports=%u overflow=%u\n",
            dev_vid, dev_pid, usbkbd_layout_name(cur_layout),
            (unsigned)usbkbd_reports, (unsigned)usbkbd_overflow);
    else
        printf("[kbd] no keyboard (layout=%s, reports=%u)\n",
               usbkbd_layout_name(cur_layout), (unsigned)usbkbd_reports);
    printf("[kbd] NKRO: %s (inst=%u, reports=%u, max keys held at once=%u)\n",
           (nkro_active ? "active" : "not seen (boot protocol, 6 keys max)"),
           (unsigned)nkro_inst, (unsigned)usbkbd_nkro_reports,
           (unsigned)usbkbd_nkro_max_keys);
}
