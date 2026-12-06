// キーのコード（2026-10-05）。文字のキーは ASCII のまま（Ctrl+英字は 0x01..0x1A、Enter 0x0D、BS 0x08、Tab 0x09、
// ESC 0x1B、Del 0x7F）。文字にならないキーは 0x80 以上に割り当てる。USB キーボード（usbkbd.c）も UART のエスケープ列
// （ansikey.c）も、同じコードで届ける。
#ifndef SGNANO_INPUT_KEYCODE_H
#define SGNANO_INPUT_KEYCODE_H

#define KEY_ENTER 0x0D
#define KEY_BS 0x08
#define KEY_TAB 0x09
#define KEY_ESC 0x1B
#define KEY_DEL 0x7F
#define KEY_F(n) (0x80 + (n)) // F1..F12 = 0x81..0x8C
#define KEY_F1 KEY_F(1)
#define KEY_F2 KEY_F(2)
#define KEY_F3 KEY_F(3)
#define KEY_F10 KEY_F(10)
#define KEY_SHIFT_F(n)                                                         \
    (0xA0 +                                                                    \
     (n)) // Shift+F1..F12 = 0xA1..0xAC（2026-10-09、ファイラーの Shift+F12）
#define KEY_UP 0x90
#define KEY_DOWN 0x91
#define KEY_LEFT 0x92
#define KEY_RIGHT 0x93
#define KEY_PGUP 0x94
#define KEY_PGDN 0x95
#define KEY_HOME 0x96
#define KEY_END 0x97
#define KEY_INS 0x98
#define KEY_IME                                                                \
    0x99 // Ctrl+Space（IME のオン・オフ、2026-10-10。スペースと区別するため別のコード）
#define KEY_MENU                                                               \
    0x9B // メニューキー（アプリケーションキー。ファイラーのコンテキストメニュー、2026-11-14）
#define KEY_PRINT_SCREEN                                                       \
    0x9A // PrintScreen（2026-10-29。ファイラーの画面キャプチャは Alt+PrintScreen）
#define KEY_GUI_L                                                              \
    0x9C // 左の GUI キー（Windows キー）を押した（2026-11-15。修飾キーなので押した瞬間に 1 回だけ届く）
#define KEY_GUI_R 0x9D // 右の GUI キー

// ---- 修飾キーつきの形（2026-10-18）----
// 元のキー（下の 8 ビット）に、押していた修飾キーの印を足したもの。元のキーは、文字のキーなら Shift を押さないときの文字
// （英字は小文字、'1' など）、ほかは上のコード（Enter・F1・Up など）。1 つのキーに 8 通り（修飾キーなし・Shift・Ctrl・Alt とその組み合わせ）を
// 割り当てられる。ファイラーの一覧のキーの表がこの形を見る（filer_key）。ほかのところへは今までの形（大文字・Ctrl+英字 0x01〜・
// Shift+F 0xA1〜など）を渡す。USB キーボードと UART の両方が組で届ける（usbkbd_getkey・ansikey_read2）
#define KEY_MOD_SHIFT 0x100
#define KEY_MOD_CTRL 0x200
#define KEY_MOD_ALT 0x400
#define KEY_MODS (KEY_MOD_SHIFT | KEY_MOD_CTRL | KEY_MOD_ALT)
#define KEY_BASE(k) ((k) & 0xFF)

// キーの名前（ログ・ヘルプ用。文字のキーなら NULL）
const char *key_name(int c);

#endif
