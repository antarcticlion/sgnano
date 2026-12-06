// テキストビュアー・エディタの色分け（2026-11-13、ユーザー指示）。言語は拡張子から（.c .h .cpp ... / .rb / .py / .bas）、
// F5 で巡回して替えられる。1 行を符号位置で受けて字ごとの種類を返し、種類を文字の属性（テキスト面の色）にする。
#ifndef SGNANO_FILER_FSYNTAX_H
#define SGNANO_FILER_FSYNTAX_H

#include <stdbool.h>
#include <stdint.h>

enum { SYN_NONE = 0, SYN_C, SYN_RUBY, SYN_PYTHON, SYN_BASIC, SYN_LANGS };
// 字の種類
enum {
    SYN_K_PLAIN = 0,
    SYN_K_KEYWORD,
    SYN_K_TYPE,
    SYN_K_CONST,
    SYN_K_STRING,
    SYN_K_NUMBER,
    SYN_K_COMMENT,
    SYN_K_PREPROC
};
// 行をまたぐ状態（0 = ふつう）
enum { SYN_S_C_COMMENT = 1, SYN_S_PY_SQ3, SYN_S_PY_DQ3, SYN_S_RB_BEGIN };
#define SYN_LINE_MAX 256u // 1 行で色を付ける字の数（その先は色を付けない）

unsigned
syn_from_name(const char *name);      // 拡張子から（当たらなければ SYN_NONE）
const char *syn_label(unsigned lang); // "C/C++" など（見出しに出す）
// 1 行の字 cp[0..n)（1 字 1 バイト: ASCII はそのまま、ほかの字は 0x80）を分けて k[0..n) に種類を書く。
// state は前の行から、戻り値は次の行へ渡す状態
uint8_t syn_classify(unsigned lang, const uint8_t *cp, unsigned n,
                     uint8_t state, uint8_t *k);

// 行をまたぐ状態だけをバイトの並びから追う（C・Ruby・Python を同時に。読み込みながら・画面の手前を飛ばすとき）。
// 字の種類までは見ないので軽い。行の頭で syn_track_pack を控え、描くとき syn_unpack で言語の状態に戻す
typedef struct {
    uint8_t ml, str, lc, esc, p;
} syn_lane_t;
typedef struct {
    syn_lane_t l[3];
    uint8_t col;
    char head[6];
} syn_track_t;
void syn_track_reset(syn_track_t *t);
void syn_track_byte(syn_track_t *t, uint8_t b);
uint8_t
syn_track_pack(const syn_track_t *t); // 3 言語の行をまたぐ状態を 1 バイトに
uint8_t syn_unpack(uint8_t packed, unsigned lang); // -> SYN_S_*（0 = ふつう）
uint32_t syn_attr(unsigned cls,
                  uint32_t plain); // 種類 -> 文字の属性（SYN_K_PLAIN は plain）

#endif
