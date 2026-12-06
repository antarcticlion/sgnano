// 時計（2026-10-10）: NTP（lwIP の SNTP）で合わせた UTC を、起動からの µs と組にして持つ。電池が無いのでリセットで消える。
// 時差は日本時間（+9 時間）。アプリ時間（フラッシュ）から呼ぶ
#ifndef SGNANO_APP_RTC_H
#define SGNANO_APP_RTC_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int year, mon, day, hour, min, sec, wday;
} rtc_tm_t; // mon 1..12、wday 0 = 日曜

#define RTC_TZ_MIN (9 * 60) // 日本時間

void rtc_set_utc(uint32_t sec,
                 uint32_t usec); // NTP で合わせた（1970 年からの秒）
bool rtc_valid(void);
void rtc_restore_utc(
    uint64_t
        utc_us); // S: に残した時刻から（起動のとき。NTP の回数には数えない。2026-11-16）
void rtc_set_manual(uint64_t utc_us); // 手で合わせた（S: に残す）
bool rtc_manual(void);                // 手で合わせた（NTP で合わせると false）
uint64_t rtc_utc_us(void); // 1970 年からの µs（合わせていなければ 0）
uint32_t rtc_now_utc(
    void); // 1970 年からの秒（合わせていなければ 0）。ファイルの日時に使う（src/fs/fstime.h）
bool rtc_local(rtc_tm_t *t,
               uint32_t *usec);  // 日本時間。合わせていなければ false
uint32_t rtc_syncs(void);        // 合わせた回数
uint32_t rtc_last_sync_ms(void); // 最後に合わせた時刻（起動からの ms）
int32_t
rtc_last_step_ms(void); // 最後に合わせたときのずれ（ms、+ = 進めた。初回は 0）
void rtc_split(uint64_t utc_us, rtc_tm_t *t);
uint64_t rtc_from_local(
    const rtc_tm_t *
        t); // 日本時間 -> UTC の µs（wday は見ない）    // UTC の µs を日本時間の年月日時分秒に
void rtc_build_date(
    rtc_tm_t *t); // ビルド日の午前0時（JST、2026-11-24 ユーザー指示）
uint64_t rtc_build_utc_us(void); // ビルド日午前0時（JST）の UTC µs

#endif
