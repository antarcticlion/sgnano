/* sgcc_soft_core.c — 非 M33 向けの 64 ビット整数補助とソフトウェア浮動小数点の核
 * 2026-12-16 (MIT License)
 *
 * このファイルは sgcc に埋め込む実行時ソースの元ファイル。sgcc 自身で解析されるため、
 * インクルードや float/double 型は使わず、32 ビット unsigned long だけで書く。
 * 64 ビットの値は (上位 32 ビット, 下位 32 ビット) の組で持ち、unsigned long long の
 * 演算（変換器が ll ヘルパー呼び出しへ下ろす）を使わない。8 ビット CPU でも小さくなる。
 *
 * メモリ上の double/float は対象 CPU のエンディアンのままのビット列。
 * __sgcc_rt_rd32/wr32（または hi/lo/sethi/setlo）で読み書きする。
 */
typedef unsigned long u32;
typedef long s32;
typedef unsigned char u8;

#ifndef SGCC_BE
#define SGCC_BE 0
#endif

/* ---- メモリ読み書き（対象のエンディアン） ---- */
static u32 __sgcc_rt_rd32(const u8 *p) {
#if SGCC_BE
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
#else
    return ((u32)p[3] << 24) | ((u32)p[2] << 16) | ((u32)p[1] << 8) | (u32)p[0];
#endif
}
static void __sgcc_rt_wr32(u8 *p, u32 v) {
#if SGCC_BE
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
#else
    p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24);
#endif
}
void __sgcc_rt_copy4(void *dst, const void *src) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    int i;
    for (i = 0; i < 4; i++) d[i] = s[i];
}
void __sgcc_rt_copy8(void *dst, const void *src) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    int i;
    for (i = 0; i < 8; i++) d[i] = s[i];
}
void __sgcc_rt_copy12(void *dst, const void *src) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    int i;
    for (i = 0; i < 12; i++) d[i] = s[i];
}
void __sgcc_rt_copy16(void *dst, const void *src) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    int i;
    for (i = 0; i < 16; i++) d[i] = s[i];
}

/* ---- 64 ビット整数ヘルパー（32 ビット演算のみ） ---- */
static u32 __sgcc_rt_hi(const void *p) { return __sgcc_rt_rd32((const u8 *)p + (SGCC_BE ? 0 : 4)); }
static u32 __sgcc_rt_lo(const void *p) { return __sgcc_rt_rd32((const u8 *)p + (SGCC_BE ? 4 : 0)); }
static void __sgcc_rt_sethi(void *p, u32 v) { __sgcc_rt_wr32((u8 *)p + (SGCC_BE ? 0 : 4), v); }
static void __sgcc_rt_setlo(void *p, u32 v) { __sgcc_rt_wr32((u8 *)p + (SGCC_BE ? 4 : 0), v); }

void __sgcc_ll_not(void *out, const void *a) {
    __sgcc_rt_sethi(out, ~__sgcc_rt_hi(a));
    __sgcc_rt_setlo(out, ~__sgcc_rt_lo(a));
}
void __sgcc_ll_neg(void *out, const void *a) {
    u32 lo = __sgcc_rt_lo(a);
    u32 hi = __sgcc_rt_hi(a);
    u32 nlo = 0u - lo;
    u32 nhi = 0u - hi - (lo != 0u ? 1u : 0u);
    __sgcc_rt_sethi(out, nhi);
    __sgcc_rt_setlo(out, nlo);
}
void __sgcc_ll_add(void *out, const void *a, const void *b) {
    u32 al = __sgcc_rt_lo(a), ah = __sgcc_rt_hi(a);
    u32 bl = __sgcc_rt_lo(b), bh = __sgcc_rt_hi(b);
    u32 rl = al + bl;
    u32 carry = (rl < al) ? 1u : 0u;
    __sgcc_rt_sethi(out, ah + bh + carry);
    __sgcc_rt_setlo(out, rl);
}
void __sgcc_ll_sub(void *out, const void *a, const void *b) {
    u32 al = __sgcc_rt_lo(a), ah = __sgcc_rt_hi(a);
    u32 bl = __sgcc_rt_lo(b), bh = __sgcc_rt_hi(b);
    u32 rl = al - bl;
    u32 borrow = (al < bl) ? 1u : 0u;
    __sgcc_rt_sethi(out, ah - bh - borrow);
    __sgcc_rt_setlo(out, rl);
}
void __sgcc_ll_and(void *out, const void *a, const void *b) {
    __sgcc_rt_sethi(out, __sgcc_rt_hi(a) & __sgcc_rt_hi(b));
    __sgcc_rt_setlo(out, __sgcc_rt_lo(a) & __sgcc_rt_lo(b));
}
void __sgcc_ll_or(void *out, const void *a, const void *b) {
    __sgcc_rt_sethi(out, __sgcc_rt_hi(a) | __sgcc_rt_hi(b));
    __sgcc_rt_setlo(out, __sgcc_rt_lo(a) | __sgcc_rt_lo(b));
}
void __sgcc_ll_xor(void *out, const void *a, const void *b) {
    __sgcc_rt_sethi(out, __sgcc_rt_hi(a) ^ __sgcc_rt_hi(b));
    __sgcc_rt_setlo(out, __sgcc_rt_lo(a) ^ __sgcc_rt_lo(b));
}

/* 32x32 -> 64 の積（16 ビットずつに分ける） */
static void __sgcc_rt_mul32(u32 *ohi, u32 *olo, u32 a, u32 b) {
    u32 a0 = a & 0xFFFFu, a1 = a >> 16;
    u32 b0 = b & 0xFFFFu, b1 = b >> 16;
    u32 p00 = a0 * b0;
    u32 p01 = a0 * b1;
    u32 p10 = a1 * b0;
    u32 p11 = a1 * b1;
    u32 mid = (p00 >> 16) + (p01 & 0xFFFFu) + (p10 & 0xFFFFu);
    *olo = (p00 & 0xFFFFu) | (mid << 16);
    *ohi = p11 + (p01 >> 16) + (p10 >> 16) + (mid >> 16);
}
void __sgcc_ll_mul(void *out, const void *a, const void *b) {
    u32 alo = __sgcc_rt_lo(a), ahi = __sgcc_rt_hi(a);
    u32 blo = __sgcc_rt_lo(b), bhi = __sgcc_rt_hi(b);
    u32 ploh, plol, xh, xl, yh, yl;
    __sgcc_rt_mul32(&ploh, &plol, alo, blo);
    __sgcc_rt_mul32(&xh, &xl, alo, bhi);
    __sgcc_rt_mul32(&yh, &yl, ahi, blo);
    __sgcc_rt_setlo(out, plol);
    __sgcc_rt_sethi(out, ploh + xl + yl);
}
void __sgcc_ll_shl(void *out, const void *a, u32 n) {
    u32 lo = __sgcc_rt_lo(a), hi = __sgcc_rt_hi(a);
    n &= 63u;
    if (n == 0u) { __sgcc_rt_sethi(out, hi); __sgcc_rt_setlo(out, lo); return; }
    if (n < 32u) {
        __sgcc_rt_sethi(out, (hi << n) | (lo >> (32u - n)));
        __sgcc_rt_setlo(out, lo << n);
    } else {
        __sgcc_rt_sethi(out, lo << (n - 32u)); __sgcc_rt_setlo(out, 0u);
    }
}
void __sgcc_ll_shr(void *out, const void *a, u32 n) {
    u32 lo = __sgcc_rt_lo(a), hi = __sgcc_rt_hi(a);
    n &= 63u;
    if (n == 0u) { __sgcc_rt_sethi(out, hi); __sgcc_rt_setlo(out, lo); return; }
    if (n < 32u) {
        __sgcc_rt_sethi(out, hi >> n);
        __sgcc_rt_setlo(out, (lo >> n) | (hi << (32u - n)));
    } else {
        __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, hi >> (n - 32u));
    }
}
void __sgcc_ll_sar(void *out, const void *a, u32 n) {
    u32 lo = __sgcc_rt_lo(a), hi = __sgcc_rt_hi(a);
    u32 fill = (hi & 0x80000000u) ? 0xFFFFFFFFu : 0u;
    n &= 63u;
    if (n == 0u) { __sgcc_rt_sethi(out, hi); __sgcc_rt_setlo(out, lo); return; }
    if (n < 32u) {
        __sgcc_rt_sethi(out, (hi >> n) | (fill << (32u - n)));
        __sgcc_rt_setlo(out, (lo >> n) | (hi << (32u - n)));
    } else if (n == 32u) {
        __sgcc_rt_sethi(out, fill); __sgcc_rt_setlo(out, hi);
    } else {
        __sgcc_rt_sethi(out, fill);
        __sgcc_rt_setlo(out, (hi >> (n - 32u)) | (fill << (64u - n)));
    }
}
int __sgcc_ll_eq(const void *a, const void *b) {
    return __sgcc_rt_hi(a) == __sgcc_rt_hi(b) && __sgcc_rt_lo(a) == __sgcc_rt_lo(b);
}
int __sgcc_ll_ne(const void *a, const void *b) { return !__sgcc_ll_eq(a, b); }
int __sgcc_ll_ne0(const void *a) {
    return (__sgcc_rt_hi(a) | __sgcc_rt_lo(a)) != 0u;
}
int __sgcc_ll_ltu(const void *a, const void *b) {
    u32 ah = __sgcc_rt_hi(a), bh = __sgcc_rt_hi(b);
    if (ah != bh) return ah < bh;
    return __sgcc_rt_lo(a) < __sgcc_rt_lo(b);
}
int __sgcc_ll_leu(const void *a, const void *b) {
    u32 ah = __sgcc_rt_hi(a), bh = __sgcc_rt_hi(b);
    if (ah != bh) return ah < bh;
    return __sgcc_rt_lo(a) <= __sgcc_rt_lo(b);
}
int __sgcc_ll_lts(const void *a, const void *b) {
    u32 ah = __sgcc_rt_hi(a), bh = __sgcc_rt_hi(b);
    if (ah != bh) {
        u32 sa = ah & 0x80000000u, sb = bh & 0x80000000u;
        if (sa != sb) return sa != 0u;
        return ah < bh;
    }
    return __sgcc_rt_lo(a) < __sgcc_rt_lo(b);
}
int __sgcc_ll_les(const void *a, const void *b) {
    u32 ah = __sgcc_rt_hi(a), bh = __sgcc_rt_hi(b);
    if (ah != bh) {
        u32 sa = ah & 0x80000000u, sb = bh & 0x80000000u;
        if (sa != sb) return sa != 0u;
        return ah < bh;
    }
    return __sgcc_rt_lo(a) <= __sgcc_rt_lo(b);
}

/* 符号つき/なしの 64 ビット除算。qout/rout はどちらか 0 可 */
void __sgcc_rt_divcore(void *qout, void *rout, const void *a, const void *b,
                       u32 is_signed) {
    u32 qh = 0u, ql = 0u, rh = 0u, rl = 0u;
    u32 nh = __sgcc_rt_hi(a), nl = __sgcc_rt_lo(a);
    u32 bh = __sgcc_rt_hi(b), bl = __sgcc_rt_lo(b);
    u32 negq = 0u, negr = 0u;
    int i;
    if (bh == 0u && bl == 0u) {
        if (qout) { __sgcc_rt_sethi(qout, 0u); __sgcc_rt_setlo(qout, 0u); }
        if (rout) { __sgcc_rt_sethi(rout, 0u); __sgcc_rt_setlo(rout, 0u); }
        return;
    }
    if (is_signed) {
        if (nh & 0x80000000u) {
            u32 ol = nl;
            nl = 0u - ol;
            nh = 0u - nh - (ol != 0u ? 1u : 0u);
            negq = !negq; negr = 1u;
        }
        if (bh & 0x80000000u) {
            u32 ol = bl;
            bl = 0u - ol;
            bh = 0u - bh - (ol != 0u ? 1u : 0u);
            negq = !negq;
        }
    }
    if (bh == 0u && nh == 0u) {
        qh = 0u; rh = 0u;
        ql = nl / bl;
        rl = nl % bl;
    } else if (bh == 0u) {
        u32 rem = 0u;
        qh = nh / bl;
        rem = nh % bl;
        ql = 0u;
        for (i = 0; i < 32; i++) {
            u32 bit = (nl >> 31) & 1u;
            nl <<= 1;
            u32 rhi = (rem >> 31) & 1u;
            rem = (rem << 1) | bit;
            ql <<= 1;
            if (rhi || rem >= bl) { rem -= bl; ql |= 1u; }
        }
        rl = rem; rh = 0u;
    } else {
        for (i = 0; i < 64; i++) {
            u32 bit = (nh >> 31) & 1u;
            nh = (nh << 1) | (nl >> 31);
            nl <<= 1;
            rh = (rh << 1) | (rl >> 31);
            rl = (rl << 1) | bit;
            qh = (qh << 1) | (ql >> 31);
            ql <<= 1;
            if (rh > bh || (rh == bh && rl >= bl)) {
                u32 borrow = (rl < bl) ? 1u : 0u;
                rl -= bl;
                rh = rh - bh - borrow;
                ql |= 1u;
            }
        }
    }
    if (is_signed) {
        if (negq) {
            u32 ol = ql;
            ql = 0u - ol;
            qh = 0u - qh - (ol != 0u ? 1u : 0u);
        }
        if (negr) {
            u32 ol = rl;
            rl = 0u - ol;
            rh = 0u - rh - (ol != 0u ? 1u : 0u);
        }
    }
    if (qout) { __sgcc_rt_sethi(qout, qh); __sgcc_rt_setlo(qout, ql); }
    if (rout) { __sgcc_rt_sethi(rout, rh); __sgcc_rt_setlo(rout, rl); }
}
void __sgcc_ll_div(void *out, const void *a, const void *b) { __sgcc_rt_divcore(out, 0, a, b, 1u); }
void __sgcc_ll_mod(void *out, const void *a, const void *b) { __sgcc_rt_divcore(0, out, a, b, 1u); }
void __sgcc_ll_divu(void *out, const void *a, const void *b) { __sgcc_rt_divcore(out, 0, a, b, 0u); }
void __sgcc_ll_modu(void *out, const void *a, const void *b) { __sgcc_rt_divcore(0, out, a, b, 0u); }
void __sgcc_ll_from_s32(void *out, s32 v) {
    __sgcc_rt_sethi(out, v < 0 ? 0xFFFFFFFFu : 0u);
    __sgcc_rt_setlo(out, (u32)v);
}
void __sgcc_ll_from_u32(void *out, u32 v) {
    __sgcc_rt_sethi(out, 0u);
    __sgcc_rt_setlo(out, v);
}
s32 __sgcc_ll_to_s32(const void *a) { return (s32)__sgcc_rt_lo(a); }
u32 __sgcc_ll_to_u32(const void *a) { return __sgcc_rt_lo(a); }

/* f32 の演算は f64 で計算して戻す（p=53 は 2*24+2 以上なので二重丸めは起きない） */
void __sgcc_f32_to_f64(void *out, const void *a);
void __sgcc_f64_to_f32(void *out, const void *a);
void __sgcc_f64_add(void *out, const void *a, const void *b);
void __sgcc_f64_sub(void *out, const void *a, const void *b);
void __sgcc_f64_mul(void *out, const void *a, const void *b);
void __sgcc_f64_div(void *out, const void *a, const void *b);
void __sgcc_f64_sqrt(void *out, const void *a);
int __sgcc_f64_cmp(const void *a, const void *b, u32 kind);

/* ---- 32 ビット浮動小数点（IEEE 754 binary32） ---- */
/* 仮数は bit31 を隠れ 1 とする 24 ビットを bit31..8 に置き、下 8 ビットに
 * 丸め用の印（bit7 が guard、それ以下は粘着の印）を入れる。 */
#define F32_SIGN 0x80000000u
#define F32_EXP  0x7F800000u
#define F32_FRAC 0x007FFFFFu

static u32 __f32_bits(const void *p) { return __sgcc_rt_rd32((const u8 *)p); }
static void __f32_store(void *p, u32 b) { __sgcc_rt_wr32((u8 *)p, b); }
static int __f32_isnan(u32 b) { return (b & F32_EXP) == F32_EXP && (b & F32_FRAC) != 0u; }
static u32 __f32_nan(void) { return 0x7FC00000u; }

/* sig は bit31=1 の正規化 32 ビット（下位 8 ビットが丸め用）。
 * 値 = sig * 2^(e - 31)。 */
static u32 __f32_pack_norm(u32 sign, int e, u32 sig) {
    int exp = e + 127;
    if (exp >= 255) return sign | F32_EXP;
    if (exp > 0) {
        u32 m = sig >> 8;
        u32 rem = sig & 0xFFu;
        if ((rem & 0x80u) && ((rem & 0x7Fu) || (m & 1u))) m++;
        if (m & 0x1000000u) { m >>= 1; exp++; }
        if (exp >= 255) return sign | F32_EXP;
        return sign | ((u32)exp << 23) | (m & F32_FRAC);
    } else {
        int sh = 9 - exp;
        if (sh > 32) return sign;
        if (sh == 32) {
            if (sig > 0x80000000u) return sign | 1u;
            return sign;
        }
        u32 lost = 0u;
        int i;
        for (i = 1; i < sh; i++) {
            lost |= sig & 1u;
            sig >>= 1;
        }
        u32 guard = sig & 1u;
        sig >>= 1;
        if (guard && (lost || (sig & 1u))) sig++;
        if (sig & 0x800000u) return sign | 0x00800000u;
        return sign | (sig & F32_FRAC);
    }
}
static void __f32_unpack(u32 b, u32 *os, int *oe, u32 *om) {
    int ex = (int)((b >> 23) & 0xFFu);
    u32 f = b & F32_FRAC;
    *os = b >> 31;
    if (ex == 0) {
        u32 m = f;
        int e = -126;
        while ((m & 0x800000u) == 0u) { m <<= 1; e--; }
        *oe = e; *om = m;
    } else {
        *oe = ex - 127; *om = 0x800000u | f;
    }
}
static u32 __f32_add_bits(u32 a, u32 b) {
    u32 sa = a >> 31, sb = b >> 31;
    int ea = (int)((a >> 23) & 0xFFu), eb = (int)((b >> 23) & 0xFFu);
    if (ea == 255 || eb == 255) {
        if (__f32_isnan(a) || __f32_isnan(b)) return __f32_nan();
        if (ea == 255 && eb == 255 && sa != sb) return __f32_nan();
        return (ea == 255) ? a : b;
    }
    if ((a & ~F32_SIGN) == 0u) {
        if ((b & ~F32_SIGN) == 0u) return (sa && sb) ? F32_SIGN : 0u;
        return b;
    }
    if ((b & ~F32_SIGN) == 0u) return a;
    u32 ma, mb, sgn;
    int e, eb2;
    __f32_unpack(a, &sgn, &e, &ma);
    __f32_unpack(b, &sb, &eb2, &mb);
    sa = sgn;
    u32 x = ma << 8, y = mb << 8;
    int diff = e - eb2;
    if (diff < 0) {
        u32 tx = x; x = y; y = tx;
        int te = e; e = eb2; eb2 = te;
        u32 ts = sa; sa = sb; sb = ts;
        diff = -diff;
    }
    if (diff > 0) {
        if (diff >= 32) {
            if (y != 0u) y = 1u;
        } else {
            u32 lost = 0u;
            while (diff > 0) {
                lost |= y & 1u;
                y >>= 1;
                diff--;
            }
            if (lost) y |= 1u;
        }
    }
    if (sa == sb) {
        u32 s = x + y;
        if (s < x) {
            u32 lost = s & 1u;
            s = (s >> 1) | 0x80000000u;
            if (lost) s |= 1u;
            e++;
        }
        return __f32_pack_norm(sa << 31, e, s);
    } else {
        if (x < y) {
            u32 tx = x; x = y; y = tx;
            int te = e; e = eb2; eb2 = te;
            u32 ts = sa; sa = sb; sb = ts;
        }
        u32 s = x - y;
        if (s == 0u) return 0u;
        while ((s & 0x80000000u) == 0u) { s <<= 1; e--; }
        return __f32_pack_norm(sa << 31, e, s);
    }
}
static u32 __f32_mul_bits(u32 a, u32 b) {
    u32 sa = a >> 31, sb = b >> 31;
    int ea = (int)((a >> 23) & 0xFFu), eb = (int)((b >> 23) & 0xFFu);
    u32 sign = sa ^ sb;
    if (ea == 255 || eb == 255) {
        if (__f32_isnan(a) || __f32_isnan(b)) return __f32_nan();
        if ((a & ~F32_SIGN) == 0u || (b & ~F32_SIGN) == 0u)
            return (sign << 31) | F32_EXP | 0x400000u;
        return (sign << 31) | F32_EXP;
    }
    if ((a & ~F32_SIGN) == 0u || (b & ~F32_SIGN) == 0u) return sign << 31;
    u32 ma, mb, sgn;
    int e, eb2;
    __f32_unpack(a, &sgn, &e, &ma);
    __f32_unpack(b, &sgn, &eb2, &mb);
    u32 phi, plo;
    __sgcc_rt_mul32(&phi, &plo, ma, mb);
    int e2 = e + eb2;
    u32 sig;
    if (phi & 0x8000u) {
        sig = (phi << 16) | (plo >> 16);
        if (plo & 0xFFFFu) sig |= 1u;
        e2++;
    } else {
        sig = (phi << 17) | (plo >> 15);
        if (plo & 0x7FFFu) sig |= 1u;
    }
    return __f32_pack_norm(sign << 31, e2, sig);
}
static u32 __f32_div_bits(u32 a, u32 b) {
    u32 sa = a >> 31, sb = b >> 31;
    int ea = (int)((a >> 23) & 0xFFu), eb = (int)((b >> 23) & 0xFFu);
    u32 sign = sa ^ sb;
    if (ea == 255 || eb == 255) {
        if (__f32_isnan(a) || __f32_isnan(b)) return __f32_nan();
        if (ea == 255 && eb == 255) return __f32_nan();
        if (ea == 255) return (sign << 31) | F32_EXP;
        return sign << 31;
    }
    if ((b & ~F32_SIGN) == 0u) {
        if ((a & ~F32_SIGN) == 0u) return __f32_nan();
        return (sign << 31) | F32_EXP;
    }
    if ((a & ~F32_SIGN) == 0u) return sign << 31;
    u32 ma, mb, sgn;
    int e, eb2;
    __f32_unpack(a, &sgn, &e, &ma);
    __f32_unpack(b, &sgn, &eb2, &mb);
    if (ma < mb) { ma <<= 1; e--; }
    u32 rem = ma, q = 0u;
    int i;
    for (i = 0; i < 32; i++) {
        q <<= 1;
        if (rem >= mb) { rem -= mb; q |= 1u; }
        if (i != 31) rem <<= 1;
    }
    if (rem != 0u) q |= 1u;
    return __f32_pack_norm(sign << 31, e - eb2, q);
}
static u32 __f32_sqrt_bits(u32 a) {
    u32 sign = a >> 31;
    int ea = (int)((a >> 23) & 0xFFu);
    if (ea == 255) {
        if (__f32_isnan(a)) return __f32_nan();
        if (sign) return __f32_nan();
        return a;
    }
    if ((a & ~F32_SIGN) == 0u) return a;
    if (sign) return __f32_nan();
    int e = ea - 127;
    u32 ma;
    if (ea == 0) {
        ma = a & F32_FRAC;
        e = -126;
        while ((ma & 0x800000u) == 0u) { ma <<= 1; e--; }
    } else {
        ma = 0x800000u | (a & F32_FRAC);
    }
    int r = e & 1;
    if (e < 0 && (e % 2) != 0) r = 1;
    int k = (e - r) / 2;
    /* N = ma << (39 + r)。64 ビットを上から 2 ビットずつ読み、整数平方根 q を作る。 */
    u32 nh = ma << (7 + r), nl = 0u;
    u32 remh = 0u, reml = 0u, q = 0u;
    int i;
    for (i = 0; i < 32; i++) {
        u32 bits = nh >> 30;
        nh = (nh << 2) | (nl >> 30);
        nl <<= 2;
        remh = (remh << 2) | (reml >> 30);
        reml = (reml << 2) | bits;
        u32 trh = q >> 30;
        u32 trl = (q << 2) | 1u;
        if (remh > trh || (remh == trh && reml >= trl)) {
            u32 borrow = (reml < trl) ? 1u : 0u;
            reml -= trl;
            remh = remh - trh - borrow;
            q = (q << 1) | 1u;
        } else {
            q <<= 1;
        }
    }
    if ((remh | reml) != 0u) q |= 1u;
    return __f32_pack_norm(0u, k, q);
}
void __sgcc_f32_add(void *out, const void *a, const void *b) {
    double da, db, r;
    __sgcc_f32_to_f64(&da, a);
    __sgcc_f32_to_f64(&db, b);
    __sgcc_f64_add(&r, &da, &db);
    __sgcc_f64_to_f32(out, &r);
}
void __sgcc_f32_sub(void *out, const void *a, const void *b) {
    double da, db, r;
    __sgcc_f32_to_f64(&da, a);
    __sgcc_f32_to_f64(&db, b);
    __sgcc_f64_sub(&r, &da, &db);
    __sgcc_f64_to_f32(out, &r);
}
void __sgcc_f32_mul(void *out, const void *a, const void *b) {
    double da, db, r;
    __sgcc_f32_to_f64(&da, a);
    __sgcc_f32_to_f64(&db, b);
    __sgcc_f64_mul(&r, &da, &db);
    __sgcc_f64_to_f32(out, &r);
}
void __sgcc_f32_div(void *out, const void *a, const void *b) {
    double da, db, r;
    __sgcc_f32_to_f64(&da, a);
    __sgcc_f32_to_f64(&db, b);
    __sgcc_f64_div(&r, &da, &db);
    __sgcc_f64_to_f32(out, &r);
}
void __sgcc_f32_neg(void *out, const void *a) {
    __f32_store(out, __f32_bits(a) ^ F32_SIGN);
}
void __sgcc_f32_abs(void *out, const void *a) {
    __f32_store(out, __f32_bits(a) & ~F32_SIGN);
}
void __sgcc_f32_sqrt(void *out, const void *a) {
    double da, r;
    __sgcc_f32_to_f64(&da, a);
    __sgcc_f64_sqrt(&r, &da);
    __sgcc_f64_to_f32(out, &r);
}
int __sgcc_f32_cmp(const void *a, const void *b, u32 kind) {
    double da, db;
    __sgcc_f32_to_f64(&da, a);
    __sgcc_f32_to_f64(&db, b);
    return __sgcc_f64_cmp(&da, &db, kind);
}
int __sgcc_f32_neq0(const void *a) {
    u32 x = __f32_bits(a);
    if (__f32_isnan(x)) return 1;
    return (x & ~F32_SIGN) != 0u;
}

/* ---- 64 ビット浮動小数点（IEEE 754 binary64） ---- */
/* 仮数は 56 ビットの (hi, lo) 組。hi の bit23 が bit55（隠れ 1）で、
 * lo の下位 3 ビットが丸め用の印。値 = sig56 * 2^(e - 55)。 */
#define F64_SIGN 0x80000000u
#define F64_EXPH 0x7FF00000u
#define F64_FRACH 0x000FFFFFu

static int __f64_isnan(u32 h, u32 l) {
    return (h & F64_EXPH) == F64_EXPH && ((h & F64_FRACH) | l) != 0u;
}
/* 56 ビットの仮数を正規化・丸めして double のビット列を *oh/*ol に返す */
static void __f64_pack_norm(u32 sign, int e, u32 shi, u32 slo, u32 *oh, u32 *ol) {
    int exp = e + 1023;
    if (exp >= 0x7FF) { *oh = sign | F64_EXPH; *ol = 0u; return; }
    if (exp > 0) {
        u32 mh = shi >> 3;
        u32 ml = (shi << 29) | (slo >> 3);
        u32 rem = slo & 7u;
        if (rem > 4u || (rem == 4u && (ml & 1u))) {
            ml++;
            if (ml == 0u) mh++;
        }
        if (mh & 0x200000u) {
            ml = (ml >> 1) | (mh << 31);
            mh >>= 1;
            exp++;
        }
        if (exp >= 0x7FF) { *oh = sign | F64_EXPH; *ol = 0u; return; }
        *oh = sign | ((u32)exp << 20) | (mh & F64_FRACH);
        *ol = ml;
    } else {
        int sh = 4 - exp;
        if (sh > 56) { *oh = sign; *ol = 0u; return; }
        u32 lost = 0u;
        int i;
        for (i = 1; i < sh; i++) {
            lost |= slo & 1u;
            slo = (slo >> 1) | (shi << 31);
            shi >>= 1;
        }
        u32 guard = slo & 1u;
        slo = (slo >> 1) | (shi << 31);
        shi >>= 1;
        if (guard && (lost || (slo & 1u))) {
            slo++;
            if (slo == 0u) shi++;
        }
        if (shi & 0x100000u) { *oh = sign | 0x00100000u; *ol = 0u; return; }
        *oh = sign | shi;
        *ol = slo;
    }
}
/* double のビット列を符号・指数・53 ビット仮数（mhi は 21 ビット）に分ける。
 * 0 は呼ぶ前に処理しておく。 */
static void __f64_unpack(u32 bh, u32 bl, u32 *os, int *oe, u32 *omh, u32 *oml) {
    int ex = (int)((bh >> 20) & 0x7FFu);
    *os = bh >> 31;
    if (ex == 0) {
        u32 mh = bh & F64_FRACH, ml = bl;
        int e = -1022;
        while ((mh & 0x100000u) == 0u) {
            mh = (mh << 1) | (ml >> 31);
            ml <<= 1;
            e--;
        }
        *oe = e; *omh = mh; *oml = ml;
    } else {
        *oe = ex - 1023;
        *omh = (bh & F64_FRACH) | 0x100000u;
        *oml = bl;
    }
}
static void __f64_addsub(void *out, const void *a, const void *b, u32 flip) {
    u32 ah = __sgcc_rt_hi(a), al = __sgcc_rt_lo(a);
    u32 bh = __sgcc_rt_hi(b) ^ flip, bl = __sgcc_rt_lo(b);
    u32 sa = ah >> 31, sb = bh >> 31;
    int ea = (int)((ah >> 20) & 0x7FFu), eb = (int)((bh >> 20) & 0x7FFu);
    if (ea == 0x7FF || eb == 0x7FF) {
        if (__f64_isnan(ah, al) || __f64_isnan(bh, bl)) {
            __sgcc_rt_sethi(out, 0x7FF80000u); __sgcc_rt_setlo(out, 0u); return;
        }
        if (ea == 0x7FF && eb == 0x7FF && sa != sb) {
            __sgcc_rt_sethi(out, 0x7FF80000u); __sgcc_rt_setlo(out, 0u); return;
        }
        if (ea == 0x7FF) { __sgcc_rt_sethi(out, ah); __sgcc_rt_setlo(out, al); }
        else { __sgcc_rt_sethi(out, bh); __sgcc_rt_setlo(out, bl); }
        return;
    }
    if ((ah & ~F64_SIGN) == 0u && al == 0u) {
        if ((bh & ~F64_SIGN) == 0u && bl == 0u) {
            if (sa && sb) { __sgcc_rt_sethi(out, F64_SIGN); __sgcc_rt_setlo(out, 0u); }
            else { __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); }
        } else { __sgcc_rt_sethi(out, bh); __sgcc_rt_setlo(out, bl); }
        return;
    }
    if ((bh & ~F64_SIGN) == 0u && bl == 0u) {
        __sgcc_rt_sethi(out, ah); __sgcc_rt_setlo(out, al); return;
    }
    u32 ma_h, ma_l, mb_h, mb_l;
    int e, f;
    __f64_unpack(ah, al, &sa, &e, &ma_h, &ma_l);
    __f64_unpack(bh, bl, &sb, &f, &mb_h, &mb_l);
    u32 xh = (ma_h << 3) | (ma_l >> 29), xl = ma_l << 3;
    u32 yh = (mb_h << 3) | (mb_l >> 29), yl = mb_l << 3;
    int diff = e - f;
    if (diff < 0) {
        u32 th = xh; xh = yh; yh = th;
        u32 tl = xl; xl = yl; yl = tl;
        int te = e; e = f; f = te;
        u32 ts = sa; sa = sb; sb = ts;
        diff = -diff;
    }
    if (diff > 0) {
        if (diff >= 56) {
            if ((yh | yl) != 0u) yl = 1u;
            yh = 0u;
        } else {
            u32 lost = 0u;
            while (diff > 0) {
                lost |= yl & 1u;
                yl = (yl >> 1) | (yh << 31);
                yh >>= 1;
                diff--;
            }
            if (lost) yl |= 1u;
        }
    }
    u32 oh, ol;
    if (sa == sb) {
        u32 lo = xl + yl;
        u32 carry = (lo < xl) ? 1u : 0u;
        u32 hi = xh + yh + carry;
        if (hi & 0x01000000u) {
            u32 lost = lo & 1u;
            lo = (lo >> 1) | (hi << 31);
            hi >>= 1;
            if (lost) lo |= 1u;
            e++;
        }
        __f64_pack_norm(sa << 31, e, hi, lo, &oh, &ol);
    } else {
        if (xh < yh || (xh == yh && xl < yl)) {
            u32 th = xh; xh = yh; yh = th;
            u32 tl = xl; xl = yl; yl = tl;
            int te = e; e = f; f = te;
            u32 ts = sa; sa = sb; sb = ts;
        }
        u32 lo = xl - yl;
        u32 borrow = (xl < yl) ? 1u : 0u;
        u32 hi = xh - yh - borrow;
        if ((hi | lo) == 0u) {
            __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); return;
        }
        while ((hi & 0x00800000u) == 0u) {
            hi = (hi << 1) | (lo >> 31);
            lo <<= 1;
            e--;
        }
        __f64_pack_norm(sa << 31, e, hi, lo, &oh, &ol);
    }
    __sgcc_rt_sethi(out, oh);
    __sgcc_rt_setlo(out, ol);
}
void __sgcc_f64_add(void *out, const void *a, const void *b) {
    __f64_addsub(out, a, b, 0u);
}
void __sgcc_f64_sub(void *out, const void *a, const void *b) {
    __f64_addsub(out, a, b, F64_SIGN);
}
void __sgcc_f64_mul(void *out, const void *a, const void *b) {
    u32 ah = __sgcc_rt_hi(a), al = __sgcc_rt_lo(a);
    u32 bh = __sgcc_rt_hi(b), bl = __sgcc_rt_lo(b);
    u32 sign = (ah >> 31) ^ (bh >> 31);
    int ea = (int)((ah >> 20) & 0x7FFu), eb = (int)((bh >> 20) & 0x7FFu);
    if (ea == 0x7FF || eb == 0x7FF) {
        if (__f64_isnan(ah, al) || __f64_isnan(bh, bl)) {
            __sgcc_rt_sethi(out, 0x7FF80000u); __sgcc_rt_setlo(out, 0u); return;
        }
        if (((ah & ~F64_SIGN) == 0u && al == 0u) ||
            ((bh & ~F64_SIGN) == 0u && bl == 0u)) {
            __sgcc_rt_sethi(out, (sign << 31) | F64_EXPH | 0x00080000u);
            __sgcc_rt_setlo(out, 0u); return;
        }
        __sgcc_rt_sethi(out, (sign << 31) | F64_EXPH); __sgcc_rt_setlo(out, 0u); return;
    }
    if (((ah & ~F64_SIGN) == 0u && al == 0u) ||
        ((bh & ~F64_SIGN) == 0u && bl == 0u)) {
        __sgcc_rt_sethi(out, sign << 31); __sgcc_rt_setlo(out, 0u); return;
    }
    u32 sa, ma_h, ma_l, sb, mb_h, mb_l;
    int e, f;
    __f64_unpack(ah, al, &sa, &e, &ma_h, &ma_l);
    __f64_unpack(bh, bl, &sb, &f, &mb_h, &mb_l);
    u32 p0h, p0l, xh, xl, yh, yl, qh, ql;
    __sgcc_rt_mul32(&p0h, &p0l, ma_l, mb_l);
    __sgcc_rt_mul32(&xh, &xl, ma_l, mb_h);
    __sgcc_rt_mul32(&yh, &yl, ma_h, mb_l);
    __sgcc_rt_mul32(&qh, &ql, ma_h, mb_h);
    u32 w0 = p0l;
    u32 w1 = p0h + xl;
    u32 c = (w1 < p0h) ? 1u : 0u;
    u32 t1 = w1 + yl;
    c += (t1 < w1) ? 1u : 0u;
    w1 = t1;
    u32 w2 = xh + yh;
    u32 c2 = (w2 < xh) ? 1u : 0u;
    u32 t2 = w2 + ql;
    c2 += (t2 < w2) ? 1u : 0u;
    u32 t3 = t2 + c;
    c2 += (t3 < t2) ? 1u : 0u;
    w2 = t3;
    u32 w3 = qh + c2;
    int e2 = e + f;
    u32 shi, slo;
    if (w3 & 0x200u) {
        e2++;
        shi = (w3 << 14) | (w2 >> 18);
        slo = (w2 << 14) | (w1 >> 18);
        if ((w1 & 0x3FFFFu) | w0) slo |= 1u;
    } else {
        shi = (w3 << 15) | (w2 >> 17);
        slo = (w2 << 15) | (w1 >> 17);
        if ((w1 & 0x1FFFFu) | w0) slo |= 1u;
    }
    u32 oh, ol;
    __f64_pack_norm(sign << 31, e2, shi, slo, &oh, &ol);
    __sgcc_rt_sethi(out, oh);
    __sgcc_rt_setlo(out, ol);
}
void __sgcc_f64_div(void *out, const void *a, const void *b) {
    u32 ah = __sgcc_rt_hi(a), al = __sgcc_rt_lo(a);
    u32 bh = __sgcc_rt_hi(b), bl = __sgcc_rt_lo(b);
    u32 sign = (ah >> 31) ^ (bh >> 31);
    int ea = (int)((ah >> 20) & 0x7FFu), eb = (int)((bh >> 20) & 0x7FFu);
    if (ea == 0x7FF || eb == 0x7FF) {
        if (__f64_isnan(ah, al) || __f64_isnan(bh, bl) ||
            (ea == 0x7FF && eb == 0x7FF)) {
            __sgcc_rt_sethi(out, 0x7FF80000u); __sgcc_rt_setlo(out, 0u); return;
        }
        if (ea == 0x7FF) {
            __sgcc_rt_sethi(out, (sign << 31) | F64_EXPH); __sgcc_rt_setlo(out, 0u); return;
        }
        __sgcc_rt_sethi(out, sign << 31); __sgcc_rt_setlo(out, 0u); return;
    }
    if ((bh & ~F64_SIGN) == 0u && bl == 0u) {
        if ((ah & ~F64_SIGN) == 0u && al == 0u) {
            __sgcc_rt_sethi(out, 0x7FF80000u); __sgcc_rt_setlo(out, 0u);
        } else {
            __sgcc_rt_sethi(out, (sign << 31) | F64_EXPH); __sgcc_rt_setlo(out, 0u);
        }
        return;
    }
    if ((ah & ~F64_SIGN) == 0u && al == 0u) {
        __sgcc_rt_sethi(out, sign << 31); __sgcc_rt_setlo(out, 0u); return;
    }
    u32 sa, ma_h, ma_l, sb, mb_h, mb_l;
    int e, f;
    __f64_unpack(ah, al, &sa, &e, &ma_h, &ma_l);
    __f64_unpack(bh, bl, &sb, &f, &mb_h, &mb_l);
    if (ma_h < mb_h || (ma_h == mb_h && ma_l < mb_l)) {
        ma_h = (ma_h << 1) | (ma_l >> 31);
        ma_l <<= 1;
        e--;
    }
    u32 rh = ma_h, rl = ma_l, qh = 0u, ql = 0u;
    int i;
    for (i = 0; i < 56; i++) {
        qh = (qh << 1) | (ql >> 31);
        ql <<= 1;
        if (rh > mb_h || (rh == mb_h && rl >= mb_l)) {
            u32 borrow = (rl < mb_l) ? 1u : 0u;
            rl -= mb_l;
            rh = rh - mb_h - borrow;
            ql |= 1u;
        }
        if (i != 55) {
            rh = (rh << 1) | (rl >> 31);
            rl <<= 1;
        }
    }
    if ((rh | rl) != 0u) ql |= 1u;
    u32 oh, ol;
    __f64_pack_norm(sign << 31, e - f, qh, ql, &oh, &ol);
    __sgcc_rt_sethi(out, oh);
    __sgcc_rt_setlo(out, ol);
}
void __sgcc_f64_sqrt(void *out, const void *a) {
    u32 ah = __sgcc_rt_hi(a), al = __sgcc_rt_lo(a);
    u32 sa = ah >> 31;
    int ea = (int)((ah >> 20) & 0x7FFu);
    if (ea == 0x7FF) {
        if (__f64_isnan(ah, al) || sa) {
            __sgcc_rt_sethi(out, 0x7FF80000u); __sgcc_rt_setlo(out, 0u);
        } else {
            __sgcc_rt_sethi(out, ah); __sgcc_rt_setlo(out, al);
        }
        return;
    }
    if ((ah & ~F64_SIGN) == 0u && al == 0u) {
        __sgcc_rt_sethi(out, ah); __sgcc_rt_setlo(out, al); return;
    }
    if (sa) {
        __sgcc_rt_sethi(out, 0x7FF80000u); __sgcc_rt_setlo(out, 0u); return;
    }
    u32 os, ma_h, ma_l;
    int e;
    __f64_unpack(ah, al, &os, &e, &ma_h, &ma_l);
    int r = e & 1;
    if (e < 0 && (e % 2) != 0) r = 1;
    int k = (e - r) / 2;
    /* 128 ビットの N = ma << (74 + r) を上から 2 ビットずつ読み、56 ビットの根を作る。 */
    int bs = 10 + r;
    u32 n3 = (ma_h << bs) | (ma_l >> (32 - bs));
    u32 n2 = ma_l << bs;
    u32 n1 = 0u, n0 = 0u;
    u32 remh = 0u, reml = 0u, qh = 0u, ql = 0u;
    int i;
    for (i = 0; i < 56; i++) {
        u32 bits = n3 >> 30;
        n3 = (n3 << 2) | (n2 >> 30);
        n2 = (n2 << 2) | (n1 >> 30);
        n1 = (n1 << 2) | (n0 >> 30);
        n0 <<= 2;
        remh = (remh << 2) | (reml >> 30);
        reml = (reml << 2) | bits;
        u32 trh = (qh << 2) | (ql >> 30);
        u32 trl = (ql << 2) | 1u;
        int take = (remh > trh) || (remh == trh && reml >= trl);
        if (take) {
            u32 borrow = (reml < trl) ? 1u : 0u;
            reml -= trl;
            remh = remh - trh - borrow;
        }
        u32 nql = (ql << 1) | (take ? 1u : 0u);
        qh = (qh << 1) | (ql >> 31);
        ql = nql;
    }
    if ((remh | reml) != 0u) ql |= 1u;
    u32 oh, ol;
    __f64_pack_norm(0u, k, qh, ql, &oh, &ol);
    __sgcc_rt_sethi(out, oh);
    __sgcc_rt_setlo(out, ol);
}
void __sgcc_f64_neg(void *out, const void *a) {
    __sgcc_rt_sethi(out, __sgcc_rt_hi(a) ^ F64_SIGN);
    __sgcc_rt_setlo(out, __sgcc_rt_lo(a));
}
void __sgcc_f64_abs(void *out, const void *a) {
    __sgcc_rt_sethi(out, __sgcc_rt_hi(a) & ~F64_SIGN);
    __sgcc_rt_setlo(out, __sgcc_rt_lo(a));
}
int __sgcc_f64_cmp(const void *a, const void *b, u32 kind) {
    u32 xh = __sgcc_rt_hi(a), xl = __sgcc_rt_lo(a);
    u32 yh = __sgcc_rt_hi(b), yl = __sgcc_rt_lo(b);
    if (__f64_isnan(xh, xl) || __f64_isnan(yh, yl)) return (kind == 1u) ? 1 : 0;
    u32 axh = xh & ~F64_SIGN, ayh = yh & ~F64_SIGN;
    if ((axh | xl) == 0u && (ayh | yl) == 0u)
        return (kind == 0u || kind == 3u) ? 1 : 0;
    int sx = (xh >> 31) != 0u, sy = (yh >> 31) != 0u;
    int lt = 0, eq = 0;
    if (sx != sy) lt = sx;
    else if (axh == ayh && xl == yl) eq = 1;
    else if (!sx) lt = (axh < ayh) || (axh == ayh && xl < yl);
    else lt = (axh > ayh) || (axh == ayh && xl > yl);
    if (kind == 0u) return eq;
    if (kind == 1u) return !eq;
    if (kind == 2u) return lt;
    return lt || eq;
}
int __sgcc_f64_neq0(const void *a) {
    u32 h = __sgcc_rt_hi(a), l = __sgcc_rt_lo(a);
    if (__f64_isnan(h, l)) return 1;
    return ((h & ~F64_SIGN) | l) != 0u;
}

/* ---- f32 <-> f64 ---- */
void __sgcc_f32_to_f64(void *out, const void *a) {
    u32 f = __f32_bits(a);
    u32 sign = f & F32_SIGN;
    int e = (int)((f >> 23) & 0xFFu);
    u32 frac = f & F32_FRAC;
    u32 m;
    if (e == 0xFF) {
        __sgcc_rt_sethi(out, sign | F64_EXPH | (frac >> 3));
        __sgcc_rt_setlo(out, (frac & 7u) << 29);
        return;
    }
    if (e == 0) {
        if (frac == 0u) {
            __sgcc_rt_sethi(out, sign); __sgcc_rt_setlo(out, 0u); return;
        }
        m = frac;
        e = -126;
        while ((m & 0x800000u) == 0u) { m <<= 1; e--; }
    } else {
        m = 0x800000u | frac;
        e -= 127;
    }
    __sgcc_rt_sethi(out, sign | ((u32)(e + 1023) << 20) | ((m >> 3) & F64_FRACH));
    __sgcc_rt_setlo(out, (m & 7u) << 29);
}
void __sgcc_f64_to_f32(void *out, const void *a) {
    u32 bh = __sgcc_rt_hi(a), bl = __sgcc_rt_lo(a);
    u32 sign = bh & F32_SIGN;
    int e = (int)((bh >> 20) & 0x7FFu);
    u32 fh = bh & F64_FRACH;
    if (e == 0x7FF) {
        if ((fh | bl) != 0u) {
            u32 q = 0x400000u | ((fh << 3) | (bl >> 29));
            __f32_store(out, sign | F32_EXP | (q & F32_FRAC));
        } else {
            __f32_store(out, sign | F32_EXP);
        }
        return;
    }
    if (e == 0) { __f32_store(out, sign); return; }
    u32 mh = fh | 0x100000u, ml = bl;
    int fe = e - 1023 + 127;
    if (fe <= 0) {
        int sh = 30 - fe;
        if (sh > 53) { __f32_store(out, sign); return; }
        u32 lost = 0u;
        int i;
        for (i = 1; i < sh; i++) {
            lost |= ml & 1u;
            ml = (ml >> 1) | (mh << 31);
            mh >>= 1;
        }
        u32 guard = ml & 1u;
        ml = (ml >> 1) | (mh << 31);
        mh >>= 1;
        if (guard && (lost || (ml & 1u))) {
            ml++;
            if (ml == 0u) mh++;
        }
        __f32_store(out, sign | ml);
        return;
    }
    u32 q = (mh << 3) | (ml >> 29);
    u32 rem = ml & 0x1FFFFFFFu;
    if (rem > 0x10000000u || (rem == 0x10000000u && (q & 1u))) q++;
    if (q & 0x1000000u) { q >>= 1; fe++; }
    if (fe >= 0xFF) { __f32_store(out, sign | F32_EXP); return; }
    __f32_store(out, sign | ((u32)fe << 23) | (q & F32_FRAC));
}

/* ---- 整数 <-> f64 ---- */
static void __sgcc_f64_from_mag(u32 sign, u32 mh, u32 ml, int e, void *out) {
    /* 64 ビットの大きさ (mh:ml) を bit63=1 へ正規化し、56 ビットへ丸める */
    while ((mh & 0x80000000u) == 0u) {
        mh = (mh << 1) | (ml >> 31);
        ml <<= 1;
        e--;
    }
    u32 shi = mh >> 8;
    u32 slo = (mh << 24) | (ml >> 8);
    if ((ml & 0xFFu) != 0u) slo |= 1u;
    u32 oh, ol;
    __f64_pack_norm(sign, e, shi, slo, &oh, &ol);
    __sgcc_rt_sethi(out, oh);
    __sgcc_rt_setlo(out, ol);
}
void __sgcc_s32_to_f64(void *out, s32 v) {
    u32 sign = 0u;
    u32 m = (u32)v;
    if (v < 0) { sign = F64_SIGN; m = 0u - m; }
    if (m == 0u) { __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); return; }
    int e = 31;
    while ((m & 0x80000000u) == 0u) {
        m <<= 1;
        e--;
    }
    u32 oh, ol;
    __f64_pack_norm(sign, e, m >> 8, m << 24, &oh, &ol);
    __sgcc_rt_sethi(out, oh);
    __sgcc_rt_setlo(out, ol);
}
void __sgcc_u32_to_f64(void *out, u32 v) {
    if (v == 0u) { __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); return; }
    int e = 31;
    u32 m = v;
    while ((m & 0x80000000u) == 0u) {
        m <<= 1;
        e--;
    }
    u32 oh, ol;
    __f64_pack_norm(0u, e, m >> 8, m << 24, &oh, &ol);
    __sgcc_rt_sethi(out, oh);
    __sgcc_rt_setlo(out, ol);
}
void __sgcc_s64_to_f64(void *out, const void *a) {
    u32 hi = __sgcc_rt_hi(a), lo = __sgcc_rt_lo(a);
    u32 sign = 0u;
    if (hi & 0x80000000u) {
        sign = F64_SIGN;
        u32 ol = lo;
        lo = 0u - lo;
        hi = 0u - hi - (ol != 0u ? 1u : 0u);
    }
    if ((hi | lo) == 0u) { __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); return; }
    __sgcc_f64_from_mag(sign, hi, lo, 63, out);
}
void __sgcc_u64_to_f64(void *out, const void *a) {
    u32 hi = __sgcc_rt_hi(a), lo = __sgcc_rt_lo(a);
    if ((hi | lo) == 0u) { __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); return; }
    __sgcc_f64_from_mag(0u, hi, lo, 63, out);
}
static u32 __f64_mag32(u32 ah, u32 al, int e, u32 *mag_out) {
    /* 有効な正規化数から整数部の下位 32 ビットを取り出す */
    u32 mh = (ah & F64_FRACH) | 0x100000u;
    int sh = e - 1075;
    u32 r = 0u;
    if (sh >= 32) { *mag_out = 0u; return 0u; }
    if (sh >= 0) {
        r = al << sh;
    } else {
        int k = -sh;
        if (k < 32) r = (al >> k) | (mh << (32 - k));
        else if (k < 64) r = mh >> (k - 32);
        else r = 0u;
    }
    *mag_out = r;
    return 1u;
}
s32 __sgcc_f64_to_s32(const void *a) {
    u32 ah = __sgcc_rt_hi(a), al = __sgcc_rt_lo(a);
    int e = (int)((ah >> 20) & 0x7FFu);
    if (e == 0x7FF || e == 0) return 0;
    u32 mag = 0u;
    __f64_mag32(ah, al, e, &mag);
    if (ah & F64_SIGN) mag = 0u - mag;
    return (s32)mag;
}
u32 __sgcc_f64_to_u32(const void *a) {
    u32 ah = __sgcc_rt_hi(a), al = __sgcc_rt_lo(a);
    int e = (int)((ah >> 20) & 0x7FFu);
    if (e == 0x7FF || e == 0) return 0u;
    u32 mag = 0u;
    __f64_mag32(ah, al, e, &mag);
    if (ah & F64_SIGN) return 0u - mag;
    return mag;
}
static void __f64_to_64bits(void *out, const void *a, u32 is_signed) {
    u32 ah = __sgcc_rt_hi(a), al = __sgcc_rt_lo(a);
    int e = (int)((ah >> 20) & 0x7FFu);
    if (e == 0x7FF || e == 0) {
        __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); return;
    }
    if (!is_signed && (ah & F64_SIGN)) {
        __sgcc_rt_sethi(out, 0u); __sgcc_rt_setlo(out, 0u); return;
    }
    u32 mh = (ah & F64_FRACH) | 0x100000u, ml = al;
    int sh = e - 1075;
    u32 rh, rl;
    if (sh >= 64) {
        rh = 0u; rl = 0u;
    } else if (sh >= 0) {
        int ws = sh >> 5, bs = sh & 31;
        if (ws == 0) {
            rh = (mh << bs) | (ml >> (32 - bs));
            rl = ml << bs;
            if (bs == 0) { rh = mh; rl = ml; }
        } else {
            rh = ml << bs;
            rl = 0u;
        }
    } else {
        int k = -sh;
        if (k >= 64) { rh = 0u; rl = 0u; }
        else if (k >= 32) { rh = 0u; rl = mh >> (k - 32); }
        else {
            rl = (ml >> k) | (mh << (32 - k));
            rh = mh >> k;
        }
    }
    if (is_signed && (ah & F64_SIGN)) {
        u32 ol = rl;
        rl = 0u - rl;
        rh = 0u - rh - (ol != 0u ? 1u : 0u);
    }
    __sgcc_rt_sethi(out, rh);
    __sgcc_rt_setlo(out, rl);
}
void __sgcc_f64_to_s64(void *out, const void *a) { __f64_to_64bits(out, a, 1u); }
void __sgcc_f64_to_u64(void *out, const void *a) { __f64_to_64bits(out, a, 0u); }
void __sgcc_f64_from_s64(void *out, const void *a) { __sgcc_s64_to_f64(out, a); }
void __sgcc_f64_from_u64(void *out, const void *a) { __sgcc_u64_to_f64(out, a); }
