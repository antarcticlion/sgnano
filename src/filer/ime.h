// IME（2026-11-01）: sgnanoime（カナ漢字変換）をファイラーとエディタから使う口。
//
// 日本語はローマ字 -> かな -> 連文節変換（辞書は USB の SgnanoIME フォルダ）。
// English は直接入力＋予測、한국어 は 2 ボル式。辞書が無いときは日本語はかな入力だけになる。
// エディタは ime_key() にキーを渡し、確定した文字列を commit で受け取る。
// 変換中は ime_candidate_* / ime_bunsetsu_* を画面に出す。
// 設定の言語（ime_language / ime_set_language）は filer/settings が持つ。
#ifndef SGNANO_FILER_IME_H
#define SGNANO_FILER_IME_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    IME_OFF,
    IME_HIRA,
    IME_KATA,
    IME_HKATA,
    IME_HHIRA
}; // 半角カタカナ・半角ひらがな（2026-11-15）

typedef enum {
    IME_LANG_JA = 0,
    IME_LANG_EN,
    IME_LANG_KO,
    IME_LANG_COUNT
} ime_lang_t;

typedef struct {
    const char *code;
    const char *name;
} ime_lang_info_t;

// 辞書・学習・ユーザー辞書を開く。起動時ではなく、IME を初めてオンにしたときでもよい。
bool ime_init(void);
bool ime_working(void); // 辞書を引いている（ウォッチドッグの見張りを延ばす）
// アプリ（監督）タスクで IME を作る（ファイラータスクからは作らない。2026-11-03）
bool ime_work(void);
bool ime_initializing(void);
void ime_shutdown(void);
const char *ime_last_message(void);

// 言語。code は "ja" / "en" / "ko"。
// 動いている IME があるときは作り直す（未確定は捨てる）。
bool ime_set_language(const char *code);
int ime_language(void);               // IME_LANG_JA / EN / KO
const char *ime_language_code(void);  // "ja" "en" "ko"
const char *ime_language_name(void);  // "日本語" "English" "한국어"
const char *ime_cycle_language(void); // ja -> en -> ko -> ja
unsigned ime_languages(ime_lang_info_t *out, unsigned max);
const char *ime_state_label(void); // A / あ / カ / 英 / 한 / 漢 / 予
const char *ime_engine_name(void);
bool ime_kana_only(void); // 辞書が無く、かな入力だけか

void ime_set_mode(int mode);
int ime_mode(void);
bool ime_composing(void);      // 組成中（変換中も含む）
bool ime_converting(void);     // 候補を出している
bool ime_predicting(void);     // 予測候補を出している
const char *ime_preedit(void); // 画面に出す文字（変換中は選択候補）
const char *ime_reading(void); // 読み（ひらがな）
bool ime_toggle_japanese_prediction(void);
bool ime_japanese_prediction(void);

// キーを渡す。扱ったら true。確定した文字列は commit に入れる（無ければ空）。
bool ime_key(int key, char *commit, unsigned n);
void ime_cancel(void);
void ime_flush(char *commit, unsigned n);

// 候補（文全体）
int ime_candidate_count(void);
const char *ime_candidate(int index);
const char *ime_candidate_reading(int index);
int ime_candidate_cost(int index);
int ime_selected_candidate(void);
int ime_select_candidate(int index);

// 文節（DOS ATOK 風）
int ime_bunsetsu_count(void);
int ime_bunsetsu_selected(void);
const char *ime_bunsetsu_text(int index);
int ime_bunsetsu_next(void);
int ime_bunsetsu_prev(void);
int ime_bunsetsu_extend_left(void);
int ime_bunsetsu_extend_right(void);
int ime_bunsetsu_candidate_count(void);
const char *ime_bunsetsu_candidate(int index);
int ime_bunsetsu_candidate_selected(void);
int ime_preview_count(void); // 入力中の区切りの文節の数（変換前、日本語）
int ime_preview_end(
    int i); // 文節 i の終わり（未確定の文字列の頭からのバイト数）
int ime_bunsetsu_prepare(void); // 選んでいる文節の候補を作る（文には当てない）
int ime_bunsetsu_resize(
    int delta); // 選んでいる文節の右端をかな delta 字ぶん動かす（負 = 縮める）
int ime_bunsetsu_shrink_right(void); // 選んでいる文節の右端を 1 語縮める
int ime_bunsetsu_candidate_select(int index); // 番号で選ぶ（候補の窓）
int ime_bunsetsu_candidate_next(void);
int ime_bunsetsu_candidate_prev(void);

// いまの読み・表記をユーザー辞書に足して保存する。
int ime_user_add_current(void);

// 辞書の版（画面の「について」用）
const char *ime_version(void);
const char *ime_dict_revision(void);

#ifdef __cplusplus
}
#endif

#endif
