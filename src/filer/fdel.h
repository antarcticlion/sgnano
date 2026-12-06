// ファイラーの削除（2026-11-09）: 印・範囲で選んだ複数の項目と、フォルダの中身をまとめて消す。説明は fdel.c
#ifndef SGNANO_FILER_FDEL_H
#define SGNANO_FILER_FDEL_H

#include <stdbool.h>
#include <stdint.h>

#include "input/usbfat.h"

// 消す品物（ファイラーの一覧の名前と、フォルダかどうか）
typedef struct {
    const char *name;
    bool is_dir;
} fdel_item_t;

// 下回り（ファイラーが渡す）。select は読み書きの向き先を決める（src_select）。一覧と削除はアプリ時間に進む
typedef struct {
    void (*select)(void);
    bool (*list)(const char *path, usbfat_list_t *out,
                 usbfat_write_done_fn done);
    bool (*del)(const char *path, usbfat_write_done_fn done);
} fdel_ops_t;

// 始める（アプリ時間に）。dir = いまのフォルダ（"" = ルート）、items[0..n-1] = 選んだ項目。
// 名前はこの中で写すので、始めたあとはファイラーの一覧を返してよい。だめなら false と *why
bool fdel_start(const fdel_ops_t *ops, const char *dir,
                const fdel_item_t *items, unsigned n, const char **why);

void fdel_app_time(void); // アプリ時間に毎フレーム（一覧・削除を進める）
bool fdel_active(void);   // まだ動いている
void fdel_cancel(void);   // いまの 1 つが終わったら止める
void fdel_status(char *buf, unsigned n); // 進み具合（知らせの行に出す）
// 終わったら 1 度だけ true。*ok = 全部消せた、text = 知らせ（"deleted 3 files..." など）。この中で置き場を返す
bool fdel_result(bool *ok, char *text, unsigned n);

#endif
