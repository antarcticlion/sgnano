// 起動バナーの星（2026-11-16）: ローレゾのオブジェクトをジョブコントロールで生み・動かし・消す（banner_job.c）。
// 【2026-11-27】動きの計算と「Ａ」の 4 つの向きの描画は Core 0 のサブタスク。アプリ時間は結果を写すだけ
#ifndef SGNANO_APP_BANNER_JOB_H
#define SGNANO_APP_BANNER_JOB_H

#include <stdbool.h>
#include "video/text.h"

#define BJOB_PALETTES                                                          \
    8u // 星の色: 淡いパステルの赤紫・青紫・水色・緑・ピンク・オレンジ・黄・ラベンダー（2026-11-16）
// タイトルの「Ａ」の属性（banner.c の C_NAME と同じ。全角・倍角で 4 桁 x 2 行 = 8 セル）
#define BJOB_TITLE_ATTR                                                        \
    (TATTR(14, 0) | TATTR_BG_TRANS | TATTR_DH | TATTR_DW | TATTR_BOLD)
#define BJOB_TITLE_CELLS 8u

bool bjob_start(
    void); // ローレゾ面が開いていれば、絵とパレットを写して星を始める（false = 面が無い）
void bjob_run(
    void); // 毎フレーム（banner_tick から。アプリ時間）: Core 0 が出した最後の結果を OAM へ写す
void bjob_stop(void); // 星を全部消し、Core 0 のサブタスクを止める
// Core 0 のサブタスクが前もって描いた「Ａ」（rot = 0..3 で 0 / 90 / 180 / 270 度）。まだなら NULL
const text_cell_img_t *bjob_title(unsigned rot, unsigned *n);

#endif
