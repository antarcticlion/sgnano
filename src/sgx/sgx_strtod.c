// SGX の strtod / strtof（ABI 5.48 の口）: 確保をしない、正しく丸める版（2026-12-18）。
//
// 5.48 ではファームの newlib の strtod をそのまま渡していたが、newlib は大きな数・小さな数
// （1e300・5e-324 など）で多倍長を malloc で取る（mprec.c の Balloc）。ファームの malloc は
// SG BASIC の実行中しか使えないので NULL になり、assert から _exit の bkpt で止まった
// （awk の printf の試しで見つけた）。ここでは多倍長をスタックに置き、確保をしない。
//
// - 10 進: 有効数字の頭 200 桁を使い、それより後ろに 0 でない桁があれば 201 桁目に 1 を足す。
//   200 桁を超える入力で、ちょうど丸めの境目のすぐそば（相対 1e-200 以内）にあるときだけ glibc と
//   1 ulp 違いうる。ふつうの入力（17 桁程度）は正確に丸める（偶数への丸め、非正規化数も）。
// - 16 進（0x1.8p3）・inf / infinity・nan / nan(...) も C のとおりに読む。
// - あふれは ±HUGE_VAL、0 へ落ちたもの・非正規化数で丸めが起きたものは errno = ERANGE。
// - スタックは約 700 B。浮動小数点の演算は使わない（整数だけで組む）。
#include "sgx/sgx_strtod.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MAX_DIG 200

// ---- 多倍長（32 ビットの語、[0] が一番下） ----
static int big_bits(const uint32_t *a, int n) {
    while (((n > 0) && (a[n - 1] == 0u)))
        n--;
    if ((n == 0))
        return 0;
    return (((n - 1) * 32) + (32 - __builtin_clz(a[n - 1])));
}
static int big_len(const uint32_t *a, int n) {
    while (((n > 0) && (a[n - 1] == 0u)))
        n--;
    return n;
}
// a = a x mul + add（a の語数 *n、上限 cap。溢れたら false）
static bool big_muladd(uint32_t *a, int *n, int cap, uint32_t mul,
                       uint32_t add) {
    uint64_t carry = add;
    for (int i = 0; (i < *n); i++) {
        const uint64_t t = (((uint64_t)a[i] * mul) + carry);
        a[i] = (uint32_t)t;
        carry = (t >> 32);
    }
    if ((carry != 0u)) {
        if ((*n >= cap))
            return false;
        a[(*n)++] = (uint32_t)carry;
    }
    return true;
}
static bool big_bit(const uint32_t *a, int n, int i) {
    if (((i < 0) || ((i >> 5) >= n)))
        return false;
    return (((a[i >> 5] >> (i & 31)) & 1u) != 0u);
}

// M x 2^b（sticky = 本当はそれより少し大きい）を、仮数 mant ビット・最小の指数 elow の形へ
// 偶数への丸めで直し、ビットの並びを返す（double: 53 / -1074 / 偏り 1075、float: 24 / -149 / 150）
static uint64_t round_bits(const uint32_t *m, int n, int b, bool sticky,
                           int mant, int elow, int bias, int emax_biased,
                           bool *range) {
    const int L = big_bits(m, n);
    if ((L == 0)) {
        if (sticky)
            *range = true;
        return 0u;
    }
    int lowexp = ((b + L) - mant);
    if ((lowexp < elow))
        lowexp = elow;
    const int shift = (lowexp - b);
    uint64_t q = 0;
    bool inexact = sticky;
    if ((shift <= 0)) {
        for (int i = (L - 1); (i >= 0); i--)
            q = ((q << 1) | (big_bit(m, n, i) ? 1u : 0u));
        q <<= (-shift);
    } else {
        for (int i = (L - 1); (i >= shift); i--)
            q = ((q << 1) | (big_bit(m, n, i) ? 1u : 0u));
        const bool half = big_bit(m, n, (shift - 1));
        bool below = sticky;
        for (int i = (shift - 2); ((i >= 0) && (!below)); i--) {
            if (big_bit(m, n, i))
                below = true;
        }
        inexact = (half || below);
        if ((half && (below || ((q & 1u) != 0u))))
            q++;
    }
    int e = lowexp;
    if ((q >> mant)) {
        q >>= 1;
        e++;
    }
    if ((q == 0u)) {
        *range = true;
        return 0u;
    }
    if ((q < (1ull << (mant - 1)))) {
        // 非正規化数（e は elow のまま）
        if (inexact)
            *range = true;
        return q;
    }
    const int be = (e + bias);
    if ((be >= emax_biased)) {
        *range = true;
        return ((uint64_t)emax_biased << (mant - 1));
    }
    return (((uint64_t)be << (mant - 1)) | (q & ((1ull << (mant - 1)) - 1u)));
}

static bool is_space(char c) {
    return ((c == ' ') || ((c >= '\t') && (c <= '\r')));
}
static int lower(int c) {
    return (((c >= 'A') && (c <= 'Z')) ? (c + 32) : c);
}
static int hexval(int c) {
    if (((c >= '0') && (c <= '9')))
        return (c - '0');
    c = lower(c);
    if (((c >= 'a') && (c <= 'f')))
        return ((c - 'a') + 10);
    return -1;
}
// s が word で始まるか（大文字小文字を区別しない）
static bool starts_ci(const char *s, const char *word) {
    for (; (*word != '\0'); s++, word++) {
        if ((lower((unsigned char)*s) != *word))
            return false;
    }
    return true;
}

// 指数の数字を読む（大きすぎる値は 100000 で止める）。読めなければ p をそのまま返す
static const char *read_exp(const char *p, long *out) {
    const char *q = (p + 1);
    bool neg = false;
    if (((*q == '+') || (*q == '-'))) {
        neg = (*q == '-');
        q++;
    }
    if ((!((*q >= '0') && (*q <= '9'))))
        return p;
    long v = 0;
    while (((*q >= '0') && (*q <= '9'))) {
        if ((v < 100000))
            v = ((v * 10) + (*q - '0'));
        q++;
    }
    *out = (neg ? -v : v);
    return q;
}

// 本体: 結果のビット（符号は別）。fmt: 0 = double、1 = float
static uint64_t parse(const char *s, char **end, int fmt, bool *neg_out) {
    const int mant = ((fmt == 0) ? 53 : 24);
    const int elow = ((fmt == 0) ? -1074 : -149);
    const int bias = ((fmt == 0) ? 1075 : 150);
    const int emaxb = ((fmt == 0) ? 2047 : 255);
    const uint64_t inf_bits = ((uint64_t)emaxb << (mant - 1));
    const char *p = s;
    while (is_space(*p))
        p++;
    bool neg = false;
    if (((*p == '+') || (*p == '-'))) {
        neg = (*p == '-');
        p++;
    }
    *neg_out = neg;
    if (starts_ci(p, "inf")) {
        p += (starts_ci(p, "infinity") ? 8 : 3);
        if (end)
            *end = (char *)p;
        return inf_bits;
    }
    if (starts_ci(p, "nan")) {
        p += 3;
        if ((*p == '(')) {
            const char *q = (p + 1);
            while (((((*q >= '0') && (*q <= '9')) ||
                     ((lower(*q) >= 'a') && (lower(*q) <= 'z'))) ||
                    (*q == '_')))
                q++;
            if ((*q == ')'))
                p = (q + 1);
        }
        if (end)
            *end = (char *)p;
        return (inf_bits | (1ull << (mant - 2)));
    }
    bool range = false;
    uint64_t bits = 0;
    // 16 進
    if ((((p[0] == '0') && (lower(p[1]) == 'x')) &&
         ((hexval(p[2]) >= 0) || ((p[2] == '.') && (hexval(p[3]) >= 0))))) {
        p += 2;
        uint64_t m = 0;
        int nbits = 0; // m に入れた有効なビット
        long bexp = 0;
        bool sticky = false;
        bool seen_point = false;
        for (;; p++) {
            if (((*p == '.') && (!seen_point))) {
                seen_point = true;
                continue;
            }
            const int h = hexval(*p);
            if ((h < 0))
                break;
            if ((((m == 0u) && (h == 0)))) {
                if (seen_point)
                    bexp -= 4;
                continue;
            }
            if ((nbits <= 56)) {
                m = ((m << 4) | (uint64_t)h);
                nbits += 4;
                if (seen_point)
                    bexp -= 4;
            } else {
                if ((h != 0))
                    sticky = true;
                if ((!seen_point))
                    bexp += 4;
            }
        }
        if ((lower(*p) == 'p')) {
            long e = 0;
            const char *q = read_exp(p, &e);
            if ((q != p)) {
                bexp += e;
                p = q;
            }
        }
        if (end)
            *end = (char *)p;
        uint32_t w[2] = {(uint32_t)m, (uint32_t)(m >> 32)};
        if ((m == 0u))
            return 0u;
        if ((bexp > 5000))
            bexp = 5000;
        if ((bexp < -5000))
            bexp = -5000;
        bits = round_bits(w, 2, (int)bexp, sticky, mant, elow, bias, emaxb,
                          (&range));
        if (range)
            errno = ERANGE;
        return bits;
    }
    // 10 進
    char dig[MAX_DIG + 1];
    int nd = 0;
    long dexp = 0; // 値 = dig x 10^dexp
    bool any = false;
    bool sticky = false;
    bool seen_point = false;
    for (;; p++) {
        if (((*p == '.') && (!seen_point))) {
            seen_point = true;
            continue;
        }
        if ((!((*p >= '0') && (*p <= '9'))))
            break;
        any = true;
        const char c = *p;
        if (((nd == 0) && (c == '0'))) {
            if (seen_point)
                dexp--;
            continue;
        }
        if ((nd < MAX_DIG)) {
            dig[nd++] = c;
            if (seen_point)
                dexp--;
        } else {
            if ((c != '0'))
                sticky = true;
            if ((!seen_point))
                dexp++;
        }
    }
    if ((!any)) {
        *neg_out = false; // 数が無ければ符号も読まなかったことに（0 を返す）
        if (end)
            *end = (char *)s;
        return 0u;
    }
    if (((lower(*p) == 'e'))) {
        long e = 0;
        const char *q = read_exp(p, &e);
        if ((q != p)) {
            dexp += e;
            p = q;
        }
    }
    if (end)
        *end = (char *)p;
    if ((nd == 0))
        return 0u;
    if (sticky) {
        dig[nd++] = '1';
        dexp--;
    }
    // 大きさの見当: 値 < 10^(nd + dexp)、値 >= 10^(nd + dexp - 1)
    if (((nd + dexp) > 311)) {
        errno = ERANGE;
        return inf_bits;
    }
    if (((nd + dexp) < -325)) {
        errno = ERANGE;
        return 0u;
    }
    // 桁を 2 進の多倍長へ（201 桁 < 670 ビット）
    uint32_t D[24];
    int dn = 0;
    for (int i = 0; (i < nd); i += 9) {
        uint32_t chunk = 0;
        uint32_t mul = 1;
        for (int j = i; ((j < nd) && (j < (i + 9))); j++) {
            chunk = ((chunk * 10u) + (uint32_t)(dig[j] - '0'));
            mul *= 10u;
        }
        (void)big_muladd(D, (&dn), 24, mul, chunk);
    }
    if ((dexp >= 0)) {
        // D x 10^dexp（< 10^311 = 1034 ビット）
        uint32_t M[36];
        memcpy(M, D, ((size_t)dn * 4u));
        int mn = dn;
        long r = dexp;
        while ((r > 0)) {
            const int s9 = ((r > 9) ? 9 : (int)r);
            uint32_t mul = 1;
            for (int i = 0; (i < s9); i++)
                mul *= 10u;
            if ((!big_muladd(M, (&mn), 36, mul, 0u))) {
                errno = ERANGE;
                return inf_bits;
            }
            r -= s9;
        }
        bits = round_bits(M, mn, 0, false, mant, elow, bias, emaxb, (&range));
    } else {
        // D / 10^k: D x 2^s を 10^k で割った商（56 ビット以上）と余りの有無
        const long k = -dexp; // nd + dexp >= -325 なので k <= 526
        uint32_t P[58];
        int pn = 1;
        P[0] = 1u;
        for (long r = k; (r > 0);) {
            const int s9 = ((r > 9) ? 9 : (int)r);
            uint32_t mul = 1;
            for (int i = 0; (i < s9); i++)
                mul *= 10u;
            (void)big_muladd(P, (&pn), 58, mul, 0u);
            r -= s9;
        }
        const int LD = big_bits(D, dn);
        const int LP = big_bits(P, pn);
        int sh = ((LP - LD) + 57);
        if ((sh < 0))
            sh = 0;
        const int LN = (LD + sh);
        // 1 ビットずつの割り算（N のビットは D のビットを sh だけずらしたもの）
        uint32_t R[59];
        uint32_t Q[24];
        memset(R, 0, sizeof R);
        memset(Q, 0, sizeof Q);
        const int rn = (pn + 1);
        for (int i = (LN - 1); (i >= 0); i--) {
            // R = 2R + N のビット
            uint32_t c = (big_bit(D, dn, (i - sh)) ? 1u : 0u);
            for (int j = 0; (j < rn); j++) {
                const uint32_t nc = (R[j] >> 31);
                R[j] = ((R[j] << 1) | c);
                c = nc;
            }
            // R >= P なら引いて商のビットを立てる
            int cmp = 0;
            for (int j = (rn - 1); (j >= 0); j--) {
                const uint32_t pj = ((j < pn) ? P[j] : 0u);
                if ((R[j] != pj)) {
                    cmp = ((R[j] > pj) ? 1 : -1);
                    break;
                }
            }
            if ((cmp >= 0)) {
                uint64_t borrow = 0;
                for (int j = 0; (j < rn); j++) {
                    const uint64_t pj = ((j < pn) ? P[j] : 0u);
                    const uint64_t t = (((uint64_t)R[j] - pj) - borrow);
                    R[j] = (uint32_t)t;
                    borrow = ((t >> 63) & 1u);
                }
                if (((i >> 5) < 24))
                    Q[i >> 5] |= (1u << (i & 31));
            }
        }
        const bool rem = (big_len(R, rn) != 0);
        bits = round_bits(Q, 24, -sh, rem, mant, elow, bias, emaxb, (&range));
    }
    if (range)
        errno = ERANGE;
    return bits;
}

double sgx_strtod(const char *s, char **end) {
    bool neg = false;
    const uint64_t bits = parse(s, end, 0, (&neg));
    const uint64_t u = (bits | (neg ? (1ull << 63) : 0u));
    double v;
    memcpy((&v), (&u), 8);
    return v;
}

float sgx_strtof(const char *s, char **end) {
    bool neg = false;
    const uint64_t bits = parse(s, end, 1, (&neg));
    const uint32_t u = ((uint32_t)bits | (neg ? 0x80000000u : 0u));
    float v;
    memcpy((&v), (&u), 4);
    return v;
}
