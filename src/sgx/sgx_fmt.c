// SGX の vsnprintf（ABI の口）: 浮動小数点の変換を C のとおりに書く（2026-12-18）。
//
// ファームの vsnprintf（pico_printf）は浮動小数点の書き方が C と違う: %g が末尾の 0 を落とさない
// （4.75 -> "4.75000"）、%e の繰り上げで "10.000000e+01"、%.10g の桁が狂う、%f が 1e9 を超えると
// 指数の形になる。SGX のプログラム（awk・sort・表計算・sgcc の printf など）は C のとおりの出力を
// 前提にするので、ABI の vsnprintf だけここで直す（ファームのログの printf は pico_printf のまま）。
//
// - 書式に e E f F g G も %hhd も無ければ、今までどおり pico_printf に丸ごと渡す（速さを変えない）。
// - あれば変換指定ごとに分け、浮動小数点はここで、それ以外は 1 つずつ pico_printf に渡す。
// - 桁は double をそのまま 10 進に直し（10 億進の多倍長、スタックに 360 B）、要る桁で偶数への丸め。
//   glibc と同じ値になる。桁の文字列は作らず、多倍長から 1 桁ずつ引く（SRAM の静的な置き場を使わない）。
// - %a / %A は pico_printf のまま。long double は double と同じ（arm の EABI）。
#include "sgx/sgx_fmt.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// 出力先（cap を超えた分は数えるだけ。cap 0 なら長さを数えるだけ）
typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} out_t;

static void put_ch(out_t *o, char c) {
    if (((o->len + 1u) < o->cap))
        o->buf[o->len] = c;
    o->len++;
}
static void put_rep(out_t *o, char c, int n) {
    for (int i = 0; (i < n); i++)
        put_ch(o, c);
}
static void put_str(out_t *o, const char *s, size_t n) {
    for (size_t i = 0; (i < n); i++)
        put_ch(o, s[i]);
}

// ---- double の正確な 10 進 ----
// 最大は 2^1023（308 桁）と 2^-1074 x 仮数（767 桁）。10 億進で 90 語あれば足りる
#define BIG_LIMBS 90

typedef struct {
    uint32_t big[BIG_LIMBS]; // 10 億進、big[0] が一番下
    int nl;                  // 語の数
    int fl;                  // 一番上の語の桁数
    int nd;                  // 全体の桁数（先頭に 0 は無い）
    int dexp;                // 値 = 0.d0 d1 d2 ... x 10^dexp
    bool zero;
} dec_t;

static const uint32_t k_pow10[10] = {
    1u,      10u,      100u,      1000u,      10000u,
    100000u, 1000000u, 10000000u, 100000000u, 1000000000u};

// 多倍長に mul を掛ける（呼び手は 2^29・5^12 まで: 10^9 x mul が 64 ビットに入る）
static void big_mul(dec_t *d, uint32_t mul) {
    uint64_t carry = 0;
    for (int i = 0; (i < d->nl); i++) {
        const uint64_t t = (((uint64_t)d->big[i] * mul) + carry);
        d->big[i] = (uint32_t)(t % 1000000000u);
        carry = (t / 1000000000u);
    }
    while (((carry != 0u) && (d->nl < BIG_LIMBS))) {
        d->big[d->nl++] = (uint32_t)(carry % 1000000000u);
        carry /= 1000000000u;
    }
}

// 正の有限の値を正確に 10 進へ
static void dec_from(dec_t *d, double v) {
    uint64_t u;
    memcpy(&u, &v, 8);
    int e2 = (int)((u >> 52) & 0x7FFu);
    uint64_t m = (u & 0xFFFFFFFFFFFFFull);
    if ((e2 == 0)) {
        e2 = 1;
    } else {
        m |= (1ull << 52);
    }
    e2 -= 1075; // 値 = m x 2^e2
    d->zero = (m == 0u);
    if (d->zero) {
        d->nl = 0;
        d->nd = 1;
        d->fl = 1;
        d->dexp = 1;
        return;
    }
    // 末尾の 0 のビットを落として掛け算を減らす
    while ((((m & 1u) == 0u) && (e2 < 0))) {
        m >>= 1;
        e2++;
    }
    d->nl = 0;
    while ((m != 0u)) {
        d->big[d->nl++] = (uint32_t)(m % 1000000000u);
        m /= 1000000000u;
    }
    int k = 0; // 値 = big x 10^(-k)
    if ((e2 >= 0)) {
        for (int r = e2; (r > 0); r -= 29)
            big_mul(d, (1u << ((r > 29) ? 29 : r)));
    } else {
        // m / 2^k = m x 5^k / 10^k
        k = -e2;
        for (int r = k; (r > 0); r -= 12) {
            const int s = ((r > 12) ? 12 : r);
            uint32_t mul = 1;
            for (int i = 0; (i < s); i++)
                mul *= 5u;
            big_mul(d, mul);
        }
    }
    const uint32_t top = d->big[d->nl - 1];
    d->fl = 1;
    while (((d->fl < 9) && (top >= k_pow10[d->fl])))
        d->fl++;
    d->nd = (d->fl + (9 * (d->nl - 1)));
    d->dexp = (d->nd - k);
}

// 先頭から i 番目の桁（0..9）。範囲の外は 0
static int dec_digit(const dec_t *d, int i) {
    if (((d->zero || (i < 0)) || (i >= d->nd)))
        return 0;
    if ((i < d->fl))
        return (int)((d->big[d->nl - 1] / k_pow10[(d->fl - 1) - i]) % 10u);
    const int j = (i - d->fl);
    const int limb = ((d->nl - 2) - (j / 9));
    return (int)((d->big[limb] / k_pow10[8 - (j % 9)]) % 10u);
}

// 先頭から keep 桁に偶数への丸めをした姿（桁を書き換えず、引き方だけを持つ）
typedef struct {
    int n;      // 有効な桁の数（これより後ろは 0）
    int inc_at; // 繰り上げる桁（-1 = 無し）
    bool one;   // 全部 9 が繰り上がった / keep <= 0 で上げた: "1" のあと 0
    bool zero;  // 丸めて 0
    int dexp;
} rnd_t;

static rnd_t dec_round(const dec_t *d, int keep) {
    rnd_t r = {d->nd, -1, false, d->zero, d->dexp};
    if ((d->zero || (keep >= d->nd)))
        return r;
    bool up = false;
    if ((keep >= 0)) {
        const int c = dec_digit(d, keep);
        if ((c > 5)) {
            up = true;
        } else if ((c == 5)) {
            bool rest = false;
            for (int i = (keep + 1); (i < d->nd); i++) {
                if ((dec_digit(d, i) != 0)) {
                    rest = true;
                    break;
                }
            }
            // ちょうど半分なら残す最後の桁が奇数のときだけ上げる（keep == 0 は 0 とみなす）
            up = (rest ||
                  ((keep > 0) && ((dec_digit(d, (keep - 1)) & 1) != 0)));
        }
    }
    if ((keep <= 0)) {
        if (up) {
            r.one = true;
            r.n = 1;
            r.dexp = (d->dexp + (1 - keep));
        } else {
            r.zero = true;
            r.n = 0;
        }
        return r;
    }
    r.n = keep;
    if (up) {
        int i = (keep - 1);
        while (((i >= 0) && (dec_digit(d, i) == 9)))
            i--;
        if ((i >= 0)) {
            r.inc_at = i;
        } else {
            r.one = true;
            r.n = 1;
            r.dexp = (d->dexp + 1);
        }
    }
    return r;
}

// 丸めたあとの i 番目の桁の文字
static char rdig(const dec_t *d, const rnd_t *r, int i) {
    if (((r->zero || (i < 0)) || (i >= r->n)))
        return '0';
    if (r->one)
        return ((i == 0) ? '1' : '0');
    if ((r->inc_at >= 0)) {
        if ((i > r->inc_at))
            return '0';
        if ((i == r->inc_at))
            return (char)('1' + dec_digit(d, i));
    }
    return (char)('0' + dec_digit(d, i));
}

// 書式の印
typedef struct {
    bool minus, plus, space, alt, zero;
    int width;
    int prec; // -1 = 指定なし
    char conv;
} spec_t;

// 本体の組み立て方（%f か %e、小数の桁）
typedef struct {
    const dec_t *d;
    rnd_t r;
    bool efmt;
    bool upper;
    bool alt;
    int prec; // 書く小数の桁（%g の 0 落としの後）
    int x;    // %e の指数
} body_t;

static void put_body(out_t *o, const body_t *b) {
    if ((!b->efmt)) {
        const int de = (b->r.zero ? 1 : b->r.dexp);
        if ((de <= 0)) {
            put_ch(o, '0');
        } else {
            for (int i = 0; (i < de); i++)
                put_ch(o, rdig(b->d, (&b->r), i));
        }
        if (((b->prec > 0) || b->alt))
            put_ch(o, '.');
        for (int k = 0; (k < b->prec); k++)
            put_ch(o, rdig(b->d, (&b->r), (de + k)));
        return;
    }
    put_ch(o, rdig(b->d, (&b->r), 0));
    if (((b->prec > 0) || b->alt))
        put_ch(o, '.');
    for (int k = 1; (k <= b->prec); k++)
        put_ch(o, rdig(b->d, (&b->r), k));
    put_ch(o, (b->upper ? 'E' : 'e'));
    put_ch(o, ((b->x < 0) ? '-' : '+'));
    const int ax = ((b->x < 0) ? -b->x : b->x);
    if ((ax >= 100))
        put_ch(o, (char)('0' + (ax / 100)));
    put_ch(o, (char)('0' + ((ax / 10) % 10)));
    put_ch(o, (char)('0' + (ax % 10)));
}

// 符号・本体を幅に合わせて書く（0 詰めは符号のあと、inf / nan は 0 詰めしない）
static void emit_num(out_t *o, const spec_t *sp, char sign, const body_t *b,
                     const char *text) {
    size_t blen = 0;
    if (b) {
        out_t cnt = {NULL, 0u, 0u};
        put_body((&cnt), b);
        blen = cnt.len;
    } else {
        blen = strlen(text);
    }
    const int len = ((int)blen + ((sign != 0) ? 1 : 0));
    const int pad = ((sp->width > len) ? (sp->width - len) : 0);
    const bool zpad = (((!sp->minus) && sp->zero) && (b != NULL));
    if (((!sp->minus) && (!zpad)))
        put_rep(o, ' ', pad);
    if ((sign != 0))
        put_ch(o, sign);
    if (zpad)
        put_rep(o, '0', pad);
    if (b) {
        put_body(o, b);
    } else {
        put_str(o, text, blen);
    }
    if (sp->minus)
        put_rep(o, ' ', pad);
}

static void fmt_float(out_t *o, const spec_t *sp, double v) {
    uint64_t u;
    memcpy(&u, &v, 8);
    const bool neg = ((u >> 63) != 0u);
    char sign = 0;
    if (neg) {
        sign = '-';
    } else if (sp->plus) {
        sign = '+';
    } else if (sp->space) {
        sign = ' ';
    }
    const bool upper =
        (((sp->conv == 'E') || (sp->conv == 'F')) || (sp->conv == 'G'));
    if ((((u >> 52) & 0x7FFu) == 0x7FFu)) {
        const bool nan = ((u & 0xFFFFFFFFFFFFFull) != 0u);
        const char *t =
            (nan ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf"));
        emit_num(o, sp, sign, NULL, t);
        return;
    }
    dec_t d;
    dec_from((&d), (neg ? -v : v));
    char c = (char)(sp->conv | 0x20);
    int prec = ((sp->prec < 0) ? 6 : sp->prec);
    bool strip = false;
    if ((c == 'g')) {
        // %g: 有効数字 P 桁に丸めた指数 X で %e か %f を選ぶ
        const int P = ((prec == 0) ? 1 : prec);
        const rnd_t r = dec_round((&d), P);
        const int x = (r.zero ? 0 : (r.dexp - 1));
        if (((P > x) && (x >= -4))) {
            c = 'f';
            prec = ((P - 1) - x);
        } else {
            c = 'e';
            prec = (P - 1);
        }
        strip = (!sp->alt);
    }
    body_t b;
    memset((&b), 0, sizeof b);
    b.d = (&d);
    b.upper = upper;
    b.alt = sp->alt;
    if ((c == 'f')) {
        b.r = dec_round((&d), (d.dexp + prec));
        const int de = (b.r.zero ? 1 : b.r.dexp);
        if (strip) {
            while (((prec > 0) &&
                    (rdig((&d), (&b.r), ((de + prec) - 1)) == '0')))
                prec--;
        }
    } else {
        b.efmt = true;
        b.r = dec_round((&d), (prec + 1));
        b.x = (b.r.zero ? 0 : (b.r.dexp - 1));
        if (strip) {
            while (((prec > 0) && (rdig((&d), (&b.r), prec) == '0')))
                prec--;
        }
    }
    b.prec = prec;
    emit_num(o, sp, sign, (&b), NULL);
}

// ---- 書式を読む ----
static bool is_flag_or_len(char c) {
    return ((c != '\0') && (strchr("-+ #0123456789.*hljztLq'", c) != NULL));
}

// 自分で読む変換があるか: 浮動小数点と %hhd・%hhi（pico_printf は (char) に直すので、char が符号なしの
// ARM では -1 が 255 になる。2026-12-19）
static bool needs_own(const char *f) {
    for (const char *p = f; (*p != '\0'); p++) {
        if ((*p != '%'))
            continue;
        p++;
        unsigned h = 0;
        while (is_flag_or_len(*p)) {
            if ((*p == 'h'))
                h++;
            p++;
        }
        if ((*p == '\0'))
            return false;
        if ((strchr("eEfFgG", *p) != NULL))
            return true;
        if (((h == 2u) && ((*p == 'd') || (*p == 'i'))))
            return true;
    }
    return false;
}

// 1 つの変換指定を pico_printf に渡して書く
static void put_fmt(out_t *o, const char *spec, ...) {
    char tmp[96];
    va_list ap;
    va_start(ap, spec);
    const int n = vsnprintf(tmp, sizeof tmp, spec, ap);
    va_end(ap);
    if ((n <= 0))
        return;
    if (((size_t)n < sizeof tmp)) {
        put_str(o, tmp, (size_t)n);
        return;
    }
    // 長いもの（長い %s・大きな幅）は出力先へ直に書く
    if (((o->len + 1u) < o->cap)) {
        va_start(ap, spec);
        (void)vsnprintf((o->buf + o->len), (o->cap - o->len), spec, ap);
        va_end(ap);
    }
    o->len += (size_t)n;
}

int sgx_fmt_vsnprintf(char *buf, size_t n, const char *f, va_list ap) {
    if ((!needs_own(f)))
        return vsnprintf(buf, n, f, ap);
    out_t o = {buf, n, 0u};
    va_list a;
    va_copy(a, ap);
    for (const char *p = f; (*p != '\0'); p++) {
        if ((*p != '%')) {
            put_ch((&o), *p);
            continue;
        }
        const char *start = p;
        p++;
        if ((*p == '%')) {
            put_ch((&o), '%');
            continue;
        }
        spec_t sp;
        memset((&sp), 0, sizeof sp);
        sp.prec = -1;
        for (;; p++) {
            if ((*p == '-')) {
                sp.minus = true;
            } else if ((*p == '+')) {
                sp.plus = true;
            } else if ((*p == ' ')) {
                sp.space = true;
            } else if ((*p == '#')) {
                sp.alt = true;
            } else if ((*p == '0')) {
                sp.zero = true;
            } else {
                break;
            }
        }
        if ((*p == '*')) {
            int w = va_arg(a, int);
            if ((w < 0)) {
                sp.minus = true;
                w = -w;
            }
            sp.width = w;
            p++;
        } else {
            while (((*p >= '0') && (*p <= '9')))
                sp.width = ((sp.width * 10) + (*p++ - '0'));
        }
        if ((*p == '.')) {
            p++;
            sp.prec = 0;
            if ((*p == '*')) {
                const int pr = va_arg(a, int);
                sp.prec = ((pr < 0) ? -1 : pr);
                p++;
            } else {
                while (((*p >= '0') && (*p <= '9')))
                    sp.prec = ((sp.prec * 10) + (*p++ - '0'));
            }
        }
        // 長さの印: 0 = int、1 = long、2 = long long、3 = size_t 類
        const char *lstart = p;
        int lng = 0;
        unsigned half = 0; // h の数
        while (((*p != '\0') && (strchr("hljztLq", *p) != NULL))) {
            if ((*p == 'l')) {
                lng = ((lng == 1) ? 2 : 1);
            } else if (((*p == 'j') || (*p == 'q'))) {
                lng = 2;
            } else if (((*p == 'z') || (*p == 't'))) {
                lng = 3;
            } else if ((*p == 'h')) {
                half++;
            }
            p++;
        }
        const char cv = *p;
        if ((cv == '\0'))
            break;
        sp.conv = cv;
        if ((strchr("eEfFgG", cv) != NULL)) {
            fmt_float((&o), (&sp), va_arg(a, double));
            continue;
        }
        // そのほかは読んだ値で変換指定を組み直して pico_printf へ（* は数に直す）
        char spec[40];
        int sl = 0;
        spec[sl++] = '%';
        if (sp.minus)
            spec[sl++] = '-';
        if (sp.plus)
            spec[sl++] = '+';
        if (sp.space)
            spec[sl++] = ' ';
        if (sp.alt)
            spec[sl++] = '#';
        if (sp.zero)
            spec[sl++] = '0';
        if ((sp.width > 0))
            sl += snprintf((spec + sl), (sizeof spec - (size_t)sl), "%d",
                           sp.width);
        if ((sp.prec >= 0))
            sl += snprintf((spec + sl), (sizeof spec - (size_t)sl), ".%d",
                           sp.prec);
        for (const char *q = lstart; ((q <= p) && (sl < 38)); q++)
            spec[sl++] = *q;
        spec[sl] = '\0';
        switch (cv) {
        case 'd':
        case 'i':
            if ((lng == 2)) {
                put_fmt((&o), spec, va_arg(a, long long));
            } else if ((lng == 1)) {
                put_fmt((&o), spec, va_arg(a, long));
            } else if ((lng == 3)) {
                put_fmt((&o), spec, va_arg(a, ptrdiff_t));
            } else if ((half == 2u)) {
                // "hh" を外し、符号つきの char に直した値を渡す
                spec[sl - 3] = cv;
                spec[sl - 2] = '\0';
                put_fmt((&o), spec, (int)(signed char)va_arg(a, int));
            } else {
                put_fmt((&o), spec, va_arg(a, int));
            }
            break;
        case 'u':
        case 'o':
        case 'x':
        case 'X':
            if ((lng == 2)) {
                put_fmt((&o), spec, va_arg(a, unsigned long long));
            } else if ((lng == 1)) {
                put_fmt((&o), spec, va_arg(a, unsigned long));
            } else if ((lng == 3)) {
                put_fmt((&o), spec, va_arg(a, size_t));
            } else {
                put_fmt((&o), spec, va_arg(a, unsigned));
            }
            break;
        case 'c':
            put_fmt((&o), spec, va_arg(a, int));
            break;
        case 's':
            put_fmt((&o), spec, va_arg(a, const char *));
            break;
        case 'p':
            put_fmt((&o), spec, va_arg(a, void *));
            break;
        case 'a':
        case 'A':
            put_fmt((&o), spec, va_arg(a, double));
            break;
        case 'n': {
            int *np = va_arg(a, int *);
            if (np)
                *np = (int)o.len;
            break;
        }
        default:
            // 知らない変換は文字のまま
            put_str((&o), start, (size_t)((p - start) + 1));
            break;
        }
    }
    va_end(a);
    if ((n > 0u))
        buf[((o.len < n) ? o.len : (n - 1u))] = '\0';
    return (int)o.len;
}
