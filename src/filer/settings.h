// ファイラーの設定（2026-11-03）。表示の言語・IME の言語・キーボードロケールを 1 つのテキストにまとめる。
// 置き場は S:/SystemSettings/SystemSettings.cfg:
//   lang=ja      表示の言語（S:/SystemFiles/Locale/<lang>.txt）
//   ime=ja       IME の言語（日本語・英語・ハングル）
//   kbd=en       キーボードロケール（英語 US 104 / 日本語 109 / 韓国語 103・106）
//   boot=filer   起動バナーのあとに立ち上げる画面（filer = ファイラー（既定）/ shell = シェル sgsh。
//                2026-12-18）
// 読む・書くは filer_work から（rbfs で同期。読み書きの間は FB を隠す）。
// 昔の locale.cfg / ime.cfg / kbd.cfg があれば、初回に読んで新しいファイルへ移す。
#ifndef SGNANO_FILER_SETTINGS_H
#define SGNANO_FILER_SETTINGS_H

#include <stdbool.h>

void settings_start(void);       // 起動時: 次の filer_work で S: の設定を読む
bool settings_want(void);        // filer_work が見る
void settings_work(void);        // 読む・書く（rbfs。FB を隠して行う）
const char *settings_lang(void); // いまの表示の言語（"ja" など）
const char *settings_ime(void);  // いまの IME の言語（"ja" "en" "ko"）
const char *settings_kbd(void);  // いまのキーボードロケール（"en" "ja" "ko"）
const char *
settings_wallpaper(void); // いまの壁紙 PNG のパス（"" = 未設定・黒地）
unsigned settings_wallpaper_brightness(
    void); // 壁紙の輝度（0..100%、100=原画・0=黒、既定 50）
void settings_set_lang(
    const char *code); // F10 で選んだ（次の settings_work で書く）
void settings_set_ime(const char *code);
void settings_set_kbd(const char *code);
void settings_set_wallpaper(const char *path); // NULL / "" で解除
void settings_set_wallpaper_brightness(
    unsigned pct); // 0..100% (100=原画, 0=黒)
bool settings_boot_shell(void); // 起動後にシェルを立ち上げるか（false = ファイラー）
void settings_set_boot_shell(bool shell); // 設定の窓から（次の settings_work で書く）
// 起動して初めて設定を読み、boot=shell だったとき true（ファイラーがシェルを開いたら done）
bool settings_boot_shell_pending(void);
void settings_boot_shell_done(void);

#endif
