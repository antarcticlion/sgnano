// UTF-8・かなコード・伸びる文字列。sgnano の C の書き方に合わせて、
// 例外も stdio も使わない。
#include "sgime_internal.h"

uint32_t sgime_utf8_decode(const char *s, size_t len, size_t *used) {
    const unsigned char *p = (const unsigned char *)s;
    if (used)
        *used = 0;
    if ((!len))
        return 0;
    uint32_t c = p[0];
    if ((c < 0x80)) {
        if (used)
            *used = 1;
        return c;
    }
    unsigned n;
    if (((c & 0xE0) == 0xC0)) {
        c &= 0x1F;
        n = 1;
    } else if (((c & 0xF0) == 0xE0)) {
        c &= 0x0F;
        n = 2;
    } else if (((c & 0xF8) == 0xF0)) {
        c &= 0x07;
        n = 3;
    } else {
        if (used)
            *used = 1;
        return 0xFFFDu;
    }
    if ((len < ((size_t)n + 1))) {
        if (used)
            *used = 1;
        return 0xFFFDu;
    }
    for (unsigned i = 1; (i <= n); (i++)) {
        if (((p[i] & 0xC0) != 0x80)) {
            if (used)
                *used = 1;
            return 0xFFFDu;
        }
        c = (((c << 6) | (p[i] & 0x3F)));
    }
    if (used)
        *used = ((n + 1));
    return c;
}

int sgime_utf8_encode(uint32_t cp, char *out, size_t cap) {
    if ((cp <= 0x7F)) {
        if ((cap < 1))
            return -1;
        out[0] = (char)cp;
        return 1;
    }
    if ((cp <= 0x7FF)) {
        if ((cap < 2))
            return -1;
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if ((cp <= 0xFFFF)) {
        if ((cap < 3))
            return -1;
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if ((cp <= 0x10FFFF)) {
        if ((cap < 4))
            return -1;
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return -1;
}

size_t sgime_utf8_count(const char *s, size_t len) {
    size_t n = 0, i = 0;
    while ((i < len)) {
        size_t used;
        sgime_utf8_decode((s + i), (len - i), (&used));
        if ((!used))
            break;
        i += used;
        n++;
    }
    return n;
}

uint32_t sgime_kata_to_hira_cp(uint32_t cp) {
    if (((cp >= 0x30A1) && (cp <= 0x30F6)))
        return ((cp - 0x60));
    switch (cp) {
    case 0x30F7:
        return 0x308F; // ヷ -> わ
    case 0x30F8:
        return 0x3090; // ヸ -> ゐ
    case 0x30F9:
        return 0x3091; // ヹ -> ゑ
    case 0x30FA:
        return 0x3092; // ヺ -> を
    case 0x30FD:
        return 0x309D; // ヽ -> ゝ
    case 0x30FE:
        return 0x309E; // ヾ -> ゞ
    case 0x30FC:
        return 0x30FC; // ー はそのまま
    case 0x30FB:
        return 0x30FB; // ・ はそのまま
    default:
        return cp;
    }
}

bool sgime_is_kana_cp(uint32_t cp) {
    return ((((((((((cp >= 0x3041) && (cp <= 0x3096)) ||
                   ((cp >= 0x30A1) && (cp <= 0x30FA))) ||
                  (cp == 0x30FB)) ||
                 (cp == 0x30FC)) ||
                (cp == 0x309D)) ||
               (cp == 0x309E)) ||
              (cp == 0x30FD)) ||
             (cp == 0x30FE)));
}

int sgime_kana_code(uint32_t cp) {
    if (((cp >= 0x3041) && (cp <= 0x3096)))
        return (int)((cp - 0x3041) + 1);
    if (((cp >= 0x30A1) && (cp <= 0x30F6)))
        return (int)(((cp - 0x60) - 0x3041) + 1);
    switch (cp) {
    case 0x30F7:
        return (int)((0x308F - 0x3041) + 1);
    case 0x30F8:
        return (int)((0x3090 - 0x3041) + 1);
    case 0x30F9:
        return (int)((0x3091 - 0x3041) + 1);
    case 0x30FA:
        return (int)((0x3092 - 0x3041) + 1);
    case 0x30FC:
        return 0x57; // ー
    case 0x30FB:
        return 0x58; // ・
    case 0x309D:
    case 0x30FD:
        return 0x59; // ゝ
    case 0x309E:
    case 0x30FE:
        return 0x5A; // ゞ
    default:
        return 0;
    }
}

uint32_t sgime_kana_cp(int code) {
    if (((code >= 0x01) && (code <= 0x56)))
        return (((0x3041u + (uint32_t)code) - 1));
    switch (code) {
    case 0x57:
        return 0x30FC;
    case 0x58:
        return 0x30FB;
    case 0x59:
        return 0x309D;
    case 0x5A:
        return 0x309E;
    default:
        return 0;
    }
}

int sgime_kana_encode(const char *utf8, size_t len, uint8_t *out, size_t cap) {
    size_t i = 0, n = 0;
    while ((i < len)) {
        size_t used;
        uint32_t cp = sgime_utf8_decode((utf8 + i), (len - i), (&used));
        if ((!used))
            return -1;
        i += used;
        int code = sgime_kana_code(sgime_kata_to_hira_cp(cp));
        if ((!code))
            return -1;
        if ((n >= cap))
            return -1;
        out[(n++)] = (uint8_t)code;
    }
    return (int)n;
}

int sgime_kana_decode(const uint8_t *in, size_t len, char *out, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; (i < len); (i++)) {
        uint32_t cp = sgime_kana_cp(in[i]);
        if ((!cp))
            return -1;
        int w = sgime_utf8_encode(cp, (out + n), (cap - n));
        if ((w < 0))
            return -1;
        n += (size_t)w;
    }
    return (int)n;
}

uint32_t sgime_kana_to_utf8(const uint8_t *in, uint32_t len, char *out,
                            uint32_t cap) {
    int n = sgime_kana_decode(in, len, out, cap);
    return (((n < 0) ? 0 : (uint32_t)n));
}

// ---- 伸びる文字列 ----

void sgime_buf_init(sgime_buf_t *b) {
    b->p = NULL;
    b->len = ((b->cap = 0));
}

void sgime_buf_free(sgime_t *ime, sgime_buf_t *b) {
    if (b->p)
        ime->alloc.free(ime->alloc.ctx, b->p);
    b->p = NULL;
    b->len = ((b->cap = 0));
}

bool sgime_buf_reserve(sgime_t *ime, sgime_buf_t *b, size_t need) {
    if ((b->cap >= need))
        return true;
    size_t cap = ((b->cap ? b->cap : 32));
    while ((cap < need)) {
        if ((cap > (SIZE_MAX >> 1)))
            return false;
        cap <<= 1;
    }
    char *p = (char *)ime->alloc.alloc(ime->alloc.ctx, cap);
    if ((!p))
        return false;
    if ((b->p && b->len))
        memcpy(p, b->p, b->len);
    if (b->p)
        ime->alloc.free(ime->alloc.ctx, b->p);
    b->p = p;
    b->cap = cap;
    return true;
}

bool sgime_buf_append(sgime_t *ime, sgime_buf_t *b, const void *p, size_t n) {
    if ((!n))
        return true;
    if ((!sgime_buf_reserve(ime, b, (b->len + n))))
        return false;
    memcpy((b->p + b->len), p, n);
    b->len += n;
    return true;
}

bool sgime_buf_append_cp(sgime_t *ime, sgime_buf_t *b, uint32_t cp) {
    char tmp[4];
    int n = sgime_utf8_encode(cp, tmp, sizeof tmp);
    if ((n < 0))
        return false;
    return sgime_buf_append(ime, b, tmp, (size_t)n);
}

bool sgime_buf_terminate(sgime_t *ime, sgime_buf_t *b) {
    if ((!sgime_buf_reserve(ime, b, (b->len + 1))))
        return false;
    b->p[b->len] = '\0';
    return true;
}

// ---- 学習用のハッシュ ----

uint64_t sgime_hash_bytes(uint64_t h, const void *p, size_t n) {
    const uint8_t *s = (const uint8_t *)p;
    for (size_t i = 0; (i < n); (i++)) {
        h ^= s[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

uint64_t sgime_word_hash(const char *reading, size_t rlen, const char *surface,
                         size_t slen) {
    uint64_t h = 0xcbf29ce484222325ull;
    h = sgime_hash_bytes(h, reading, rlen);
    h = sgime_hash_bytes(h, "\xff", 1);
    h = sgime_hash_bytes(h, surface, slen);
    return h;
}

uint64_t sgime_surface_hash(const char *s, size_t n) {
    return sgime_hash_bytes(0xcbf29ce484222325ull, s, n);
}

uint64_t sgime_bigram_hash(uint64_t prev_surface_hash, uint64_t surface_hash) {
    uint64_t h = 0xcbf29ce484222325ull;
    h = sgime_hash_bytes(h, (&prev_surface_hash), sizeof prev_surface_hash);
    h = sgime_hash_bytes(h, (&surface_hash), sizeof surface_hash);
    return h;
}
