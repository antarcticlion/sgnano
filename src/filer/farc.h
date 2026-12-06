// ファイラー: 書庫の中を見る・展開する・圧縮する（2026-11-17、ユーザー指示。src/archive/arcfw.h の上）。
// 一覧の読み込み・展開・圧縮は専用のタスク（PSRAM のスタック）で回し、窓に進み具合を出す（frender と同じ段取り）。
// 走っている間は FB を隠す（タスクがアプリ時間の外で PSRAM に書くので）。ESC で止める（書きかけは消す）。
#ifndef SGNANO_FILER_FARC_H
#define SGNANO_FILER_FARC_H

#include <stdbool.h>
#include "archive/arc.h"

// 書庫の窓を開いて中を見る（Enter・コンテキストメニューの @arclist）。dest は展開の行き先（書庫の名前のフォルダ）
bool farc_open(const char *abs, const char *dest, const char **why);
// すぐ展開する（@extract）。only = NULL で全部
bool farc_extract(const char *abs, const char *dest, const char *only,
                  const char **why);
// 圧縮する（@zip @7z @tgz @tbz2 @txz）。paths は絶対パス（n 個、32 個まで）
bool farc_create(const char *out_abs, int kind, arc_fmt_t method,
                 const char *const *paths, unsigned n, const char **why);
bool farc_active(void); // 窓が開いている
bool farc_busy(void);   // タスクが走っている（ファイラーはドライブを触らない）
void farc_app_time(void);
bool farc_take_dirty(void);
void farc_draw(void);
bool farc_key(int key);
bool farc_closed(void); // 閉じた（1 度だけ true。ファイラーは一覧を読み直す）
bool farc_result(char *out, unsigned n); // 29 行目に出す結果（1 度だけ）
bool farc_is_archive(const char *name);  // Enter で書庫の窓を開く拡張子か

#endif
