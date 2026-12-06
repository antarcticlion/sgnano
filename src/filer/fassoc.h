// 拡張子と起動するプログラムの対応表（2026-11-06、ユーザー指示）。S:/SystemSettings/FileTypes.cfg を読み、ファイラーの Enter が引く。
// 書き方は fassoc.c の頭の DEFAULT_CFG（初めて起動したときにそのまま書き出す見本）
#ifndef SGNANO_FILER_FASSOC_H
#define SGNANO_FILER_FASSOC_H

#include <stdbool.h>

#define FASSOC_ARGS 4

void fassoc_start(void); // 起動・F5: 次の長い仕事で読み直す
bool fassoc_want(void);
void fassoc_work(
    void); // ファイラーの長い仕事から（rbfs で読む。無ければ見本を書く）
// 拡張子（"pov" の形、大文字小文字を区別しない）に当たれば、プログラムの絶対パスと、%f・%d・%n を置き換えた引数を返す
bool fassoc_lookup(const char *ext, const char *file_abs, char *prog,
                   unsigned prog_n, char args[FASSOC_ARGS][200], int *argc);

// "プログラム 引数..." の 1 行を同じ決まりで展開する（fmenu.c）
bool fassoc_expand(const char *cmd, const char *file_abs, char *prog,
                   unsigned prog_n, char args[FASSOC_ARGS][200], int *argc);

#endif
