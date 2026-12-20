// sgx_iconv.c — POSIX iconv
// 対応: UTF-8 / ASCII / Shift_JIS / ISO-2022-JP / EUC-JP / UTF-16LE / UTF-16BE
// 2026-12-18（sgnano SGX SDK。sgcc の内蔵 <iconv.h> にも同じ実装を埋め込む）
//
// FreeBSD src の lib/libc/iconv（NetBSD Citrus Project 由来）と
// lib/libiconv_modules の UTF8 / MSKanji / EUC / ISO2022 / UTF1632、
// share/i18n/csmapper/JIS の変換表を元にした移植。元のファイルの著作権表示と
// BSD 2-Clause / BSD 3-Clause の条件、変換表の出所は
// sdk/sgx/ICONV_LICENSES.txt にある。
#ifndef SGNANO_ICONV_API
#define SGNANO_ICONV_API
#endif

#ifndef SGNANO_ICONV_EMBEDDED
#include "iconv.h"
#endif

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ICONV_JIS_DIM 94u
#define ICONV_JIS_CELLS (ICONV_JIS_DIM * ICONV_JIS_DIM)

// 生成物 sdk/sgx/iconv_tables.inc が使う型。
typedef struct {
    const char *const *lines;
    int nlines;
} iconv_table_blob_t;

typedef struct {
    uint8_t table;
    uint16_t ucs;
    uint16_t jis;
} iconv_table_alias_t;

#include "iconv_tables.inc"

enum {
    ICONV_ENC_UTF8 = 0,
    ICONV_ENC_ASCII,
    ICONV_ENC_SJIS,
    ICONV_ENC_ISO2022JP,
    ICONV_ENC_EUCJP,
    ICONV_ENC_UTF16LE,
    ICONV_ENC_UTF16BE
};

enum {
    ICONV_SRC_ISO_ASCII = 0,
    ICONV_SRC_ISO_JIS1978,
    ICONV_SRC_ISO_JIS1990,
    ICONV_SRC_ISO_ROMAN
};

enum {
    ICONV_DST_ISO_ASCII = 0,
    ICONV_DST_ISO_JIS1990,
    ICONV_DST_ISO_ROMAN
};

typedef struct {
    uint16_t *fwd; // 94x94: JIS 行桁 -> Unicode（0 = 未対応）
    uint32_t *rev; // 並べ替えた (Unicode << 16) | JIS 行桁
    int rev_n;
} iconv_jis_t;

struct __tag_iconv_t {
    int src_enc;
    int dst_enc;
    bool src_started; // UTF-16 の先頭 BOM を見終えた
    int src_iso;
    int dst_iso;
    iconv_jis_t *jis[3]; // 0 = JIS X 0208:1990, 1 = 1978, 2 = JIS X 0212
};

static int iconv_b64_value(uint8_t c) {
    if (((c >= 'A') && (c <= 'Z')))
        return (int)(c - 'A');
    if (((c >= 'a') && (c <= 'z')))
        return (((int)(c - 'a') + 26));
    if (((c >= '0') && (c <= '9')))
        return (((int)(c - '0') + 52));
    if ((c == '+'))
        return 62;
    if ((c == '/'))
        return 63;
    return -1;
}

static uint8_t *iconv_b64_decode(const iconv_table_blob_t *blob,
                                 size_t *out_len) {
    size_t total = 0;
    for (int i = 0; (i < blob->nlines); (i++))
        total += strlen(blob->lines[i]);
    if ((total < 4u))
        return NULL;
    size_t cap = (((((total + 3u) / 4u) * 3u) + 4u));
    uint8_t *out = (uint8_t *)malloc(cap);
    if ((!out))
        return NULL;
    int q[4];
    int qn = 0;
    int pad = 0;
    size_t n = 0;
    bool stopped = false;
    for (int i = 0; ((i < blob->nlines) && (!stopped)); (i++)) {
        const char *p = blob->lines[i];
        while (((*p) && (!stopped))) {
            uint8_t c = (uint8_t)(*(p++));
            if (((((c == ' ') || (c == '\t')) || (c == '\n')) || (c == '\r')))
                continue;
            int v;
            if ((c == '=')) {
                v = 0;
                pad++;
            } else {
                if ((pad > 0)) {
                    free(out);
                    return NULL;
                }
                v = iconv_b64_value(c);
                if ((v < 0)) {
                    free(out);
                    return NULL;
                }
            }
            q[(qn++)] = v;
            if ((qn == 4)) {
                if ((pad > 2)) {
                    free(out);
                    return NULL;
                }
                out[(n++)] = (uint8_t)((q[0] << 2) | (q[1] >> 4));
                if ((pad < 2))
                    out[(n++)] = (uint8_t)(((q[1] & 15) << 4) | (q[2] >> 2));
                if ((pad < 1))
                    out[(n++)] = (uint8_t)(((q[2] & 3) << 6) | q[3]);
                qn = 0;
                if ((pad > 0))
                    stopped = true;
                pad = 0;
            }
        }
    }
    if ((qn != 0)) {
        free(out);
        return NULL;
    }
    *out_len = n;
    return out;
}

static bool iconv_parse_delta(const iconv_table_blob_t *blob,
                              uint16_t *fwd) {
    size_t raw_len = 0;
    uint8_t *raw = iconv_b64_decode(blob, (&raw_len));
    if ((!raw))
        return false;
    size_t pos = 0;
    int32_t prev = 0;
    bool ok = true;
    for (size_t i = 0; ((i < ICONV_JIS_CELLS) && ok); (i++)) {
        if ((pos >= raw_len)) {
            ok = false;
            break;
        }
        if ((raw[pos] == 0u)) {
            pos++;
            fwd[i] = 0u;
            continue;
        }
        uint32_t zz = 0;
        unsigned shift = 0;
        bool done = false;
        while ((!done)) {
            if (((pos >= raw_len) || (shift > 28u))) {
                ok = false;
                break;
            }
            uint8_t b = raw[(pos++)];
            zz |= (((uint32_t)(b & 0x7Fu) << shift));
            if (((b & 0x80u) == 0u))
                done = true;
            else
                shift += 7u;
        }
        if ((!ok))
            break;
        int32_t delta;
        if (((zz & 1u) != 0u))
            delta = (-((int32_t)((zz + 1u) >> 1)));
        else
            delta = (int32_t)(zz >> 1);
        prev += delta;
        if (((prev <= 0) || (prev > 0xFFFF))) {
            ok = false;
            break;
        }
        fwd[i] = (uint16_t)prev;
    }
    free(raw);
    return ((ok && (pos <= raw_len)));
}

static iconv_jis_t *iconv_jis_get(iconv_t h, int id) {
    if (((id < 0) || (id >= 3)))
        return NULL;
    if (h->jis[id])
        return h->jis[id];
    iconv_jis_t *t = (iconv_jis_t *)calloc(1u, sizeof(*t));
    if ((!t))
        return NULL;
    t->fwd = (uint16_t *)malloc(((size_t)ICONV_JIS_CELLS * sizeof(uint16_t)));
    if ((!t->fwd)) {
        free(t);
        return NULL;
    }
    if ((!iconv_parse_delta((&k_iconv_table_blobs[id]), t->fwd))) {
        free(t->fwd);
        free(t);
        return NULL;
    }
    h->jis[id] = t;
    return t;
}

static int iconv_cmp_u32(const void *a, const void *b) {
    const uint32_t x = (*(const uint32_t *)a);
    const uint32_t y = (*(const uint32_t *)b);
    if ((x < y))
        return -1;
    if ((x > y))
        return 1;
    return 0;
}

static int iconv_jis_reverse(iconv_t h, int id, uint32_t cp,
                             uint16_t *jis_out) {
    if ((cp > 0xFFFFu))
        return 0;
    iconv_jis_t *t = iconv_jis_get(h, id);
    if ((!t))
        return -1;
    if ((!t->rev)) {
        int n = 0;
        for (size_t i = 0; (i < ICONV_JIS_CELLS); (i++))
            if (t->fwd[i])
                n++;
        size_t na = ((sizeof(k_iconv_table_aliases) /
                    sizeof(k_iconv_table_aliases[0])));
        for (size_t i = 0; (i < na); (i++))
            if ((k_iconv_table_aliases[i].table == (uint8_t)id))
                n++;
        if ((n <= 0))
            return 0;
        uint32_t *pairs = (uint32_t *)malloc(((size_t)n * sizeof(uint32_t)));
        if ((!pairs))
            return -1;
        int k = 0;
        for (size_t i = 0; (i < ICONV_JIS_CELLS); (i++)) {
            uint16_t u = t->fwd[i];
            if ((!u))
                continue;
            uint32_t row = (((uint32_t)(i / ICONV_JIS_DIM) + 0x21u));
            uint32_t col = (((uint32_t)(i % ICONV_JIS_DIM) + 0x21u));
            pairs[(k++)] = ((((uint32_t)u << 16) | ((row << 8) | col)));
        }
        for (size_t i = 0; (i < na); (i++)) {
            if ((k_iconv_table_aliases[i].table != (uint8_t)id))
                continue;
            pairs[(k++)] = ((((uint32_t)k_iconv_table_aliases[i].ucs << 16) |
                         (uint32_t)k_iconv_table_aliases[i].jis));
        }
        qsort(pairs, (size_t)k, sizeof(uint32_t), iconv_cmp_u32);
        int w = 0;
        for (int i = 0; (i < k); (i++)) {
            if (((w > 0) && ((pairs[(w - 1)] >> 16) == (pairs[i] >> 16))))
                continue;
            pairs[(w++)] = pairs[i];
        }
        t->rev = pairs;
        t->rev_n = w;
    }
    int lo = 0;
    int hi = ((t->rev_n - 1));
    while ((lo <= hi)) {
        int mid = (((lo + hi) / 2));
        uint32_t u = ((t->rev[mid] >> 16));
        if ((u == cp)) {
            *jis_out = (uint16_t)(t->rev[mid] & 0xFFFFu);
            return 1;
        }
        if ((u < cp))
            lo = ((mid + 1));
        else
            hi = ((mid - 1));
    }
    return 0;
}

static uint16_t iconv_jis_forward(iconv_t h, int id, unsigned row,
                                  unsigned col, bool *oom) {
    if (((((row < 0x21u) || (row > 0x7Eu)) || (col < 0x21u)) || (col > 0x7Eu)))
        return 0u;
    iconv_jis_t *t = iconv_jis_get(h, id);
    if ((!t)) {
        *oom = true;
        return 0u;
    }
    size_t idx = ((((size_t)(row - 0x21u) * ICONV_JIS_DIM) +
                 (size_t)(col - 0x21u)));
    return t->fwd[idx];
}

static int iconv_enc_find(const char *name) {
    if (((!name) || (!name[0])))
        return -1;
    char norm[48];
    int n = 0;
    for (const char *p = name; (*p); (p++)) {
        if (((p[0] == '/') && (p[1] == '/')))
            break;
        uint8_t c = (uint8_t)(*p);
        if (((c == '-') || (c == '_')))
            continue;
        if (((c >= 'a') && (c <= 'z')))
            c = (uint8_t)(c - 32u);
        if ((((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')))) {
            if ((n >= ((int)sizeof(norm) - 1)))
                return -1;
            norm[(n++)] = (char)c;
        } else {
            return -1;
        }
    }
    if ((n == 0))
        return -1;
    norm[n] = '\0';
    if (((strcmp(norm, "UTF8") == 0) || (strcmp(norm, "CSUTF8") == 0)))
        return ICONV_ENC_UTF8;
    if (((strcmp(norm, "ASCII") == 0) || (strcmp(norm, "USASCII") == 0)))
        return ICONV_ENC_ASCII;
    if (((strcmp(norm, "ISO646US") == 0) || (strcmp(norm, "ISOIR6") == 0)))
        return ICONV_ENC_ASCII;
    if (((strcmp(norm, "ANSIX341968") == 0) ||
         (strcmp(norm, "CSASCII") == 0)))
        return ICONV_ENC_ASCII;
    if ((strcmp(norm, "646") == 0))
        return ICONV_ENC_ASCII;
    if (((((strcmp(norm, "SHIFTJIS") == 0) || (strcmp(norm, "SJIS") == 0)) ||
        (strcmp(norm, "MSKANJI") == 0)) ||
        (strcmp(norm, "CSSHIFTJIS") == 0)))
        return ICONV_ENC_SJIS;
    if (((strcmp(norm, "ISO2022JP") == 0) ||
        (strcmp(norm, "CSISO2022JP") == 0)))
        return ICONV_ENC_ISO2022JP;
    if (((((strcmp(norm, "EUCJP") == 0) ||
        (strcmp(norm, "CSEUCPKDFMTJAPANESE") == 0)) ||
        (strcmp(norm, "IBMEUCJP") == 0)) || (strcmp(norm, "XEUCJP") == 0)))
        return ICONV_ENC_EUCJP;
    if ((((strcmp(norm, "UTF16LE") == 0) || (strcmp(norm, "UCS2LE") == 0)) ||
        (strcmp(norm, "UNICODELITTLE") == 0)))
        return ICONV_ENC_UTF16LE;
    if (((((((strcmp(norm, "UTF16BE") == 0) || (strcmp(norm, "UCS2BE") == 0)) ||
        (strcmp(norm, "CSUNICODE") == 0)) ||
        (strcmp(norm, "CSUNICODE11") == 0)) ||
        (strcmp(norm, "UNICODE11") == 0)) ||
        (strcmp(norm, "UNICODEBIG") == 0)))
        return ICONV_ENC_UTF16BE;
    return -1;
}

typedef enum {
    ICONV_DEC_CHAR = 0,
    ICONV_DEC_NONE,
    ICONV_DEC_INCOMPLETE,
    ICONV_DEC_ILSEQ,
    ICONV_DEC_NOMEM
} iconv_dec_t;

typedef enum {
    ICONV_ENC_OK = 0,
    ICONV_ENC_ILSEQ,
    ICONV_ENC_NOMEM
} iconv_enc_t;

static iconv_dec_t iconv_decode_utf8(const uint8_t *p, size_t len,
                                     uint32_t *cp_out, uint32_t *cons_out) {
    uint8_t b0 = p[0];
    if ((b0 < 0x80u)) {
        *cp_out = (uint32_t)b0;
        *cons_out = 1u;
        return ICONV_DEC_CHAR;
    }
    unsigned need;
    uint32_t cp;
    uint32_t min_cp;
    if (((b0 >= 0xC2u) && (b0 <= 0xDFu))) {
        need = 2u;
        cp = (uint32_t)(b0 & 0x1Fu);
        min_cp = 0x80u;
    } else if (((b0 >= 0xE0u) && (b0 <= 0xEFu))) {
        need = 3u;
        cp = (uint32_t)(b0 & 0x0Fu);
        min_cp = 0x800u;
    } else if (((b0 >= 0xF0u) && (b0 <= 0xF4u))) {
        need = 4u;
        cp = (uint32_t)(b0 & 0x07u);
        min_cp = 0x10000u;
    } else {
        return ICONV_DEC_ILSEQ;
    }
    for (unsigned i = 1u; ((i < need) && (i < len)); (i++)) {
        uint8_t b = p[i];
        if (((b & 0xC0u) != 0x80u))
            return ICONV_DEC_ILSEQ;
        cp = (((cp << 6) | (uint32_t)(b & 0x3Fu)));
    }
    if ((len < need))
        return ICONV_DEC_INCOMPLETE;
    if ((((cp < min_cp) || (cp > 0x10FFFFu)) ||
        ((cp >= 0xD800u) && (cp <= 0xDFFFu))))
        return ICONV_DEC_ILSEQ;
    *cp_out = cp;
    *cons_out = need;
    return ICONV_DEC_CHAR;
}

static iconv_dec_t iconv_decode_one(iconv_t h, const uint8_t **pp,
                                    size_t *plen, uint32_t *cp_out) {
    const uint8_t *p = (*pp);
    size_t len = (*plen);
    if ((len == 0u))
        return ICONV_DEC_INCOMPLETE;
    switch (h->src_enc) {
    case ICONV_ENC_ASCII:
        if ((p[0] >= 0x80u))
            return ICONV_DEC_ILSEQ;
        *cp_out = (uint32_t)p[0];
        *pp = ((p + 1));
        *plen = ((len - 1u));
        return ICONV_DEC_CHAR;
    case ICONV_ENC_UTF8: {
        uint32_t cp = 0;
        uint32_t cons = 0;
        iconv_dec_t r = iconv_decode_utf8(p, len, (&cp), (&cons));
        if ((r != ICONV_DEC_CHAR))
            return r;
        *cp_out = cp;
        *pp = ((p + cons));
        *plen = ((len - cons));
        return ICONV_DEC_CHAR;
    }
    case ICONV_ENC_UTF16LE:
    case ICONV_ENC_UTF16BE: {
        bool le = ((h->src_enc == ICONV_ENC_UTF16LE));
        bool started = h->src_started;
        if ((!started)) {
            if ((len < 2u))
                return ICONV_DEC_INCOMPLETE;
            if ((((p[0] == 0xFEu) && (p[1] == 0xFFu)) ||
                ((p[0] == 0xFFu) && (p[1] == 0xFEu)))) {
                p += 2;
                len -= 2u;
                started = true;
                if ((len == 0u)) {
                    h->src_started = true;
                    *pp = p;
                    *plen = 0u;
                    return ICONV_DEC_NONE;
                }
            } else {
                started = true;
            }
        }
        if ((len < 2u))
            return ICONV_DEC_INCOMPLETE;
        uint32_t u0;
        if (le)
            u0 = (((uint32_t)p[0] | ((uint32_t)p[1] << 8)));
        else
            u0 = ((((uint32_t)p[0] << 8) | (uint32_t)p[1]));
        uint32_t cp;
        uint32_t cons = 2u;
        if (((u0 >= 0xD800u) && (u0 <= 0xDBFFu))) {
            if ((len < 4u))
                return ICONV_DEC_INCOMPLETE;
            uint32_t u1;
            if (le)
                u1 = (((uint32_t)p[2] | ((uint32_t)p[3] << 8)));
            else
                u1 = ((((uint32_t)p[2] << 8) | (uint32_t)p[3]));
            if (((u1 < 0xDC00u) || (u1 > 0xDFFFu)))
                return ICONV_DEC_ILSEQ;
            cp = ((0x10000u + (((u0 - 0xD800u) << 10) + (u1 - 0xDC00u))));
            cons = 4u;
        } else if (((u0 >= 0xDC00u) && (u0 <= 0xDFFFu))) {
            return ICONV_DEC_ILSEQ;
        } else {
            cp = u0;
        }
        h->src_started = true;
        *cp_out = cp;
        *pp = ((p + cons));
        *plen = ((len - cons));
        return ICONV_DEC_CHAR;
    }
    case ICONV_ENC_SJIS: {
        uint8_t b0 = p[0];
        if ((b0 < 0x80u)) {
            if ((b0 == 0x5Cu))
                *cp_out = 0x00A5u;
            else if ((b0 == 0x7Eu))
                *cp_out = 0x203Eu;
            else
                *cp_out = (uint32_t)b0;
            *pp = ((p + 1));
            *plen = ((len - 1u));
            return ICONV_DEC_CHAR;
        }
        if (((b0 >= 0xA1u) && (b0 <= 0xDFu))) {
            *cp_out = ((0xFF61u + (uint32_t)(b0 - 0xA1u)));
            *pp = ((p + 1));
            *plen = ((len - 1u));
            return ICONV_DEC_CHAR;
        }
        if ((!(((b0 >= 0x81u) && (b0 <= 0x9Fu)) ||
              ((b0 >= 0xE0u) && (b0 <= 0xFCu)))))
            return ICONV_DEC_ILSEQ;
        if ((len < 2u))
            return ICONV_DEC_INCOMPLETE;
        uint8_t b1 = p[1];
        if ((!(((b1 >= 0x40u) && (b1 <= 0x7Eu)) ||
              ((b1 >= 0x80u) && (b1 <= 0xFCu)))))
            return ICONV_DEC_ILSEQ;
        uint32_t row;
        if ((b0 >= 0xE0u))
            row = (((uint32_t)b0 - 0xC1u));
        else
            row = (((uint32_t)b0 - 0x81u));
        row = (((row * 2u) + 0x21u));
        uint32_t col = (((uint32_t)b1 - 0x1Fu));
        if ((col >= 0x61u))
            col -= 1u;
        if ((col > 0x7Eu)) {
            row += 1u;
            col -= 0x5Eu;
        }
        if (((((row < 0x21u) || (row > 0x7Eu)) || (col < 0x21u)) ||
            (col > 0x7Eu)))
            return ICONV_DEC_ILSEQ;
        bool oom = false;
        uint16_t u = iconv_jis_forward(h, 0, row, col, (&oom));
        if (oom)
            return ICONV_DEC_NOMEM;
        if ((u == 0u))
            return ICONV_DEC_ILSEQ;
        *cp_out = (uint32_t)u;
        *pp = ((p + 2));
        *plen = ((len - 2u));
        return ICONV_DEC_CHAR;
    }
    case ICONV_ENC_EUCJP: {
        uint8_t b0 = p[0];
        if ((b0 < 0x80u)) {
            if ((b0 == 0x5Cu))
                *cp_out = 0x00A5u;
            else if ((b0 == 0x7Eu))
                *cp_out = 0x203Eu;
            else
                *cp_out = (uint32_t)b0;
            *pp = ((p + 1));
            *plen = ((len - 1u));
            return ICONV_DEC_CHAR;
        }
        if ((b0 == 0x8Eu)) {
            if ((len < 2u))
                return ICONV_DEC_INCOMPLETE;
            uint8_t b1 = p[1];
            if (((b1 < 0xA1u) || (b1 > 0xDFu)))
                return ICONV_DEC_ILSEQ;
            *cp_out = ((0xFF61u + (uint32_t)(b1 - 0xA1u)));
            *pp = ((p + 2));
            *plen = ((len - 2u));
            return ICONV_DEC_CHAR;
        }
        if ((b0 == 0x8Fu)) {
            if ((len < 3u))
                return ICONV_DEC_INCOMPLETE;
            uint8_t b1 = p[1];
            uint8_t b2 = p[2];
            if (((((b1 < 0xA1u) || (b1 > 0xFEu)) || (b2 < 0xA1u)) ||
                (b2 > 0xFEu)))
                return ICONV_DEC_ILSEQ;
            bool oom = false;
            uint16_t u = iconv_jis_forward(h, 2, ((unsigned)b1 - 0x80u),
                                           ((unsigned)b2 - 0x80u), (&oom));
            if (oom)
                return ICONV_DEC_NOMEM;
            if ((u == 0u))
                return ICONV_DEC_ILSEQ;
            *cp_out = (uint32_t)u;
            *pp = ((p + 3));
            *plen = ((len - 3u));
            return ICONV_DEC_CHAR;
        }
        if (((b0 >= 0xA1u) && (b0 <= 0xFEu))) {
            if ((len < 2u))
                return ICONV_DEC_INCOMPLETE;
            uint8_t b1 = p[1];
            if (((b1 < 0xA1u) || (b1 > 0xFEu)))
                return ICONV_DEC_ILSEQ;
            bool oom = false;
            uint16_t u = iconv_jis_forward(h, 0, ((unsigned)b0 - 0x80u),
                                           ((unsigned)b1 - 0x80u), (&oom));
            if (oom)
                return ICONV_DEC_NOMEM;
            if ((u == 0u))
                return ICONV_DEC_ILSEQ;
            *cp_out = (uint32_t)u;
            *pp = ((p + 2));
            *plen = ((len - 2u));
            return ICONV_DEC_CHAR;
        }
        return ICONV_DEC_ILSEQ;
    }
    case ICONV_ENC_ISO2022JP: {
        int mode = h->src_iso;
        while ((len > 0u)) {
            uint8_t b = p[0];
            if ((b == 0x1Bu)) {
                if ((len < 2u))
                    return ICONV_DEC_INCOMPLETE;
                uint8_t b1 = p[1];
                if ((b1 == '(')) {
                    if ((len < 3u))
                        return ICONV_DEC_INCOMPLETE;
                    uint8_t b2 = p[2];
                    if ((b2 == 'B'))
                        mode = ICONV_SRC_ISO_ASCII;
                    else if ((b2 == 'J'))
                        mode = ICONV_SRC_ISO_ROMAN;
                    else
                        return ICONV_DEC_ILSEQ;
                    p += 3;
                    len -= 3u;
                    if ((len == 0u)) {
                        h->src_iso = mode;
                        *pp = p;
                        *plen = 0u;
                        return ICONV_DEC_NONE;
                    }
                    continue;
                }
                if ((b1 == '$')) {
                    if ((len < 3u))
                        return ICONV_DEC_INCOMPLETE;
                    uint8_t b2 = p[2];
                    if ((b2 == '@'))
                        mode = ICONV_SRC_ISO_JIS1978;
                    else if ((b2 == 'B'))
                        mode = ICONV_SRC_ISO_JIS1990;
                    else
                        return ICONV_DEC_ILSEQ;
                    p += 3;
                    len -= 3u;
                    if ((len == 0u)) {
                        h->src_iso = mode;
                        *pp = p;
                        *plen = 0u;
                        return ICONV_DEC_NONE;
                    }
                    continue;
                }
                return ICONV_DEC_ILSEQ;
            }
            if ((mode == ICONV_SRC_ISO_ASCII)) {
                if ((b >= 0x80u))
                    return ICONV_DEC_ILSEQ;
                *cp_out = (uint32_t)b;
                p++;
                len--;
                h->src_iso = mode;
                *pp = p;
                *plen = len;
                return ICONV_DEC_CHAR;
            }
            if ((mode == ICONV_SRC_ISO_ROMAN)) {
                if ((b >= 0x80u))
                    return ICONV_DEC_ILSEQ;
                if ((b == 0x5Cu))
                    *cp_out = 0x00A5u;
                else if ((b == 0x7Eu))
                    *cp_out = 0x203Eu;
                else
                    *cp_out = (uint32_t)b;
                p++;
                len--;
                h->src_iso = mode;
                *pp = p;
                *plen = len;
                return ICONV_DEC_CHAR;
            }
            if (((b <= 0x20u) || (b == 0x7Fu))) {
                *cp_out = (uint32_t)b;
                p++;
                len--;
                h->src_iso = mode;
                *pp = p;
                *plen = len;
                return ICONV_DEC_CHAR;
            }
            if (((b < 0x21u) || (b > 0x7Eu)))
                return ICONV_DEC_ILSEQ;
            if ((len < 2u))
                return ICONV_DEC_INCOMPLETE;
            uint8_t b1 = p[1];
            if (((b1 < 0x21u) || (b1 > 0x7Eu)))
                return ICONV_DEC_ILSEQ;
            bool oom = false;
            int tid = (((mode == ICONV_SRC_ISO_JIS1978) ? 1 : 0));
            uint16_t u = iconv_jis_forward(h, tid, b, b1, (&oom));
            if (oom)
                return ICONV_DEC_NOMEM;
            if ((u == 0u))
                return ICONV_DEC_ILSEQ;
            *cp_out = (uint32_t)u;
            p += 2;
            len -= 2u;
            h->src_iso = mode;
            *pp = p;
            *plen = len;
            return ICONV_DEC_CHAR;
        }
        return ICONV_DEC_NONE;
    }
    default:
        return ICONV_DEC_ILSEQ;
    }
}

static void iconv_put16(uint8_t *p, uint32_t v, bool le) {
    if (le) {
        p[0] = (uint8_t)(v & 0xFFu);
        p[1] = (uint8_t)((v >> 8) & 0xFFu);
    } else {
        p[0] = (uint8_t)((v >> 8) & 0xFFu);
        p[1] = (uint8_t)(v & 0xFFu);
    }
}

static iconv_enc_t iconv_encode_one(iconv_t h, uint32_t cp, uint8_t *tmp,
                                    size_t *out_n) {
    switch (h->dst_enc) {
    case ICONV_ENC_ASCII:
        if ((cp >= 0x80u))
            return ICONV_ENC_ILSEQ;
        tmp[0] = (uint8_t)cp;
        *out_n = 1u;
        return ICONV_ENC_OK;
    case ICONV_ENC_UTF8:
        if ((cp < 0x80u)) {
            tmp[0] = (uint8_t)cp;
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        if ((cp < 0x800u)) {
            tmp[0] = (uint8_t)(0xC0u | (cp >> 6));
            tmp[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
            *out_n = 2u;
            return ICONV_ENC_OK;
        }
        if (((cp >= 0xD800u) && (cp <= 0xDFFFu)))
            return ICONV_ENC_ILSEQ;
        if ((cp > 0x10FFFFu))
            return ICONV_ENC_ILSEQ;
        if ((cp < 0x10000u)) {
            tmp[0] = (uint8_t)(0xE0u | (cp >> 12));
            tmp[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            tmp[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
            *out_n = 3u;
            return ICONV_ENC_OK;
        }
        tmp[0] = (uint8_t)(0xF0u | (cp >> 18));
        tmp[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        tmp[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        tmp[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
        *out_n = 4u;
        return ICONV_ENC_OK;
    case ICONV_ENC_UTF16LE:
    case ICONV_ENC_UTF16BE: {
        bool le = ((h->dst_enc == ICONV_ENC_UTF16LE));
        if (((cp > 0x10FFFFu) || ((cp >= 0xD800u) && (cp <= 0xDFFFu))))
            return ICONV_ENC_ILSEQ;
        if ((cp <= 0xFFFFu)) {
            iconv_put16(tmp, cp, le);
            *out_n = 2u;
            return ICONV_ENC_OK;
        }
        uint32_t v = ((cp - 0x10000u));
        uint32_t hi = ((0xD800u + (v >> 10)));
        uint32_t lo = ((0xDC00u + (v & 0x3FFu)));
        iconv_put16(tmp, hi, le);
        iconv_put16((tmp + 2), lo, le);
        *out_n = 4u;
        return ICONV_ENC_OK;
    }
    case ICONV_ENC_SJIS: {
        if ((cp < 0x80u)) {
            tmp[0] = (uint8_t)cp;
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        if ((cp == 0x00A5u)) {
            tmp[0] = 0x5Cu;
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        if ((cp == 0x203Eu)) {
            tmp[0] = 0x7Eu;
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        if (((cp >= 0xFF61u) && (cp <= 0xFF9Fu))) {
            tmp[0] = (uint8_t)(0xA1u + (cp - 0xFF61u));
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        uint16_t jis = 0;
        int r = iconv_jis_reverse(h, 0, cp, (&jis));
        if ((r < 0))
            return ICONV_ENC_NOMEM;
        if ((r == 0))
            return ICONV_ENC_ILSEQ;
        uint32_t row = (uint32_t)(jis >> 8);
        uint32_t col = (uint32_t)(jis & 0xFFu);
        uint32_t offset = (((row < 0x5Fu) ? 0x81u : 0xC1u));
        uint32_t rr = ((row - 0x21u));
        uint32_t cc = ((col - 0x21u));
        if (((rr & 1u) == 0u)) {
            cc += 0x40u;
            if ((cc >= 0x7Fu))
                cc += 1u;
        } else {
            cc += 0x9Fu;
        }
        tmp[0] = (uint8_t)((rr / 2u) + offset);
        tmp[1] = (uint8_t)cc;
        *out_n = 2u;
        return ICONV_ENC_OK;
    }
    case ICONV_ENC_EUCJP: {
        if ((cp < 0x80u)) {
            tmp[0] = (uint8_t)cp;
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        if ((cp == 0x00A5u)) {
            tmp[0] = 0x5Cu;
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        if ((cp == 0x203Eu)) {
            tmp[0] = 0x7Eu;
            *out_n = 1u;
            return ICONV_ENC_OK;
        }
        if (((cp >= 0xFF61u) && (cp <= 0xFF9Fu))) {
            tmp[0] = 0x8Eu;
            tmp[1] = (uint8_t)(0xA1u + (cp - 0xFF61u));
            *out_n = 2u;
            return ICONV_ENC_OK;
        }
        uint16_t jis = 0;
        int r = iconv_jis_reverse(h, 0, cp, (&jis));
        if ((r < 0))
            return ICONV_ENC_NOMEM;
        if ((r > 0)) {
            tmp[0] = (uint8_t)(((jis >> 8) & 0xFFu) + 0x80u);
            tmp[1] = (uint8_t)((jis & 0xFFu) + 0x80u);
            *out_n = 2u;
            return ICONV_ENC_OK;
        }
        r = iconv_jis_reverse(h, 2, cp, (&jis));
        if ((r < 0))
            return ICONV_ENC_NOMEM;
        if ((r > 0)) {
            tmp[0] = 0x8Fu;
            tmp[1] = (uint8_t)(((jis >> 8) & 0xFFu) + 0x80u);
            tmp[2] = (uint8_t)((jis & 0xFFu) + 0x80u);
            *out_n = 3u;
            return ICONV_ENC_OK;
        }
        return ICONV_ENC_ILSEQ;
    }
    case ICONV_ENC_ISO2022JP: {
        int mode = h->dst_iso;
        size_t n = 0;
        if (((cp == 0x00A5u) || (cp == 0x203Eu))) {
            if ((mode != ICONV_DST_ISO_ROMAN)) {
                tmp[(n++)] = 0x1Bu;
                tmp[(n++)] = (uint8_t)'(';
                tmp[(n++)] = (uint8_t)'J';
                mode = ICONV_DST_ISO_ROMAN;
            }
            tmp[(n++)] = (((cp == 0x00A5u) ? 0x5Cu : 0x7Eu));
            h->dst_iso = mode;
            *out_n = n;
            return ICONV_ENC_OK;
        }
        if ((cp < 0x80u)) {
            if ((mode != ICONV_DST_ISO_ASCII)) {
                tmp[(n++)] = 0x1Bu;
                tmp[(n++)] = (uint8_t)'(';
                tmp[(n++)] = (uint8_t)'B';
                mode = ICONV_DST_ISO_ASCII;
            }
            tmp[(n++)] = (uint8_t)cp;
            h->dst_iso = mode;
            *out_n = n;
            return ICONV_ENC_OK;
        }
        uint16_t jis = 0;
        int r = iconv_jis_reverse(h, 0, cp, (&jis));
        if ((r < 0))
            return ICONV_ENC_NOMEM;
        if ((r == 0))
            return ICONV_ENC_ILSEQ;
        if ((mode != ICONV_DST_ISO_JIS1990)) {
            tmp[(n++)] = 0x1Bu;
            tmp[(n++)] = (uint8_t)'$';
            tmp[(n++)] = (uint8_t)'B';
            mode = ICONV_DST_ISO_JIS1990;
        }
        tmp[(n++)] = (uint8_t)(jis >> 8);
        tmp[(n++)] = (uint8_t)(jis & 0xFFu);
        h->dst_iso = mode;
        *out_n = n;
        return ICONV_ENC_OK;
    }
    default:
        return ICONV_ENC_ILSEQ;
    }
}

static void iconv_store_state(iconv_t h, char **inbuf, size_t *inbytesleft,
                              char **outbuf, size_t *outbytesleft, char *in,
                              size_t ileft, char *out, size_t oleft) {
    if (inbuf)
        *inbuf = in;
    if (inbytesleft)
        *inbytesleft = ileft;
    if (outbuf)
        *outbuf = out;
    if (outbytesleft)
        *outbytesleft = oleft;
    (void)h;
}

SGNANO_ICONV_API iconv_t iconv_open(const char *tocode,
                                    const char *fromcode) {
    int dst = iconv_enc_find(tocode);
    int src = iconv_enc_find(fromcode);
    if (((dst < 0) || (src < 0))) {
        errno = EINVAL;
        return (iconv_t)-1;
    }
    iconv_t h = (iconv_t)calloc(1u, sizeof(*h));
    if ((!h)) {
        errno = ENOMEM;
        return (iconv_t)-1;
    }
    h->src_enc = src;
    h->dst_enc = dst;
    h->src_started = false;
    h->src_iso = ICONV_SRC_ISO_ASCII;
    h->dst_iso = ICONV_DST_ISO_ASCII;
    return h;
}

SGNANO_ICONV_API size_t iconv(iconv_t cd, char **inbuf, size_t *inbytesleft,
                              char **outbuf, size_t *outbytesleft) {
    if (((!cd) || (cd == (iconv_t)-1))) {
        errno = EBADF;
        return (size_t)-1;
    }
    if (((inbuf == NULL) || ((*inbuf) == NULL))) {
        if (((outbuf != NULL) && ((*outbuf) != NULL))) {
            if ((outbytesleft == NULL)) {
                errno = EINVAL;
                return (size_t)-1;
            }
            uint8_t tmp[4];
            size_t n = 0;
            if (((cd->dst_enc == ICONV_ENC_ISO2022JP) &&
                (cd->dst_iso != ICONV_DST_ISO_ASCII))) {
                tmp[0] = 0x1Bu;
                tmp[1] = (uint8_t)'(';
                tmp[2] = (uint8_t)'B';
                n = 3u;
            }
            if ((n > (*outbytesleft))) {
                errno = E2BIG;
                return (size_t)-1;
            }
            if ((n > 0u)) {
                memcpy((*outbuf), tmp, n);
                *outbuf += n;
                *outbytesleft -= n;
            }
        }
        cd->src_started = false;
        cd->src_iso = ICONV_SRC_ISO_ASCII;
        cd->dst_iso = ICONV_DST_ISO_ASCII;
        return 0;
    }
    if (((((inbytesleft == NULL) || (outbuf == NULL)) || ((*outbuf) == NULL)) ||
        (outbytesleft == NULL))) {
        errno = EINVAL;
        return (size_t)-1;
    }
    char *in = (*inbuf);
    size_t ileft = (*inbytesleft);
    char *out = (*outbuf);
    size_t oleft = (*outbytesleft);
    while ((ileft > 0u)) {
        const uint8_t *dp = (const uint8_t *)in;
        size_t dleft = ileft;
        bool saved_started = cd->src_started;
        int saved_src_iso = cd->src_iso;
        int saved_dst_iso = cd->dst_iso;
        uint32_t cp = 0;
        iconv_dec_t dr = iconv_decode_one(cd, (&dp), (&dleft), (&cp));
        if ((dr == ICONV_DEC_NONE)) {
            in = (char *)dp;
            ileft = dleft;
            continue;
        }
        if ((dr == ICONV_DEC_INCOMPLETE)) {
            cd->src_started = saved_started;
            cd->src_iso = saved_src_iso;
            cd->dst_iso = saved_dst_iso;
            iconv_store_state(cd, inbuf, inbytesleft, outbuf, outbytesleft,
                              in, ileft, out, oleft);
            errno = EINVAL;
            return (size_t)-1;
        }
        if ((dr == ICONV_DEC_ILSEQ)) {
            cd->src_started = saved_started;
            cd->src_iso = saved_src_iso;
            cd->dst_iso = saved_dst_iso;
            iconv_store_state(cd, inbuf, inbytesleft, outbuf, outbytesleft,
                              in, ileft, out, oleft);
            errno = EILSEQ;
            return (size_t)-1;
        }
        if ((dr == ICONV_DEC_NOMEM)) {
            cd->src_started = saved_started;
            cd->src_iso = saved_src_iso;
            cd->dst_iso = saved_dst_iso;
            iconv_store_state(cd, inbuf, inbytesleft, outbuf, outbytesleft,
                              in, ileft, out, oleft);
            errno = ENOMEM;
            return (size_t)-1;
        }
        uint8_t tmp[8];
        size_t n = 0;
        iconv_enc_t er = iconv_encode_one(cd, cp, tmp, (&n));
        if ((er == ICONV_ENC_NOMEM)) {
            cd->src_started = saved_started;
            cd->src_iso = saved_src_iso;
            cd->dst_iso = saved_dst_iso;
            iconv_store_state(cd, inbuf, inbytesleft, outbuf, outbytesleft,
                              in, ileft, out, oleft);
            errno = ENOMEM;
            return (size_t)-1;
        }
        if ((er == ICONV_ENC_ILSEQ)) {
            cd->src_started = saved_started;
            cd->src_iso = saved_src_iso;
            cd->dst_iso = saved_dst_iso;
            iconv_store_state(cd, inbuf, inbytesleft, outbuf, outbytesleft,
                              in, ileft, out, oleft);
            errno = EILSEQ;
            return (size_t)-1;
        }
        if ((n > oleft)) {
            cd->src_started = saved_started;
            cd->src_iso = saved_src_iso;
            cd->dst_iso = saved_dst_iso;
            iconv_store_state(cd, inbuf, inbytesleft, outbuf, outbytesleft,
                              in, ileft, out, oleft);
            errno = E2BIG;
            return (size_t)-1;
        }
        if ((n > 0u)) {
            memcpy(out, tmp, n);
            out += n;
            oleft -= n;
        }
        in = (char *)dp;
        ileft = dleft;
    }
    iconv_store_state(cd, inbuf, inbytesleft, outbuf, outbytesleft, in, ileft,
                      out, oleft);
    return 0;
}

SGNANO_ICONV_API int iconv_close(iconv_t cd) {
    if (((!cd) || (cd == (iconv_t)-1))) {
        errno = EBADF;
        return -1;
    }
    for (int i = 0; (i < 3); (i++)) {
        if (cd->jis[i]) {
            free(cd->jis[i]->fwd);
            free(cd->jis[i]->rev);
            free(cd->jis[i]);
        }
    }
    free(cd);
    return 0;
}
