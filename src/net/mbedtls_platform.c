// mbedTLS の時計（2026-10-30）。X.509 の有効期間と、TLS の時間切れに使う。
// 壁時計は RTC（NTP で合っていれば正しい）。単調時計は起動からの µs。
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "app/rtc.h"
#include "pico/stdlib.h"
#include <stdint.h>

mbedtls_ms_time_t mbedtls_ms_time(void) {
    return (mbedtls_ms_time_t)(time_us_64() / 1000u);
}
static mbedtls_time_t wall_time(mbedtls_time_t *t) {
    const uint64_t us = rtc_utc_us();
    const mbedtls_time_t s = (mbedtls_time_t)(us / 1000000u);
    if (t)
        *t = s;
    return s;
}
void sgnano_mbedtls_platform_init(void) {
    (void)mbedtls_platform_set_time(wall_time);
}
