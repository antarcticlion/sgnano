// ファイルの分割と結合（2026-10-24）。7-Zip の無圧縮の分割と同じ形（name.001, name.002 ... を順につなぐと元のファイル）。説明は fsplit.c
#ifndef SGNANO_FILER_FSPLIT_H
#define SGNANO_FILER_FSPLIT_H

#include <stdbool.h>
#include <stdint.h>

#define FSPLIT_PART_DEFAULT                                                    \
    (4u * 1024u * 1024u) // 分けるときの 1 つの大きさ（ZMODEM で送れる上限）

// アプリ時間に。abs = "A:/dir/name.001"（結合: 出来上がりは "name"）か "A:/dir/name"（分割: "name.001" ...）。同じフォルダに書く（同じ名前は置き換える）。FAT だけ
bool fsplit_start(const char *abs, bool join, uint32_t part_size,
                  const char **why);
bool fsplit_active(void);
bool fsplit_is_join(void);
void fsplit_app_time(void); // アプリ時間に毎フレーム
void fsplit_progress(uint32_t *done, uint32_t *total);
bool fsplit_result(
    bool *ok, char *msg,
    unsigned n); // 終わったら 1 度だけ true（置き場を返す。ファイラーが受ける）
// 最後に終わった分の結果（遠隔コマンドが待ったあとに読む）。parts = 結合したか分けた数
void fsplit_last(bool *ok, unsigned *parts, char *msg, unsigned n);

#endif
