// マウスカーソル（2026-10-10）: 画面の合成のいちばん手前（テキスト面のさらに手前）に重ねる 16x16 の絵。
//   画素は CLUT7（lowres.h と同じ: 1 画素 1 バイト、bit7 = 透過、bit0-6 = 色番号）。色はカーソル専用の 128 色のパレット（mcursor_set_color）。
//   座標は表示の画素（640 x 表示ライン数）。ホットスポット（指している点）は形と一緒に決める。初期の形は左上向きの細身の矢印
// 重ねられるのは 640 幅で合成しているモード（1〜5、テキスト面と同じ）だけ。ローレゾだけのモード（6、320 / 256 幅のネイティブ）では出ない。
// 書き換え（位置・形・色・表示）はアプリ時間に（描画が次のフレームを始める前なので、途中で割れない）
#ifndef SGNANO_VIDEO_MCURSOR_H
#define SGNANO_VIDEO_MCURSOR_H

#include <stdbool.h>
#include <stdint.h>

#define MCURSOR_W 16u
#define MCURSOR_H 16u
#define MCURSOR_TRANSPARENT 0x80u

void mcursor_init(void);           // 初期の形（矢印）と色。起動時に
void mcursor_set_visible(bool on); // 表示のオン・オフ（初めはオフ）
bool mcursor_visible(void);
bool mcursor_shown(
    void); // いま見えているか（オンで、かつ 640 幅で合成しているモード）
void mcursor_move(int x, int y); // 指している点の位置（画面の内側に収める）
void mcursor_warp(
    int x,
    int y); // アプリが内部カーソルを動かした: 位置を合わせ、マウスの基準も取り直す
void mcursor_get(int *x, int *y);
void mcursor_set_shape(const uint8_t img[MCURSOR_W * MCURSOR_H], unsigned hot_x,
                       unsigned hot_y);
void mcursor_set_color(
    unsigned idx, uint16_t native); // パレット（0..127）。色は RGB() で作る
void mcursor_follow_mouse(
    void); // USB マウスの動きに合わせて動かす（アプリ時間に毎フレーム）

// 描画から（SRAM・熱い経路）: 表示ライン y の dst（640 画素）に重ねる
void mcursor_overlay(uint16_t *dst, unsigned y);

#endif
