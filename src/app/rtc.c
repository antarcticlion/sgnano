// 時計（2026-10-10）。rtc.h を参照。フラッシュ・アプリ時間
#include <string.h>
#include "app/rtc.h"
#include "app/rtcsave.h"
#include "pico/stdlib.h"

static uint64_t base_utc_us,
    base_up_us; // 合わせたときの UTC と、そのときの起動からの µs
static bool valid;
static uint32_t syncs, last_ms;
static int32_t last_step_ms;
static bool manual; // 手で合わせた（NTP で合わせると下ろす）

uint64_t rtc_utc_us(void) {
    return ((valid ? (base_utc_us + (time_us_64() - base_up_us)) : 0u));
}
bool rtc_valid(void) {
    return valid;
}
uint32_t rtc_syncs(void) {
    return syncs;
}
uint32_t rtc_last_sync_ms(void) {
    return last_ms;
}
int32_t rtc_last_step_ms(void) {
    return last_step_ms;
}

void rtc_set_utc(uint32_t sec, uint32_t usec) {
    const uint64_t now = ((((uint64_t)sec * 1000000u) + usec));
    last_step_ms =
        ((valid ? (int32_t)((int64_t)(now - rtc_utc_us()) / 1000) : 0));
    base_utc_us = now;
    base_up_us = time_us_64();
    valid = true;
    syncs++;
    last_ms = to_ms_since_boot(get_absolute_time());
    manual = false;
    rtcsave_request(1); // S: に残す（2026-11-16）
}
// S: に残した時刻から合わせる（2026-11-16、起動のとき）。NTP で合わせた回数には数えない
void rtc_restore_utc(uint64_t utc_us) {
    base_utc_us = utc_us;
    base_up_us = time_us_64();
    valid = true;
}
// 手で合わせた（2026-11-16）。S: に残す
void rtc_set_manual(uint64_t utc_us) {
    base_utc_us = utc_us;
    base_up_us = time_us_64();
    valid = true;
    manual = true;
    rtcsave_request(2);
}
bool rtc_manual(void) {
    return manual;
}

// 1970-01-01 からの日数 -> 年月日（Howard Hinnant の civil_from_days）
static void civil(int64_t z, int *y, int *m, int *d) {
    z += 719468;
    const int64_t era = ((((z >= 0) ? z : (z - 146096)) / 146097));
    const unsigned doe = (unsigned)(z - (era * 146097));
    const unsigned yoe =
        (((((doe - (doe / 1460)) + (doe / 36524)) - (doe / 146096)) / 365));
    const unsigned doy = ((doe - (((365 * yoe) + (yoe / 4)) - (yoe / 100))));
    const unsigned mp = ((((5 * doy) + 2) / 153));
    *d = (int)((doy - (((153 * mp) + 2) / 5)) + 1);
    *m = (int)((mp < 10) ? (mp + 3) : (mp - 9));
    *y = (int)((yoe + (era * 400)) + ((*m) <= 2));
}

void rtc_split(uint64_t utc_us, rtc_tm_t *t) {
    const int64_t s = (((int64_t)(utc_us / 1000000u) + (RTC_TZ_MIN * 60)));
    const int64_t days = ((s / 86400));
    const int sod = (int)(s % 86400);
    civil(days, (&t->year), (&t->mon), (&t->day));
    t->hour = ((sod / 3600));
    t->min = (((sod / 60) % 60));
    t->sec = ((sod % 60));
    t->wday = (int)((days + 4) % 7); // 1970-01-01 は木曜
}

bool rtc_local(rtc_tm_t *t, uint32_t *usec) {
    if ((!valid))
        return false;
    const uint64_t u = rtc_utc_us();
    rtc_split(u, t);
    if (usec)
        *usec = (uint32_t)(u % 1000000u);
    return true;
}

// 日本時間の年月日時分秒 -> UTC の µs（2026-11-16、手で合わせる窓。Howard Hinnant の days_from_civil）
uint64_t rtc_from_local(const rtc_tm_t *t) {
    int y = t->year;
    const unsigned m = (unsigned)t->mon, d = (unsigned)t->day;
    y -= ((m <= 2));
    const int era = ((((y >= 0) ? y : (y - 399)) / 400));
    const unsigned yoe = (unsigned)(y - (era * 400));
    const unsigned doy =
        ((((((153 * ((m > 2) ? (m - 3) : (m + 9))) + 2) / 5) + d) - 1));
    const unsigned doe = (((((yoe * 365) + (yoe / 4)) - (yoe / 100)) + doy));
    const int64_t days = (((((int64_t)era * 146097) + (int64_t)doe) - 719468));
    const int64_t s =
        ((((((days * 86400) + (t->hour * 3600)) + (t->min * 60)) + t->sec) -
          (RTC_TZ_MIN * 60)));
    return (((s > 0) ? ((uint64_t)s * 1000000u) : 0u));
}
uint32_t rtc_now_utc(void) {
    return (uint32_t)(rtc_utc_us() / 1000000u);
}

// ビルド日の午前0時（JST、2026-11-24 ユーザー指示: 時刻を合わせられなかった時の初期値。それより前はありえないため）
void rtc_build_date(rtc_tm_t *t) {
    if ((!t))
        return;
    t->year = 2026;
    t->mon = 1;
    t->day = 1;
    t->hour = 0;
    t->min = 0;
    t->sec = 0;
    t->wday = 0;
    const char *s = __DATE__; // "Mmm dd yyyy"
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr",
                                         "May", "Jun", "Jul", "Aug",
                                         "Sep", "Oct", "Nov", "Dec"};
    for (int i = 0; (i < 12); (i++)) {
        if ((!strncmp(s, months[i], 3))) {
            t->mon = ((i + 1));
            break;
        }
    }
    t->day = (((((s[4] == ' ') ? 0 : (s[4] - '0')) * 10) + (s[5] - '0')));
    t->year = ((
        ((((s[7] - '0') * 1000) + ((s[8] - '0') * 100)) + ((s[9] - '0') * 10)) +
        (s[10] - '0')));
}

uint64_t rtc_build_utc_us(void) {
    rtc_tm_t t;
    rtc_build_date((&t));
    return rtc_from_local((&t));
}
