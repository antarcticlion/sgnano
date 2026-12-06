// ローレゾ面のデモ（第5段階 S4）。アプリ側の手本も兼ねる（SPEC §10.3）。
#ifndef SGNANO_VIDEO_LRDEMO_H
#define SGNANO_VIDEO_LRDEMO_H

#include <stdbool.h>

void lrdemo_init(
    void); // 表示を始める前に呼ぶ（フォントをパターンRAMへ展開する）
void lrdemo_tick(void); // アプリ時間に毎フレーム呼ぶ（スクロール位置を動かす）
bool lrdemo_key(int key); // アプリ時間に呼ぶ。扱ったら true
void lrdemo_print_info(void);

#endif
