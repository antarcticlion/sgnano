// TrueType / OpenType の字の形（2026-12-01）。stb_truetype を 1 回だけ組み込む。
//
// 字の輪郭（TrueType は 2 次ベジェ、CFF は 3 次ベジェ）を gfx のパスにして、
// いまの DC の塗り（アンチエイリアスは RGB555 のときだけ混ぜる）で描く。
//
// フォントは 2 つの持ち方がある:
//  - gfx_ttf_new: ファイル全体をメモリに持つ（小さいフォント・ホスト）
//  - gfx_ttf_new_paged: ファイルを読む口を渡し、表と字を要る分だけ読む（大きいフォント）
//    小さい表（head/hhea/maxp/cmap/hmtx/loca など）だけを PSRAM に写し、glyf は字ごと、
//    CFF は stb_truetype の charstring の読み出しをページのキャッシュ越しにする。
#include "gfx/gfx_int.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_malloc(x, u) gfx_alloc((uint32_t)(x))
#define STBTT_free(p, u) gfx_free(p)
// 壊れたフォントで assert を踏まない（本体は NDEBUG。ホストの試しも同じに）
#define STBTT_assert(x) ((void)0)
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "stb/stb_truetype.h"
#pragma GCC diagnostic pop

#define TTF_PAGE 4096u       // CFF の読み出しのページ
#define TTF_SMALL_MAX (4u * 1024u * 1024u) // 小さい表の合計の上限
#define TTF_GLYPH_MAX (1u * 1024u * 1024u) // 1 字の glyf の上限

struct gfx_ttf {
    stbtt_fontinfo info;
    const uint8_t *data; // メモリに持つときの全体（paged では NULL）
    gfx_ttf_read_fn read;
    void *read_ctx;
    uint32_t size;
    int ascent, descent;
    unsigned cell_h;
    bool cff;
    const uint8_t *cmap14; // 異体字セレクタ（cmap 形式 14）の先頭。無ければ NULL
    uint32_t cmap14_len;
    const uint8_t *ivs; // インストールで作った異体字の索引（借りる）。無ければ NULL
    uint32_t ivs_size;
    gfx_ttf_t *fb; // 予備のフォント（主に無い字をここから描く。借りる）
    void (*fb_ensure)(gfx_ttf_t *self, void *ctx); // 予備を読む口（遅延）
    void *fb_ctx;
    bool fb_tried; // 予備を一度試した（無い字のたびに読みにいかない）
    // paged のときの小さい表と、字の作業場
    uint8_t *small;
    uint32_t small_size;
    uint8_t *glyph;
    uint32_t glyph_cap;
    // CFF の読み出しのページ
    uint8_t cache[TTF_PAGE];
    uint32_t cache_base;
    bool cache_ok;
    gfx_path_t *path; // 1 字ぶんの作業場（使い回す）
};

static uint16_t ttf_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static uint32_t ttf_u32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
            ((uint32_t)p[2] << 8)) | p[3]));
}
static uint32_t ttf_u24(const uint8_t *p) {
    return (((((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8)) | p[2]));
}

// cmap 形式 14（異体字セレクタ）を探す。base は小さい表を詰め直した SFNT。
static void ttf_find_cmap14(gfx_ttf_t *t, const uint8_t *base, uint32_t size,
                            uint32_t fontstart) {
    t->cmap14 = NULL;
    t->cmap14_len = 0;
    if ((((!base) || (fontstart > size)) || ((size - fontstart) < 12u)))
        return;
    const uint8_t *fb = ((base + fontstart)); // 表の位置はフォントの先頭から数える
    const uint32_t fsz = ((size - fontstart));
    const unsigned nt = ttf_u16((fb + 4u));
    if ((((!nt) || (nt > 512u)) || ((12u + (nt * 16u)) > fsz)))
        return;
    for (unsigned i = 0; (i < nt); (i++)) {
        const uint8_t *r = (((fb + 12u) + (i * 16u)));
        if ((ttf_u32(r) != 0x636D6170u)) // 'cmap'
            continue;
        // 【2026-12-05、監査 M2-16】表のオフセットはファイルの頭から数える（TTC の 2 つ目以降の
        // 書体でフォントの頭を 2 度足していた）
        const uint32_t off = ttf_u32((r + 8)), len = ttf_u32((r + 12));
        if ((((off > size) || (len > (size - off))) || (len < 4u)))
            return;
        const uint8_t *c = ((base + off));
        const unsigned nsub = ttf_u16((c + 2u));
        if (((4u + (nsub * 8u)) > len))
            return;
        for (unsigned k = 0; (k < nsub); (k++)) {
            const uint32_t so = ttf_u32((((c + 4u) + (k * 8u)) + 4u));
            if (((so > len) || ((len - so) < 6u))) // 足し算の溢れを避ける（監査 M2-16）
                continue;
            if ((ttf_u16((c + so)) != 14u))
                continue;
            const uint32_t sl = ttf_u32(((c + so) + 2u));
            if (((sl >= 10u) && (sl <= (len - so)))) {
                t->cmap14 = ((c + so));
                t->cmap14_len = sl;
            }
            return;
        }
        return;
    }
}

// ---- 異体字の索引（2026-12-01。フォントのインストールで作る）----
// 形は gfx.h の説明。数はすべて下位バイトから。
static uint32_t ivs_rd16(const uint8_t *p) {
    return (((uint32_t)p[0] | ((uint32_t)p[1] << 8)));
}
static uint32_t ivs_rd32(const uint8_t *p) {
    return ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) |
            (((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))));
}
static void ivs_wr16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void ivs_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

typedef struct {
    uint32_t base, vs;
    uint32_t glyph;
} ivs_rec_t;

static int ivs_cmp(const void *a, const void *b) {
    const ivs_rec_t *x = a, *y = b;
    if ((x->base < y->base))
        return -1;
    if ((x->base > y->base))
        return 1;
    if ((x->vs < y->vs))
        return -1;
    if ((x->vs > y->vs))
        return 1;
    return 0;
}

typedef void (*ivs_scan_fn)(void *u, uint32_t base, uint32_t vs, uint32_t glyph);

// cmap 形式 14 の異体字（既定でない字形）を 1 つずつ。戻り値は数。
static uint32_t ivs_cmap_scan(const gfx_ttf_t *t, ivs_scan_fn fn, void *u) {
    const uint8_t *c = t->cmap14;
    const uint32_t len = t->cmap14_len;
    if (((!c) || (len < 10u)))
        return 0;
    const uint32_t n = ttf_u32((c + 6u));
    uint32_t total = 0;
    for (uint32_t i = 0; (i < n); (i++)) {
        const uint32_t ro = ((10u + (i * 11u)));
        if ((((uint64_t)ro + 11u) > len))
            break;
        const uint8_t *r = ((c + ro));
        const uint32_t nd = ttf_u32((r + 7u));
        if (((!nd) || (((uint64_t)nd + 4u) > len)))
            continue;
        const uint32_t cnt = ttf_u32((c + nd));
        if (((((uint64_t)nd + 4u) + ((uint64_t)cnt * 5u)) > len))
            continue;
        const uint8_t *m = (((c + nd) + 4u));
        const uint32_t vs = ttf_u24(r);
        for (uint32_t k = 0; (k < cnt); (k++)) {
            const uint32_t base = ttf_u24((m + (k * 5u)));
            const uint32_t g = ttf_u16(((m + (k * 5u)) + 3u));
            if (fn)
                fn(u, base, vs, g);
            total++;
        }
    }
    return total;
}

// 索引から (基底字, セレクタ) の glyph。無ければ 0。
static int ivs_find(const gfx_ttf_t *t, uint32_t cp, uint32_t vs) {
    const uint8_t *d = t->ivs;
    if (((!d) || (t->ivs_size < 40u)))
        return 0;
    const uint32_t nb = ivs_rd32((d + 12u));
    const uint32_t bo = ivs_rd32((d + 20u));
    const uint32_t vo = ivs_rd32((d + 24u));
    uint32_t lo = 0, hi = nb;
    while ((lo < hi)) {
        const uint32_t mid = (((lo + hi) / 2u));
        const uint32_t v = ivs_rd32(((d + bo) + (mid * 12u)));
        if ((v < cp))
            lo = ((mid + 1u));
        else
            hi = mid;
    }
    if ((lo >= nb))
        return 0;
    const uint8_t *r = (((d + bo) + (lo * 12u)));
    if ((ivs_rd32(r) != cp))
        return 0;
    const uint32_t first = ivs_rd32((r + 4u));
    const uint32_t cnt = ivs_rd16((r + 8u));
    for (uint32_t k = 0; (k < cnt); (k++)) {
        const uint8_t *v = (((d + vo) + ((first + k) * 8u)));
        if ((ivs_rd32(v) == vs))
            return (int)ivs_rd16((v + 4u));
    }
    return 0;
}

// 基底字 cp と異体字セレクタ vs の glyph ID。無ければ 0（基底字を使う）。
// インストール済みなら索引、まだなら cmap 形式 14 を見る。
static int ttf_variant(const gfx_ttf_t *t, uint32_t cp, uint32_t vs) {
    if (t->ivs)
        return ivs_find(t, cp, vs);
    const uint8_t *c = t->cmap14;
    const uint32_t len = t->cmap14_len;
    if (((!c) || (len < 10u)))
        return 0;
    const uint32_t n = ttf_u32((c + 6u));
    for (uint32_t i = 0; (i < n); (i++)) {
        const uint32_t ro = ((10u + (i * 11u)));
        if ((((uint64_t)ro + 11u) > len))
            break;
        const uint8_t *r = ((c + ro));
        if ((ttf_u24(r) != vs))
            continue;
        const uint32_t nd = ttf_u32((r + 7u));
        if (((!nd) || (((uint64_t)nd + 4u) > len)))
            return 0;
        const uint32_t cnt = ttf_u32((c + nd));
        const uint8_t *m = (((c + nd) + 4u));
        if (((((uint64_t)nd + 4u) + ((uint64_t)cnt * 5u)) > len))
            return 0;
        uint32_t lo = 0, hi = cnt;
        while ((lo < hi)) {
            const uint32_t mid = (((lo + hi) / 2u));
            const uint32_t v = ttf_u24((m + (mid * 5u)));
            if ((v < cp))
                lo = ((mid + 1u));
            else
                hi = mid;
        }
        if (((lo < cnt) && (ttf_u24((m + (lo * 5u))) == cp)))
            return (int)ttf_u16(((m + (lo * 5u)) + 3u));
        return 0; // 既定の UVS は基底字のまま
    }
    return 0;
}

typedef struct {
    ivs_rec_t *rec;
    uint32_t n, cap;
} ivs_fill_t;

static void ivs_fill(void *u, uint32_t base, uint32_t vs, uint32_t glyph) {
    ivs_fill_t *f = u;
    if ((f->n < f->cap)) {
        f->rec[f->n].base = base;
        f->rec[f->n].vs = vs;
        f->rec[f->n].glyph = glyph;
        f->n++;
    }
}

uint32_t gfx_ttf_ivs_count(const gfx_ttf_t *t) {
    return (((t) ? ivs_cmap_scan(t, NULL, NULL) : 0u));
}

// 索引の CRC32（IEEE）。36..39 の CRC 欄は 0 とみなして数える。
// SGNIVS02 の索引だけこの CRC を検査する（SGNIVS01 は CRC なし）。
static uint32_t ivs_crc32(const uint8_t *p, uint32_t n) {
    static const uint32_t nib[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu};
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; (i < n); (i++)) {
        uint8_t b = ((((i >= 36u) && (i < 40u)) ? 0u : p[i]));
        crc ^= b;
        crc = (((crc >> 4) ^ nib[(crc & 0xFu)]));
        crc = (((crc >> 4) ^ nib[(crc & 0xFu)]));
    }
    return (~crc);
}

uint8_t *gfx_ttf_ivs_build(const gfx_ttf_t *t, uint32_t font_size,
                           uint32_t font_mtime, uint32_t *size) {
    if (size)
        *size = 0;
    if ((!t))
        return NULL;
    const uint32_t total = ivs_cmap_scan(t, NULL, NULL);
    if ((total > 400000u)) // 索引が 3.2MB を越えるものは作らない
        return NULL;
    ivs_rec_t *rec = NULL;
    uint32_t nb = 0;
    if (total) {
        rec = gfx_alloc((total * (uint32_t)sizeof *rec));
        if ((!rec))
            return NULL;
        ivs_fill_t f = {rec, 0, total};
        (void)ivs_cmap_scan(t, ivs_fill, (&f));
        if ((f.n != total)) {
            gfx_free(rec);
            return NULL;
        }
        qsort(rec, total, sizeof *rec, ivs_cmp);
        nb = 1;
        for (uint32_t i = 1; (i < total); (i++))
            if ((rec[i].base != rec[(i - 1u)].base))
                nb++;
    }
    const uint64_t bytes =
        (((40u + ((uint64_t)nb * 12u)) + ((uint64_t)total * 8u)));
    if ((bytes > ((4u * 1024u) * 1024u))) {
        gfx_free(rec);
        return NULL;
    }
    uint8_t *out = gfx_alloc((uint32_t)bytes);
    if ((!out)) {
        gfx_free(rec);
        return NULL;
    }
    // 全体を 0 で埋める（記録の 2 バイトの詰め物が残りのゴミのままで、CRC32 が毎回変わった。監査・低）
    memset(out, 0, (size_t)bytes);
    memcpy(out, "SGNIVS02", 8);
    ivs_wr32((out + 8u), 40u);
    ivs_wr32((out + 12u), nb);
    ivs_wr32((out + 16u), total);
    ivs_wr32((out + 20u), 40u);
    ivs_wr32((out + 24u), (40u + (nb * 12u)));
    ivs_wr32((out + 28u), font_size);
    ivs_wr32((out + 32u), font_mtime);
    uint32_t bi = 0, vi = 0;
    for (uint32_t i = 0; (i < total); (i++)) {
        if (((!i) || (rec[i].base != rec[(i - 1u)].base))) {
            uint8_t *r = (((out + 40u) + (bi * 12u)));
            uint32_t cnt = 1;
            while ((((i + cnt) < total) &&
                    (rec[(i + cnt)].base == rec[i].base)))
                cnt++;
            if ((cnt > 0xFFFFu)) { // 16 ビットに入らない（切り捨てずに断る。監査・低）
                gfx_free(out);
                gfx_free(rec);
                return NULL;
            }
            ivs_wr32(r, rec[i].base);
            ivs_wr32((r + 4u), vi);
            ivs_wr16((r + 8u), cnt);
            bi++;
        }
        uint8_t *v = ((((out + 40u) + (nb * 12u)) + (vi * 8u)));
        ivs_wr32(v, rec[i].vs);
        ivs_wr16((v + 4u), rec[i].glyph);
        vi++;
    }
    // 36..39: 索引の CRC32。SGNIVS02 の索引だけ CRC を見る。
    // 古い SGNIVS01 は 36..39 が 1 で、大きさ・mtime だけで使う。
    ivs_wr32((out + 36u), ivs_crc32(out, (uint32_t)bytes));
    gfx_free(rec);
    if (size)
        *size = (uint32_t)bytes;
    return out;
}

bool gfx_ttf_ivs_set(gfx_ttf_t *t, const uint8_t *data, uint32_t size,
                     uint32_t font_size, uint32_t font_mtime) {
    if ((((!t) || (!data)) || (size < 40u)))
        return false;
    const bool has_crc = (!memcmp(data, "SGNIVS02", 8));
    if (((!has_crc) && (memcmp(data, "SGNIVS01", 8))))
        return false;
    const uint32_t hs = ivs_rd32((data + 8u));
    const uint32_t nb = ivs_rd32((data + 12u));
    const uint32_t nv = ivs_rd32((data + 16u));
    const uint32_t bo = ivs_rd32((data + 20u));
    const uint32_t vo = ivs_rd32((data + 24u));
    const uint32_t fs = ivs_rd32((data + 28u));
    const uint32_t fm = ivs_rd32((data + 32u));
    if ((((hs != 40u) || (bo != 40u)) || (nb > nv)))
        return false;
    if (((uint64_t)vo != (40u + ((uint64_t)nb * 12u))))
        return false;
    if (((uint64_t)size != ((uint64_t)vo + ((uint64_t)nv * 8u))))
        return false;
    if ((font_size && (fs != font_size)))
        return false;
    if ((font_mtime && (fm != font_mtime)))
        return false;
    // SGNIVS02 は CRC32 を検査する。古い SGNIVS01 は大きさ・mtime だけ。
    if ((has_crc && (ivs_crc32(data, size) != ivs_rd32((data + 36u)))))
        return false;
    uint32_t prev = 0;
    for (uint32_t i = 0; (i < nb); (i++)) {
        const uint8_t *r = (((data + 40u) + (i * 12u)));
        const uint32_t cp = ivs_rd32(r);
        const uint32_t first = ivs_rd32((r + 4u));
        const uint32_t cnt = ivs_rd16((r + 8u));
        if (((i && (cp <= prev)) || (!cnt)))
            return false;
        if ((((uint64_t)first + cnt) > nv))
            return false;
        prev = cp;
    }
    t->ivs = data;
    t->ivs_size = size;
    return true;
}

bool gfx_ttf_ivs_stats(const gfx_ttf_t *t, uint32_t *bases, uint32_t *vars) {
    if ((((!t) || (!t->ivs)) || (t->ivs_size < 40u)))
        return false;
    if (bases)
        *bases = ivs_rd32((t->ivs + 12u));
    if (vars)
        *vars = ivs_rd32((t->ivs + 16u));
    return true;
}

unsigned gfx_ttf_ivs_list(const gfx_ttf_t *t, uint32_t base,
                          gfx_ttf_ivs_fn fn, void *ctx) {
    if (((!t) || (!t->ivs)))
        return 0;
    const uint8_t *d = t->ivs;
    const uint32_t nb = ivs_rd32((d + 12u));
    const uint32_t bo = ivs_rd32((d + 20u));
    const uint32_t vo = ivs_rd32((d + 24u));
    uint32_t lo = 0, hi = nb;
    while ((lo < hi)) {
        const uint32_t mid = (((lo + hi) / 2u));
        const uint32_t v = ivs_rd32(((d + bo) + (mid * 12u)));
        if ((v < base))
            lo = ((mid + 1u));
        else
            hi = mid;
    }
    if ((lo >= nb))
        return 0;
    const uint8_t *r = (((d + bo) + (lo * 12u)));
    if ((ivs_rd32(r) != base))
        return 0;
    const uint32_t first = ivs_rd32((r + 4u));
    const uint32_t cnt = ivs_rd16((r + 8u));
    for (uint32_t k = 0; (k < cnt); (k++)) {
        if (fn) {
            const uint8_t *v = (((d + vo) + ((first + k) * 8u)));
            fn(ctx, base, ivs_rd32(v), ivs_rd16((v + 4u)));
        }
    }
    return cnt;
}

// off から len を読む。メモリに持つときは写すだけ、paged は呼び手の口。
static bool ttf_read_at(gfx_ttf_t *t, uint32_t off, void *dst, uint32_t len) {
    if ((!len))
        return true;
    if ((((uint64_t)off + len) > t->size))
        return false;
    if (t->data) {
        memcpy(dst, (t->data + off), len);
        return true;
    }
    return ((t->read && t->read(t->read_ctx, off, dst, len)));
}

// CFF の読み出し（1 バイト）。ページのキャッシュ越しに読む。
static stbtt_uint8 ttf_stream_byte(void *ctx, stbtt_uint32 off) {
    gfx_ttf_t *t = ctx;
    if ((!t))
        return 0;
    const uint32_t base = ((off & (~(TTF_PAGE - 1u))));
    if (((!t->cache_ok) || (t->cache_base != base))) {
        t->cache_base = base;
        t->cache_ok = false;
        const uint32_t n = ((((t->size - base) < TTF_PAGE) ? (t->size - base)
                                                          : TTF_PAGE));
        memset(t->cache, 0, sizeof t->cache);
        if (ttf_read_at(t, base, t->cache, n))
            t->cache_ok = true;
    }
    return (((t->cache_ok) ? t->cache[(off - base)] : 0));
}

static bool finish_metrics(gfx_ttf_t *t) {
    int asc = 0, desc = 0;
    stbtt_GetFontVMetrics((&t->info), (&asc), (&desc), NULL);
    // 壊れた表を読んだときの暴走を防ぐ（asc-desc はふつう 1000〜3000）。
    // 0 や極端に小さいと height / cell_h が巨大になり、字が画面いっぱいに広がる。
    if ((((asc <= desc) || ((asc - desc) < 256)) || ((asc - desc) > 8192)))
        return false;
    t->ascent = asc;
    t->descent = desc;
    t->cell_h = (unsigned)(asc - desc);
    return true;
}

gfx_ttf_t *gfx_ttf_new_face(const void *data, uint32_t size,
                            unsigned face) {
    if (((!data) || (size < 12u)))
        return NULL;
    gfx_ttf_t *t = gfx_alloc(sizeof *t);
    if ((!t))
        return NULL;
    memset(t, 0, sizeof *t);
    t->data = (const uint8_t *)data;
    t->size = size;
    const int off =
        stbtt_GetFontOffsetForIndex((const unsigned char *)data, (int)face);
    // 【2026-12-05、監査 M2-17】書体の頭と目次がファイルの中にあること（壊れた TTC で外を読んだ）
    if (((off < 0) || ((((uint32_t)off > size) || ((size - (uint32_t)off) < 12u)) ||
                       (((size - (uint32_t)off) - 12u) <
                        (16u * (uint32_t)ttf_u16((((const uint8_t *)data + off) + 4u))))))) {
        gfx_free(t);
        return NULL;
    }
    // 【2026-12-05、意地悪テスト】目次・cmap・head・hhea がファイルの中にあること
    if (((!stbtt_CheckFont((const unsigned char *)data, size, off, 0)) ||
         (!stbtt_InitFont((&t->info), (const unsigned char *)data, off)))) {
        gfx_free(t);
        return NULL;
    }
    t->cff = ((t->info.cff.size != 0));
    ttf_find_cmap14(t, (const uint8_t *)data, size, (uint32_t)off);
    if ((!finish_metrics(t))) {
        gfx_free(t);
        return NULL;
    }
    t->path = gfx_path_new();
    if ((!t->path)) {
        gfx_free(t);
        return NULL;
    }
    return t;
}

gfx_ttf_t *gfx_ttf_new(const void *data, uint32_t size) {
    return gfx_ttf_new_face(data, size, 0);
}

// glyf の 1 字を読む（TrueType）。loca は小さい表に写してある。
static uint8_t *ttf_glyph_reader(const stbtt_fontinfo *info, int glyph_index,
                                 int g, int *len) {
    gfx_ttf_t *t = info->userdata;
    if ((((!t) || (!t->glyph)) || (glyph_index < 0)))
        return NULL;
    const uint8_t *loca = ((info->data + info->loca));
    uint32_t g2;
    if ((info->indexToLocFormat == 0))
        g2 = (uint32_t)(info->glyf +
                        ((uint32_t)ttf_u16(((loca + (glyph_index * 2)) + 2)) * 2u));
    else
        g2 = (uint32_t)(info->glyf +
                        ttf_u32(((loca + (glyph_index * 4)) + 4)));
    const uint32_t g1 = (uint32_t)g;
    if ((g2 <= g1))
        return NULL; // 空の字
    const uint32_t n = ((g2 - g1));
    // 字の頭（10 バイト）より短い・ファイルの外は壊れている（監査 M2-17）
    if ((((n > TTF_GLYPH_MAX) || (n < 10u)) || ((g1 > t->size) || (n > (t->size - g1)))))
        return NULL;
    if ((n > t->glyph_cap)) {
        uint8_t *p = gfx_alloc(n);
        if ((!p))
            return NULL;
        gfx_free(t->glyph);
        t->glyph = p;
        t->glyph_cap = n;
    }
    if ((!ttf_read_at(t, g1, t->glyph, n)))
        return NULL;
    *len = (int)n;
    return t->glyph;
}

// 小さい表を写す。表の番号と、ファイルのオフセット・長さ。
typedef struct {
    uint32_t tag, off, len;
} ttf_table_t;

// ページで読むフォントを開けなかった所（行番号）。0 = 失敗していない。
// 最初の読み込みが時々失敗する件の切り分け（2026-12-05）
int gfx_ttf_fail_line;
#define NP_FAIL()                     \
    do {                              \
        gfx_ttf_fail_line = __LINE__; \
        return NULL;                  \
    } while (0)
static gfx_ttf_t *new_paged(gfx_ttf_read_fn read, void *ctx, uint32_t size,
                            unsigned face) {
    gfx_ttf_fail_line = 0;
    if (((!read) || (size < 12u)))
        NP_FAIL();
    gfx_ttf_t *t = gfx_alloc(sizeof *t);
    if ((!t))
        NP_FAIL();
    memset(t, 0, sizeof *t);
    t->read = read;
    t->read_ctx = ctx;
    t->size = size;
    uint8_t hdr[12];
    if ((!ttf_read_at(t, 0, hdr, sizeof hdr))) {
        gfx_free(t);
        NP_FAIL();
    }
    uint32_t fontstart = 0;
    if ((ttf_u32(hdr) == 0x74746366u)) { // 'ttcf'
        const uint32_t nfonts = ttf_u32((hdr + 8));
        if ((((!nfonts) || (nfonts > 64u)) || (face >= nfonts))) {
            gfx_free(t);
            NP_FAIL();
        }
        uint8_t off[4];
        if ((!ttf_read_at(t, (12u + (face * 4u)), off, sizeof off))) {
            gfx_free(t);
            NP_FAIL();
        }
        fontstart = ttf_u32(off);
        if (((fontstart > size) || ((size - fontstart) < 12u))) { // 監査 M2-17
            gfx_free(t);
            NP_FAIL();
        }
    } else if ((face)) {
        gfx_free(t);
        NP_FAIL();
    }
    uint8_t dir[12];
    if ((!ttf_read_at(t, fontstart, dir, sizeof dir))) {
        gfx_free(t);
        NP_FAIL();
    }
    const uint32_t tag = ttf_u32(dir);
    if ((((tag != 0x00010000u) && (tag != 0x4F54544Fu)) && // 'OTTO'
         (tag != 0x74727565u))) {                        // 'true'
        gfx_free(t);
        NP_FAIL();
    }
    const unsigned nt = ttf_u16((dir + 4));
    if (((!nt) || (nt > 512u))) {
        gfx_free(t);
        NP_FAIL();
    }
    ttf_table_t *tb = gfx_alloc((nt * (uint32_t)sizeof *tb));
    uint8_t *raw = gfx_alloc((nt * 16u));
    if (((!tb) || (!raw))) {
        gfx_free(tb);
        gfx_free(raw);
        gfx_free(t);
        NP_FAIL();
    }
    if ((!ttf_read_at(t, (fontstart + 12u), raw, (nt * 16u)))) {
        gfx_free(tb);
        gfx_free(raw);
        gfx_free(t);
        NP_FAIL();
    }
    uint32_t small_bytes = ((12u + (nt * 16u)));
    uint32_t cff_off = 0, cff_len = 0;
    for (unsigned i = 0; (i < nt); (i++)) {
        const uint8_t *r = ((raw + (i * 16u)));
        tb[i].tag = ttf_u32(r);
        tb[i].off = ttf_u32((r + 8));
        tb[i].len = ttf_u32((r + 12));
        // 表はファイルの中にあること（監査 M2-17。CFF は off + len が size を越えて読んでいた）
        if (((tb[i].off > size) || (tb[i].len > (size - tb[i].off)))) {
            gfx_free(raw);
            gfx_free(tb);
            gfx_free(t);
            NP_FAIL();
        }
        if ((tb[i].tag == 0x43464620u)) { // 'CFF '
            cff_off = tb[i].off;
            cff_len = tb[i].len;
            continue;
        }
        if ((tb[i].tag == 0x676C7966u)) // 'glyf'
            continue;
        // 字の形の大きな表（glyf / CFF / GSUB / GPOS / GDEF / SVG / name / post）は写さない。
        // cmap は IPAmj のように 512KB を越えることがあるので、必要な表は 2MB まで写す。
        if ((((((((tb[i].tag != 0x47535542u) && // 'GSUB'
             (tb[i].tag != 0x47504F53u)) && // 'GPOS'
             (tb[i].tag != 0x47444546u)) && // 'GDEF'
             (tb[i].tag != 0x53564720u)) && // 'SVG '
             (tb[i].tag != 0x6E616D65u)) && // 'name'
             (tb[i].tag != 0x706F7374u)) && // 'post'
             (tb[i].len <= ((2u * 1024u) * 1024u))))
            small_bytes += (((tb[i].len + 3u) & (~3u)));
    }
    gfx_free(raw);
    if (((small_bytes > TTF_SMALL_MAX) || (small_bytes < (12u + (nt * 16u))))) {
        gfx_free(tb);
        gfx_free(t);
        NP_FAIL();
    }
    uint8_t *small = gfx_alloc(small_bytes);
    if ((!small)) {
        gfx_free(tb);
        gfx_free(t);
        NP_FAIL();
    }
    memset(small, 0, small_bytes);
    // 合成の SFNT を頭に作り、小さい表を続けて置く。
    // glyf / CFF は元のファイルのオフセットのまま（glyf は字ごと、CFF は stream で読む）。
    small[0] = (uint8_t)(tag >> 24); small[1] = (uint8_t)(tag >> 16);
    small[2] = (uint8_t)(tag >> 8);  small[3] = (uint8_t)tag;
    small[4] = (uint8_t)(nt >> 8);   small[5] = (uint8_t)nt;
    uint32_t data_off = ((12u + (nt * 16u)));
    // 【2026-12-04、監査 H2-12】目次には写した表と、字の形の表（CFF のフォントは CFF だけ、
    // それ以外は glyf だけ）だけを載せる。写していない表（GPOS・name・2MB を越える表など）を
    // 元のファイルのオフセットのまま載せていて、stb_truetype が小さい表の外を読んでいた。
    // CFF と glyf の両方を持つフォントで glyf を載せると、stb が glyf を選んで同じことになる。
    unsigned nw = 0;
    for (unsigned i = 0; (i < nt); (i++)) {
        uint32_t off = tb[i].off, len = tb[i].len;
        const bool copy = ((((((((((tb[i].tag != 0x43464620u) &&
                           (tb[i].tag != 0x676C7966u)) &&
                           (tb[i].tag != 0x47535542u)) &&
                           (tb[i].tag != 0x47504F53u)) &&
                           (tb[i].tag != 0x47444546u)) &&
                           (tb[i].tag != 0x53564720u)) &&
                           (tb[i].tag != 0x6E616D65u)) &&
                           (tb[i].tag != 0x706F7374u)) &&
                           (len <= ((2u * 1024u) * 1024u))));
        if (copy) {
            if ((len && (!ttf_read_at(t, off, (small + data_off), len)))) {
                gfx_free(small);
                gfx_free(tb);
                gfx_free(t);
                NP_FAIL();
            }
            off = data_off;
            data_off += (((len + 3u) & (~3u)));
        } else if ((!(((tb[i].tag == 0x43464620u) && (cff_len != 0u)) ||
                      ((tb[i].tag == 0x676C7966u) && (cff_len == 0u))))) {
            continue; // 写していない表は載せない
        }
        uint8_t *r = (((small + 12u) + ((nw++) * 16u)));
        r[0] = (uint8_t)(tb[i].tag >> 24); r[1] = (uint8_t)(tb[i].tag >> 16);
        r[2] = (uint8_t)(tb[i].tag >> 8);  r[3] = (uint8_t)tb[i].tag;
        r[4] = ((r[5] = ((r[6] = ((r[7] = 0)))))); // checksum は stb_truetype が見ない
        r[8] = (uint8_t)(off >> 24); r[9] = (uint8_t)(off >> 16);
        r[10] = (uint8_t)(off >> 8); r[11] = (uint8_t)off;
        r[12] = (uint8_t)(len >> 24); r[13] = (uint8_t)(len >> 16);
        r[14] = (uint8_t)(len >> 8);  r[15] = (uint8_t)len;
    }
    small[4] = (uint8_t)(nw >> 8);
    small[5] = (uint8_t)nw;
    uint8_t *glyph = gfx_alloc(4096u);
    if ((!glyph)) {
        gfx_free(small);
        gfx_free(tb);
        gfx_free(t);
        NP_FAIL();
    }
    t->small = small;
    t->small_size = small_bytes;
    t->glyph = glyph;
    t->glyph_cap = 4096u;
    const bool cff = ((cff_len != 0));
    t->cff = cff;
    // 【2026-12-05、意地悪テスト】写した表の中身（cmap の副表・head・hhea）の範囲
    if ((!stbtt_CheckFont(small, small_bytes, 0, 1))) {
        gfx_free(t->glyph);
        t->glyph = NULL;
        t->small = NULL;
        gfx_free(small);
        gfx_free(tb);
        gfx_free(t);
        NP_FAIL();
    }
    if (cff) {
        if ((!stbtt_InitFontPaged((&t->info), small, 0, ttf_stream_byte, t,
                                  cff_off, cff_len))) {
            gfx_free(t->glyph);
            gfx_free(small);
            gfx_free(tb);
            gfx_free(t);
            NP_FAIL();
        }
    } else {
        if ((!stbtt_InitFont((&t->info), small, 0))) {
            gfx_free(t->glyph);
            gfx_free(small);
            gfx_free(tb);
            gfx_free(t);
            NP_FAIL();
        }
        t->info.userdata = t;
        t->info.glyph_reader = ttf_glyph_reader;
        // loca が字の数 + 1 個ぶんあること（監査 M2-17。短い loca の外を読んでいた）
        uint32_t loca_len = 0;
        for (unsigned i = 0; (i < nt); (i++))
            if ((tb[i].tag == 0x6C6F6361u)) // 'loca'
                loca_len = tb[i].len;
        const uint32_t need =
            ((((uint32_t)t->info.numGlyphs + 1u) *
             ((t->info.indexToLocFormat == 0) ? 2u : 4u)));
        if ((loca_len < need)) {
            gfx_free(t->glyph);
            gfx_free(small);
            gfx_free(tb);
            gfx_free(t);
            NP_FAIL();
        }
    }
    gfx_free(tb);
    ttf_find_cmap14(t, small, small_bytes, 0u);
    if ((!finish_metrics(t))) {
        gfx_free(t->glyph);
        gfx_free(small);
        gfx_free(t);
        NP_FAIL();
    }
    t->path = gfx_path_new();
    if ((!t->path)) {
        gfx_free(t->glyph);
        gfx_free(small);
        gfx_free(t);
        NP_FAIL();
    }
    return t;
}

#undef NP_FAIL

gfx_ttf_t *gfx_ttf_new_paged_face(gfx_ttf_read_fn read, void *ctx, uint32_t size,
                                  unsigned face) {
    return new_paged(read, ctx, size, face);
}

gfx_ttf_t *gfx_ttf_new_paged(gfx_ttf_read_fn read, void *ctx, uint32_t size) {
    return gfx_ttf_new_paged_face(read, ctx, size, 0);
}

void gfx_ttf_free(gfx_ttf_t *t) {
    if ((!t))
        return;
    gfx_path_free(t->path);
    gfx_free(t->glyph);
    gfx_free(t->small);
    gfx_free(t);
}

void gfx_ttf_init(gfx_font_t *f, gfx_ttf_t *t, int32_t height, unsigned weight,
                  unsigned flags, unsigned escapement) {
    gfx_font_init(f, (&gfx_font_ttf), height, weight, flags, escapement);
    f->ctx = t;
    if (t) {
        f->cell_h = t->cell_h;
        f->ascent = (unsigned)t->ascent;
    }
}

// 字の持ち主（主フォントか予備）。予備は主に無い字（PUP など）だけに使う。
static int glyph_owner(const gfx_ttf_t **owner, gfx_ttf_t *t, uint32_t cp,
                       uint32_t vs) {
    *owner = t;
    if (vs) {
        const int v = ttf_variant(t, cp, vs);
        if (v)
            return v;
    }
    int gi = stbtt_FindGlyphIndex((&t->info), (int)cp);
    // 主に無い字: 予備（GJ の PUP など）を、そのときに初めて読む（2026-12-02）
    if ((((!gi) && (!t->fb)) && ((!t->fb_tried) && (t->fb_ensure)))) {
        t->fb_tried = true;
        t->fb_ensure(t, t->fb_ctx);
    }
    if (((!gi) && (t->fb))) { // 主に無い字は、まず予備（PUP など）へ
        gi = stbtt_FindGlyphIndex((&t->fb->info), (int)cp);
        if (gi) {
            *owner = t->fb;
            return gi;
        }
    }
    if (((!gi) && (cp != 0xFFFDu)))
        gi = stbtt_FindGlyphIndex((&t->info), 0xFFFDu);
    return gi;
}

// 予備のフォント。まだ読んでいなければ、ここで初めて読む（2026-12-12）。
gfx_ttf_t *gfx_ttf_fallback(gfx_ttf_t *t) {
    if ((!t))
        return NULL;
    if ((((!t->fb) && (!t->fb_tried)) && (t->fb_ensure))) {
        t->fb_tried = true;
        t->fb_ensure(t, t->fb_ctx);
    }
    return t->fb;
}

// cmap にある字のうち lo..hi のものを小さい順に out へ（2026-12-12、
// 文字の一覧の GJ の字）。形式 12（32 ビットの区間）だけを見る。
// 戻り値は字の数（out が足りなくても数える）。
uint32_t gfx_ttf_cmap_list(const gfx_ttf_t *t, uint32_t lo, uint32_t hi,
                           uint32_t *out, uint32_t max) {
    if ((((!t) || (!t->info.data)) || (!t->info.index_map)))
        return 0;
    const uint8_t *m = ((t->info.data + t->info.index_map));
    if ((ttf_u16(m) != 12u))
        return 0;
    const uint32_t ng = ttf_u32((m + 12));
    uint32_t n = 0;
    for (uint32_t g = 0; (g < ng); (g++)) {
        const uint8_t *r = (((m + 16) + (g * 12u)));
        uint32_t s = ttf_u32(r);
        uint32_t e = ttf_u32((r + 4));
        if (((e < lo) || (s > hi)))
            continue;
        if ((s < lo))
            s = lo;
        if ((e > hi))
            e = hi;
        for (uint32_t c = s; (c <= e); (c++)) {
            if ((out && (n < max)))
                out[n] = c;
            n++;
        }
    }
    return n;
}

void gfx_ttf_set_fallback(gfx_ttf_t *t, gfx_ttf_t *fb) {
    if (t)
        t->fb = (((fb != t) ? fb : NULL));
}
void gfx_ttf_set_fallback_source(gfx_ttf_t *t,
                                 void (*ensure)(gfx_ttf_t *self, void *ctx),
                                 void *ctx) {
    if ((!t))
        return;
    t->fb_ensure = ensure;
    t->fb_ctx = ctx;
    t->fb_tried = false;
}

// ---- PDF のベクタ文字（2026-12-04、ABI 5.33）----
static uint32_t pdf_utf8_next(const char *s, uint32_t len, uint32_t *i) {
    const uint8_t *p = (const uint8_t *)s;
    const uint32_t k = (*i);
    if ((k >= len))
        return 0;
    const uint8_t c = p[k];
    if ((c < 0x80u)) {
        *i = ((k + 1u));
        return c;
    }
    if ((((c & 0xE0u) == 0xC0u) && ((k + 1u) < len))) {
        *i = ((k + 2u));
        return (uint32_t)(((c & 0x1Fu) << 6) | (p[(k + 1u)] & 0x3Fu));
    }
    if ((((c & 0xF0u) == 0xE0u) && ((k + 2u) < len))) {
        *i = ((k + 3u));
        return (uint32_t)((((c & 0x0Fu) << 12) | ((p[(k + 1u)] & 0x3Fu) << 6)) |
                          (p[(k + 2u)] & 0x3Fu));
    }
    if ((((c & 0xF8u) == 0xF0u) && ((k + 3u) < len))) {
        *i = ((k + 4u));
        return (uint32_t)(((((c & 0x07u) << 18) | ((p[(k + 1u)] & 0x3Fu) << 12)) |
                          ((p[(k + 2u)] & 0x3Fu) << 6)) | (p[(k + 3u)] & 0x3Fu));
    }
    *i = ((k + 1u));
    return 0xFFFDu;
}

uint32_t gfx_ttf_gids(gfx_ttf_t *t, const char *utf8, uint32_t len,
                      uint16_t *gids, uint32_t max) {
    if (((((!t) || (!utf8)) || (!gids)) || (!max)))
        return 0;
    uint32_t n = 0, i = 0;
    while ((i < len)) {
        const uint32_t cp = pdf_utf8_next(utf8, len, (&i));
        if ((!cp))
            break;
        if ((((cp >= 0xFE00u) && (cp <= 0xFE0Fu)) ||
            ((cp >= 0xE0100u) && (cp <= 0xE01EFu))))
            continue; // 単独の異体字セレクタは飛ばす
        // 直後に異体字セレクタが続いていれば IVS のグリフを引く（2026-12-14）
        uint32_t vs = 0;
        if ((i < len)) {
            uint32_t j = i;
            const uint32_t nxt = pdf_utf8_next(utf8, len, (&j));
            if ((((nxt >= 0xFE00u) && (nxt <= 0xFE0Fu)) ||
                 ((nxt >= 0xE0100u) && (nxt <= 0xE01EFu)))) {
                vs = nxt;
                i = j;
            }
        }
        int g = (vs ? ttf_variant(t, cp, vs) : 0);
        if ((!g))
            g = stbtt_FindGlyphIndex((&t->info), (int)cp);
        gids[(n++)] = (uint16_t)g;
        if ((n >= max))
            break;
    }
    return n;
}

bool gfx_ttf_metrics(gfx_ttf_t *t, int32_t *upem, int32_t *ascent,
                     int32_t *descent, int32_t *xmin, int32_t *ymin,
                     int32_t *xmax, int32_t *ymax) {
    if (((!t) || (!t->info.data)))
        return false;
    const uint8_t *d = t->info.data;
    const uint32_t ho = (uint32_t)t->info.head, hh = (uint32_t)t->info.hhea;
    if (upem)
        *upem = (int32_t)ttf_u16(((d + ho) + 18u));
    if (xmin)
        *xmin = (int32_t)(int16_t)ttf_u16(((d + ho) + 36u));
    if (ymin)
        *ymin = (int32_t)(int16_t)ttf_u16(((d + ho) + 38u));
    if (xmax)
        *xmax = (int32_t)(int16_t)ttf_u16(((d + ho) + 40u));
    if (ymax)
        *ymax = (int32_t)(int16_t)ttf_u16(((d + ho) + 42u));
    if (ascent)
        *ascent = (int32_t)(int16_t)ttf_u16(((d + hh) + 4u));
    if (descent)
        *descent = (int32_t)(int16_t)ttf_u16(((d + hh) + 6u));
    return true;
}

uint16_t gfx_ttf_advance(gfx_ttf_t *t, uint16_t gid) {
    if (((!t) || ((uint32_t)gid >= (uint32_t)t->info.numGlyphs)))
        return 0;
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics((&t->info), (int)gid, (&adv), (&lsb));
    return ((uint16_t)((adv > 0) ? adv : 0));
}

static void pdf_put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static void pdf_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
// 表の目録から表の位置を探す（maxp は stbtt_fontinfo に無い）
static uint32_t pdf_table_off(gfx_ttf_t *t, uint32_t tag, uint32_t *len) {
    const uint8_t *d = t->info.data;
    if (len)
        *len = 0u;
    if ((!d))
        return 0;
    const uint32_t f = (uint32_t)t->info.fontstart;
    const uint16_t nt = ttf_u16(((d + f) + 4u));
    for (unsigned i = 0; (i < nt); (i++)) {
        const uint8_t *r = ((((d + f) + 12u) + (i * 16u)));
        if ((ttf_u32(r) == tag)) {
            if (len)
                *len = ttf_u32((r + 12u));
            return ttf_u32((r + 8u));
        }
    }
    return 0u;
}
// SFNT の表の検査和（4 バイトずつの和。長さは 4 の倍数に切り上げて 0 埋めの分も足す）
static uint32_t pdf_table_sum(const uint8_t *p, uint32_t len) {
    uint32_t s = 0;
    for (uint32_t i = 0; (i < len); (i += 4u)) {
        uint32_t w = 0;
        for (uint32_t k = 0; (k < 4u); (k++))
            w = (((w << 8) | (((i + k) < len) ? p[(i + k)] : 0u)));
        s += w;
    }
    return s;
}
// 字の glyf の位置と大きさ（元のフォントのファイルの番地）
static bool pdf_glyph_range(gfx_ttf_t *t, uint32_t gid, uint32_t *off,
                            uint32_t *len) {
    const stbtt_fontinfo *info = (&t->info);
    if ((gid >= (uint32_t)info->numGlyphs))
        return false;
    const uint8_t *loca = ((info->data + info->loca));
    uint32_t a, b;
    if ((info->indexToLocFormat == 0)) {
        a = (((uint32_t)ttf_u16((loca + (gid * 2u))) * 2u));
        b = (((uint32_t)ttf_u16(((loca + (gid * 2u)) + 2u)) * 2u));
    } else {
        a = ttf_u32((loca + (gid * 4u)));
        b = ttf_u32(((loca + (gid * 4u)) + 4u));
    }
    *off = (((uint32_t)info->glyf + a));
    *len = (((b > a) ? (b - a) : 0u));
    return true;
}

// 合成グリフの部品 1 つの長さ（flags と字の番号の 4 バイトの後ろ）
static uint32_t comp_arg_len(uint16_t flags) {
    uint32_t n = (((flags & 0x0001u) ? 4u : 2u));
    if ((flags & 0x0008u))
        n += 2u;
    else if ((flags & 0x0040u))
        n += 4u;
    else if ((flags & 0x0080u))
        n += 8u;
    return n;
}

// 使う字の並びに g を足す（もうあれば何もしない）。足したら true。
// 入りきらなければ *over を立てる
static bool subset_add(uint16_t *used, uint32_t *nused, uint32_t used_cap,
                       uint16_t g, bool *over) {
    for (uint32_t j = 0; (j < (*nused)); (j++))
        if ((used[j] == g))
            return false;
    if (((*nused) >= used_cap)) {
        *over = true;
        return false;
    }
    used[((*nused)++)] = g;
    return true;
}

// 合成グリフの参照先を使う字に足す（参照先も使う字にする）
static void subset_add_composites(gfx_ttf_t *t, uint32_t gmax, uint16_t *used,
                                  uint32_t *nused, uint32_t used_cap,
                                  bool *over) {
    for (unsigned pass = 0; (pass < 8u); (pass++)) {
        bool changed = false;
        for (uint32_t k = 0; (k < (*nused)); (k++)) {
            uint32_t go = 0, gl = 0;
            if (((!pdf_glyph_range(t, used[k], (&go), (&gl))) || (!gl)))
                continue;
            // 合成グリフを見落とさないよう、ふつうの字の大きさならどれも見る（以前は 4KB まで。それを越える
            // 合成の参照先が使う字に入らず、書き出しで 0 番の字に化けた。監査 M8）
            if (((gl < 10u) || (gl > 65535u)))
                continue;
            uint8_t *g = gfx_alloc(gl);
            if ((!g))
                continue;
            if (((ttf_read_at(t, go, g, gl)) && (((int16_t)ttf_u16(g)) < 0))) {
                uint32_t off = 10u;
                while (((off + 4u) <= gl)) {
                    const uint16_t flags = ttf_u16((g + off));
                    const uint16_t cg = ttf_u16(((g + off) + 2u));
                    if (((cg < gmax) &&
                         subset_add(used, nused, used_cap, cg, over)))
                        changed = true;
                    off += ((4u + comp_arg_len(flags)));
                    if ((!(flags & 0x0020u)))
                        break;
                }
            }
            gfx_free(g);
        }
        if ((!changed))
            break;
    }
}

// glyf を写す（振り直した番号 0..nused-1）。合成は参照先を振り直す。
// 書いた終わりの位置を返す
static uint32_t subset_write_glyf(gfx_ttf_t *t, const uint16_t *used,
                                  uint32_t nused, uint8_t *dst, uint32_t o,
                                  uint32_t glyf_len) {
    uint32_t goff = o;
    for (uint32_t i = 0; (i < nused); (i++)) {
        uint32_t go = 0, gl = 0;
        if (((!pdf_glyph_range(t, used[i], (&go), (&gl))) || (!gl)))
            continue;
        if (((goff + gl) > (o + glyf_len)))
            break;
        if ((!ttf_read_at(t, go, (dst + goff), gl)))
            break;
        if (((gl >= 10u) && (((int16_t)ttf_u16((dst + goff))) < 0))) {
            uint8_t *g = ((dst + goff));
            uint32_t off = 10u;
            while (((off + 4u) <= gl)) {
                const uint16_t flags = ttf_u16((g + off));
                const uint16_t cg = ttf_u16(((g + off) + 2u));
                uint16_t cc = 0;
                for (uint32_t j = 0; (j < nused); (j++))
                    if ((used[j] == cg)) {
                        cc = (uint16_t)j;
                        break;
                    }
                pdf_put16(((g + off) + 2u), cc);
                off += ((4u + comp_arg_len(flags)));
                if ((!(flags & 0x0020u)))
                    break;
            }
        }
        goff += (((gl + 3u) & (~3u)));
    }
    return goff;
}

// 作ったサブセットの字の頭を検査する。USB からの読みが化けたときは false を返し、
// 呼び手がフォントを読み直してやり直せるようにする（2026-12-04）。
static bool subset_verify(const uint8_t *dst, const uint32_t *t_off,
                          const uint32_t *t_len, uint32_t nused) {
    const uint8_t *loca = ((dst + t_off[4]));
    for (uint32_t i = 0; (i < nused); (i++)) {
        const uint32_t a = ttf_u32((loca + (i * 4u)));
        const uint32_t b = ttf_u32(((loca + (i * 4u)) + 4u));
        if (((b < a) || (b > t_len[0])))
            return false;
        if (((b - a) >= 10u)) {
            const int16_t n = (int16_t)ttf_u16(((dst + t_off[0]) + a));
            if (((n < -1) || (n > 2000)))
                return false;
        }
    }
    return true;
}

// オフセット表とディレクトリ。searchRange・entrySelector・rangeShift と各表の
// 検査和も入れる（以前は 0。監査 M8）。表は 7 つ: 2 のべきで 7 以下の最大は 4 = 2^2
static void subset_write_dir(uint8_t *dst, const uint32_t *t_off,
                             const uint32_t *t_len) {
    static const uint32_t tags[7] = {0x676C7966u, 0x68656164u, 0x68686561u,
                                     0x686D7478u, 0x6C6F6361u, 0x6D617870u,
                                     0x706F7374u};
    pdf_put32((dst + 0), 0x00010000u);
    pdf_put16((dst + 4), 7u);
    pdf_put16((dst + 6), 64u);  // searchRange = 4 * 16
    pdf_put16((dst + 8), 2u);   // entrySelector = log2(4)
    pdf_put16((dst + 10), 48u); // rangeShift = 7 * 16 - 64
    for (unsigned i = 0; (i < 7u); (i++)) {
        uint8_t *r = (((dst + 12u) + (i * 16u)));
        pdf_put32(r, tags[i]);
        pdf_put32((r + 4u), pdf_table_sum((dst + t_off[i]), t_len[i]));
        pdf_put32((r + 8u), t_off[i]);
        pdf_put32((r + 12u), t_len[i]);
    }
}

// head・hhea・hmtx・loca・maxp・post を o から書く。終わりの位置を返す
static uint32_t subset_write_tables(gfx_ttf_t *t, const uint16_t *used,
                                    uint32_t nused, uint8_t *dst, uint32_t o,
                                    uint32_t *t_off, uint32_t *t_len) {
    const stbtt_fontinfo *info = (&t->info);
    const uint32_t loca_len = (((nused + 1u) * 4u));
    const uint32_t hmtx_len = ((nused * 4u));
    const uint32_t head_len = 54u, hhea_len = 36u, maxp_len = 32u,
                   post_len = 32u;
    // head（54 B）のあとは 4 バイト境界にそろえる（OpenType の決まり。以前は後ろの表がすべて 4n+2 に
    // 置かれていた。監査 M8）
    const uint32_t head_pad = 56u;
    // head
    t_off[1] = o;
    memcpy((dst + o), (info->data + info->head), head_len);
    pdf_put32(((dst + o) + 8u), 0u);
    pdf_put16(((dst + o) + 50u), 1u); // indexToLocFormat = long
    t_len[1] = head_len;
    o += head_pad;
    // hhea
    t_off[2] = o;
    memcpy((dst + o), (info->data + info->hhea), hhea_len);
    pdf_put16(((dst + o) + 34u), (uint16_t)nused);
    t_len[2] = hhea_len;
    o += hhea_len;
    // hmtx
    t_off[3] = o;
    for (uint32_t i = 0; (i < nused); (i++)) {
        int adv = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(info, (int)used[i], (&adv), (&lsb));
        pdf_put16(((dst + o) + (i * 4u)), (uint16_t)((adv > 0) ? adv : 0));
        pdf_put16((((dst + o) + (i * 4u)) + 2u), (uint16_t)(int16_t)lsb);
    }
    t_len[3] = hmtx_len;
    o += hmtx_len;
    // loca
    t_off[4] = o;
    {
        uint32_t acc = 0;
        for (uint32_t i = 0; (i < nused); (i++)) {
            pdf_put32(((dst + o) + (i * 4u)), acc);
            uint32_t go = 0, gl = 0;
            if (((pdf_glyph_range(t, used[i], (&go), (&gl))) && gl))
                acc += (((gl + 3u) & (~3u)));
        }
        pdf_put32(((dst + o) + (nused * 4u)), acc);
    }
    t_len[4] = loca_len;
    o += loca_len;
    // maxp
    t_off[5] = o;
    {
        uint32_t ml = 0;
        const uint32_t mo = pdf_table_off(t, 0x6D617870u, (&ml));
        // 元の maxp の長さだけ写す（CFF の v0.5 は 6 B。32 B 決め打ちだと後ろの表を読んでいた。監査 H8）
        memset((dst + o), 0, maxp_len);
        if (mo)
            memcpy((dst + o), (info->data + mo),
                   ((ml < maxp_len) ? ml : maxp_len));
    }
    pdf_put16(((dst + o) + 4u), (uint16_t)nused);
    t_len[5] = maxp_len;
    o += maxp_len;
    // post（形式 3）
    t_off[6] = o;
    pdf_put32((dst + o), 0x00030000u);
    t_len[6] = post_len;
    o += post_len;
    return o;
}

uint32_t gfx_ttf_subset(gfx_ttf_t *t, const uint16_t *gids, uint32_t ngids,
                        uint8_t *dst, uint32_t cap) {
    if ((((((!t) || (!t->info.data)) || ((!gids) || (!dst))) || (cap < 64u)) ||
        (!ngids)))
        return 0;
    const stbtt_fontinfo *info = (&t->info);
    // CFF（.otf・Noto CJK の .ttc など）と glyf / loca の無いフォントは作れない（glyf を写す形なので。
    // 2026-12-04、監査 H8。呼ぶと loca を番地 0 から読んでいた）
    if (((t->cff || (!info->glyf)) || (!info->loca)))
        return 0;
    const uint32_t gmax = (uint32_t)info->numGlyphs;
    if (((gmax == 0u) || (gmax > 65535u)))
        return 0;
    bool over = false; // 使う字の数が used_cap を越えた（監査 M8: 黙って切り捨てない）
    // 使う字の元のグリフ番号（最初は呼び手の gids、あとで合成の参照先）
    const uint32_t used_cap = 8192u;
    uint16_t *used = gfx_alloc((used_cap * 2u));
    if ((!used))
        return 0;
    uint32_t nused = 0;
    for (uint32_t i = 0; (i < ngids); (i++))
        if ((gids[i] < gmax))
            (void)subset_add(used, (&nused), used_cap, gids[i], (&over));
    subset_add_composites(t, gmax, used, (&nused), used_cap, (&over));
    if (((nused == 0u) || over)) { // 使える字が無い・多すぎる（監査 M8）
        gfx_free(used);
        return 0;
    }
    // glyf の大きさ
    uint32_t glyf_len = 0;
    for (uint32_t i = 0; (i < nused); (i++)) {
        uint32_t go = 0, gl = 0;
        if (((pdf_glyph_range(t, used[i], (&go), (&gl))) && gl))
            glyf_len += (((gl + 3u) & (~3u)));
    }
    const uint32_t dir_len = ((12u + (7u * 16u)));
    // 決まった大きさの表: head 56（54 + そろえ）・hhea 36・maxp 32・post 32
    const uint32_t fixed_len = (((((dir_len + 56u) + 36u) + 32u) + 32u));
    const uint32_t var_len = (((nused * 4u) + ((nused + 1u) * 4u)));
    const uint32_t total = ((((fixed_len + var_len) + glyf_len) + 16u));
    if ((total > cap)) {
        gfx_free(used);
        return 0;
    }
    memset(dst, 0, total);
    uint32_t t_off[7], t_len[7];
    t_off[0] = dir_len;
    const uint32_t goff =
        subset_write_glyf(t, used, nused, dst, dir_len, glyf_len);
    t_len[0] = ((goff - dir_len));
    const uint32_t o = subset_write_tables(
        t, used, nused, dst, ((goff + 3u) & (~3u)), t_off, t_len);
    subset_write_dir(dst, t_off, t_len);
    const bool ok = subset_verify(dst, t_off, t_len, nused);
    gfx_free(used);
    return ((ok ? o : 0u));
}

static unsigned ttf_advance(const gfx_font_t *f, uint32_t cp, uint32_t vs) {
    gfx_ttf_t *t = (((f) ? (gfx_ttf_t *)f->ctx : NULL));
    if ((!t))
        return 0;
    const gfx_ttf_t *owner = NULL;
    const int gi = glyph_owner((&owner), t, cp, vs);
    int adv = 0, lsb = 0;
    stbtt_GetGlyphHMetrics((&owner->info), gi, (&adv), (&lsb));
    if ((adv <= 0))
        return 0;
    // 【2026-12-05、監査 M2-18】予備のフォントの字は、描くとき予備の cell_h で縮めるので、
    // 送り幅も主のフォントの単位へ直す（呼び手は主の cell_h で割る。字の間がずれていた）
    if ((((owner != t) && owner->cell_h) && t->cell_h))
        return (unsigned)(((uint64_t)(unsigned)adv * t->cell_h) / owner->cell_h);
    return (unsigned)adv;
}

// フォントの座標（y は上向き）を、ベースライン (bx, by) からの画面座標へ。
// esc は 0 / 900 / 1800 / 2700。斜体はベースラインから離れるほど右へずらす。
static void map_pt(const gfx_font_t *f, const gfx_ttf_t *t, float vx, float vy,
                   int32_t bx, int32_t by, unsigned esc, float dx, float rc,
                   float rs, float *ox, float *oy) {
    const float sc = (((float)f->height / (float)t->cell_h));
    float x = ((vx * sc)), y = (((-vy) * sc));
    if ((f->flags & GFX_FF_ITALIC))
        x += (((-y) * 0.20f));
    x += dx;
    switch (esc) {
    case 900:
        *ox = (((float)bx + y));
        *oy = (((float)by - x));
        break;
    case 1800:
        *ox = (((float)bx - x));
        *oy = (((float)by - y));
        break;
    case 2700:
        *ox = (((float)bx - y));
        *oy = (((float)by + x));
        break;
    default:
        *ox = (((float)bx + x));
        *oy = (((float)by + y));
        break;
    }
    if (((rc != 1.0f) || (rs != 0.0f))) { // 8 ビットの回転（ベースラインの周り）
        const float px = (((*ox) - (float)bx)), py = (((*oy) - (float)by));
        *ox = (((float)bx + ((px * rc) - (py * rs))));
        *oy = (((float)by + ((px * rs) + (py * rc))));
    }
}

static void build_path(gfx_path_t *p, const stbtt_vertex *v, int n,
                       const gfx_font_t *f, const gfx_ttf_t *t, int32_t bx,
                       int32_t by, unsigned esc, float dx, float rc,
                       float rs) {
    gfx_path_reset(p);
    bool open = false;
    float ax = 0, ay = 0, bx2 = 0, by2 = 0, cx = 0, cy = 0;
    for (int i = 0; (i < n); (i++)) {
        const stbtt_vertex *q = (&v[i]);
        switch (q->type) {
        case STBTT_vmove:
            if (open)
                gfx_path_close_contour(p);
            map_pt(f, t, q->x, q->y, bx, by, esc, dx, rc, rs, (&ax), (&ay));
            gfx_path_move(p, ax, ay);
            open = true;
            break;
        case STBTT_vline:
            map_pt(f, t, q->x, q->y, bx, by, esc, dx, rc, rs, (&ax), (&ay));
            gfx_path_line(p, ax, ay);
            break;
        case STBTT_vcurve:
            map_pt(f, t, q->cx, q->cy, bx, by, esc, dx, rc, rs, (&bx2), (&by2));
            map_pt(f, t, q->x, q->y, bx, by, esc, dx, rc, rs, (&ax), (&ay));
            gfx_path_quad(p, bx2, by2, ax, ay);
            break;
        case STBTT_vcubic:
            map_pt(f, t, q->cx, q->cy, bx, by, esc, dx, rc, rs, (&bx2), (&by2));
            map_pt(f, t, q->cx1, q->cy1, bx, by, esc, dx, rc, rs, (&cx), (&cy));
            map_pt(f, t, q->x, q->y, bx, by, esc, dx, rc, rs, (&ax), (&ay));
            gfx_path_cubic(p, bx2, by2, cx, cy, ax, ay);
            break;
        default:
            break;
        }
    }
    if (open)
        gfx_path_close_contour(p);
}

static void ttf_draw(gfx_dc_t *dc, const gfx_font_t *f, uint32_t cp, uint32_t vs,
                     int32_t x, int32_t y, unsigned esc) {
    gfx_ttf_t *t = ((f ? f->ctx : NULL));
    if (((!t) || (!t->path)))
        return;
    const gfx_ttf_t *owner = NULL;
    const int gi = glyph_owner((&owner), t, cp, vs);
    stbtt_vertex *v = NULL;
    const int n = stbtt_GetGlyphShape((&owner->info), gi, (&v));
    if ((n <= 0)) {
        if (v)
            stbtt_FreeShape((&owner->info), v);
        return;
    }
    // 字の座標が異常に大きい（表の読み違い）ときは描かない
    // 予備のフォントの字はその単位で見る・制御点も見る（監査 M2-18）
    const float lim = (((float)owner->cell_h * 4.0f));
    for (int i = 0; (i < n); (i++))
        if ((((((v[i].x < (-lim)) || (v[i].x > lim)) ||
               ((v[i].y < (-lim)) || (v[i].y > lim))) ||
              (((v[i].cx < (-lim)) || (v[i].cx > lim)) ||
               ((v[i].cy < (-lim)) || (v[i].cy > lim)))) ||
             ((v[i].type == STBTT_vcubic) && // cx1/cy1 は 3 次だけが書く（TrueType の点では未定）
              (((v[i].cx1 < (-lim)) || (v[i].cx1 > lim)) ||
               ((v[i].cy1 < (-lim)) || (v[i].cy1 > lim)))))) {
            stbtt_FreeShape((&owner->info), v);
            return;
        }
    // 文字の色で、ROP を通さずに塗る。AA は gfx_fill_path が面の形式で決める。
    const uint8_t rop = dc->rop2;
    const uint8_t fa = dc->fill_alpha;
    const uint8_t faa = dc->fill_aa_alpha;
    dc->rop2 = GFX_ROP2_COPY;
    dc->fill_alpha = dc->text_alpha; // 本体の不透明度
    dc->fill_aa_alpha = dc->text_aa_alpha; // AA の縁の強さ
    // 影: グリフを (dx, dy) ずらして、影の色と強さで先に塗る
    if (((dc->text_shadow_alpha) &&
        ((dc->text_shadow_dx) || (dc->text_shadow_dy)))) {
        const uint8_t pfa = dc->fill_alpha;
        const uint8_t pfaa = dc->fill_aa_alpha;
        build_path(t->path, v, n, f, owner, (x + dc->text_shadow_dx),
                   (y + dc->text_shadow_dy), esc, 0.0f, dc->text_rot_cos,
                   dc->text_rot_sin);
        dc->fill_alpha = dc->text_shadow_alpha;
        dc->fill_aa_alpha = dc->text_aa_alpha;
        gfx_fill_path_minwidth(dc, t->path, GFX_FILL_NONZERO, 2,
                               dc->text_shadow_color);
        dc->fill_alpha = pfa;
        dc->fill_aa_alpha = pfaa;
    }
    build_path(t->path, v, n, f, owner, x, y, esc, 0.0f, dc->text_rot_cos,
               dc->text_rot_sin);
    if (dc->text_outline_width) { // 縁取り: 太いペンで先に描き、その上に本体を塗る
        const uint32_t opc = dc->pen_color;
        const uint16_t opw = dc->pen_width;
        const uint8_t ops = dc->pen_style, opj = dc->pen_join,
                      opcap = dc->pen_cap;
        gfx_set_pen(dc, dc->text_outline_color,
                    ((unsigned)dc->text_outline_width * 2u), GFX_PS_SOLID);
        gfx_set_pen_ext(dc, GFX_CAP_ROUND, GFX_JOIN_ROUND);
        gfx_stroke_path(dc, t->path);
        gfx_set_pen(dc, opc, opw, ops);
        gfx_set_pen_ext(dc, opcap, opj);
    }
    // テクスチャは本体だけ（影と縁取りはそれぞれの色で描く）
    const bool tex = (((dc->text_tex) && (dc->s.fmt == GFX_FMT_RGB555)));
    if ((tex)) {
        dc->tex_on = true;
        // em の四角の中心（ベースラインの頭から (h/2, -h/2)）を字と同じに回してから、左上を出す
        // （以前は回さない四角のままで、回した字でテクスチャの中心がずれた。監査・低）
        const float hh = (((float)f->height * 0.5f));
        const float rcx = (((hh * dc->text_rot_cos) + (hh * dc->text_rot_sin)));
        const float rcy = (((hh * dc->text_rot_sin) - (hh * dc->text_rot_cos)));
        dc->tex_x0 = (int32_t)lroundf((((float)x + rcx) - hh));
        dc->tex_y0 = (int32_t)lroundf((((float)y + rcy) - hh));
        dc->tex_h = (int32_t)f->height;
    }
    gfx_fill_path_minwidth(dc, t->path, GFX_FILL_NONZERO, 2, dc->text_color);
    if ((f->weight >= 600u)) { // 太字は 1 画素右へずらして重ねる
        build_path(t->path, v, n, f, owner, x, y, esc, 1.0f,
                   dc->text_rot_cos, dc->text_rot_sin);
        gfx_fill_path_minwidth(dc, t->path, GFX_FILL_NONZERO, 2,
                               dc->text_color);
    }
    dc->tex_on = false;
    dc->fill_alpha = fa;
    dc->fill_aa_alpha = faa;
    dc->rop2 = rop;
    stbtt_FreeShape((&owner->info), v);
}

const gfx_font_ops_t gfx_font_ttf = {2048u, 1536u, NULL, ttf_advance,
                                     ttf_draw};
