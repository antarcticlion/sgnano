// ファイラーの中で共有するもの（filer.c = フラッシュ・アプリ時間、fio.c = SRAM）
#ifndef SGNANO_FILER_FILER_INT_H
#define SGNANO_FILER_FILER_INT_H

#include <stdbool.h>
#include <stdint.h>
#include "input/usbfat.h"

#define FILER_ENT_MAX 512u // 1つのフォルダで覚える項目の数
#define FILER_POOL                                                             \
    (8u *                                                                      \
     1024u) // 名前の置き場（UTF-8。2026-11-09: 24KB では USB の受け場・fat names が入らなくなった）

// 一覧（USB の完了コールバックが書く印は volatile）
typedef struct {
    usbfat_list_t lst;
    uint16_t *
        order; // 並べ替えた順（フォルダが先、名前の順。大文字小文字を区別しない）
    volatile bool busy, done, ok; // 読んでいる / 読み終えた / うまくいった
    volatile bool sorted;         // 並べ替えた（filer_work が開始後に行う）
} filer_list_t;
extern filer_list_t fl;

void fio_list_done(bool ok, const char *why); // usbfat_list の完了（SRAM）
void fio_work(void); // 一覧を読み終えていたら並べ替える（filer_work から）
void fio_log(
    const char
        *line); // ログを1行（開始後に出す。アプリ時間の中で printf しない）
// ファイルの書き込みの完了（usbfat_write_file などの done に渡す。SRAM）。filer_app_time が fio_wr_done を見て後始末する
extern volatile bool fio_wr_busy, fio_wr_done, fio_wr_ok;
extern const char *volatile fio_wr_why;
void fio_write_done(bool ok, const char *why);
static inline const char *fl_name(unsigned i) {
    return ((fl.lst.pool + fl.lst.ents[fl.order[i]].name_off));
}
static inline const usbfat_dirent_t *fl_ent(unsigned i) {
    return (&fl.lst.ents[fl.order[i]]);
}

#endif
