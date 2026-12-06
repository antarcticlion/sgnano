// ファイルの日時（2026-10-16）。FAT（usbfat）・exFAT・NTFS・ISO9660 と Ruby で共通に使う。
// 一覧に載せる日時は 1970 年からの UTC の秒（uint32_t、0 = 分からない）。FAT・exFAT の DOS 形式は地方時で書かれているので、
// 日本時間（FS_TZ_MIN、src/app/rtc.h の RTC_TZ_MIN と同じ）とみなして直す（exFAT は時差の印があればそれを使う）。
// 書くときの「いま」は rtc_now_utc()（src/app/rtc.c。NTP で合わせていなければ 0）。弱いシンボルなので、時計の無いホスト試験では
// 呼ばずに既定の日時（FS_TIME_FALLBACK = 2026-10-04 12:00 日本時間。以前の固定の日付と同じ）を使う
#ifndef SGNANO_FS_FSTIME_H
#define SGNANO_FS_FSTIME_H

#include <stdint.h>

#define FS_TZ_MIN 540                   // 日本時間（+9 時間）
#define FS_TIME_FALLBACK 1791082800u    // 2026-10-04 03:00:00 UTC
#define FS_NT_EPOCH_DIFF 11644473600ull // 1601-01-01 から 1970-01-01 までの秒

uint32_t rtc_now_utc(void)
    __attribute__((weak)); // 1970 年からの UTC の秒。合わせていなければ 0
uint64_t rtc_build_utc_us(void) __attribute__((weak));

static inline uint32_t fs_now_utc(void) {
    const uint32_t t = ((rtc_now_utc ? rtc_now_utc() : 0u));
    if (t)
        return t;
    if (rtc_build_utc_us)
        return (uint32_t)(rtc_build_utc_us() / 1000000u);
    return FS_TIME_FALLBACK;
}

// 年月日 <-> 1970-01-01 からの日数（グレゴリオ暦。H. Hinnant のやり方）
static inline int32_t fs_days_from_civil(int y, unsigned m, unsigned d) {
    y -= ((m <= 2u));
    const int era = ((((y >= 0) ? y : (y - 399)) / 400));
    const unsigned yoe = (unsigned)(y - (era * 400));
    const unsigned doy =
        ((((((153u * ((m > 2u) ? (m - 3u) : (m + 9u))) + 2u) / 5u) + d) - 1u));
    const unsigned doe = (((((yoe * 365u) + (yoe / 4u)) - (yoe / 100u)) + doy));
    return ((((era * 146097) + (int32_t)doe) - 719468));
}
static inline void fs_civil_from_days(int32_t z, int *y, unsigned *m,
                                      unsigned *d) {
    z += 719468;
    const int era = ((((z >= 0) ? z : (z - 146096)) / 146097));
    const unsigned doe = (unsigned)(z - (era * 146097));
    const unsigned yoe =
        (((((doe - (doe / 1460u)) + (doe / 36524u)) - (doe / 146096u)) / 365u));
    const unsigned doy = ((doe - (((365u * yoe) + (yoe / 4u)) - (yoe / 100u))));
    const unsigned mp = ((((5u * doy) + 2u) / 153u));
    *d = (((doy - (((153u * mp) + 2u) / 5u)) + 1u));
    *m = (((mp < 10u) ? (mp + 3u) : (mp - 9u)));
    *y = ((((int)yoe + (era * 400)) + ((*m) <= 2u)));
}

// DOS の日時（上位 16 ビット = 日付、下位 16 ビット = 時刻。2 秒単位）と、1970 年からの地方時の秒
static inline uint32_t fs_dos_from_local(uint32_t local) {
    int y;
    unsigned m, d;
    fs_civil_from_days((int32_t)(local / 86400u), (&y), (&m), (&d));
    const uint32_t s = ((local % 86400u));
    if ((y < 1980)) {
        y = 1980;
        m = 1;
        d = 1;
    }
    const uint32_t date = (((((uint32_t)(y - 1980) << 9) | (m << 5)) | d));
    const uint32_t time =
        (((((s / 3600u) << 11) | (((s / 60u) % 60u) << 5)) | ((s % 60u) / 2u)));
    return (((date << 16) | time));
}
static inline uint32_t fs_local_from_dos(uint32_t dos) { // 正しくない日付なら 0
    const uint32_t date = ((dos >> 16)), time = ((dos & 0xFFFFu));
    const unsigned m = (((date >> 5) & 15u)), d = ((date & 31u)),
                   h = ((time >> 11)), mi = (((time >> 5) & 63u)),
                   s2 = ((time & 31u));
    if (((((((!m) || (m > 12u)) || (!d)) || (h > 23u)) || (mi > 59u)) ||
         (s2 > 29u)))
        return 0;
    const int32_t days = fs_days_from_civil((1980 + (int)(date >> 9)), m, d);
    return (
        (((((uint32_t)days * 86400u) + (h * 3600u)) + (mi * 60u)) + (s2 * 2u)));
}
// 年月日時分秒（off_min 分ずれた地方時）-> UTC の秒（正しくなければ 0）。USB の完了の受け口から一覧を詰めるとき（usbfat・isofs、SRAM）に
// 使う。各所に展開すると SRAM が増えるので 1 つの関数 fs_civil_utc にする。本体は src/input/usbfat.c が SRAM に強いシンボルで定める
// （弱いシンボルのままだと、リンカがフラッシュに置いたファイラーの写しを選び、FB を表示中に完了の受け口からフラッシュを読んで
// fifo_stall が出た。2026-10-16）。ここの弱いものは usbfat.c を組まないホスト試験のため
static inline uint32_t fs_civil_utc_calc(int y, unsigned mo, unsigned d,
                                         unsigned h, unsigned mi, unsigned s,
                                         int off_min) {
    if (((((((((!mo) || (mo > 12u)) || (!d)) || (d > 31u)) || (h > 23u)) ||
           (mi > 59u)) ||
          (s > 60u)) ||
         (y < 1970)))
        return 0;
    const int64_t t =
        (((((((int64_t)fs_days_from_civil(y, mo, d) * 86400) + (h * 3600u)) +
            (mi * 60u)) +
           s) -
          ((int64_t)off_min * 60)));
    return (((t <= 0) ? 0u : ((t > 0xFFFFFFFFll) ? 0xFFFFFFFFu : (uint32_t)t)));
}
uint32_t fs_civil_utc(int y, unsigned mo, unsigned d, unsigned h, unsigned mi,
                      unsigned s, int off_min);
#ifndef FS_CIVIL_UTC_STRONG // usbfat.c だけが定めて、強いシンボルを作る
__attribute__((weak, noinline)) uint32_t fs_civil_utc(int y, unsigned mo,
                                                      unsigned d, unsigned h,
                                                      unsigned mi, unsigned s,
                                                      int off_min) {
    return fs_civil_utc_calc(y, mo, d, h, mi, s, off_min);
}
#endif
static inline uint32_t fs_utc_from_dos_fast(
    uint32_t
        dos) { // DOS の日時（日本時間）-> UTC。fs_civil_utc を呼ぶだけ（展開しても小さい）
    return fs_civil_utc((1980 + (int)(dos >> 25)), ((dos >> 21) & 15u),
                        ((dos >> 16) & 31u), ((dos >> 11) & 31u),
                        ((dos >> 5) & 63u), ((dos & 31u) * 2u), FS_TZ_MIN);
}

// DOS の日時（地方時、日本時間とみなす）<-> UTC の秒
static inline uint32_t fs_dos_from_utc(uint32_t utc) {
    return fs_dos_from_local((utc + (FS_TZ_MIN * 60u)));
}
static inline uint32_t fs_utc_from_dos(uint32_t dos, int off_min) {
    const uint32_t l = fs_local_from_dos(dos);
    return ((l ? (l - (uint32_t)(off_min * 60)) : 0u));
}
// exFAT の時差の印（bit7 = 有効、下位 7 ビット = 15 分単位の符号つき）から分。無効なら日本時間とみなす
static inline int fs_exfat_off_min(uint8_t b) {
    if ((!(b & 0x80u)))
        return FS_TZ_MIN;
    const int q = (((b & 0x40u) ? ((int)(b & 0x7Fu) - 128) : (int)(b & 0x7Fu)));
    return ((q * 15));
}
#define FS_EXFAT_OFF_JST ((uint8_t)(0x80u | (FS_TZ_MIN / 15)))

// NTFS の日時（1601 年からの 100ns）<-> UTC の秒
static inline uint64_t fs_nt_from_utc(uint32_t utc) {
    return ((((uint64_t)utc + FS_NT_EPOCH_DIFF) * 10000000ull));
}
static inline uint32_t fs_utc_from_nt(uint64_t nt) {
    const uint64_t s = ((nt / 10000000ull));
    if ((s <= FS_NT_EPOCH_DIFF))
        return 0;
    const uint64_t u = ((s - FS_NT_EPOCH_DIFF));
    return (((u > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)u));
}

#endif
