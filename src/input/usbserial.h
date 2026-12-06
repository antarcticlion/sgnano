// USB の大容量記憶の機器のシリアル番号（2026-11-16、ドライブ文字の固定のため。積み残し #81）。
// 機器がつながってから 3 秒たったら、機器記述子と iSerialNumber の文字列記述子を 1 度だけ読んで覚える（外れたら忘れる）。
// 読むのはアプリ時間（ファイラーの usbpart_poll と同じ所）。1 度に 1 つの制御転送だけ、塞がっていれば次のフレームへ
#ifndef SGNANO_USBSERIAL_H
#define SGNANO_USBSERIAL_H

#include <stdbool.h>
#include <stdint.h>

void usbserial_poll(void);
// daddr の機器のシリアル番号（ASCII。無い機器は ""）。まだ読んでいなければ NULL
const char *usbserial_get(uint8_t daddr, uint16_t vid, uint16_t pid);

#endif
