/* adv.h — sgcc の意地悪テストの共通部分（2026-12-16）
 *
 * 各項目は自分で答え合わせをする: CHECK(式, 期待値) が食い違えば
 * "NG L<行> got <16進> want <16進>" を出し、最後に adv_end() が
 * "END <検査の数> NG <食い違いの数>" を出して、食い違いがあれば 1 を返す。
 * 出力は putchar だけ（printf の無いターゲットでも動くように）。改行は CR LF。
 *
 * 期待値の正しさは、ホストの gcc（int 32 ビット、char の符号を両方）と
 * ia16-elf-gcc（int 16 ビット）で "NG 0" になることで確かめる（run_adv.py）。
 * int の幅で答えが変わる検査は I16（int が 16 ビット）で分ける。
 */
#ifndef ADV_H
#define ADV_H
#include <stdio.h>
#include <stdint.h>
#include <limits.h>

#if INT_MAX == 32767
#define I16 1
#else
#define I16 0
#endif
#if CHAR_MIN < 0
#define SCHAR 1
#else
#define SCHAR 0
#endif

static unsigned adv_n;
static unsigned adv_ng;

static void adv_s(const char *s) {
    while (*s) {
        putchar((unsigned char)*s);
        s++;
    }
}

static void adv_u(uint32_t v) {
    char b[12];
    int n = 0;
    if (v == 0u) {
        b[n++] = '0';
    }
    while (v != 0u) {
        b[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    while (n > 0) {
        putchar((unsigned char)b[--n]);
    }
}

static void adv_x(uint32_t v) {
    static const char h[] = "0123456789abcdef";
    int k;
    for (k = 28; k >= 0; k -= 4) {
        putchar((unsigned char)h[(v >> k) & 15u]);
    }
}

static void adv_nl(void) {
    putchar('\r');
    putchar('\n');
}

static void adv_fail(unsigned line, uint32_t got, uint32_t want) {
    adv_ng++;
    adv_s("NG L");
    adv_u((uint32_t)line);
    adv_s(" got ");
    adv_x(got);
    adv_s(" want ");
    adv_x(want);
    adv_nl();
}

/* 値は uint32_t に直して比べる（符号つきの負の値も 2 の補数の形で比べる） */
#define CHECK(got, want)                                  \
    do {                                                  \
        uint32_t adv_g_ = (uint32_t)(got);                \
        uint32_t adv_w_ = (uint32_t)(want);               \
        adv_n++;                                          \
        if (adv_g_ != adv_w_) {                           \
            adv_fail((unsigned)__LINE__, adv_g_, adv_w_); \
        }                                                 \
    } while (0)

/* 真偽だけを見る（真は 1） */
#define CHECKT(cond) CHECK(((cond) ? 1 : 0), 1)

#ifdef ADV_LL
/* 64 ビットの値は上と下の語に分けて比べる（long long の無いターゲットでは組めない = ×） */
#define CHECK64(got, want)                                                \
    do {                                                                  \
        unsigned long long adv_g_ = (unsigned long long)(got);            \
        unsigned long long adv_w_ = (unsigned long long)(want);           \
        adv_n++;                                                          \
        if (adv_g_ != adv_w_) {                                           \
            adv_fail((unsigned)__LINE__, (uint32_t)(adv_g_ >> 32),        \
                     (uint32_t)(adv_w_ >> 32));                           \
            adv_fail((unsigned)__LINE__, (uint32_t)adv_g_,                \
                     (uint32_t)adv_w_);                                   \
            adv_ng--;                                                     \
        }                                                                 \
    } while (0)
#endif

static int adv_end(void) {
    adv_s("END ");
    adv_u((uint32_t)adv_n);
    adv_s(" NG ");
    adv_u((uint32_t)adv_ng);
    adv_nl();
    return (adv_ng != 0u) ? 1 : 0;
}

#endif
