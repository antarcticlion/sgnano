// ファイラーの表示の言語（2026-10-25、ユーザー指示）。
// 設定は S:/SystemSettings/SystemSettings.cfg（settings.c。lang=ja など）、文字列は S:/SystemFiles/Locale/<lang>.txt（UTF-8）。標準は日本語（ファームに入っている）。
// 画面に出す日本語の文字列は L("…") を通す: 読み込んだ言語の訳があればそれ、無ければ元の日本語（gettext と同じく、日本語の文がそのまま鍵）。
// 知らせ（英語で作ってログにも出す）は fstr_msg で、日本語は fja.c の表、ほかの言語はファイルの表で直す（英語はそのまま）。
// 訳の % の並び（%d %s など）が元と違う行は使わない（読み込むときに確かめる）。フラッシュに置き、アプリ時間・filer_work から呼ぶ
#ifndef SGNANO_FILER_FSTR_H
#define SGNANO_FILER_FSTR_H

#include <stdbool.h>

const char *L(const char *ja); // 日本語の文 -> いまの言語の文
void fstr_msg(const char *en, char *out,
              unsigned n); // 知らせ（英語）-> いまの言語の文
void fstr_msg_exact(
    const char *en, char *out,
    unsigned
        n); // 表の文と完全に同じ英語だけを直す（組み込みアプリの UI の文。sgx.c の a_translate）
const char *fstr_lang(void);      // "ja" "en" "ko" など
const char *fstr_lang_name(void); // "日本語" "English" "한국어"

// 言語を替える・読み込む（filer_work で、同期のファイル操作 rbfs で）
void fstr_request(
    const char *lang); // 次の filer_work で読み込む（保存は settings.c）
bool fstr_want(void);
bool fstr_working(void); // 実際に読んでいる間（切り替えの窓、2026-11-17）
void fstr_work(void);
bool fstr_take_changed(void); // 読み込みが終わって言語が替わった（描き直す）
const char *fstr_last_error(
    void); // 読み込みでうまくいかなかったこと（英語、無ければ NULL）

// 選べる言語（設定の窓に出す）。S:/SystemFiles/Locale に入っているものと、ファームの日本語
#define FSTR_LANGS                                                             \
    80 // 2026-10-25 に 8 から 24、2026-11-16 に 32、2026-11-17 に 80（62 言語 + 予備）
typedef struct {
    char code[8];
    char name[32];
} fstr_lang_t;
unsigned fstr_langs(fstr_lang_t *out,
                    unsigned max); // 前の fstr_work で集めたもの
void fstr_rescan(void); // 次の filer_work で集め直す（設定の窓を開いたとき）
bool fstr_take_scanned(void); // 集め直し終えた

#endif
