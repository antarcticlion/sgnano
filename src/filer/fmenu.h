// コンテキストメニュー（2026-11-14、ユーザー指示）: ファイラーでカーソルの項目にメニューキー（か Ctrl+Enter）を押すと、
// その項目にできる操作を小さな窓に並べる。中身は S:/SystemSettings/ContextMenu.cfg（拡張子ごとの項目を 1 つのファイルに）。
// 書き方は fmenu.c の頭の DEFAULT_CFG（初めて起動したときにそのまま書き出す見本）
#ifndef SGNANO_FILER_FMENU_H
#define SGNANO_FILER_FMENU_H

#include <stdbool.h>
#include <stdint.h>

#define FMENU_ITEMS 18u // 1 つの窓に並べる数（一覧の 19 行に収める）

void fmenu_start(void); // 起動・F5: 次の長い仕事で読み直す
bool fmenu_want(void);
void fmenu_work(
    void); // ファイラーの長い仕事から（rbfs で読む。無ければ見本を書く）
// 拡張子（"mid" の形、無ければ ""）かフォルダに当たる行を、ファイルに書いた順に idx へ（同じ操作の行は先のものだけ）。数を返す
unsigned fmenu_match(const char *ext, bool is_dir, uint8_t *idx, unsigned max);
const char *fmenu_label(unsigned i);
const char *fmenu_action(
    unsigned
        i); // "@open" など組み込みの操作か、"プログラム 引数..."（fassoc_expand で展開する）

#endif
