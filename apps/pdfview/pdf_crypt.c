// PDF の標準のセキュリティ（2026-12-05）: パスワードの無い（空の利用者パスワードの）文書を開く。
// R2〜R4（RC4 40〜128 ビット・AESV2）。R5/R6（AES-256）は未対応。MD5・RC4・AES は自前（小さい物）。
#include "pdf.h"

#include <string.h>

// ---- MD5 ----
typedef struct {
    uint32_t s[4];
    uint64_t n;
    uint8_t b[64];
} md5_t;
static const uint32_t K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
static const uint8_t R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                              5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                              4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                              6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
static void md5_block(md5_t *m, const uint8_t *p) {
    uint32_t w[16], a = m->s[0], b = m->s[1], c = m->s[2], d = m->s[3];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i * 4] | (uint32_t)p[i * 4 + 1] << 8 | (uint32_t)p[i * 4 + 2] << 16 |
               (uint32_t)p[i * 4 + 3] << 24;
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16)
            f = (b & c) | (~b & d), g = i;
        else if (i < 32)
            f = (d & b) | (~d & c), g = (5 * i + 1) & 15;
        else if (i < 48)
            f = b ^ c ^ d, g = (3 * i + 5) & 15;
        else
            f = c ^ (b | ~d), g = (7 * i) & 15;
        const uint32_t t = d;
        d = c;
        c = b;
        const uint32_t x = a + f + K[i] + w[g];
        b = b + (x << R[i] | x >> (32 - R[i]));
        a = t;
    }
    m->s[0] += a, m->s[1] += b, m->s[2] += c, m->s[3] += d;
}
static void md5_init(md5_t *m) {
    m->s[0] = 0x67452301, m->s[1] = 0xefcdab89, m->s[2] = 0x98badcfe, m->s[3] = 0x10325476;
    m->n = 0;
}
static void md5_add(md5_t *m, const void *v, uint32_t n) {
    const uint8_t *p = v;
    while (n--) {
        m->b[m->n++ & 63] = *p++;
        if (!(m->n & 63))
            md5_block(m, m->b);
    }
}
static void md5_end(md5_t *m, uint8_t out[16]) {
    const uint64_t bits = m->n * 8u;
    const uint8_t one = 0x80, zero = 0;
    md5_add(m, &one, 1);
    while ((m->n & 63) != 56)
        md5_add(m, &zero, 1);
    for (int i = 0; i < 8; i++) {
        const uint8_t b = (uint8_t)(bits >> (8 * i));
        md5_add(m, &b, 1);
    }
    for (int i = 0; i < 16; i++)
        out[i] = (uint8_t)(m->s[i / 4] >> (8 * (i % 4)));
}

// ---- RC4 ----
static void rc4(const uint8_t *key, int kl, uint8_t *buf, uint32_t n) {
    uint8_t s[256];
    for (int i = 0; i < 256; i++)
        s[i] = (uint8_t)i;
    for (int i = 0, j = 0; i < 256; i++) {
        j = (j + s[i] + key[i % kl]) & 255;
        const uint8_t t = s[i];
        s[i] = s[j], s[j] = t;
    }
    for (uint32_t k = 0, i = 0, j = 0; k < n; k++) {
        i = (i + 1) & 255;
        j = (j + s[i]) & 255;
        const uint8_t t = s[i];
        s[i] = s[j], s[j] = t;
        buf[k] ^= s[(s[i] + s[j]) & 255];
    }
}

// ---- AES-128 の復号 ----
static uint8_t sbox[256], isbox[256];
static uint32_t td[256]; // 逆の列混ぜ（14, 9, 13, 11 を詰めた物）と逆の S を合わせた表
static uint8_t xt(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}
static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    while (b) {
        if (b & 1)
            p ^= a;
        a = xt(a);
        b >>= 1;
    }
    return p;
}
static void aes_tables(void) {
    if (sbox[0] == 0x63)
        return;
    uint8_t p = 1, q = 1;
    do { // 3 と 3 の逆を回して作る
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1b : 0));
        q ^= (uint8_t)(q << 1);
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80)
            q ^= 0x09;
        const uint8_t x = (uint8_t)(q ^ (q << 1 | q >> 7) ^ (q << 2 | q >> 6) ^
                                    (q << 3 | q >> 5) ^ (q << 4 | q >> 4));
        sbox[p] = x ^ 0x63;
    } while (p != 1);
    sbox[0] = 0x63;
    for (int i = 0; i < 256; i++)
        isbox[sbox[i]] = (uint8_t)i;
    for (int i = 0; i < 256; i++) {
        const uint8_t x = isbox[i];
        td[i] = (uint32_t)gmul(x, 14) | (uint32_t)gmul(x, 9) << 8 | (uint32_t)gmul(x, 13) << 16 |
                (uint32_t)gmul(x, 11) << 24;
    }
}
static void aes_expand(const uint8_t key[16], uint8_t rk[176]) {
    memcpy(rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
        if (i % 16 == 0) {
            const uint8_t u = t[0];
            t[0] = sbox[t[1]] ^ rcon, t[1] = sbox[t[2]], t[2] = sbox[t[3]], t[3] = sbox[u];
            rcon = xt(rcon);
        }
        for (int k = 0; k < 4; k++)
            rk[i + k] = rk[i - 16 + k] ^ t[k];
    }
}
static uint32_t rotl8(uint32_t v, int n) {
    return (v << n) | (v >> (32 - n));
}
// 逆の列混ぜを先に回した鍵（Equivalent Inverse Cipher）で、1 回を表引き 16 回にする
static void aes_dec_keys(const uint8_t rk[176], uint8_t dk[176]) {
    memcpy(dk, rk, 176);
    for (int r = 1; r < 10; r++)
        for (int c = 0; c < 4; c++) {
            uint8_t *a = dk + r * 16 + c * 4;
            const uint32_t v = td[sbox[a[0]]] ^ rotl8(td[sbox[a[1]]], 8) ^
                               rotl8(td[sbox[a[2]]], 16) ^ rotl8(td[sbox[a[3]]], 24);
            a[0] = (uint8_t)v, a[1] = (uint8_t)(v >> 8), a[2] = (uint8_t)(v >> 16),
            a[3] = (uint8_t)(v >> 24);
        }
}
static void aes_dec_block(const uint8_t dk[176], uint8_t s[16]) {
    for (int i = 0; i < 16; i++)
        s[i] ^= dk[160 + i];
    for (int r = 9; r >= 1; r--) {
        uint8_t t[16];
        for (int c = 0; c < 4; c++) {
            const uint32_t v = td[s[c * 4 + 0]] ^ rotl8(td[s[((c + 3) & 3) * 4 + 1]], 8) ^
                               rotl8(td[s[((c + 2) & 3) * 4 + 2]], 16) ^
                               rotl8(td[s[((c + 1) & 3) * 4 + 3]], 24);
            const uint8_t *k = dk + r * 16 + c * 4;
            t[c * 4 + 0] = (uint8_t)v ^ k[0];
            t[c * 4 + 1] = (uint8_t)(v >> 8) ^ k[1];
            t[c * 4 + 2] = (uint8_t)(v >> 16) ^ k[2];
            t[c * 4 + 3] = (uint8_t)(v >> 24) ^ k[3];
        }
        memcpy(s, t, 16);
    }
    uint8_t t[16];
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++)
            t[c * 4 + row] = isbox[s[((c - row + 4) & 3) * 4 + row]] ^ dk[c * 4 + row];
    memcpy(s, t, 16);
}

static const uint8_t pad[32] = {0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41, 0x64, 0x00, 0x4E,
                                0x56, 0xFF, 0xFA, 0x01, 0x08, 0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68,
                                0x3E, 0x80, 0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A};

static int cf_method(pdf_doc_t *d, pdf_obj_t *enc, const char *which, pdf_arena_t *a) {
    // 0 = Identity、1 = RC4、2 = AES
    const pdf_obj_t *nm = pdf_get(d, enc, which, a);
    if (!nm || pdf_is_name(nm, "Identity"))
        return nm ? 0 : 1;
    pdf_obj_t *cf = pdf_get(d, pdf_get(d, enc, "CF", a), nm->u.str.s, a);
    const pdf_obj_t *m = pdf_get(d, cf, "CFM", a);
    if (pdf_is_name(m, "AESV2"))
        return 2;
    if (pdf_is_name(m, "None"))
        return 0;
    return 1;
}

bool pdf_crypt_init(pdf_doc_t *d, pdf_obj_t *enc) {
    pdf_arena_t *a = &d->doc_arena;
    enc = pdf_resolve(d, enc, a);
    if (!pdf_is_name(pdf_get(d, enc, "Filter", a), "Standard")) {
        d->why = "encrypted PDF (not Standard security)";
        return false;
    }
    const int V = pdf_int(pdf_get(d, enc, "V", a), 0);
    const int Rv = pdf_int(pdf_get(d, enc, "R", a), 2);
    if (Rv < 2 || Rv > 4) {
        d->why = "encrypted PDF (AES-256 is not supported)";
        return false;
    }
    const pdf_obj_t *O = pdf_get(d, enc, "O", a), *U = pdf_get(d, enc, "U", a);
    if (!O || O->kind != PO_STR || O->u.str.len < 32 || !U || U->kind != PO_STR) {
        d->why = "encrypted PDF (bad Encrypt)";
        return false;
    }
    const int32_t P = pdf_int(pdf_get(d, enc, "P", a), 0);
    int n = (Rv == 2) ? 5 : pdf_int(pdf_get(d, enc, "Length", a), 40) / 8;
    if (n < 5 || n > 16)
        n = 16;
    d->crypt.stm = d->crypt.str = 1;
    if (V >= 4) {
        d->crypt.stm = (uint8_t)cf_method(d, enc, "StmF", a);
        d->crypt.str = (uint8_t)cf_method(d, enc, "StrF", a);
        if (d->crypt.stm == 2 || d->crypt.str == 2)
            n = 16;
    }
    pdf_obj_t *em = pdf_get(d, enc, "EncryptMetadata", a);
    const bool encmeta = !(em && em->kind == PO_BOOL && !em->u.b);
    md5_t m;
    md5_init(&m);
    md5_add(&m, pad, 32);
    md5_add(&m, O->u.str.s, 32);
    const uint8_t pb[4] = {(uint8_t)P, (uint8_t)(P >> 8), (uint8_t)(P >> 16), (uint8_t)(P >> 24)};
    md5_add(&m, pb, 4);
    pdf_obj_t *id = pdf_get(d, d->trailer, "ID", a);
    if (id && id->kind == PO_ARR && id->u.arr.n) {
        const pdf_obj_t *i0 = pdf_resolve(d, id->u.arr.v[0], a);
        if (i0 && i0->kind == PO_STR)
            md5_add(&m, i0->u.str.s, i0->u.str.len);
    }
    if (Rv >= 4 && !encmeta) {
        const uint8_t ff[4] = {255, 255, 255, 255};
        md5_add(&m, ff, 4);
    }
    uint8_t h[16];
    md5_end(&m, h);
    if (Rv >= 3)
        for (int i = 0; i < 50; i++) {
            md5_init(&m);
            md5_add(&m, h, (uint32_t)n);
            md5_end(&m, h);
        }
    memcpy(d->crypt.key, h, 16);
    d->crypt.keylen = (uint8_t)n;
    // 利用者パスワードが空かを U で確かめる
    uint8_t u[32];
    if (Rv == 2) {
        memcpy(u, pad, 32);
        rc4(h, n, u, 32);
        if (memcmp(u, U->u.str.s, 32)) {
            d->why = "the PDF needs a password";
            return false;
        }
    } else {
        md5_init(&m);
        md5_add(&m, pad, 32);
        if (id && id->kind == PO_ARR && id->u.arr.n) {
            const pdf_obj_t *i0 = pdf_resolve(d, id->u.arr.v[0], a);
            if (i0 && i0->kind == PO_STR)
                md5_add(&m, i0->u.str.s, i0->u.str.len);
        }
        md5_end(&m, u);
        for (int i = 0; i < 20; i++) {
            uint8_t k[16] = {0};
            for (int j = 0; j < n; j++)
                k[j] = h[j] ^ (uint8_t)i;
            rc4(k, n, u, 16);
        }
        if (memcmp(u, U->u.str.s, 16)) {
            d->why = "the PDF needs a password";
            return false;
        }
    }
    aes_tables();
    d->crypt.on = true;
    return true;
}

// 中身を解く。AES のときは長さが縮む
void pdf_crypt_buf(pdf_doc_t *d, uint32_t num, uint32_t gen, bool str, uint8_t *buf,
                   uint32_t *len) {
    const int meth = str ? d->crypt.str : d->crypt.stm;
    if (!d->crypt.on || !meth)
        return;
    md5_t m;
    md5_init(&m);
    md5_add(&m, d->crypt.key, d->crypt.keylen);
    const uint8_t ng[5] = {(uint8_t)num, (uint8_t)(num >> 8), (uint8_t)(num >> 16), (uint8_t)gen,
                           (uint8_t)(gen >> 8)};
    md5_add(&m, ng, 5);
    if (meth == 2)
        md5_add(&m, "sAlT", 4);
    uint8_t k[16];
    md5_end(&m, k);
    const int kl = d->crypt.keylen + 5 > 16 ? 16 : d->crypt.keylen + 5;
    if (meth == 1) {
        rc4(k, kl, buf, *len);
        return;
    }
    if (*len < 32 || (*len & 15)) {
        *len = 0;
        return;
    }
    uint8_t rk[176], dk[176], iv[16], prev[16];
    aes_expand(k, rk);
    aes_dec_keys(rk, dk);
    memcpy(iv, buf, 16);
    const uint32_t n = *len - 16;
    for (uint32_t i = 0; i < n; i += 16) {
        uint8_t *b = buf + 16 + i;
        memcpy(prev, b, 16);
        aes_dec_block(dk, b);
        for (int j = 0; j < 16; j++)
            b[j] ^= iv[j];
        memcpy(iv, prev, 16);
    }
    memmove(buf, buf + 16, n);
    uint32_t out = n;
    const uint8_t p = buf[n - 1];
    if (p >= 1 && p <= 16 && p <= n)
        out -= p;
    *len = out;
}
