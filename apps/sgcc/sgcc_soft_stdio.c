/* sgcc_soft_stdio.c — M33 以外向けの printf 一式（sgcc 自身で解析・ソフト浮動小数点へ下ろす）
 * 2026-12-16 (MIT License)
 * 標準の printf/sprintf/snprintf/vsnprintf の呼び出しを __sgcc_std_* へ付け替えて使う。
 * 出力は putchar（各バックエンドの組み込み）へ流す。sgcc のメモリ型 ABI に合わせ、
 * double / long long の可変長引数は番地 1 語で受け取り、__builtin_va_arg が複写する。
 */
#include <stdarg.h>

/* 使う機能（2026-12-18）。sgcc が -O1 / -Os で書式の文字列を調べて前に #define を置く。
 * 無ければ全部。1 浮動小数点・2 long long・4 long・8 旗と幅と精度・16 文字列へ書く・
 * 32 16 進と 8 進と %p・64 h / hh・128 s と c のほかの数 */
#ifndef SGCC_IO
#define SGCC_IO 255
#endif

int putchar(int c);

#if SGCC_IO & 3
#define IO_RAW 25

static void __sgcc_io_ch(char *buf, unsigned int cap, unsigned int *pos, int ch) {
    if (buf) {
        if (cap > 0u && *pos + 1u < cap) buf[*pos] = (char)ch;
    } else {
        putchar(ch);
    }
    (*pos)++;
}
static void __sgcc_io_str(char *buf, unsigned int cap, unsigned int *pos,
                          const char *s, int n) {
    int i;
    if (n < 0) {
        while (*s) { __sgcc_io_ch(buf, cap, pos, (unsigned char)*s); s++; }
        return;
    }
    for (i = 0; i < n; i++) {
        if (!s[i]) break;
        __sgcc_io_ch(buf, cap, pos, (unsigned char)s[i]);
    }
}
static void __sgcc_io_pad(char *buf, unsigned int cap, unsigned int *pos,
                          int ch, int n) {
    while (n-- > 0) __sgcc_io_ch(buf, cap, pos, ch);
}
/* 符号・接頭辞・幅・精度の 0 埋めをまとめて出す */
static void __sgcc_io_emit(char *buf, unsigned int cap, unsigned int *pos,
                           const char *body, int width, int left, int zero,
                           char sign, const char *pfx, int zpad) {
    int n = 0, pn = 0, pad;
    while (body[n]) n++;
    if (pfx) while (pfx[pn]) pn++;
    pad = width - (sign ? 1 : 0) - pn - zpad - n;
    if (!left && !zero) __sgcc_io_pad(buf, cap, pos, ' ', pad);
    if (sign) __sgcc_io_ch(buf, cap, pos, sign);
    if (pn) __sgcc_io_str(buf, cap, pos, pfx, pn);
    if (!left && zero) __sgcc_io_pad(buf, cap, pos, '0', pad);
    __sgcc_io_pad(buf, cap, pos, '0', zpad);
    __sgcc_io_str(buf, cap, pos, body, n);
    if (left) __sgcc_io_pad(buf, cap, pos, ' ', pad);
}

#if SGCC_IO & 1
/* 10 の整数乗を作る（2 の累乗で大きい指数も扱う） */
static double __sgcc_io_p10(int n) {
    double r = 1.0, b = 10.0;
    if (n < 0) return 0.0;
    while (n > 0) {
        if (n & 1) r = r * b;
        n >>= 1;
        if (n) b = b * b;
    }
    return r;
}

#endif
/* 64 ビット（hi:lo）を 16 ビットの組に分けて base 変換する。 */
static int __sgcc_io_utoa2(unsigned long hi, unsigned long lo,
                           unsigned long base, int upper, char *out) {
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    unsigned short w[4];
    unsigned char rev[70];
    int n = 0, len = 0, i;
    w[0] = (unsigned short)(lo & 0xFFFFUL);
    w[1] = (unsigned short)((lo >> 16) & 0xFFFFUL);
    w[2] = (unsigned short)(hi & 0xFFFFUL);
    w[3] = (unsigned short)((hi >> 16) & 0xFFFFUL);
    if (hi == 0UL && lo == 0UL) { out[0] = '0'; out[1] = 0; return 1; }
    while (w[0] || w[1] || w[2] || w[3]) {
        unsigned long rem = 0;
        for (i = 3; i >= 0; i--) {
            unsigned long cur = rem * 65536UL + (unsigned long)w[i];
            w[i] = (unsigned short)(cur / base);
            rem = cur % base;
        }
        rev[n++] = (unsigned char)dig[rem];
    }
    while (n > 0) out[len++] = (char)rev[--n];
    out[len] = 0;
    return len;
}
/* 非 M33 の可変長引数では、double / long long は番地 1 語で積まれる。 */
static void __sgcc_io_arg64(va_list *app, u32 *hi, u32 *lo) {
#ifdef SGCC_HOST_VA
    long long v = va_arg(*app, long long);
    const unsigned char *b = (const unsigned char *)&v;
    *hi = __sgcc_rt_rd32(b + (SGCC_BE ? 0 : 4));
    *lo = __sgcc_rt_rd32(b + (SGCC_BE ? 4 : 0));
#else
    const unsigned char *p = (const unsigned char *)(*app);
    const void *src = *(const void *const *)p;
    *app = (va_list)(p + sizeof(void *));
    const unsigned char *b = (const unsigned char *)src;
    *hi = __sgcc_rt_rd32(b + (SGCC_BE ? 0 : 4));
    *lo = __sgcc_rt_rd32(b + (SGCC_BE ? 4 : 0));
#endif
}
#if SGCC_IO & 1
static void __sgcc_io_argdouble(va_list *app, double *dst) {
#ifdef SGCC_HOST_VA
    *dst = va_arg(*app, double);
#else
    const unsigned char *p = (const unsigned char *)(*app);
    const void *src = *(const void *const *)p;
    *app = (va_list)(p + sizeof(void *));
    __sgcc_rt_copy8(dst, src);
#endif
}
static void __sgcc_io_mul10(u32 *ph, u32 *pl) {
    u32 h = *ph, l = *pl;
    u32 l2 = l << 1, l8 = l << 3, l10 = l2 + l8;
    u32 c = (l >> 31) + (l >> 29) + ((l10 < l2) ? 1u : 0u);
    *pl = l10;
    *ph = h * 10u + c;
}
static u32 __sgcc_io_top(u32 h, u32 l, int k) {
    if (k <= 0) return l;
    if (k >= 32) return h >> (k - 32);
    return (l >> k) | (h << (32 - k));
}
static void __sgcc_io_masklo(u32 *ph, u32 *pl, int k) {
    if (k <= 0) { *ph = 0u; *pl = 0u; }
    else if (k < 32) { *ph = 0u; *pl &= (1UL << k) - 1u; }
    else if (k == 32) { *ph = 0u; }
    else { *ph &= (1UL << (k - 32)) - 1u; }
}

/* 指数が極端な値（1e-4 未満や 2^64 以上）用の、double で正規化する近似桁。 */
static void __sgcc_io_rawdigits_fb(double ax, char *digs, int *exp10) {
    int i;
    if (ax == 0.0) return;
    u32 h = __sgcc_rt_hi(&ax);
    int raw_e = (int)((h >> 20) & 0x7FFu);
    int be = raw_e == 0 ? -1022 : raw_e - 1023;
    int ed = be / 4 + be / 32 + be / 64 + be / 256;
    if (ed > 300L) ed = 300L;
    if (ed < -300L) ed = -300L;
    int e = ed;
    double tx = ax;
    if (ed > 0) tx = tx / __sgcc_io_p10(ed);
    else if (ed < 0) tx = tx * __sgcc_io_p10(-ed);
    while (tx >= 10.0) { tx = tx / 10.0; e++; }
    while (tx < 1.0) { tx = tx * 10.0; e--; }
    for (i = 0; i < IO_RAW; i++) {
        int d = (int)tx;
        if (d < 0) d = 0;
        if (d > 9) d = 9;
        digs[i] = (char)('0' + d);
        tx = (tx - (double)d) * 10.0;
    }
    *exp10 = e;
    if (tx > 0.0) digs[IO_RAW] = '1';
}

/* 絶対値 x から IO_RAW 桁の生の十進数字と指数を作る。 */
static void __sgcc_io_rawdigits(double ax, char *digs, int *exp10) {
    int i;
    for (i = 0; i <= IO_RAW; i++) digs[i] = '0';
    digs[IO_RAW + 1] = 0;
    *exp10 = 0;
    if (ax == 0.0) return;
    u32 h = __sgcc_rt_hi(&ax), l = __sgcc_rt_lo(&ax);
    int raw_e = (int)((h >> 20) & 0x7FFu);
    if (raw_e == 0) { __sgcc_io_rawdigits_fb(ax, digs, exp10); return; }
    u32 mh = (h & 0xFFFFFu) | 0x100000u, ml = l;
    int bexp = raw_e - 1023 - 52;
    if (bexp >= 0 && bexp <= 11) {
        u32 vh = mh, vl = ml;
        int bs = (int)bexp;
        if (bs > 0) { vh = (vh << bs) | (vl >> (32 - bs)); vl <<= bs; }
        char s[32];
        int len = __sgcc_io_utoa2(vh, vl, 10UL, 0, s);
        *exp10 = len - 1;
        for (i = 0; i <= IO_RAW; i++) digs[i] = i < len ? s[i] : '0';
        return;
    }
    if (bexp < 0) {
        int k = -bexp;
        if (k > 60) { __sgcc_io_rawdigits_fb(ax, digs, exp10); return; }
        u32 ivh = 0u, ivl = 0u;
        if (k < 53) {
            if (k >= 32) { ivh = 0u; ivl = mh >> (k - 32); }
            else { ivh = mh >> k; ivl = (ml >> k) | (mh << (32 - k)); }
        }
        u32 fh = mh, fl = ml;
        __sgcc_io_masklo(&fh, &fl, k);
        if (ivh != 0u || ivl != 0u) {
            char s[32];
            int len = __sgcc_io_utoa2(ivh, ivl, 10UL, 0, s);
            for (i = 0; i < len && i < IO_RAW; i++) digs[i] = s[i];
            *exp10 = len - 1;
            for (i = len; i < IO_RAW; i++) {
                __sgcc_io_mul10(&fh, &fl);
                digs[i] = (char)('0' + (int)__sgcc_io_top(fh, fl, k));
                __sgcc_io_masklo(&fh, &fl, k);
            }
            if (fh != 0u || fl != 0u) digs[IO_RAW] = '1';
            return;
        }
        int pos = 0;
        int d = 0;
        while (d == 0) {
            __sgcc_io_mul10(&fh, &fl);
            d = (int)__sgcc_io_top(fh, fl, k);
            __sgcc_io_masklo(&fh, &fl, k);
            if (++pos > 30) { __sgcc_io_rawdigits_fb(ax, digs, exp10); return; }
        }
        digs[0] = (char)('0' + d);
        *exp10 = -pos;
        for (i = 1; i < IO_RAW; i++) {
            __sgcc_io_mul10(&fh, &fl);
            digs[i] = (char)('0' + (int)__sgcc_io_top(fh, fl, k));
            __sgcc_io_masklo(&fh, &fl, k);
        }
        if (fh != 0u || fl != 0u) digs[IO_RAW] = '1';
        return;
    }
    __sgcc_io_rawdigits_fb(ax, digs, exp10);
}

/* 最初の keep 桁を最近接偶数へ丸める。桁上がりなら *e10 を増やす。 */
static int __sgcc_io_round(char *digs, int keep, int *e10) {
    int i;
    if (keep <= 0) return 0;
    if (keep > IO_RAW) {
        for (i = IO_RAW; i < keep; i++) digs[i] = '0';
    }
    int guard = 0, sticky = 0;
    if (keep < IO_RAW) {
        guard = digs[keep] - '0';
        for (i = keep + 1; i <= IO_RAW; i++) if (digs[i] != '0') sticky = 1;
    }
    int up = 0;
    if (guard > 5) up = 1;
    else if (guard == 5 && (sticky || (((digs[keep - 1] - '0') & 1) != 0))) up = 1;
    if (up) {
        i = keep - 1;
        while (i >= 0 && digs[i] == '9') { digs[i] = '0'; i--; }
        if (i < 0) {
            for (i = keep; i > 0; i--) digs[i] = digs[i - 1];
            digs[0] = '1';
            (*e10)++;
        } else {
            digs[i] = (char)(digs[i] + 1);
        }
    }
    digs[keep] = 0;
    return keep;
}
static int __sgcc_io_emit_e(char *out, char *digs, int keep, int e10,
                            int prec, int alt, int upper) {
    int o = 0, i;
    out[o++] = digs[0];
    if (prec > 0 || alt) out[o++] = '.';
    for (i = 1; i <= prec; i++) out[o++] = i < keep ? digs[i] : '0';
    out[o++] = upper ? 'E' : 'e';
    if (e10 >= 0) out[o++] = '+'; else { out[o++] = '-'; e10 = -e10; }
    if (e10 < 10) out[o++] = '0';
    char eb[12]; int en = 0;
    if (e10 == 0) eb[en++] = '0';
    while (e10 > 0) { eb[en++] = (char)('0' + (e10 % 10)); e10 /= 10; }
    while (en > 0) out[o++] = eb[--en];
    out[o] = 0;
    return o;
}
static int __sgcc_io_emit_f(char *out, char *digs, int keep, int e10,
                            int prec, int alt) {
    int o = 0, i;
    if (e10 >= 0) {
        int ip = (int)e10 + 1;
        for (i = 0; i < ip; i++) out[o++] = i < keep ? digs[i] : '0';
        if (prec > 0 || alt) out[o++] = '.';
        for (i = 0; i < prec; i++) {
            int idx = ip + i;
            out[o++] = idx < keep ? digs[idx] : '0';
        }
    } else {
        out[o++] = '0';
        if (prec > 0 || alt) out[o++] = '.';
        int lead = -(e10 + 1), j;
        for (j = 0; j < lead && j < prec; j++) out[o++] = '0';
        int di = 0;
        for (j = lead; j < prec; j++) {
            out[o++] = di < keep ? digs[di] : '0';
            di++;
        }
    }
    out[o] = 0;
    return o;
}
/* 末尾の 0 を落とす（exp_mode=0 は %f、1 は %e 用） */
static void __sgcc_io_strip(char *s, int exp_mode) {
    char *dot = 0, *z = s, *e = 0;
    for (;;) {
        char c = *z;
        if (c == '.') dot = z;
        else if (exp_mode && (c == 'e' || c == 'E')) { e = z; break; }
        if (!c) break;
        z++;
    }
    if (!dot) return;
    if (!exp_mode) {
        while (z > dot + 1 && z[-1] == '0') z--;
        if (z == dot + 1) z = dot;
        *z = 0;
        return;
    }
    if (!e) return;
    char *end = e;
    while (end > dot + 1 && end[-1] == '0') end--;
    if (end == dot + 1) end = dot;
    if (end != e) {
        char *src = e, *dst = end;
        while ((*dst++ = *src++) != 0) {}
    }
}
/* %f/%e/%g/%a の本体。数値を out に作り、長さを返す。 */
static int __sgcc_io_float(char *out, int cap, double x, char conv, int prec,
                           int alt, int plus, int space) {
    u32 hi = __sgcc_rt_hi(&x), lo = __sgcc_rt_lo(&x);
    int neg = (int)(hi >> 31);
    u32 eh = (hi >> 20) & 0x7FFu;
    int is_nan = (eh == 0x7FFu) && ((hi & 0xFFFFFu) | lo) != 0u;
    int is_inf = (eh == 0x7FFu) && ((hi & 0xFFFFFu) | lo) == 0u;
    int o = 0;
    if (neg) out[o++] = '-';
    else if (plus) out[o++] = '+';
    else if (space) out[o++] = ' ';
    if (is_nan) {
        const char *s = (conv >= 'A' && conv <= 'Z') ? "NAN" : "nan";
        while (*s && o < cap - 1) out[o++] = *s++;
        out[o] = 0;
        return o;
    }
    if (is_inf) {
        const char *s = (conv >= 'A' && conv <= 'Z') ? "INF" : "inf";
        while (*s && o < cap - 1) out[o++] = *s++;
        out[o] = 0;
        return o;
    }
    if (x < 0.0) x = -x;
    int upper = (conv >= 'A' && conv <= 'Z');
    char lc = (char)(upper ? conv + 32 : conv);
    if (lc == 'a') {
        int e = (int)eh;
        u32 fh = hi & 0xFFFFFu, fl = lo;
        if ((hi & 0x7FFFFFFFu) == 0u && lo == 0u) {
            out[o++] = '0'; out[o++] = upper ? 'X' : 'x'; out[o++] = '0';
            out[o++] = (upper ? 'P' : 'p'); out[o++] = '+'; out[o++] = '0';
            out[o] = 0; return o;
        }
        if (e == 0) {
            int ee = -1022;
            while ((fh & 0x100000u) == 0u) {
                fh = (fh << 1) | (fl >> 31);
                fl <<= 1;
                ee--;
            }
            e = ee;
        } else {
            e -= 1023;
        }
        out[o++] = '0'; out[o++] = upper ? 'X' : 'x'; out[o++] = '1';
        char *dp = out + o;
        char *d = dp;
        *d++ = '.';
        int i;
        for (i = 0; i < 13; i++) {
            u32 nib;
            if (i < 5) nib = (fh >> (16 - i * 4)) & 15u;
            else nib = (fl >> (28 - (i - 5) * 4)) & 15u;
            *d++ = (char)(nib < 10u ? '0' + nib : (upper ? 'A' : 'a') + (nib - 10u));
        }
        if (prec < 0) {
            while (d > dp + 1 && d[-1] == '0') d--;
            if (d == dp + 1) d = dp;
        } else if (prec > 13) {
            while (d - (dp + 1) < prec) *d++ = '0';
        } else {
            char *g = dp + 1 + prec;
            int up = (prec < 13) && (*g >= '8');
            if (prec < 13) d = g;
            if (up) {
                char *k = d - 1;
                while (k >= dp + 1) {
                    int v = (*k <= '9') ? (*k - '0') : (((*k) | 32) - 'a' + 10);
                    v++;
                    if (v < 16) {
                        *k = (char)(v < 10 ? '0' + v : (upper ? 'A' : 'a') + v - 10);
                        break;
                    }
                    *k = '0';
                    k--;
                }
                if (k < dp + 1) e++;
            }
            if (prec == 0) d = alt ? dp + 1 : dp;
        }
        o = (int)(d - out);
        out[o++] = upper ? 'P' : 'p';
        if (e >= 0) out[o++] = '+'; else { out[o++] = '-'; e = -e; }
        char eb[12]; int en = 0;
        if (e == 0) eb[en++] = '0';
        while (e > 0) { eb[en++] = (char)('0' + (e % 10)); e /= 10; }
        while (en > 0) out[o++] = eb[--en];
        out[o] = 0;
        return o;
    }
    if (prec < 0) prec = 6;
    char digs[120];
    int e10 = 0;
    __sgcc_io_rawdigits(x, digs, &e10);
    char *t = out + o;
    if (lc == 'e') {
        int keep = prec + 1;
        if (keep > 80) keep = 80;
        __sgcc_io_round(digs, keep, &e10);
        o += __sgcc_io_emit_e(t, digs, keep, e10, prec, alt, upper);
        out[o] = 0;
        return o;
    }
    if (lc == 'g') {
        int p = prec == 0 ? 1 : prec;
        if (p > 80) p = 80;
        __sgcc_io_round(digs, p, &e10);
        if (e10 < -4 || e10 >= p) {
            __sgcc_io_emit_e(t, digs, p, e10, p - 1, alt, upper);
            if (!alt) __sgcc_io_strip(t, 1);
        } else {
            int fp = p - (int)(e10 + 1);
            if (fp < 0) fp = 0;
            __sgcc_io_emit_f(t, digs, p, e10, fp, alt);
            if (!alt) __sgcc_io_strip(t, 0);
        }
        int n = 0;
        while (t[n]) n++;
        o += n;
        out[o] = 0;
        return o;
    }
    int keep_l = e10 + prec + 1;
    if (keep_l <= 0) {
        int up = 0;
        if (keep_l == 0) {
            int guard = digs[0] - '0', sticky = 0, i;
            for (i = 1; i <= IO_RAW; i++) if (digs[i] != '0') sticky = 1;
            if (guard > 5 || (guard == 5 && sticky)) up = 1;
        }
        if (!up) {
            digs[0] = 0;
            o += __sgcc_io_emit_f(t, digs, 0, 0, prec, alt);
        } else if (prec == 0) {
            t[0] = '1'; t[1] = 0;
            o += 1;
        } else {
            int ti = 0, i;
            t[ti++] = '0'; t[ti++] = '.';
            for (i = 0; i < prec - 1; i++) t[ti++] = '0';
            t[ti++] = '1'; t[ti] = 0;
            o += ti;
        }
    } else {
        int keep = (int)keep_l;
        if (keep > 80) keep = 80;
        __sgcc_io_round(digs, keep, &e10);
        o += __sgcc_io_emit_f(t, digs, keep, e10, prec, alt);
    }
    out[o] = 0;
    return o;
}

#endif
static int __sgcc_fmt_core(char *buf, unsigned int cap, const char *fmt, va_list ap) {
    unsigned int pos = 0;
    const char *p = fmt;
    while (*p) {
        if (*p != '%') {
            __sgcc_io_ch(buf, cap, &pos, (unsigned char)*p++);
            continue;
        }
        p++;
        if (*p == '%') { __sgcc_io_ch(buf, cap, &pos, '%'); p++; continue; }
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0;
        for (;;) {
            if (*p == '-') { left = 1; p++; }
            else if (*p == '0') { zero = 1; p++; }
            else if (*p == '+') { plus = 1; p++; }
            else if (*p == ' ') { space = 1; p++; }
            else if (*p == '#') { alt = 1; p++; }
            else break;
        }
        int width = 0;
        if (*p == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left = 1; width = -width; }
            p++;
        } else {
            while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); p++; }
        }
        int prec = -1;
        if (*p == '.') {
            p++;
            prec = 0;
            if (*p == '*') { prec = va_arg(ap, int); p++; }
            else while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); p++; }
            if (prec < 0) prec = 0;
        }
        int lmod = 0;
        if (*p == 'h') { p++; if (*p == 'h') { lmod = 4; p++; } else lmod = 3; }
        else if (*p == 'l') { p++; if (*p == 'l') { lmod = 2; p++; } else lmod = 1; }
        else if (*p == 'L' || *p == 'j') { p++; lmod = 2; }
        else if (*p == 'z' || *p == 't') p++; /* size_t・ptrdiff_t は int と同じ幅 */
        char conv = *p ? *p++ : 0;
        if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' ||
            conv == 'x' || conv == 'X') {
            unsigned long hi = 0, lo = 0;
            char sign = 0;
            if (conv == 'd' || conv == 'i') {
                if (lmod == 2) {
                    __sgcc_io_arg64(&ap, &hi, &lo);
                    if (hi & 0x80000000UL) {
                        sign = '-';
                        unsigned long oldlo = lo;
                        lo = 0UL - lo;
                        hi = 0UL - hi - (oldlo != 0UL ? 1UL : 0UL);
                    }
                } else if (lmod == 1) {
                    long sv = va_arg(ap, long);
                    if (sv < 0) { sign = '-'; lo = 0UL - (unsigned long)sv; }
                    else lo = (unsigned long)sv;
                } else {
                    int sv = va_arg(ap, int);
                    if (lmod == 3) sv = (short)sv;
                    if (lmod == 4) sv = (signed char)sv;
                    if (sv < 0) { sign = '-'; lo = 0UL - (unsigned long)(long)sv; }
                    else lo = (unsigned long)(long)sv;
                }
                if (!sign) { if (plus) sign = '+'; else if (space) sign = ' '; }
            } else {
                if (lmod == 2) {
                    __sgcc_io_arg64(&ap, &hi, &lo);
                } else if (lmod == 1) {
                    lo = (unsigned long)va_arg(ap, unsigned long);
                } else {
                    lo = (unsigned long)(unsigned int)va_arg(ap, unsigned int);
                    if (lmod == 3) lo &= 0xFFFFUL;
                    if (lmod == 4) lo &= 0xFFUL;
                }
            }
            unsigned long base = (conv == 'o') ? 8UL :
                                 ((conv == 'x' || conv == 'X') ? 16UL : 10UL);
            char d[70];
            int n = 0;
            if (prec == 0 && hi == 0UL && lo == 0UL) {
                d[0] = 0;
            } else {
                n = __sgcc_io_utoa2(hi, lo, base, conv == 'X', d);
            }
            const char *pfx = "";
            if (alt && conv == 'o' && (n == 0 || d[0] != '0')) pfx = "0";
            else if (alt && (conv == 'x' || conv == 'X') && (hi != 0UL || lo != 0UL))
                pfx = (conv == 'x') ? "0x" : "0X";
            int zpad = 0;
            if (prec >= 0) { zero = 0; if (prec > n) zpad = prec - n; }
            __sgcc_io_emit(buf, cap, &pos, d, width, left, zero, sign, pfx, zpad);
        } else if (conv == 'c') {
            char d[2]; d[0] = (char)va_arg(ap, int); d[1] = 0;
            __sgcc_io_emit(buf, cap, &pos, d, width, left, 0, 0, 0, 0);
        } else if (conv == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int n = 0;
            while (s[n] && (prec < 0 || n < prec)) n++;
            int pad = width - n;
            if (!left) __sgcc_io_pad(buf, cap, &pos, ' ', pad);
            __sgcc_io_str(buf, cap, &pos, s, n);
            if (left) __sgcc_io_pad(buf, cap, &pos, ' ', pad);
        } else if (conv == 'p') {
            unsigned long v = (unsigned long)va_arg(ap, void *);
            char d[70];
            __sgcc_io_utoa2(0UL, v, 16UL, 0, d);
            __sgcc_io_emit(buf, cap, &pos, d, width, left, 0, 0, "0x", 0);
#if SGCC_IO & 1
        } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||
                   conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {
            double v;
            __sgcc_io_argdouble(&ap, &v);
            char nb[300];
            __sgcc_io_float(nb, 300, v, conv, (int)prec, alt, plus, space);
            int has_sign = (nb[0] == '-' || nb[0] == '+' || nb[0] == ' ');
            char sign = has_sign ? nb[0] : 0;
            __sgcc_io_emit(buf, cap, &pos, nb + (has_sign ? 1 : 0),
                           width, left, zero, sign, 0, 0);
#endif
        } else {
            __sgcc_io_ch(buf, cap, &pos, '%');
            if (conv) __sgcc_io_ch(buf, cap, &pos, conv);
        }
    }
    if (buf && cap > 0u) {
        unsigned int at = pos < cap - 1u ? pos : cap - 1u;
        buf[at] = 0;
    }
    return (int)pos;
}

#else
/* 浮動小数点も long long も要らないときの小さい版。出力の行き先は静的な変数に置く
 * （8 ビット機では引数で渡すより短い） */
#if SGCC_IO & 4
#define IO_NUM unsigned long
#define IO_INT long
#else
#define IO_NUM unsigned int
#define IO_INT int
#endif
static unsigned int __sgcc_io_n;
#if SGCC_IO & 16
static char *__sgcc_io_b;
static unsigned int __sgcc_io_cap;
#endif
static void __sgcc_io_ch(int ch) {
#if SGCC_IO & 16
    if (__sgcc_io_b) {
        if (__sgcc_io_n + 1u < __sgcc_io_cap) __sgcc_io_b[__sgcc_io_n] = (char)ch;
    } else
#endif
        putchar(ch);
    __sgcc_io_n++;
}
#if SGCC_IO & 8
static void __sgcc_io_pad(int ch, int n) {
    while (n-- > 0) __sgcc_io_ch(ch);
}
#endif
static int __sgcc_fmt_core(char *buf, unsigned int cap, const char *p, va_list ap) {
    char d[12];
    const char *s;
    int c, n;
#if SGCC_IO & 8
    int width, prec, left, zero, plus, alt, zpad;
#endif
#if SGCC_IO & 196
    int lmod;
#endif
#if SGCC_IO & 128
    IO_NUM v;
    unsigned int base;
    int sign, pfx, hex;
#endif
    __sgcc_io_n = 0;
#if SGCC_IO & 16
    __sgcc_io_b = buf;
    __sgcc_io_cap = cap;
#endif
    while ((c = (unsigned char)*p++) != 0) {
        if (c != '%') { __sgcc_io_ch(c); continue; }
        c = *p++;
        if (c == '%') { __sgcc_io_ch(c); continue; }
#if SGCC_IO & 8
        left = 0; zero = 0; plus = 0; alt = 0; width = 0; prec = -1; zpad = 0;
        for (;;) {
            if (c == '-') left = 1;
            else if (c == '0') zero = 1;
            else if (c == '+') plus = '+';
            else if (c == ' ') { if (!plus) plus = ' '; }
            else if (c == '#') alt = 1;
            else break;
            c = *p++;
        }
        if (c == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left = 1; width = -width; }
            c = *p++;
        } else {
            while (c >= '0' && c <= '9') { width = width * 10 + (c - '0'); c = *p++; }
        }
        if (c == '.') {
            c = *p++;
            prec = 0;
            if (c == '*') { prec = va_arg(ap, int); c = *p++; }
            else while (c >= '0' && c <= '9') { prec = prec * 10 + (c - '0'); c = *p++; }
        }
#endif
#if SGCC_IO & 196
        lmod = 0;
        if (c == 'l') { lmod = 1; c = *p++; }
        else if (c == 'z' || c == 't') c = *p++;
#if SGCC_IO & 64
        else if (c == 'h') {
            lmod = 2; c = *p++;
            if (c == 'h') { lmod = 3; c = *p++; }
        }
#endif
#endif
        if (c == 0) { __sgcc_io_ch('%'); break; }
        s = d;
#if SGCC_IO & 128
        sign = 0; pfx = 0;
#endif
        if (c == 'c') {
            d[0] = (char)va_arg(ap, int);
            n = 1;
        } else if (c == 's') {
            s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            n = 0;
#if SGCC_IO & 8
            while (s[n] && (prec < 0 || n < prec)) n++;
#else
            while (s[n]) n++;
#endif
#if SGCC_IO & 128
        } else if (c == 'd' || c == 'i' || c == 'u'
#if SGCC_IO & 32
                   || c == 'x' || c == 'X' || c == 'o' || c == 'p'
#endif
                   ) {
            base = 10;
            hex = 0;
            if (c == 'd' || c == 'i') {
                IO_INT sv;
#if SGCC_IO & 4
                if (lmod == 1) sv = va_arg(ap, long);
                else
#endif
                    sv = va_arg(ap, int);
#if SGCC_IO & 64
                if (lmod == 2) sv = (short)sv;
                if (lmod == 3) sv = (signed char)sv;
#endif
                v = (IO_NUM)sv;
                if (sv < 0) { sign = '-'; v = 0u - v; }
#if SGCC_IO & 8
                else sign = plus;
#endif
            } else {
#if SGCC_IO & 32
                if (c == 'p') {
                    v = (IO_NUM)va_arg(ap, void *);
                    pfx = 'x';
                } else
#endif
#if SGCC_IO & 4
                if (lmod == 1) v = va_arg(ap, unsigned long);
                else
#endif
                    v = va_arg(ap, unsigned int);
#if SGCC_IO & 64
                if (lmod == 2) v = (unsigned short)v;
                if (lmod == 3) v = (unsigned char)v;
#endif
#if SGCC_IO & 32
                if (c == 'o') base = 8;
                else if (c != 'u') {
                    base = 16;
                    hex = (c == 'X') ? ('A' - 10 - '0') : ('a' - 10 - '0');
#if SGCC_IO & 8
                    if (alt && v && c != 'p') pfx = c;
#endif
                }
#endif
            }
            n = 12;
#if SGCC_IO & 8
            if (prec != 0 || v != 0)
#endif
                do {
                    int g = (int)(v % base);
                    v = v / base;
                    if (g > 9) g += hex;
                    d[--n] = (char)(g + '0');
                } while (v);
            s = d + n;
            n = 12 - n;
#if SGCC_IO & 8
#if SGCC_IO & 32
            if (alt && c == 'o' && (n == 0 || s[0] != '0') && prec <= n) prec = n + 1;
#endif
            if (prec >= 0) zero = 0;
            if (prec > n) zpad = prec - n;
#endif
#endif
        } else {
            __sgcc_io_ch('%');
            __sgcc_io_ch(c);
            continue;
        }
#if SGCC_IO & 8
        width -= n + zpad;
#if SGCC_IO & 128
        if (sign) width--;
        if (pfx) width -= 2;
#endif
        if (c == 's' || c == 'c') zero = 0;
        if (!left && !zero) __sgcc_io_pad(' ', width);
#endif
#if SGCC_IO & 128
        if (sign) __sgcc_io_ch(sign);
        if (pfx) { __sgcc_io_ch('0'); __sgcc_io_ch(pfx); }
#endif
#if SGCC_IO & 8
        if (!left && zero) __sgcc_io_pad('0', width);
        __sgcc_io_pad('0', zpad);
#endif
        while (n-- > 0) __sgcc_io_ch((unsigned char)*s++);
#if SGCC_IO & 8
        if (left) __sgcc_io_pad(' ', width);
#endif
    }
#if SGCC_IO & 16
    if (buf && cap > 0u) buf[__sgcc_io_n < cap - 1u ? __sgcc_io_n : cap - 1u] = 0;
#endif
    return (int)__sgcc_io_n;
}
#endif

#if SGCC_IO & 16
int __sgcc_std_vsnprintf(char *buf, unsigned int n, const char *fmt, va_list ap) {
    return __sgcc_fmt_core(buf, n, fmt, ap);
}
int __sgcc_std_snprintf(char *buf, unsigned int n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    return __sgcc_fmt_core(buf, n, fmt, ap);
}
int __sgcc_std_sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    return __sgcc_fmt_core(buf, 0xFFFFu, fmt, ap);
}
#endif
int __sgcc_std_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    return __sgcc_fmt_core((char *)0, 0u, fmt, ap);
}
