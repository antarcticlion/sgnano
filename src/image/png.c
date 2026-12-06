// PNG の解読。説明は png.h。
//
// inflate: ハフマン符号は 9 ビットの表を1回引いて解く（FAST_BITS 以下の符号。それより長い符号だけ、puff（zlib の参照実装）
// と同じく「長さごとの数」と「記号の並び」から1ビットずつたどる）。ビットは 32 ビットの溜め（bitbuf）にバイト単位で補充し、
// IDAT の中は境目の確かめなしで SRAM の控えから読む。出力は 32KB の環（窓）に書くだけにし、行の組み立て（フィルタの解除と
// RGB888 への変換）へはあとでまとめて写す（inflate_feed）。読み終えた行はすぐコールバックへ返すので、画像全体を持たない。
// 【2026-10-05】1ビットずつたどる作りだった頃は、1344x896 の RGB で伸長に 1.75 秒かかっていた（全体 2.56 秒）。
// 入力（PSRAM のファイル）は 4KB ずつ SRAM へ写して読む。IDAT は何個に分かれていてもつなげて読む。
#include "image/png.h"

#include <string.h>
#include "hardware/watchdog.h"

#define WIN 32768u
#define IN_BYTES 4096u
#define FAST_BITS 9u // ハフマンの表を1回で引く符号の長さ
#define FEED_AT                                                                \
    (WIN / 2u) // 窓にこれだけ溜まったら行へ写す（窓が一周して上書きされる前に）

// ハフマンの表: fast[ビット列（読んだ順）] = (記号 << 4) | 符号の長さ（0 = 長い符号。count/symbol でたどる）
typedef struct {
    int16_t count[16];
    uint16_t symbol[288];
    uint16_t fast[1u << FAST_BITS];
} huff_t;

typedef struct {
    // 入力（2026-10-05 から「読む関数」から順に受け取る。ファイラーは USB から読みながら解読する）
    png_read_fn rd;
    void *ruser;
    bool eof; // 読む関数が終わりを返した
    uint8_t *in;
    uint32_t in_start,
        in_len;         // SRAM の控え（ファイルの in_start から in_len バイト）
    uint32_t pos;       // 次に読むファイルの位置
    uint32_t idat_left; // いまの IDAT の残り
    const char *err;
    // ビット
    uint32_t bitbuf;
    unsigned bitcnt;
    // 窓と出力
    uint8_t *win;
    uint32_t wpos, fed; // 書いた位置、行へ写し終えた位置（どちらも通算）
    // 行
    png_info_t info;
    uint8_t *cur, *prev, *rgb;
    uint32_t rowbytes, rowpos, y;
    unsigned bpp; // フィルタの「左隣」の距離（バイト、最低 1）
    uint8_t filter;
    bool have_filter, done;
    uint8_t pal[256 * 3], trns[256];
    png_row_fn row;
    void *user;
    huff_t lit, dist; // ハフマンの表（作業用メモリの中。.bss に置かない）
} dec_t;

static uint32_t be32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
              ((uint32_t)p[2] << 8)) |
             p[3]));
}

static unsigned channels(uint8_t color) {
    return (
        ((color == 2) ? 3u : ((color == 4) ? 2u : ((color == 6) ? 4u : 1u))));
}

const char *png_info(const uint8_t *data, uint32_t size, png_info_t *info) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    uint8_t h[33];
    if ((size < 33))
        return "too short";
    memcpy(h, data, 33); // PSRAM から一度に写す
    if (memcmp(h, sig, 8))
        return "not a PNG file";
    if (memcmp((h + 12), "IHDR", 4))
        return "no IHDR";
    info->width = be32((h + 16));
    info->height = be32((h + 20));
    info->depth = h[24];
    info->color = h[25];
    info->interlace = h[28];
    const uint8_t d = info->depth, c = info->color;
    const bool ok =
        (((((c == 0) && (((((d == 1) || (d == 2)) || (d == 4)) || (d == 8)) ||
                         (d == 16))) ||
           ((c == 3) && ((((d == 1) || (d == 2)) || (d == 4)) || (d == 8)))) ||
          ((((c == 2) || (c == 4)) || (c == 6)) && ((d == 8) || (d == 16)))));
    if ((!ok))
        return "unsupported color type / bit depth";
    if (((h[26] != 0) || (h[27] != 0)))
        return "unsupported compression / filter method";
    if (info->interlace)
        return "interlaced (Adam7) PNG is not supported";
    if (((((!info->width) || (!info->height)) || (info->width > 8192u)) ||
         (info->height > 65535u)))
        return "unsupported size";
    return NULL;
}

static uint32_t rowbytes_of(const png_info_t *i) {
    return (((((i->width * channels(i->color)) * i->depth) + 7u) / 8u));
}

// 作業用メモリ: 解読の状態（dec_t、パレットとハフマンの表を含む約 4.4KB）・窓 32KB・入力の控え・2行ぶん・RGB の1行。
// 【2026-10-04】dec_t とハフマンの表は以前 static（.bss）だった。解読のときしか使わないので、作業用メモリに入れて
// SRAM のアリーナを空けた
#define DEC_BYTES ((sizeof(dec_t) + 7u) & ~7u)
uint32_t png_work_bytes(const png_info_t *info) {
    return ((((((DEC_BYTES + WIN) + IN_BYTES) + (2u * rowbytes_of(info))) +
              (info->width * 3u)) +
             16u));
}

// ---- 入力 ----
// 次の1バイト。控えの外なら読む関数から続きを読む（先へ飛ばしたときは、読み捨てて進む。入力は頭から順にしか読まない）
static int file_byte(dec_t *d) {
    while ((d->pos >= (d->in_start + d->in_len))) {
        if (d->eof) {
            d->err = "truncated file";
            return -1;
        }
        d->in_start += d->in_len;
        d->in_len = d->rd(d->ruser, d->in, IN_BYTES);
        if ((!d->in_len))
            d->eof = true;
    }
    return d->in[((d->pos++) - d->in_start)];
}

static uint32_t file_be32(dec_t *d) {
    uint32_t v = 0;
    for (unsigned i = 0; (i < 4); (i++)) {
        const int b = file_byte(d);
        if ((b < 0))
            return 0;
        v = (((v << 8) | (uint32_t)b));
    }
    return v;
}

// IDAT の中身を1バイト。IDAT の境目では CRC を飛ばし、次の IDAT を探す
static int idat_byte(dec_t *d) {
    while ((!d->idat_left)) {
        if (d->err)
            return -1;
        d->pos += 4; // 前の IDAT の CRC
        const uint32_t len = file_be32(d);
        const uint32_t type = file_be32(d);
        if (d->err)
            return -1;
        if ((type == 0x49444154u)) {
            d->idat_left = len;
            continue;
        } // "IDAT"
        d->err = "the image data ended early";
        return -1;
    }
    d->idat_left--;
    return file_byte(d);
}

// ---- ビット（32 ビットの溜めに、バイト単位で補充する）----
// IDAT の中の次の1バイト。SRAM の控えに入っていて IDAT の途中なら、その場で返す（速い道）
static inline int next_byte(dec_t *d) {
    if (((d->idat_left && (d->pos >= d->in_start)) &&
         (d->pos < (d->in_start + d->in_len)))) {
        d->idat_left--;
        return d->in[((d->pos++) - d->in_start)];
    }
    return idat_byte(d);
}
// 溜めに n ビット以上あるようにする（n <= 25）
static inline bool need(dec_t *d, unsigned n) {
    while ((d->bitcnt < n)) {
        const int b = next_byte(d);
        if ((b < 0))
            return false;
        d->bitbuf |= (((uint32_t)b << d->bitcnt));
        d->bitcnt += 8;
    }
    return true;
}
static inline void drop(dec_t *d, unsigned n) {
    d->bitbuf >>= n;
    d->bitcnt -= n;
}

static int bits(dec_t *d, unsigned n) {
    if ((!n))
        return 0;
    if ((!need(d, n)))
        return -1;
    const int v = (int)(d->bitbuf & ((1u << n) - 1u));
    drop(d, n);
    return v;
}

// ---- 行の組み立て ----
// フィルタの解除。先頭の bpp バイト（左隣が無い）を分けて扱い、残りはループの中に条件を持たない
static void unfilter(dec_t *d) {
    uint8_t *r = d->cur;
    const uint8_t *p = d->prev;
    const uint32_t n = d->rowbytes, bpp = (((d->bpp < n) ? d->bpp : n));
    switch (d->filter) {
    case 1:
        for (uint32_t i = bpp; (i < n); (i++))
            r[i] = (uint8_t)(r[i] + r[(i - bpp)]);
        break;
    case 2:
        for (uint32_t i = 0; (i < n); (i++))
            r[i] = (uint8_t)(r[i] + p[i]);
        break;
    case 3:
        for (uint32_t i = 0; (i < bpp); (i++))
            r[i] = (uint8_t)(r[i] + (p[i] >> 1));
        for (uint32_t i = bpp; (i < n); (i++))
            r[i] = (uint8_t)(r[i] + ((r[(i - bpp)] + p[i]) >> 1));
        break;
    case 4: // Paeth: 左 a・上 b・左上 c のうち a + b - c に近いもの
        for (uint32_t i = 0; (i < bpp); (i++))
            r[i] = (uint8_t)(r[i] + p[i]); // 左が無いと b になる
        for (uint32_t i = bpp; (i < n); (i++)) {
            const int a = r[(i - bpp)], b = p[i], c = p[(i - bpp)];
            const int pa =
                ((((b - c) < 0) ? (c - b) : (b - c))); // |p - a| = |b - c|
            const int pb =
                ((((a - c) < 0) ? (c - a) : (a - c))); // |p - b| = |a - c|
            const int pc = (((((a + b) - (2 * c)) < 0) ? (((2 * c) - a) - b)
                                                       : ((a + b) - (2 * c))));
            r[i] = (uint8_t)(r[i] + (((pa <= pb) && (pa <= pc))
                                         ? a
                                         : ((pb <= pc) ? b : c)));
        }
        break;
    default:
        break;
    }
}

// 深さ 1/2/4 の i 番目の値
static unsigned sub_byte(const uint8_t *r, uint32_t i, unsigned depth) {
    const uint32_t bit = ((i * depth));
    return (((r[(bit >> 3)] >> ((8u - depth) - (bit & 7u))) &
             ((1u << depth) - 1u)));
}

// RGB888 の1行を返す。RGB 8 ビットはフィルタを解いた行そのまま（写さない）。ほかは d->rgb に変換する
static const uint8_t *to_rgb(dec_t *d) {
    const uint8_t *r = d->cur;
    uint8_t *o = d->rgb;
    const unsigned depth = d->info.depth;
    const uint32_t w = d->info.width;
    if (((d->info.color == 2) && (depth == 8)))
        return r;
    if (((d->info.color == 6) &&
         (depth == 8))) { // RGBA 8 ビット（よくある形）: 黒の上に重ねる
        for (uint32_t x = 0; (x < w); (x++), (r += 4), (o += 3)) {
            const unsigned a = r[3];
            if ((a == 255)) {
                o[0] = r[0];
                o[1] = r[1];
                o[2] = r[2];
            } else {
                o[0] = (uint8_t)((r[0] * a) / 255u);
                o[1] = (uint8_t)((r[1] * a) / 255u);
                o[2] = (uint8_t)((r[2] * a) / 255u);
            }
        }
        return d->rgb;
    }
    const unsigned s =
        (((depth == 16) ? 2u : 1u)); // 16 ビットは上位バイトだけ使う
    for (uint32_t x = 0; (x < w); (x++), (o += 3)) {
        unsigned rr, gg, bb, a = 255;
        switch (d->info.color) {
        case 0: {
            const unsigned v =
                (((depth >= 8) ? r[(x * s)]
                               : ((sub_byte(r, x, depth) * 255u) /
                                  ((1u << depth) - 1u))));
            rr = ((gg = ((bb = v))));
            break;
        }
        case 2:
            rr = r[((x * 3) * s)];
            gg = r[(((x * 3) * s) + s)];
            bb = r[(((x * 3) * s) + (2 * s))];
            break;
        case 3: {
            const unsigned idx =
                (((depth == 8) ? r[x] : sub_byte(r, x, depth)));
            rr = d->pal[(idx * 3)];
            gg = d->pal[((idx * 3) + 1)];
            bb = d->pal[((idx * 3) + 2)];
            a = d->trns[idx];
            break;
        }
        case 4:
            rr = ((gg = ((bb = r[((x * 2) * s)]))));
            a = r[(((x * 2) * s) + s)];
            break;
        default:
            rr = r[((x * 4) * s)];
            gg = r[(((x * 4) * s) + s)];
            bb = r[(((x * 4) * s) + (2 * s))];
            a = r[(((x * 4) * s) + (3 * s))];
            break;
        }
        if ((a != 255)) {
            rr = (((rr * a) / 255u));
            gg = (((gg * a) / 255u));
            bb = (((bb * a) / 255u));
        } // 黒の上に重ねる
        o[0] = (uint8_t)rr;
        o[1] = (uint8_t)gg;
        o[2] = (uint8_t)bb;
    }
    return d->rgb;
}

static void row_done(dec_t *d) {
    unfilter(d);
    d->row(d->y, to_rgb(d), d->user);
    uint8_t *t = d->prev;
    d->prev = d->cur;
    d->cur = t;
    d->have_filter = false;
    if (((++d->y) >= d->info.height))
        d->done = true;
    if ((!(d->y & 15u)))
        watchdog_update(); // 長い画像でもウォッチドッグを止めない
}

// 窓に溜まった出力を行へ写す（フィルタの種類の1バイト + 行の中身。中身はまとめて memcpy）
static void inflate_feed(dec_t *d) {
    while (((d->fed != d->wpos) && (!d->done))) {
        if ((!d->have_filter)) {
            const uint8_t b = d->win[((d->fed++) & (WIN - 1u))];
            if ((b > 4)) {
                d->err = "bad filter type";
                d->done = true;
                return;
            }
            d->filter = b;
            d->have_filter = true;
            d->rowpos = 0;
            continue;
        }
        const uint32_t at = ((d->fed & (WIN - 1u)));
        uint32_t n = ((d->rowbytes - d->rowpos));
        if ((n > (d->wpos - d->fed)))
            n = ((d->wpos - d->fed));
        if ((n > (WIN - at)))
            n = ((WIN - at)); // 環の終わりで切る
        memcpy((d->cur + d->rowpos), (d->win + at), n);
        d->rowpos += n;
        d->fed += n;
        if ((d->rowpos == d->rowbytes))
            row_done(d);
    }
    d->fed = d->wpos; // 画像の後ろの余り（あれば）は捨てる
}

// ---- inflate ----
static uint16_t rev_bits(uint16_t v, unsigned n) {
    uint16_t r = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        r = (uint16_t)((r << 1) | (v & 1u));
        v >>= 1;
    }
    return r;
}

static void build(huff_t *h, const uint8_t *len, unsigned n) {
    int16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (unsigned i = 0; (i < n); (i++))
        h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (unsigned i = 1; (i < 15); (i++))
        offs[(i + 1)] = (int16_t)(offs[i] + h->count[i]);
    for (unsigned i = 0; (i < n); (i++))
        if (len[i])
            h->symbol[(offs[len[i]]++)] = (uint16_t)i;
    // 速い表: 正準ハフマン符号を長さの順に割り振り、FAST_BITS 以下のものを、読んだ順（ビットを逆にした）の位置に、
    // 残りのビットのすべての組み合わせぶん書く。長い符号の位置は 0 のまま（たどる道へ）
    memset(h->fast, 0, sizeof h->fast);
    unsigned code = 0, k = 0;
    for (unsigned l = 1; (l <= FAST_BITS); (l++)) {
        for (int c = 0; (c < h->count[l]); (c++), (k++), (code++)) {
            const uint16_t ent = (uint16_t)((h->symbol[k] << 4) | l);
            for (unsigned r = rev_bits((uint16_t)code, l);
                 (r < (1u << FAST_BITS)); (r += ((1u << l))))
                h->fast[r] = ent;
        }
        code <<= 1;
    }
}

// 長い符号（または表に無い組み合わせ）: puff と同じく1ビットずつたどる（ビットは溜めから見る）
static int decode_slow(dec_t *d, const huff_t *h) {
    int code = 0, first = 0, index = 0;
    for (unsigned len = 1; (len <= 15); (len++)) {
        if ((!need(d, len)))
            return -1;
        code |= (int)((d->bitbuf >> (len - 1u)) & 1u);
        const int count = h->count[len];
        if (((code - count) < first)) {
            drop(d, len);
            return h->symbol[(index + (code - first))];
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    d->err = "bad Huffman code";
    return -1;
}

// 先に FAST_BITS ビットを補充する。正しい PNG なら伸長したデータの後ろに adler32（4 バイト）が続くので、終わりの近くでも足りる
static inline int decode(dec_t *d, const huff_t *h) {
    if ((!need(d, FAST_BITS)))
        return -1;
    const uint16_t ent = h->fast[(d->bitbuf & ((1u << FAST_BITS) - 1u))];
    if (ent) {
        drop(d, (ent & 15u));
        return ((ent >> 4));
    }
    return decode_slow(d, h);
}

static const uint16_t len_base[29] = {
    3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
                                      1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
                                      4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[30] = {
    1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
    33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
    1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[30] = {0, 0, 0,  0,  1,  1,  2,  2,  3,  3,
                                       4, 4, 5,  5,  6,  6,  7,  7,  8,  8,
                                       9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// 主ループ。ビットの溜めと窓の書き込み位置はローカル変数に持つ（構造体に置くと、窓への uint8_t の書き込みのたびに
// コンパイラが読み直す）。IDAT の境目などの遅い道へ行くときだけ構造体と同期する（SYNC / LOAD）
static bool codes(dec_t *d, const huff_t *lit, const huff_t *dist) {
    uint32_t bb = d->bitbuf, wpos = d->wpos;
    unsigned bc = d->bitcnt;
    uint8_t *const win = d->win;
    const uint16_t *const lf = lit->fast, *const df = dist->fast;
#define SYNC() (d->bitbuf = bb, d->bitcnt = bc, d->wpos = wpos)
#define LOAD() (bb = d->bitbuf, bc = d->bitcnt, wpos = d->wpos)
#define NEED(n)                                                                \
    do {                                                                       \
        if (bc < (n)) {                                                        \
            SYNC();                                                            \
            if (!need(d, (n)))                                                 \
                return false;                                                  \
            LOAD();                                                            \
        }                                                                      \
    } while (0)
#define DROP(n)                                                                \
    do {                                                                       \
        bb >>= (n);                                                            \
        bc -= (n);                                                             \
    } while (0)
    for (;;) {
        if (((wpos - d->fed) >= FEED_AT)) {
            SYNC();
            inflate_feed(d);
            if (d->err)
                return false;
            LOAD();
        }
        if (d->done) {
            SYNC();
            return true;
        }
        // 補充: SRAM の控えの、IDAT の中のバイトを溜めへ（溜めが 25 ビット以上になるまで）
        if (((bc <= 24u) && (d->pos >= d->in_start))) {
            uint32_t off = ((d->pos - d->in_start)),
                     avail = (((off < d->in_len) ? (d->in_len - off) : 0u));
            if ((avail > d->idat_left))
                avail = d->idat_left;
            const uint8_t *ip = ((d->in + off));
            uint32_t take = 0;
            while (((bc <= 24u) && (take < avail))) {
                bb |= (((uint32_t)ip[(take++)] << bc));
                bc += 8u;
            }
            d->pos += take;
            d->idat_left -= take;
        }
        NEED(FAST_BITS);
        int sym;
        unsigned ent = lf[(bb & ((1u << FAST_BITS) - 1u))];
        if (ent) {
            sym = (int)(ent >> 4);
            DROP((ent & 15u));
        } else {
            SYNC();
            sym = decode_slow(d, lit);
            if ((sym < 0))
                return false;
            LOAD();
        }
        if ((sym < 256)) {
            win[((wpos++) & (WIN - 1u))] = (uint8_t)sym;
            continue;
        }
        if ((sym == 256)) {
            SYNC();
            return true;
        }
        sym -= 257;
        if ((sym >= 29)) {
            SYNC();
            d->err = "bad length code";
            return false;
        }
        const unsigned le = len_extra[sym];
        NEED(le);
        const unsigned len = ((len_base[sym] + (bb & ((1u << le) - 1u))));
        DROP(le);
        NEED(FAST_BITS);
        int ds;
        ent = df[(bb & ((1u << FAST_BITS) - 1u))];
        if (ent) {
            ds = (int)(ent >> 4);
            DROP((ent & 15u));
        } else {
            SYNC();
            ds = decode_slow(d, dist);
            if ((ds < 0))
                return false;
            LOAD();
        }
        if ((ds >= 30)) {
            SYNC();
            d->err = "bad distance code";
            return false;
        }
        const unsigned de = dist_extra[ds];
        NEED(de);
        const uint32_t dd = ((dist_base[ds] + (bb & ((1u << de) - 1u))));
        DROP(de);
        if ((dd > wpos)) {
            SYNC();
            d->err = "distance too far back";
            return false;
        }
        // 距離 dd 前から len バイトを写す（重ならず、環の端もまたがなければ memcpy）
        uint32_t from = (((wpos - dd) & (WIN - 1u))),
                 to = ((wpos & (WIN - 1u)));
        if ((((dd >= len) && ((from + len) <= WIN)) && ((to + len) <= WIN)))
            memcpy((win + to), (win + from), len);
        else
            for (unsigned i = 0; (i < len); (i++)) {
                win[to] = win[from];
                to = (((to + 1u) & (WIN - 1u)));
                from = (((from + 1u) & (WIN - 1u)));
            }
        wpos += len;
    }
#undef SYNC
#undef LOAD
#undef NEED
#undef DROP
}

static bool stored(dec_t *d) {
    drop(
        d,
        (d->bitcnt &
         7u)); // バイトの境目へ（溜めに残る丸ごとのバイトは、先に読んだ入力として使う）
    int b[4];
    for (unsigned i = 0; (i < 4); (i++))
        if (((b[i] = bits(d, 8)) < 0))
            return false;
    const unsigned len = (((unsigned)b[0] | ((unsigned)b[1] << 8))),
                   nlen = (((unsigned)b[2] | ((unsigned)b[3] << 8)));
    if ((len != ((~nlen) & 0xFFFFu))) {
        d->err = "bad stored block";
        return false;
    }
    for (unsigned i = 0; (i < len); (i++)) {
        const int v = bits(d, 8);
        if ((v < 0))
            return false;
        d->win[((d->wpos++) & (WIN - 1u))] = (uint8_t)v;
        if (((d->wpos - d->fed) >= FEED_AT)) {
            inflate_feed(d);
            if (d->err)
                return false;
            if (d->done)
                return true;
        }
    }
    return true;
}

static bool fixed(dec_t *d, huff_t *lit, huff_t *dist) {
    uint8_t l[288];
    unsigned i = 0;
    for (; (i < 144); (i++))
        l[i] = 8;
    for (; (i < 256); (i++))
        l[i] = 9;
    for (; (i < 280); (i++))
        l[i] = 7;
    for (; (i < 288); (i++))
        l[i] = 8;
    build(lit, l, 288);
    for ((i = 0); (i < 30); (i++))
        l[i] = 5;
    build(dist, l, 30);
    return codes(d, lit, dist);
}

static bool dynamic(dec_t *d, huff_t *lit, huff_t *dist) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                      11, 4,  12, 3, 13, 2, 14, 1, 15};
    uint8_t l[320];
    const int nlen = bits(d, 5), ndist = bits(d, 5), ncode = bits(d, 4);
    if ((((nlen < 0) || (ndist < 0)) || (ncode < 0)))
        return false;
    const unsigned nl = (((unsigned)nlen + 257u)),
                   nd = (((unsigned)ndist + 1u)), nc = (((unsigned)ncode + 4u));
    if (((nl > 286) || (nd > 30))) {
        d->err = "bad dynamic block";
        return false;
    }
    memset(l, 0, 19);
    for (unsigned i = 0; (i < nc); (i++)) {
        const int v = bits(d, 3);
        if ((v < 0))
            return false;
        l[order[i]] = (uint8_t)v;
    }
    build(lit, l, 19); // 符号長の符号（一時的に lit を使う）
    unsigned i = 0;
    while ((i < (nl + nd))) {
        int sym = decode(d, lit);
        if ((sym < 0))
            return false;
        if ((sym < 16)) {
            l[(i++)] = (uint8_t)sym;
            continue;
        }
        unsigned rep;
        uint8_t val = 0;
        if ((sym == 16)) {
            if ((!i)) {
                d->err = "bad repeat";
                return false;
            }
            val = l[(i - 1)];
            const int e = bits(d, 2);
            if ((e < 0))
                return false;
            rep = ((3u + (unsigned)e));
        } else if ((sym == 17)) {
            const int e = bits(d, 3);
            if ((e < 0))
                return false;
            rep = ((3u + (unsigned)e));
        } else {
            const int e = bits(d, 7);
            if ((e < 0))
                return false;
            rep = ((11u + (unsigned)e));
        }
        if (((i + rep) > (nl + nd))) {
            d->err = "bad repeat";
            return false;
        }
        while ((rep--))
            l[(i++)] = val;
    }
    build(lit, l, nl);
    build(dist, (l + nl), nd);
    return codes(d, lit, dist);
}

static bool inflate_all(dec_t *d) {
    huff_t *lit = (&d->lit), *dist = (&d->dist);
    const int cmf = idat_byte(d), flg = idat_byte(d);
    if (((cmf < 0) || (flg < 0)))
        return false;
    if ((((cmf & 15) != 8) || (((cmf << 8) | flg) % 31))) {
        d->err = "bad zlib header";
        return false;
    }
    if ((flg & 0x20)) {
        d->err = "zlib preset dictionary";
        return false;
    }
    for (;;) {
        const int last = bits(d, 1), type = bits(d, 2);
        if (((last < 0) || (type < 0)))
            return false;
        bool ok;
        if ((type == 0))
            ok = stored(d);
        else if ((type == 1))
            ok = fixed(d, lit, dist);
        else if ((type == 2))
            ok = dynamic(d, lit, dist);
        else {
            d->err = "bad block type";
            return false;
        }
        if (((!ok) || d->err))
            return false;
        inflate_feed(d); // ブロックの終わり: 溜まった出力を行へ
        if (d->err)
            return false;
        if ((d->done || last))
            return true;
    }
}

const char *png_decode_stream(png_read_fn rd, void *ruser,
                              const png_info_t *info, uint8_t *work,
                              uint32_t work_bytes, png_row_fn row, void *user) {
    if ((work_bytes < png_work_bytes(info)))
        return "not enough work memory";
    dec_t *dp = (dec_t *)(void *)
        work; // 作業用メモリの先頭（呼び出し側が 4 バイト以上に整列して渡す）
#define d (*dp)
    memset((&d), 0, sizeof d);
    d.info = (*info);
    work += DEC_BYTES;
    d.rd = rd;
    d.ruser = ruser;
    d.row = row;
    d.user = user;
    d.rowbytes = rowbytes_of((&d.info));
    d.bpp = ((((channels(d.info.color) * d.info.depth) + 7u) / 8u));
    d.win = work;
    d.in = ((work + WIN));
    d.cur = ((d.in + IN_BYTES));
    d.prev = ((d.cur + d.rowbytes));
    d.rgb = ((d.prev + d.rowbytes));
    memset(d.prev, 0, d.rowbytes);
    memset(d.trns, 255, sizeof d.trns);
    // IDAT の前の塊を読む（PLTE・tRNS）。先頭 8 バイトは署名
    d.pos = 8;
    for (;;) {
        const uint32_t len = file_be32((&d)), type = file_be32((&d));
        if (d.err)
            return d.err;
        if ((type == 0x49444154u)) {
            d.idat_left = len;
            break;
        } // "IDAT"
        if ((type == 0x49454E44u))
            return "no image data";                     // "IEND"
        if (((type == 0x504C5445u) && (len <= 768u))) { // "PLTE"
            for (uint32_t i = 0; (i < len); (i++))
                d.pal[i] = (uint8_t)file_byte((&d));
            d.pos += 4;
            continue;
        }
        if ((((type == 0x74524E53u) && (d.info.color == 3)) &&
             (len <= 256u))) { // "tRNS"（パレットの透明度）
            for (uint32_t i = 0; (i < len); (i++))
                d.trns[i] = (uint8_t)file_byte((&d));
            d.pos += 4;
            continue;
        }
        d.pos += ((len + 4u)); // ほかの塊（と CRC）は飛ばす
    }
    if (((!inflate_all((&d))) && (!d.err)))
        d.err = "decompression failed";
    if ((d.err && (d.y < d.info.height)))
        return d.err;
    if ((d.y < d.info.height))
        return "the image data ended early";
    return NULL;
#undef d
}

// メモリ上のファイルから読む（PSRAM でもよい。IN_BYTES ずつ SRAM の控えへ写す）
typedef struct {
    const uint8_t *data;
    uint32_t size, off;
} mem_src_t;
static uint32_t mem_read(void *user, uint8_t *dst, uint32_t max) {
    mem_src_t *m = user;
    const uint32_t n =
        ((((m->size - m->off) < max) ? (m->size - m->off) : max));
    memcpy(dst, (m->data + m->off), n);
    m->off += n;
    return n;
}

const char *png_decode(const uint8_t *data, uint32_t size, uint8_t *work,
                       uint32_t work_bytes, png_row_fn row, void *user) {
    png_info_t info;
    const char *e = png_info(data, size, (&info));
    if (e)
        return e;
    mem_src_t m = {data, size, 0};
    return png_decode_stream(mem_read, (&m), (&info), work, work_bytes, row,
                             user);
}
