// 曲の長さの表（songlen.h）。MD5 は RFC 1321 の決まりどおりに自分で書いた（2026-11-22）
#include "songlen.h"

#include <string.h>

// ---- MD5 ----
typedef struct {
    uint32_t a, b, c, d;
} md5_state_t;

static uint32_t rol(uint32_t x, unsigned s) {
    return (((x << s) | (x >> (32u - s))));
}

static const uint32_t K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a,
    0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
    0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
    0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
    0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
    0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const uint8_t S[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

static void md5_block(md5_state_t *st, const uint8_t *p) {
    uint32_t m[16];
    for (unsigned i = 0; (i < 16); (i++))
        m[i] = (((((uint32_t)p[(i * 4)] | ((uint32_t)p[((i * 4) + 1)] << 8)) |
                  ((uint32_t)p[((i * 4) + 2)] << 16)) |
                 ((uint32_t)p[((i * 4) + 3)] << 24)));
    uint32_t a = st->a, b = st->b, c = st->c, d = st->d;
    for (unsigned i = 0; (i < 64); (i++)) {
        uint32_t f;
        unsigned g;
        if ((i < 16)) {
            f = (((b & c) | ((~b) & d)));
            g = i;
        } else if ((i < 32)) {
            f = (((d & b) | ((~d) & c)));
            g = ((((5u * i) + 1u) & 15u));
        } else if ((i < 48)) {
            f = (((b ^ c) ^ d));
            g = ((((3u * i) + 5u) & 15u));
        } else {
            f = ((c ^ (b | (~d))));
            g = (((7u * i) & 15u));
        }
        const uint32_t t = d;
        d = c;
        c = b;
        b = ((b + rol((((a + f) + K[i]) + m[g]), S[i])));
        a = t;
    }
    st->a += a;
    st->b += b;
    st->c += c;
    st->d += d;
}

void songlen_md5(const uint8_t *data, uint32_t n, uint8_t out[16]) {
    md5_state_t st = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    uint32_t i = 0;
    for (; ((i + 64u) <= n); (i += 64u))
        md5_block((&st), (data + i));
    uint8_t tail[128];
    const uint32_t rest = ((n - i));
    memcpy(tail, (data + i), rest);
    tail[rest] = 0x80;
    const uint32_t tn = (((((rest + 1u) + 8u) <= 64u) ? 64u : 128u));
    memset(((tail + rest) + 1u), 0, ((tn - rest) - 1u));
    const uint64_t bits = (((uint64_t)n * 8u));
    for (unsigned k = 0; (k < 8); (k++))
        tail[((tn - 8u) + k)] = (uint8_t)(bits >> (8u * k));
    md5_block((&st), tail);
    if ((tn == 128u))
        md5_block((&st), (tail + 64));
    const uint32_t w[4] = {st.a, st.b, st.c, st.d};
    for (unsigned k = 0; (k < 16); (k++))
        out[k] = (uint8_t)(w[(k / 4)] >> (8u * (k % 4)));
}

// ---- 表を探す ----
static int hexv(char c) {
    if (((c >= '0') && (c <= '9')))
        return ((c - '0'));
    if (((c >= 'a') && (c <= 'f')))
        return (((c - 'a') + 10));
    if (((c >= 'A') && (c <= 'F')))
        return (((c - 'A') + 10));
    return -1;
}

// 行の「=」の後ろから、曲ごとの長さ（ミリ秒）を取る。曲の数を返す
static unsigned parse_times(const char *s, const char *end, uint32_t *out,
                            unsigned max) {
    unsigned idx = 0;
    while (((s < end) && (idx < max))) {
        while (((s < end) && (((*s) == ' ') || ((*s) == '\t'))))
            s++;
        if ((s >= end))
            break;
        // m:ss[.mmm]、続く (G) などの印は読み飛ばす
        uint32_t mins = 0, secs = 0, ms = 0;
        bool ok = false;
        while ((((s < end) && ((*s) >= '0')) && ((*s) <= '9'))) {
            mins = (((mins * 10u) + (uint32_t)((*(s++)) - '0')));
            ok = true;
        }
        if (((ok && (s < end)) && ((*s) == ':'))) {
            s++;
            while ((((s < end) && ((*s) >= '0')) && ((*s) <= '9')))
                secs = (((secs * 10u) + (uint32_t)((*(s++)) - '0')));
            if (((s < end) && ((*s) == '.'))) {
                s++;
                unsigned digits = 0;
                while ((((s < end) && ((*s) >= '0')) && ((*s) <= '9'))) {
                    if ((digits < 3)) {
                        ms = (((ms * 10u) + (uint32_t)((*s) - '0')));
                        digits++;
                    }
                    s++;
                }
                while ((digits < 3)) {
                    ms *= 10u;
                    digits++;
                }
            }
        } else
            ok = false;
        if ((!ok))
            break;
        while (((((s < end) && ((*s) != ' ')) && ((*s) != '\t')) &&
                ((*s) != '\r')))
            s++; // (G) などの残り
        out[(idx++)] = (((((mins * 60u) + secs) * 1000u) + ms));
    }
    return idx;
}

uint32_t songlen_lookup(songlen_read_fn rd, void *ctx, uint32_t size,
                        const uint8_t md5[16], unsigned song, char *buf,
                        uint32_t buf_n) {
    static uint32_t ms[256];
    if (((!song) || (song > 256u)))
        return 0;
    const unsigned n = songlen_find(rd, ctx, size, md5, ms, 256u, buf, buf_n);
    return (((song <= n) ? ms[(song - 1u)] : 0));
}

unsigned songlen_find(songlen_read_fn rd, void *ctx, uint32_t size,
                      const uint8_t md5[16], uint32_t *ms, unsigned max,
                      char *buf, uint32_t buf_n) {
    if (((((!rd) || (!buf)) || (buf_n < 256u)) || (!max)))
        return 0;
    char key[33];
    static const char hx[] = "0123456789abcdef";
    for (unsigned i = 0; (i < 16); (i++)) {
        key[(i * 2)] = hx[(md5[i] >> 4)];
        key[((i * 2) + 1)] = hx[(md5[i] & 15u)];
    }
    key[32] = 0;
    // 行ごとに見る。塊の終わりで切れた行は、次の塊の頭へ持ち越す
    uint32_t off = 0, have = 0;
    for (;;) {
        if (((off < size) && (have < (buf_n - 1u)))) {
            uint32_t want = (((buf_n - 1u) - have));
            if ((want > (size - off)))
                want = ((size - off));
            const int got = rd(ctx, off, (buf + have), want);
            if ((got < 0))
                return 0;
            off += (uint32_t)got;
            have += (uint32_t)got;
            if ((got == 0))
                size = off; // 早く終わった
        }
        if ((!have))
            return 0;
        buf[have] = 0;
        char *p = buf, *const end = ((buf + have));
        for (;;) {
            char *nl = memchr(p, '\n', (size_t)(end - p));
            if (((!nl) && (off < size)))
                break; // 行が切れている: 持ち越す
            const char *le = ((nl ? nl : end));
            if ((((le - p) >= 33) && (p[32] == '='))) {
                bool same = true;
                for (unsigned i = 0; ((i < 32) && same); (i++)) {
                    const int v = hexv(p[i]);
                    same = (((v >= 0) && (hx[v] == key[i])));
                }
                if (same)
                    return parse_times((p + 33), le, ms, max);
            }
            if ((!nl)) {
                have = 0;
                break;
            }
            p = ((nl + 1));
            if ((p >= end)) {
                have = 0;
                break;
            }
        }
        if (have) { // 残りの切れた行を頭へ寄せる
            const uint32_t rest = (uint32_t)(end - p);
            if ((rest >= (buf_n - 1u))) {
                have = 0;
                continue;
            } // 1 行が作業場より長い: 捨てる
            memmove(buf, p, rest);
            have = rest;
        }
        if (((off >= size) && (!have)))
            return 0;
    }
}
