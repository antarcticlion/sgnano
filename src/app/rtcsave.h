// 時刻を S: に残す（2026-11-16、ユーザー指示。RTC が無いので）。
// ファイルは S:/SystemSettings の TIMEIDX.DAT（インデックス）・TIME1.DAT・TIME2.DAT（時刻）。どれも 4KB（1 クラスタ）。
// - 起動のとき: インデックスのいちばん後ろの正しい記録が指す時刻ファイルの、いちばん後ろの正しい記録から時計を合わせる
// - 15 分ごと・NTP や手で合わせたとき: インデックスを読む -> 指していない方の時刻ファイルに今の時刻を書き足す -> インデックスにそちらを書き足す
// - 書き足すのは消したままの 0xFF の所だけ（1 -> 0 なので S: の部品は消さずに書く）。ファイルの大きさ・日時もフォルダの並びも変えない。
//   4KB が埋まったときだけ消して頭から（128 回に 1 回）。記録は 32 バイトで、印と CRC32 を付ける（半端に書けた記録は読み飛ばす）
#ifndef SGNANO_APP_RTCSAVE_H
#define SGNANO_APP_RTCSAVE_H

#include <stdbool.h>
#include <stdint.h>

#define RTCSAVE_EVERY_MS (15u * 60u * 1000u)

void rtcsave_boot(
    void); // S: を確かめたあと・映像の前に: 残した時刻から時計を合わせる
void rtcsave_app_time(void); // アプリ時間に毎周（書く段を進める）
void rtcsave_request(
    unsigned
        src); // いま書いてほしい（src: 1 = NTP で合わせた、2 = 手で合わせた）
bool rtcsave_want_create(void); // ファイルが無い: fio の裏の仕事で作る
void rtcsave_create_work(void);
bool rtcsave_restored(
    void); // 起動のとき S: の記録から合わせた（まだ NTP・手で合わせていない）

#endif
