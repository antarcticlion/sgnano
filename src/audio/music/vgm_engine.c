// VGM の再生エンジン（2026-11-07）。説明は vgm_engine.h
// 時間の進め方: 命令を待ち（0x61・0x62・0x63・0x7n）まで進め、待ちの分のフレームを各チップから 44.1kHz で作って混ぜる。
// 待ちの間はチップへの書き込みが無いので、ymfm・SegaPCM はまとめて作る。DAC ストリーム（0x90〜0x95）だけは
// 44.1kHz の 1 標本ごとに進め、そのたびに OKIM6258 へデータを送る（X68000 の VGM の ADPCM）。
// 頭の項目は、データの始まり（0x34 の印。古い版は 0x40）より手前のものだけを読む。1.51 の曲はデータが 0x80 から始まり、
// その後ろ（OKIM6258 のクロックの 0x90 など）は頭ではなく曲のデータ（2026-11-07 の実機: Out Run・Darius で取り違えた）
#include "vgm_engine.h"
#include "vgm_chips.h"
#include "miniz_tinfl.h"

#include <string.h>

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
extern void mb_gate_clear_qmi_self(void);
static inline void vgm_sram_phase(const void *one) {
    if ((((uintptr_t)one >> 28) == 2u))
        mb_gate_clear_qmi_self();
}
#else
static inline void vgm_sram_phase(const void *one) {
    (void)one;
}
#endif

#define BLOCK                                                                  \
    128u // 1 回に作るフレーム数（命令の待ちで短くなる）。混ぜ場を SRAM に取るので 128（2026-11-08 に 256 から）
#define MAX_BLOCKS 256u
#define MAX_STREAMS 8u

static vgm_mem_t mem;
void vgm_set_mem(const vgm_mem_t *m) {
    mem = (*m);
}
void *vgm_alloc(uint32_t bytes) {
    return ((mem.alloc ? mem.alloc(bytes) : NULL));
}
void vgm_free(void *p) {
    if ((p && mem.free))
        mem.free(p);
}
// 速い置き場（SRAM など）: 取れなければふつうの置き場。返すときにどちらから取ったかを見分けるため、頭に 8 バイトの印を付ける
void *vgm_alloc_fast(uint32_t bytes) {
    uint32_t *p = ((mem.alloc_fast ? mem.alloc_fast((bytes + 8u)) : NULL));
    if (p) {
        p[0] = 0x46415354u;
        return ((p + 2));
    } // "FAST"
    p = vgm_alloc((bytes + 8u));
    if (p)
        p[0] = 0;
    return ((p ? (p + 2) : NULL));
}
void vgm_free_fast(void *q) {
    if ((!q))
        return;
    uint32_t *p = (((uint32_t *)q - 2));
    if (((p[0] == 0x46415354u) && mem.free_fast))
        mem.free_fast(p);
    else
        vgm_free(p);
}

typedef struct {
    // 曲
    const uint8_t *d;
    uint32_t len, hdr_end, pos, loop_pos, wait_left;
    uint8_t *owned; // 展開した .vgz（閉じるとき返す）
    unsigned loops, loops_done;
    bool ended;
    uint64_t played;
    vgm_info_t info;
    // チップ
    bool have_opn, have_opn2, have_opm, have_oki, have_spcm;
    bool have_ssg[2], have_sn[2], have_ym2612, have_ym2610, ym2610_b, have_nes,
        have_msm, ssg_is_ay;
    bool have_ym2608, have_ym3812, have_ym3526, have_ymf262;
    bool have_c140, have_fds, have_huc6280, have_k051649;
    bool have_oki6295, have_k054539, have_c352;
    bool have_ym2612_2,
        have_rf5c[2];        // YM2612 の 2 台目・RF5C68 / RF5C164（2026-11-13）
    uint32_t ym2612_dac_pos; // VGM 0x8n が読む YM2612 の PCM バンクの位置
    // 出力（チップごと）
    unsigned nout;
    uint32_t out_chip[VGM_MAX_OUT];
    uint8_t oi_opn[2], oi_opm, oi_ssg[2], oi_oki,
        oi_spcm; // チップ -> 出力の番号
    uint8_t oi_sn[2], oi_ym2612, oi_ym2610, oi_nes, oi_msm;
    uint8_t oi_ym2608, oi_ym3812, oi_ym3526, oi_ymf262;
    uint8_t oi_c140, oi_fds, oi_huc6280, oi_k051649;
    uint8_t oi_oki6295, oi_k054539, oi_c352;
    uint8_t oi_ym2612_2, oi_rf5c[2];
    // データブロック（型 0x00〜0x3F は DAC ストリームのバンク）。書き出しのときは p = NULL で foff（ファイルの中の位置）
    struct {
        uint8_t type;
        const uint8_t *p;
        uint32_t len, bank_off, foff;
    } blk[MAX_BLOCKS];
    unsigned nblk, last_blk;
    uint32_t bank_len[0x40];
    // DAC ストリーム
    struct {
        bool used, playing, loop, reverse;
        uint8_t chip, reg, bank, step_size, step_base;
        uint8_t chip2; // 2 台目のチップへ（0x90 のチップの bit7）
        uint32_t freq, acc, start, pos, left, total;
    } ds[MAX_STREAMS];
    // 作業場
    struct vgm_work *w;                  // 混ぜ場（毎標本触る。速い置き場から）
    int16_t tmp[VGM_MAX_OUT][BLOCK * 2]; // vgm_render（1 本に混ぜる）の受け場
    // 書き出し（vgm_open_src、2026-11-16）: 曲は read で要る所だけを 4KB のページで引く。d は頭の写し（hdr / hdr8 が読む）
    bool paged;
    vgm_src_t src;
    uint8_t *head;   // 頭の写し（d がこれを指す）
    uint8_t *pg_buf; // ページ（PG_WAYS 本ずつの組）
    uint32_t *pg_tag, *pg_age,
        pg_tick; // ページの番号 + 1（0 = 空き）と、最後に使った時刻
    unsigned pg_sets;
    void *copies
        [MAX_BLOCKS]; // 中身をそのまま指すチップ（SegaPCM・YM2610・YM2608）へ渡した写し
    unsigned ncopies;
    bool read_err;
    uint8_t gain; // 合算後の出力ゲイン（%、既定 100。0..100）
} vgm_t;
// 毎標本足し込む混ぜ場は速い置き場（ファームは SRAM）から別に取る（2026-11-08）。PSRAM はキャッシュを通っても、
// フラッシュのコードとキャッシュを取り合う（Power Drift の 4 曲目で、ここまで直して 96%）
struct vgm_work {
    int32_t mix[VGM_MAX_OUT][BLOCK * 2];
    int32_t
        one[BLOCK * 2]; // 1 チップぶん（倍率を掛けてから出力の混ぜ場へ足す）
};
static vgm_t *V;

static uint32_t le32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}
static uint32_t hdr(uint32_t off) {
    return ((((off + 4u) <= V->hdr_end) ? le32((V->d + off)) : 0u));
} // 頭の中だけ
// チップのクロック（下 30 ビット）。64MHz を越えるものは無いものとする（2026-12-05、意地悪テスト。
// 壊れた VGM が十数個のチップに数億 Hz を名乗り、1 標本ごとの計算が膨れてウォッチドッグで再起動した。
// 本物で最も速いのは QSound・YMF278B などの数十 MHz）
#define VGM_CLK_MAX (64u * 1000u * 1000u)
static uint32_t clk(uint32_t off) {
    const uint32_t c = ((hdr(off) & 0x3FFFFFFFu));
    if ((c > VGM_CLK_MAX)) {
        printf("[vgm] chip clock at 0x%02lx is %lu Hz: ignored\n",
               (unsigned long)off, (unsigned long)c);
        return 0u;
    }
    return c;
}
static uint8_t hdr8(uint32_t off) {
    return (((off < V->hdr_end) ? V->d[off] : 0u));
}

// ---------------- 書き出しのページのキャッシュ（2026-11-16、積み残し #82）----------------
// 4KB のページ、PG_WAYS 本の組（番号 % 組の数）。外れたら組の中でいちばん古いものを読み直す。命令の列は頭から順に、
// PCM の音の素は声ごとに順に読むので、1MB ほどあればよく当たる。書き出しは実時間でなくてよい（読むのは USB）
#define PG_SHIFT 12u
#define PG_BYTES (1u << PG_SHIFT)
#define PG_WAYS 4u
uint8_t vgm_page_byte(uint32_t off) {
    if ((((!V) || (!V->paged)) || (off >= V->src.len)))
        return 0xFFu;
    const uint32_t pn = ((off >> PG_SHIFT));
    const unsigned set = ((pn % V->pg_sets));
    uint32_t *tag = (&V->pg_tag[(set * PG_WAYS)]),
             *age = (&V->pg_age[(set * PG_WAYS)]);
    unsigned w = 0;
    for (unsigned i = 0; (i < PG_WAYS); (i++)) {
        if ((tag[i] == (pn + 1u))) {
            age[i] = (++V->pg_tick);
            return V->pg_buf[(((((size_t)set * PG_WAYS) + i) * PG_BYTES) +
                              (off & (PG_BYTES - 1u)))];
        }
        if ((age[i] < age[w]))
            w = i;
    }
    uint8_t *page = (&V->pg_buf[((((size_t)set * PG_WAYS) + w) * PG_BYTES)]);
    const uint32_t base = ((pn << PG_SHIFT));
    const uint32_t n =
        ((((V->src.len - base) < PG_BYTES) ? (V->src.len - base) : PG_BYTES));
    if (V->src.read(V->src.user, base, page, n)) {
        V->read_err = true;
        memset(page, 0xFF, n);
    }
    tag[w] = ((pn + 1u));
    age[w] = (++V->pg_tick);
    return page[(off & (PG_BYTES - 1u))];
}
static uint8_t B(uint32_t off) {
    return ((V->paged ? vgm_page_byte(off) : V->d[off]));
} // 曲の 1 バイト（どちらの形でも）
static void pg_copy(uint32_t off, uint8_t *dst, uint32_t n) {
    for (uint32_t i = 0; (i < n); (i++))
        dst[i] = vgm_page_byte((off + i));
}

// ---------------- gzip ----------------
static const char *gunzip(const uint8_t *raw, uint32_t size) {
    if (((size < 18u) || (raw[2] != 8u)))
        return "unknown gzip method";
    const uint8_t flg = raw[3];
    uint32_t p = 10;
    if ((flg & 4u))
        p += ((2u + (uint32_t)(raw[p] | (raw[(p + 1u)] << 8))));
    if ((flg & 8u)) {
        while (((p < size) && raw[p]))
            p++;
        p++;
    }
    if ((flg & 16u)) {
        while (((p < size) && raw[p]))
            p++;
        p++;
    }
    if ((flg & 2u))
        p += 2u;
    const uint32_t isize = le32(((raw + size) - 4u));
    if ((((p >= (size - 8u)) || (!isize)) || (isize > ((32u * 1024u) * 1024u))))
        return "broken gzip header";
    uint8_t *out = vgm_alloc(isize);
    if ((!out))
        return "not enough memory to unpack the .vgz";
    // 展開の状態（約 11KB）は置き場から取る（tinfl_decompress_mem_to_mem はスタックに置く。ファームの音楽のタスクの
    // スタックは VGM のとき SRAM の 8KB なので溢れる。2026-11-08）。中身は tinfl_decompress_mem_to_mem と同じ
    tinfl_decompressor *dc = vgm_alloc(sizeof *dc);
    if ((!dc)) {
        vgm_free(out);
        return "not enough memory to unpack the .vgz";
    }
    tinfl_init(dc);
    size_t in_n = (((size - 8u) - p)), out_n = isize;
    const tinfl_status st =
        tinfl_decompress(dc, (raw + p), (&in_n), out, out, (&out_n),
                         TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    vgm_free(dc);
    if (((st != TINFL_STATUS_DONE) || (out_n != isize))) {
        vgm_free(out);
        return "the .vgz could not be unpacked";
    }
    V->owned = out;
    V->d = out;
    V->len = isize;
    return NULL;
}

// ---------------- GD3（UTF-16LE -> UTF-8） ----------------
static void parse_gd3(void) {
    const uint32_t g = ((hdr(0x14) ? (0x14u + hdr(0x14)) : 0u));
    if (((((((!g) || ((g + 12u) > V->len)) || (B(g) != 'G')) ||
           (B((g + 1u)) != 'd')) ||
          (B((g + 2u)) != '3')) ||
         (B((g + 3u)) != ' ')))
        return;
    char *dst[6] = {V->info.track,   V->info.track_jp, V->info.game,
                    V->info.game_jp, V->info.system,   V->info.author};
    const int which[11] = {
        0, 1,  2,  3,  4, -1,
        5, -1, -1, -1, -1}; // 曲名 英・日、ゲーム 英・日、機種 英、作者 英
    uint32_t p = ((g + 12u));
    const uint32_t glen =
        (((((uint32_t)B((g + 8u)) | ((uint32_t)B((g + 9u)) << 8)) |
           ((uint32_t)B((g + 10u)) << 16)) |
          ((uint32_t)B((g + 11u)) << 24)));
    const uint32_t end =
        (((((g + 12u) + glen) < V->len) ? ((g + 12u) + glen) : V->len));
    for (unsigned k = 0; ((k < 11u) && ((p + 1u) < end)); (k++)) {
        char *o = (((which[k] >= 0) ? dst[which[k]] : NULL));
        unsigned n = 0;
        while (((p + 1u) < end)) {
            uint32_t c = (((uint32_t)B(p) | ((uint32_t)B((p + 1u)) << 8)));
            p += 2u;
            if ((!c))
                break;
            if ((((c >= 0xD800u) && (c < 0xDC00u)) && ((p + 1u) < end))) {
                const uint32_t lo =
                    (((uint32_t)B(p) | ((uint32_t)B((p + 1u)) << 8)));
                if (((lo >= 0xDC00u) && (lo < 0xE000u))) {
                    c = (((0x10000u + ((c - 0xD800u) << 10)) + (lo - 0xDC00u)));
                    p += 2u;
                }
            }
            if ((!o))
                continue;
            if (((c == '\n') || (c == '\r')))
                c = ' ';
            char b[4];
            unsigned m;
            if ((c < 0x80u)) {
                b[0] = (char)c;
                m = 1;
            } else if ((c < 0x800u)) {
                b[0] = (char)(0xC0u | (c >> 6));
                b[1] = (char)(0x80u | (c & 0x3Fu));
                m = 2;
            } else if ((c < 0x10000u)) {
                b[0] = (char)(0xE0u | (c >> 12));
                b[1] = (char)(0x80u | ((c >> 6) & 0x3Fu));
                b[2] = (char)(0x80u | (c & 0x3Fu));
                m = 3;
            } else {
                b[0] = (char)(0xF0u | (c >> 18));
                b[1] = (char)(0x80u | ((c >> 12) & 0x3Fu));
                b[2] = (char)(0x80u | ((c >> 6) & 0x3Fu));
                b[3] = (char)(0x80u | (c & 0x3Fu));
                m = 4;
            }
            if (((n + m) < 96u)) {
                memcpy((o + n), b, m);
                n += m;
            }
        }
        if (o)
            o[n] = 0;
    }
}

// ---------------- データブロック ----------------
static void data_block(uint8_t type, const uint8_t *p, uint32_t len) {
    if ((type < 0x40u)) { // DAC ストリームのデータ（型ごとに続けてつなぐ）
        if ((V->nblk < MAX_BLOCKS)) {
            V->blk[V->nblk].type = type;
            V->blk[V->nblk].p = p;
            V->blk[V->nblk].len = len;
            V->blk[V->nblk].bank_off = V->bank_len[type];
            V->nblk++;
        }
        V->bank_len[type] += len;
        if (((type == 0x07u) && V->have_nes))
            vgm_nes_dpcm(p, len); // NES APU の DPCM 標本
    } else if (
        (((type == 0x80u) && (len >= 8u)) &&
         V->have_spcm)) { // SegaPCM の ROM: [ROM の大きさ 4][始まり 4][中身]
        vgm_spcm_rom(le32(p), le32((p + 4u)), (p + 8u), (len - 8u));
    } else if (((((type == 0x82u) || (type == 0x83u)) && (len >= 8u)) &&
                V->have_ym2610)) {
        vgm_ym2610_rom(type, le32(p), le32((p + 4u)), (p + 8u),
                       (len - 8u)); // YM2610 の ADPCM-A/B ROM
    } else if ((((type == 0x81u) && (len >= 8u)) && V->have_ym2608)) {
        vgm_ym2608_rom(type, le32(p), le32((p + 4u)), (p + 8u),
                       (len - 8u)); // YM2608 の DELTA-T（ADPCM-B）ROM
    } else if ((((type == 0x8Bu) && (len >= 8u)) && V->have_oki6295)) {
        vgm_oki6295_rom(le32(p), le32((p + 4u)), (p + 8u),
                        (len - 8u)); // OKIM6295 の ADPCM ROM
    } else if ((((type == 0x8Cu) && (len >= 8u)) && V->have_k054539)) {
        vgm_k054539_rom(le32(p), le32((p + 4u)), (p + 8u),
                        (len - 8u)); // K054539 の PCM ROM
    } else if ((((type == 0x8Du) && (len >= 8u)) && V->have_c140)) {
        vgm_c140_rom(le32(p), le32((p + 4u)), (p + 8u),
                     (len - 8u)); // C140 の PCM ROM
    } else if ((((type == 0x92u) && (len >= 8u)) && V->have_c352)) {
        vgm_c352_rom(le32(p), le32((p + 4u)), (p + 8u),
                     (len - 8u)); // C352 の PCM ROM
    } else if (((((type == 0xC0u) || (type == 0xC1u)) && (len >= 2u)) &&
                V->have_rf5c[(type - 0xC0u)])) {
        vgm_rf5c_ram((type - 0xC0u), ((uint32_t)p[0] | ((uint32_t)p[1] << 8)),
                     (p + 2u),
                     (len - 2u)); // RF5C68 / RF5C164 の RAM（2026-11-13）
    } else if ((((type == 0xC2u) && (len >= 2u)) && V->have_nes)) {
        vgm_nes_ram(((uint32_t)p[0] | ((uint32_t)p[1] << 8)), (p + 2u),
                    (len - 2u)); // NES APU の RAM
    }
}
static int bank_byte(uint8_t type, uint32_t off) {
    const unsigned l = V->last_blk;
    if (((((l < V->nblk) && (V->blk[l].type == type)) &&
          (off >= V->blk[l].bank_off)) &&
         ((off - V->blk[l].bank_off) < V->blk[l].len)))
        return ((V->blk[l].p ? V->blk[l].p[(off - V->blk[l].bank_off)]
                             : vgm_page_byte(((V->blk[l].foff + off) -
                                              V->blk[l].bank_off))));
    for (unsigned i = 0; (i < V->nblk); (i++))
        if ((((V->blk[i].type == type) && (off >= V->blk[i].bank_off)) &&
             ((off - V->blk[i].bank_off) < V->blk[i].len))) {
            V->last_blk = i;
            return ((V->blk[i].p ? V->blk[i].p[(off - V->blk[i].bank_off)]
                                 : vgm_page_byte(((V->blk[i].foff + off) -
                                                  V->blk[i].bank_off))));
        }
    return -1;
}

// 書き出しのデータブロック（2026-11-16）: 中身はファイルの中（foff から len バイト）のまま。PCM の ROM の断片を使うチップには
// 仮のポインタを、中身をそのまま指すチップには写しを、RAM へ写すものには小分けにして渡す
static void *copy_block(uint32_t foff, uint32_t len) {
    if ((V->ncopies >= MAX_BLOCKS))
        return NULL;
    uint8_t *c = vgm_alloc((len ? len : 1u));
    if ((!c))
        return NULL;
    pg_copy(foff, c, len);
    V->copies[(V->ncopies++)] = c;
    return c;
}
static uint32_t pg32(uint32_t off) {
    return (((((uint32_t)vgm_page_byte(off) |
               ((uint32_t)vgm_page_byte((off + 1u)) << 8)) |
              ((uint32_t)vgm_page_byte((off + 2u)) << 16)) |
             ((uint32_t)vgm_page_byte((off + 3u)) << 24)));
}
static void data_block_paged(uint8_t type, uint32_t foff, uint32_t len) {
    const uint8_t *vp =
        (const uint8_t
             *)(uintptr_t)((VGM_VPTR_BASE + foff) +
                           8u); // ROM の頭（大きさ・始まりの 8 バイト）の後ろ
    if ((type < 0x40u)) {
        if ((V->nblk < MAX_BLOCKS)) {
            V->blk[V->nblk].type = type;
            V->blk[V->nblk].p = NULL;
            V->blk[V->nblk].foff = foff;
            V->blk[V->nblk].len = len;
            V->blk[V->nblk].bank_off = V->bank_len[type];
            V->nblk++;
        }
        V->bank_len[type] += len;
        if (((type == 0x07u) && V->have_nes)) {
            const uint8_t *c =
                copy_block(foff, ((len < 0x8000u) ? len : 0x8000u));
            if (c)
                vgm_nes_dpcm(c, ((len < 0x8000u) ? len : 0x8000u));
        }
    } else if ((((type == 0x80u) && (len >= 8u)) && V->have_spcm)) {
        const uint8_t *c = copy_block((foff + 8u), (len - 8u));
        if (c)
            vgm_spcm_rom(pg32(foff), pg32((foff + 4u)), c, (len - 8u));
    } else if (((((type == 0x82u) || (type == 0x83u)) && (len >= 8u)) &&
                V->have_ym2610)) {
        const uint8_t *c = copy_block((foff + 8u), (len - 8u));
        if (c)
            vgm_ym2610_rom(type, pg32(foff), pg32((foff + 4u)), c, (len - 8u));
    } else if ((((type == 0x81u) && (len >= 8u)) && V->have_ym2608)) {
        const uint8_t *c = copy_block((foff + 8u), (len - 8u));
        if (c)
            vgm_ym2608_rom(type, pg32(foff), pg32((foff + 4u)), c, (len - 8u));
    } else if ((((type == 0x8Bu) && (len >= 8u)) && V->have_oki6295)) {
        vgm_oki6295_rom(pg32(foff), pg32((foff + 4u)), vp, (len - 8u));
    } else if ((((type == 0x8Cu) && (len >= 8u)) && V->have_k054539)) {
        vgm_k054539_rom(pg32(foff), pg32((foff + 4u)), vp, (len - 8u));
    } else if ((((type == 0x8Du) && (len >= 8u)) && V->have_c140)) {
        vgm_c140_rom(pg32(foff), pg32((foff + 4u)), vp, (len - 8u));
    } else if ((((type == 0x92u) && (len >= 8u)) && V->have_c352)) {
        vgm_c352_rom(pg32(foff), pg32((foff + 4u)), vp, (len - 8u));
    } else if ((((((type == 0xC0u) || (type == 0xC1u)) && (len >= 2u)) &&
                 V->have_rf5c[(type - 0xC0u)]) ||
                (((type == 0xC2u) && (len >= 2u)) && V->have_nes))) {
        const uint32_t to = (((uint32_t)vgm_page_byte(foff) |
                              ((uint32_t)vgm_page_byte((foff + 1u)) << 8)));
        uint8_t chunk[256];
        for (uint32_t k = 0;
             ((k + 2u) < len);) { // RAM へ写すので、小分けにして渡す
            const uint32_t n =
                (((((len - 2u) - k) < sizeof chunk) ? ((len - 2u) - k)
                                                    : (uint32_t)sizeof chunk));
            pg_copy(((foff + 2u) + k), chunk, n);
            if ((type == 0xC2u))
                vgm_nes_ram((to + k), chunk, n);
            else
                vgm_rf5c_ram((type - 0xC0u), (to + k), chunk, n);
            k += n;
        }
    }
}

// ---------------- DAC ストリーム（いまは OKIM6258 = 型 0x17 へだけ送る） ----------------
static void ds_start(unsigned s, uint32_t start, uint8_t mode, uint32_t len) {
    if (((s >= MAX_STREAMS) || (!V->ds[s].used)))
        return;
    typeof(V->ds[0]) *t = (&V->ds[s]);
    if ((start != 0xFFFFFFFFu))
        t->start = start;
    const unsigned step = ((t->step_size ? t->step_size : 1u));
    switch ((mode & 3u)) {
    case 1:
        t->total = len;
        break; // 命令の数
    case 2:
        t->total = (uint32_t)(((uint64_t)len * t->freq) / 1000u);
        break; // ミリ秒
    case 3:
        t->total = (((V->bank_len[(t->bank & 0x3Fu)] > t->start)
                         ? ((V->bank_len[(t->bank & 0x3Fu)] - t->start) / step)
                         : 0u));
        break;
    default:
        break; // 0: 長さはそのまま
    }
    t->loop = (((mode & 0x80u) != 0));
    t->reverse = (((mode & 0x10u) != 0));
    t->pos = ((t->start + t->step_base));
    t->left = t->total;
    t->acc = 0;
    t->playing = ((t->left != 0));
}
static void ds_tick(void) {
    for (unsigned s = 0; (s < MAX_STREAMS); (s++)) {
        typeof(V->ds[0]) *t = (&V->ds[s]);
        if ((!t->playing))
            continue;
        t->acc += t->freq;
        while (((t->acc >= VGM_RATE) && t->playing)) {
            t->acc -= VGM_RATE;
            const int b = bank_byte((t->bank & 0x3Fu), t->pos);
            if ((((b >= 0) && (t->chip == 0x17u)) && V->have_oki))
                vgm_oki_write(t->reg, (uint8_t)b);
            else if ((((b >= 0) && (t->chip == 0x2Cu)) && V->have_msm))
                vgm_msm_reg(t->reg, (uint8_t)b); // MSM5205
            else if ((((b >= 0) && (t->chip == 0x02u)) && (t->reg == 0x2Au)))
                vgm_ym2612_dac(t->chip2,
                               (uint8_t)b); // YM2612 の DAC（2026-11-13）
            const unsigned step = ((t->step_size ? t->step_size : 1u));
            t->pos = ((t->reverse ? (t->pos - step) : (t->pos + step)));
            if (((--t->left) == 0u)) {
                if (t->loop) {
                    t->pos = ((t->start + t->step_base));
                    t->left = t->total;
                } else
                    t->playing = false;
            }
        }
    }
}

// ---------------- 開く ----------------
static void chips_open(void) {
    const uint32_t c_opm = (clk(0x30)),
                   c_spcm = (clk(0x38));
    const uint32_t c_opn = (clk(0x44)),
                   c_oki = (clk(0x90));
    const uint32_t c_sn = (clk(0x0C)),
                   c_ym2612 = (clk(0x2C)); // bit30 = 2 台目、bit31 = YM3438
    // YM2610・NES は bit31 が印（B 版・FDS）なので、clk() で上限だけ確かめて印は残す
    const uint32_t c_ym2610 =
                       (clk(0x4C) ? (hdr(0x4C) & 0x7FFFFFFFu) : 0u),
                   c_nes = (clk(0x84) ? (hdr(0x84) & 0x7FFFFFFFu) : 0u);
    const uint32_t c_msm = (clk(0xF0));
    const uint32_t c_ym2608 = (clk(0x48)),
                   c_ym3812 = (clk(0x50));
    const uint32_t c_ym3526 = (clk(0x54)),
                   c_ymf262 = (clk(0x5C));
    const uint32_t c_c140 = (clk(0xA8)),
                   c_huc = (clk(0xA4));
    const uint32_t c_k051 = (clk(0x9C));
    const uint32_t c_oki6295 = (clk(0x98)),
                   c_k054539 = (clk(0xA0));
    uint32_t c_c352 = (clk(0xDC));
    const uint8_t c352_div = hdr8(0xD6);
    uint32_t c_ssg = (clk(0x74));
    if (c_opn) {
        V->have_opn = vgm_opn_open(0, c_opn);
        if ((V->have_opn && (hdr(0x44) & 0x40000000u)))
            V->have_opn2 = vgm_opn_open(1, c_opn); // 2 個（bit30）
    }
    if (c_opm)
        V->have_opm = vgm_opm_open(c_opm);
    if (c_sn) {
        V->have_sn[0] =
            vgm_sn_open(0, c_sn, (uint16_t)hdr(0x28), hdr8(0x2A), hdr8(0x2B));
        if ((V->have_sn[0] && (hdr(0x0C) & 0x40000000u)))
            V->have_sn[1] = vgm_sn_open(1, c_sn, (uint16_t)hdr(0x28),
                                        hdr8(0x2A), hdr8(0x2B));
    }
    if (c_ym2612) {
        V->have_ym2612 = vgm_ym2612_open(0, c_ym2612);
        if ((V->have_ym2612 && (hdr(0x2C) & 0x40000000u)))
            V->have_ym2612_2 =
                vgm_ym2612_open(1, c_ym2612); // 2 台（bit30。セガ System 18）
    }
    { // RF5C68（0x40）・RF5C164（0x6C）（2026-11-13、Moonwalker）
        const uint32_t c_rf68 =
                           (((V->hdr_end > 0x40u) ? clk(0x40)
                                                  : 0u)),
                       c_rf164 = (clk(0x6C));
        if (c_rf68)
            V->have_rf5c[0] = vgm_rf5c_open(0, c_rf68);
        if (c_rf164)
            V->have_rf5c[1] = vgm_rf5c_open(1, c_rf164);
    }
    if (c_ym2610) {
        V->ym2610_b = (((hdr(0x4C) & 0x80000000u) != 0));
        V->have_ym2610 = vgm_ym2610_open(c_ym2610, V->ym2610_b);
    }
    if (c_ym2608)
        V->have_ym2608 = vgm_ym2608_open(c_ym2608);
    if (c_ym3812)
        V->have_ym3812 = vgm_ym3812_open(c_ym3812);
    if (c_ym3526)
        V->have_ym3526 = vgm_ym3526_open(c_ym3526);
    if (c_ymf262)
        V->have_ymf262 = vgm_ymf262_open(c_ymf262);
    if (c_ssg) {
        const bool ssg2 = (((hdr(0x74) & 0x40000000u) !=
                            0)); // bit30 = 2 台目（Alcon は 2xAY-3-8910）
        if ((hdr8(0x79) & 0x10u))
            c_ssg /= 2u; // YM2149 の 26 番ピン（クロックを半分に）
        V->ssg_is_ay = ((hdr8(0x78) <
                         0x10u)); // 0x00-0x03 = AY-3-8910 系、0x10- = YM2149 系
        V->have_ssg[0] = vgm_ssg_open(0, c_ssg);
        if ((V->have_ssg[0] && ssg2))
            V->have_ssg[1] = vgm_ssg_open(1, c_ssg);
    }
    if (c_nes)
        V->have_nes = vgm_nes_open(c_nes);
    if ((c_nes && (hdr(0x84) & 0x80000000u)))
        V->have_fds = vgm_fds_open(c_nes); // FDS は 0x84 の bit31
    if (c_huc)
        V->have_huc6280 = vgm_huc6280_open(c_huc);
    if (c_k051)
        V->have_k051649 =
            vgm_k051649_open(c_k051, ((hdr(0x9C) & 0x80000000u) != 0));
    if ((c_c140 && (hdr8(0x96) != 2u)))
        V->have_c140 = vgm_c140_open(c_c140, hdr8(0x96));
    if (c_oki6295)
        V->have_oki6295 =
            vgm_oki6295_open(c_oki6295, ((hdr(0x98) & 0x80000000u) != 0));
    if (c_k054539)
        V->have_k054539 = vgm_k054539_open(c_k054539, hdr8(0x95));
    if (c_c352) {
        if (c352_div)
            c_c352 = (((c_c352 * 72u) / c352_div));
        V->have_c352 = vgm_c352_open(c_c352, ((hdr(0xDC) & 0x80000000u) != 0));
    }
    if (c_msm)
        V->have_msm = vgm_msm_open(c_msm, hdr8(0xD7));
    if (c_oki)
        V->have_oki = vgm_oki_open(c_oki, hdr8(0x94));
    if (c_spcm)
        V->have_spcm = vgm_spcm_open(c_spcm, hdr(0x3C));
    // 出力の番号をチップの順に振る（5 つ目からは 4 つ目にまとめる）
    // FM を先、PSG・PCM を後に（画面の chips: と同じ順。2026-11-08: Sonic で YM2612 が voice 0 になるように）。
    // PSG 系（SN76489 x1〜2・AY-3-8910/YM2149 x1〜2）は 1 つのボイスにまとめる（2026-11-09、ユーザー指示）
    enum { GRP_PSG = 1 };
    const struct {
        bool have;
        uint32_t chip;
        uint8_t *oi;
        uint8_t group;
    } ch[] = {
        {V->have_ym2612, VGM_CHIP_YM2612, (&V->oi_ym2612), 0},
        {V->have_ym2612_2, VGM_CHIP_YM2612x2, (&V->oi_ym2612_2), 0},
        {V->have_opn, VGM_CHIP_YM2203, (&V->oi_opn[0]), 0},
        {V->have_opn2, VGM_CHIP_YM2203x2, (&V->oi_opn[1]), 0},
        {V->have_ym2610, ((V->ym2610_b ? VGM_CHIP_YM2610B : VGM_CHIP_YM2610)),
         (&V->oi_ym2610), 0},
        {V->have_ym2608, VGM_CHIP_YM2608, (&V->oi_ym2608), 0},
        {V->have_opm, VGM_CHIP_YM2151, (&V->oi_opm), 0},
        {V->have_ymf262, VGM_CHIP_YMF262, (&V->oi_ymf262), 0},
        {V->have_ym3812, VGM_CHIP_YM3812, (&V->oi_ym3812), 0},
        {V->have_ym3526, VGM_CHIP_YM3526, (&V->oi_ym3526), 0},
        {V->have_ssg[0], ((V->ssg_is_ay ? VGM_CHIP_AY8910 : VGM_CHIP_YM2149)),
         (&V->oi_ssg[0]), GRP_PSG},
        {V->have_ssg[1],
         ((V->ssg_is_ay ? VGM_CHIP_AY8910x2 : VGM_CHIP_YM2149x2)),
         (&V->oi_ssg[1]), GRP_PSG},
        {V->have_sn[0], VGM_CHIP_SN76489, (&V->oi_sn[0]), GRP_PSG},
        {V->have_sn[1], VGM_CHIP_SN76489x2, (&V->oi_sn[1]), GRP_PSG},
        {V->have_nes, VGM_CHIP_NES_APU, (&V->oi_nes), 0},
        {V->have_c140, VGM_CHIP_C140, (&V->oi_c140), 0},
        {V->have_fds, VGM_CHIP_FDS, (&V->oi_fds), 0},
        {V->have_huc6280, VGM_CHIP_HUC6280, (&V->oi_huc6280), 0},
        {V->have_k051649, VGM_CHIP_K051649, (&V->oi_k051649), 0},
        {V->have_oki6295, VGM_CHIP_OKIM6295, (&V->oi_oki6295), 0},
        {V->have_k054539, VGM_CHIP_K054539, (&V->oi_k054539), 0},
        {V->have_c352, VGM_CHIP_C352, (&V->oi_c352), 0},
        {V->have_rf5c[0], VGM_CHIP_RF5C68, (&V->oi_rf5c[0]), 0},
        {V->have_rf5c[1], VGM_CHIP_RF5C164, (&V->oi_rf5c[1]), 0},
        {V->have_spcm, VGM_CHIP_SEGAPCM, (&V->oi_spcm), 0},
        {V->have_oki, VGM_CHIP_OKIM6258, (&V->oi_oki), 0},
        {V->have_msm, VGM_CHIP_MSM5205, (&V->oi_msm), 0}};
    unsigned psg_out = 0xFFu;
    for (unsigned i = 0; (i < (sizeof ch / sizeof ch[0])); (i++)) {
        if ((!ch[i].have))
            continue;
        unsigned k;
        if ((ch[i].group == GRP_PSG)) {
            if ((psg_out == 0xFFu))
                psg_out = (((V->nout < VGM_MAX_OUT) ? (V->nout++)
                                                    : (VGM_MAX_OUT - 1u)));
            k = psg_out;
        } else
            k = (((V->nout < VGM_MAX_OUT) ? (V->nout++) : (VGM_MAX_OUT - 1u)));
        *ch[i].oi = (uint8_t)k;
        V->out_chip[k] |= ch[i].chip;
    }
    V->info.chips =
        ((((((((((((((((((((((((((((V->have_opn ? VGM_CHIP_YM2203 : 0u) |
                                   (V->have_opn2 ? VGM_CHIP_YM2203x2 : 0u)) |
                                  (V->have_opm ? VGM_CHIP_YM2151 : 0u)) |
                                 (V->have_sn[0] ? VGM_CHIP_SN76489 : 0u)) |
                                (V->have_sn[1] ? VGM_CHIP_SN76489x2 : 0u)) |
                               (V->have_ym2612 ? VGM_CHIP_YM2612 : 0u)) |
                              (V->have_nes ? VGM_CHIP_NES_APU : 0u)) |
                             (V->have_ssg[0] ? (V->ssg_is_ay ? VGM_CHIP_AY8910
                                                             : VGM_CHIP_YM2149)
                                             : 0u)) |
                            (V->have_ssg[1] ? (V->ssg_is_ay ? VGM_CHIP_AY8910x2
                                                            : VGM_CHIP_YM2149x2)
                                            : 0u)) |
                           (V->have_ym2610 ? (V->ym2610_b ? VGM_CHIP_YM2610B
                                                          : VGM_CHIP_YM2610)
                                           : 0u)) |
                          (V->have_ym2608 ? VGM_CHIP_YM2608 : 0u)) |
                         (V->have_ym3812 ? VGM_CHIP_YM3812 : 0u)) |
                        (V->have_ym3526 ? VGM_CHIP_YM3526 : 0u)) |
                       (V->have_ymf262 ? VGM_CHIP_YMF262 : 0u)) |
                      (V->have_c140 ? VGM_CHIP_C140 : 0u)) |
                     (V->have_fds ? VGM_CHIP_FDS : 0u)) |
                    (V->have_huc6280 ? VGM_CHIP_HUC6280 : 0u)) |
                   (V->have_k051649 ? VGM_CHIP_K051649 : 0u)) |
                  (V->have_oki6295 ? VGM_CHIP_OKIM6295 : 0u)) |
                 (V->have_k054539 ? VGM_CHIP_K054539 : 0u)) |
                (V->have_c352 ? VGM_CHIP_C352 : 0u)) |
               (V->have_ym2612_2 ? VGM_CHIP_YM2612x2 : 0u)) |
              (V->have_rf5c[0] ? VGM_CHIP_RF5C68 : 0u)) |
             (V->have_rf5c[1] ? VGM_CHIP_RF5C164 : 0u)) |
            (V->have_msm ? VGM_CHIP_MSM5205 : 0u)) |
           (V->have_oki ? VGM_CHIP_OKIM6258 : 0u)) |
          (V->have_spcm ? VGM_CHIP_SEGAPCM : 0u)));
    // 鳴らさないチップ（クロックの欄が 0 でない）を数える。SN76489 0x0C・YM2612 0x2C・YM2610 0x4C・
    // NES/FDS 0x84・OKIM6295 0x98・K051649 0x9C・K054539 0xA0・HuC6280 0xA4・C140 0xA8・C352 0xDC は除く
    static const uint8_t other[] = {0x10, 0x58, 0x60, 0x64, 0x68, 0x70, 0x80,
                                    0x88, 0x8C, 0xAC, 0xB0, 0xB4, 0xB8, 0xC0,
                                    0xC4, 0xC8, 0xCC, 0xD0, 0xD8, 0xE0};
    if ((c_c140 && (hdr8(0x96) == 2u)))
        V->info.unsupported++; // C219 はまだ鳴らさない
    // 版ごとに決まっている欄まで（1.70 の曲の 0xC0 から先は意味の無い値のことがある。2026-11-07 の Sorcerian）
    const uint32_t lim =
        (((V->info.version >= 0x171u)
              ? 0x100u
              : ((V->info.version >= 0x170u)
                     ? 0xBCu
                     : ((V->info.version >= 0x161u)
                            ? 0x98u
                            : ((V->info.version >= 0x151u) ? 0x80u : 0x40u)))));
    for (unsigned i = 0; (i < sizeof other); (i++))
        if (((other[i] < lim) && (hdr(other[i]) & 0x3FFFFFFFu)))
            V->info.unsupported++;
}

const char *vgm_open(const uint8_t *data, uint32_t len) {
    vgm_close();
    if ((!(V = vgm_alloc(sizeof *V))))
        return "not enough memory for the player";
    memset(V, 0, sizeof *V);
    if ((!(V->w = vgm_alloc_fast(sizeof *V->w)))) {
        vgm_free(V);
        V = NULL;
        return "not enough memory for the player";
    }
    V->d = data;
    V->len = len;
    V->loops = 2;
    V->gain = 100u;
    if ((((len >= 2u) && (data[0] == 0x1Fu)) && (data[1] == 0x8Bu))) {
        const char *e = gunzip(data, len);
        if (e) {
            vgm_close();
            return e;
        }
    }
    if (((V->len < 0x40u) || memcmp(V->d, "Vgm ", 4))) {
        vgm_close();
        return "not a VGM file";
    }
    V->info.version = le32((V->d + 8u));
    V->hdr_end = 0x40u;
    if (((V->info.version >= 0x150u) && le32((V->d + 0x34u))))
        V->hdr_end = ((0x34u + le32((V->d + 0x34u))));
    if ((V->hdr_end > V->len))
        V->hdr_end = V->len;
    V->pos = V->hdr_end;
    V->loop_pos = ((hdr(0x1C) ? (0x1Cu + hdr(0x1C)) : 0u));
    V->info.total_samples = hdr(0x18);
    V->info.loop_samples = ((V->loop_pos ? hdr(0x20) : 0u));
    parse_gd3();
    chips_open();
    if ((!V->info.chips)) {
        vgm_close();
        return "no supported chip (YM2203 / YM2151 / YM2149 / YM2612 / YM2610 / YM2608 / YM3526 / YM3812 / YMF262 / SN76489 / NES APU / MSM5205 / OKIM6258 / OKIM6295 / SegaPCM / C140 / C352 / FDS / HuC6280 / K051649 / K054539 / RF5C68 / RF5C164)";
    }
    return NULL;
}

// 書き出し（2026-11-16）: 曲を丸ごと持たずにページで引く。頭だけは写して hdr / hdr8 で読む
const char *vgm_open_src(const vgm_src_t *src, uint32_t cache_bytes) {
    vgm_close();
    if ((((!src) || (!src->read)) || (src->len < 0x40u)))
        return "not a VGM file";
    if ((!(V = vgm_alloc(sizeof *V))))
        return "not enough memory for the player";
    memset(V, 0, sizeof *V);
    if ((!(V->w = vgm_alloc_fast(sizeof *V->w)))) {
        vgm_free(V);
        V = NULL;
        return "not enough memory for the player";
    }
    V->paged = true;
    V->src = (*src);
    V->len = src->len;
    V->loops = 2;
    V->gain = 100u;
    unsigned pages = ((cache_bytes / PG_BYTES));
    if ((pages < (PG_WAYS * 4u)))
        pages = ((PG_WAYS * 4u));
    V->pg_sets = ((pages / PG_WAYS));
    V->pg_buf = vgm_alloc(((V->pg_sets * PG_WAYS) * PG_BYTES));
    V->pg_tag = vgm_alloc((((V->pg_sets * PG_WAYS) * 4u) * 2u));
    if (((!V->pg_buf) || (!V->pg_tag))) {
        vgm_close();
        return "not enough memory for the page cache";
    }
    V->pg_age = ((V->pg_tag + (V->pg_sets * PG_WAYS)));
    memset(V->pg_tag, 0, (((V->pg_sets * PG_WAYS) * 4u) * 2u));
    // 頭: 版とデータの始まりを先に読み、その範囲（最大 4KB）を写す
    uint8_t h0[0x40];
    pg_copy(0, h0, sizeof h0);
    if (memcmp(h0, "Vgm ", 4)) {
        vgm_close();
        return "not a VGM file";
    }
    const uint32_t ver = le32((h0 + 8u));
    uint32_t he = 0x40u;
    if (((ver >= 0x150u) && le32((h0 + 0x34u))))
        he = ((0x34u + le32((h0 + 0x34u))));
    if ((he > V->len))
        he = V->len;
    if ((he > 0x1000u))
        he = 0x1000u;
    if ((!(V->head = vgm_alloc(he)))) {
        vgm_close();
        return "not enough memory for the player";
    }
    pg_copy(0, V->head, he);
    V->d = V->head;
    V->info.version = ver;
    V->hdr_end = he;
    V->pos = he;
    V->loop_pos = ((hdr(0x1C) ? (0x1Cu + hdr(0x1C)) : 0u));
    V->info.total_samples = hdr(0x18);
    V->info.loop_samples = ((V->loop_pos ? hdr(0x20) : 0u));
    parse_gd3();
    chips_open();
    if ((!V->info.chips)) {
        vgm_close();
        return "no supported chip";
    }
    if (V->read_err) {
        vgm_close();
        return "cannot read the VGM";
    }
    return NULL;
}
bool vgm_read_error(void) {
    return ((V && V->read_err));
}

const vgm_info_t *vgm_info(void) {
    return ((V ? (&V->info) : NULL));
}
void vgm_set_loops(unsigned loops) {
    if (V)
        V->loops = loops;
}
void vgm_set_gain(unsigned pct) {
    if (V)
        V->gain = (uint8_t)((pct > 100u) ? 100u : pct);
}
int16_t *vgm_mixed_sram_buf(unsigned *cap_frames) {
    // vgm_render_mixed（1 本統合）は V->w->mix[0] のみ使うため、未使用の mix[1..3]（3,072B = 768 ステレオフレーム）を
    // 追加 SRAM 消費ゼロのまま SRAM 出力先として再利用できる（2026-11-24）
    if (((!V) || (!V->w))) {
        if (cap_frames)
            *cap_frames = 0u;
        return NULL;
    }
    if (cap_frames)
        *cap_frames = (unsigned)((sizeof(V->w->mix) - sizeof(V->w->mix[0])) /
                                 (2u * sizeof(int16_t)));
    return (int16_t *)(void *)(&V->w->mix[1][0]);
}
uint64_t vgm_played(void) {
    return ((V ? V->played : 0u));
}
uint32_t vgm_data_pos(uint32_t *len) {
    if (len)
        *len = ((V ? V->len : 0u));
    return ((V ? V->pos : 0u));
} // 切り分け用（2026-11-14）
unsigned vgm_loops_done(void) {
    return ((V ? V->loops_done : 0u));
}
bool vgm_ended(void) {
    return (((!V) || V->ended));
}

// VGM 0x68（PCM の RAM へ写す: 0x68 0x66 cc oooooo dddddd ssssss）。めったに来ないので関数を分け、
// フラッシュに置く（ld/placement.cmake の SGNANO_COLD_FUNCS。2026-11-13）
__attribute__((noinline)) static void vgm_cmd_pcm_ram_copy(const uint8_t *a) {
    // 以前は「知らない 1 バイト」として 1 バイトだけ進めていて、引数を命令と読み違え、Moonwalker が 1 標本も鳴らずに終わった
    const uint8_t type = a[1];
    const uint32_t from =
        ((((uint32_t)a[2] | ((uint32_t)a[3] << 8)) | ((uint32_t)a[4] << 16)));
    const uint32_t to =
        ((((uint32_t)a[5] | ((uint32_t)a[6] << 8)) | ((uint32_t)a[7] << 16)));
    uint32_t size =
        ((((uint32_t)a[8] | ((uint32_t)a[9] << 8)) | ((uint32_t)a[10] << 16)));
    if ((!size))
        size = 0x1000000u;
    const bool rf = ((((type == 0x01u) && V->have_rf5c[0]) ||
                      ((type == 0x02u) && V->have_rf5c[1])));
    if ((rf || ((type == 0x07u) && V->have_nes))) {
        uint8_t chunk[64];
        for (
            uint32_t k = 0;
            ((k < size) &&
             (k <
              0x10000u));) { // RAM は 64KB（NES は 32KB）。それより先は巡るだけなので写さない
            unsigned n = 0;
            while ((((n < sizeof chunk) && ((k + n) < size)) &&
                    ((k + n) < 0x10000u))) {
                const int b = bank_byte(type, ((from + k) + n));
                if ((b < 0))
                    break;
                chunk[(n++)] = (uint8_t)b;
            }
            if ((!n))
                break;
            if (rf)
                vgm_rf5c_ram((type - 1u), (to + k), chunk, n);
            else
                vgm_nes_ram((to + k), chunk, n);
            k += n;
        }
    }
}

// ---------------- 命令 ----------------
static void step_command(void) {
    if ((V->pos >= V->len)) {
        V->ended = true;
        return;
    }
    const uint8_t c = B(V->pos);
    const uint8_t *a;
    uint8_t tail
        [12]; // 曲の終わりの近く: 引数は 0 で埋めた写しから読む（外を読まない）
    if (V->paged) { // 書き出し: 引数の 12 バイトをページから写す
        for (unsigned i = 0; (i < sizeof tail); (i++))
            tail[i] = (((((V->pos + 1u) + i) < V->len)
                            ? vgm_page_byte(((V->pos + 1u) + i))
                            : 0u));
        a = tail;
    } else {
        a = (((V->d + V->pos) + 1u));
        if (((V->len - V->pos) < 12u)) {
            memset(tail, 0, sizeof tail);
            memcpy(tail, ((V->d + V->pos) + 1u), ((V->len - V->pos) - 1u));
            a = tail;
        }
    }
    switch (c) {
    case 0x66: // 終わり（ループ）
        if ((V->loop_pos &&
             ((V->loops == 0u) || ((V->loops_done + 1u) < V->loops)))) {
            V->loops_done++;
            V->pos = V->loop_pos;
        } else
            V->ended = true;
        return;
    case 0x61:
        V->wait_left += (uint32_t)(a[0] | (a[1] << 8));
        V->pos += 3u;
        return;
    case 0xE0:
        V->ym2612_dac_pos = le32(a);
        V->pos += 5u;
        return; // YM2612 の PCM バンクの位置を変える（Sonic のドラム）
    case 0x62:
        V->wait_left += 735u;
        V->pos += 1u;
        return;
    case 0x63:
        V->wait_left += 882u;
        V->pos += 1u;
        return;
    case 0x67: { // データブロック: 0x67 0x66 tt ssssssss
        const uint8_t type = a[1];
        const uint32_t len = ((le32((a + 2u)) & 0x7FFFFFFFu));
        if ((((V->pos + 7u) + len) <= V->len)) {
            if (V->paged)
                data_block_paged(type, (V->pos + 7u), len);
            else
                data_block(type, ((V->d + V->pos) + 7u), len);
        }
        V->pos += ((7u + len));
        return;
    }
    case 0x31: { // AY8910 の左右（bit6 = AY/YM2203、bit7 = 2 台目）
        const unsigned i = (((a[0] >> 7) & 1u));
        if (((!(a[0] & 0x40u)) && V->have_ssg[i]))
            vgm_ssg_set_stereo(i, (uint8_t)(a[0] & 0x3Fu));
        V->pos += 2u;
        return;
    }
    case 0x32:
        if (V->have_msm)
            vgm_msm_reg((uint8_t)((a[0] >> 4) & 7u), (uint8_t)(a[0] & 0x0Fu));
        V->pos += 2u;
        return; // MSM5205
    case 0x30:
        if (V->have_sn[1])
            vgm_sn_write(1, a[0]);
        V->pos += 2u;
        return; // SN76489 の 2 個目
    case 0x50:
        if (V->have_sn[0])
            vgm_sn_write(0, a[0]);
        V->pos += 2u;
        return; // SN76489
    case 0x4F:
        if (V->have_sn[0])
            vgm_sn_stereo(0, a[0]);
        V->pos += 2u;
        return; // Game Gear の PSG ステレオ
    case 0x52:
        if (V->have_ym2612)
            vgm_ym2612_write(0, 0, a[0], a[1]);
        V->pos += 3u;
        return; // YM2612 port 0
    case 0x53:
        if (V->have_ym2612)
            vgm_ym2612_write(0, 1, a[0], a[1]);
        V->pos += 3u;
        return; // YM2612 port 1
    case 0xA2:
        if (V->have_ym2612_2)
            vgm_ym2612_write(1, 0, a[0], a[1]);
        V->pos += 3u;
        return; // YM2612 の 2 台目 port 0
    case 0xA3:
        if (V->have_ym2612_2)
            vgm_ym2612_write(1, 1, a[0], a[1]);
        V->pos += 3u;
        return; // YM2612 の 2 台目 port 1
    case 0xB0:
        if (V->have_rf5c[0])
            vgm_rf5c_write(0, a[0], a[1]);
        V->pos += 3u;
        return; // RF5C68
    case 0xB1:
        if (V->have_rf5c[1])
            vgm_rf5c_write(1, a[0], a[1]);
        V->pos += 3u;
        return; // RF5C164
    case 0xC1:
        if (V->have_rf5c[0])
            vgm_rf5c_mem(0, (uint16_t)(a[0] | (a[1] << 8)), a[2]);
        V->pos += 4u;
        return; // RF5C68 の RAM（窓の中）
    case 0xC2:
        if (V->have_rf5c[1])
            vgm_rf5c_mem(1, (uint16_t)(a[0] | (a[1] << 8)), a[2]);
        V->pos += 4u;
        return; // RF5C164 の RAM
    case 0x68:
        vgm_cmd_pcm_ram_copy(a);
        V->pos += 12u;
        return; // PCM の RAM へ写す（2026-11-13: 以前は 1 バイトとして読み違えた）
    case 0x58:
        if (V->have_ym2610)
            vgm_ym2610_write(0, a[0], a[1]);
        V->pos += 3u;
        return; // YM2610 port 0
    case 0x59:
        if (V->have_ym2610)
            vgm_ym2610_write(1, a[0], a[1]);
        V->pos += 3u;
        return; // YM2610 port 1
    case 0x56:
        if (V->have_ym2608)
            vgm_ym2608_write(0, a[0], a[1]);
        V->pos += 3u;
        return; // YM2608 port 0
    case 0x57:
        if (V->have_ym2608)
            vgm_ym2608_write(1, a[0], a[1]);
        V->pos += 3u;
        return; // YM2608 port 1
    case 0x5A:
        if (V->have_ym3812)
            vgm_ym3812_write(a[0], a[1]);
        V->pos += 3u;
        return; // YM3812（OPL2）
    case 0x5B:
        if (V->have_ym3526)
            vgm_ym3526_write(a[0], a[1]);
        V->pos += 3u;
        return; // YM3526（OPL）
    case 0x5E:
        if (V->have_ymf262)
            vgm_ymf262_write(0, a[0], a[1]);
        V->pos += 3u;
        return; // YMF262 port 0
    case 0x5F:
        if (V->have_ymf262)
            vgm_ymf262_write(1, a[0], a[1]);
        V->pos += 3u;
        return;  // YMF262 port 1
    case 0xB4: { // NES APU（0x00-0x1F）と FDS（0x20-0x3F）
        const uint8_t ofs = ((a[0] & 0x7Fu));
        if ((((!(a[0] & 0x80u)) && V->have_fds) &&
             (((ofs == 0x3Fu) || ((ofs & 0xE0u) == 0x20u)) ||
              ((ofs & 0xE0u) == 0x40u))))
            vgm_fds_write((uint8_t)((ofs == 0x3Fu)
                                        ? 0x23u
                                        : (((ofs & 0xE0u) == 0x20u)
                                               ? (0x80u | (ofs & 0x1Fu))
                                               : ofs)),
                          a[1]);
        else if ((V->have_nes && (!(a[0] & 0x80u))))
            vgm_nes_write(a[0], a[1]);
        V->pos += 3u;
        return;
    }
    case 0xB9:
        if (V->have_huc6280)
            vgm_huc6280_write(a[0], a[1]);
        V->pos += 3u;
        return; // HuC6280
    case 0xB8:
        if (V->have_oki6295)
            vgm_oki6295_write(a[0], a[1]);
        V->pos += 3u;
        return; // OKIM6295
    case 0xD2:
        if (V->have_k051649)
            vgm_k051649_write((a[0] & 0x7Fu), a[1], a[2]);
        V->pos += 4u;
        return; // K051649（SCC）
    case 0xD3:
        if (V->have_k054539)
            vgm_k054539_write(
                (uint16_t)((((uint16_t)a[0] << 8) | a[1]) & 0x7FFFu), a[2]);
        V->pos += 4u;
        return; // K054539
    case 0xD4:
        if (V->have_c140)
            vgm_c140_write((uint16_t)((((uint16_t)a[0] << 8) | a[1]) & 0x7FFFu),
                           a[2]);
        V->pos += 4u;
        return; // C140
    case 0xE1:
        if (V->have_c352)
            vgm_c352_write((uint16_t)((((uint16_t)a[0] << 8) | a[1]) & 0x7FFFu),
                           (uint16_t)(((uint16_t)a[2] << 8) | a[3]));
        V->pos += 5u;
        return; // C352（番地もデータも上位バイトが先）
    case 0x54:
        if (V->have_opm)
            vgm_opm_write(a[0], a[1]);
        V->pos += 3u;
        return; // YM2151
    case 0x55:
        if (V->have_opn)
            vgm_opn_write(0, a[0], a[1]);
        V->pos += 3u;
        return; // YM2203
    case 0xA5:
        if (V->have_opn2)
            vgm_opn_write(1, a[0], a[1]);
        V->pos += 3u;
        return;  // YM2203 の 2 個目
    case 0xA0: { // AY8910 / YM2149（bit7 = 2 台目）
        const unsigned i = (((a[0] >> 7) & 1u));
        if (V->have_ssg[i])
            vgm_ssg_write(i, (uint8_t)(a[0] & 0x7Fu), a[1]);
        V->pos += 3u;
        return;
    }
    case 0xB7:
        if ((V->have_oki && (!(a[0] & 0x80u))))
            vgm_oki_write(a[0], a[1]);
        V->pos += 3u;
        return; // OKIM6258
    case 0xC0:
        if (V->have_spcm)
            vgm_spcm_write((uint16_t)(a[0] | (a[1] << 8)), a[2]);
        V->pos += 4u;
        return; // SegaPCM
    case 0x90:
        if ((a[0] < MAX_STREAMS)) {
            V->ds[a[0]].used = true;
            V->ds[a[0]].chip = ((a[1] & 0x7Fu));
            V->ds[a[0]].chip2 = (((a[1] >> 7) & 1u));
            V->ds[a[0]].reg = a[3];
        }
        V->pos += 5u;
        return;
    case 0x91:
        if ((a[0] < MAX_STREAMS)) {
            V->ds[a[0]].bank = a[1];
            V->ds[a[0]].step_size = a[2];
            V->ds[a[0]].step_base = a[3];
        }
        V->pos += 5u;
        return;
    case 0x92:
        if ((a[0] < MAX_STREAMS))
            V->ds[a[0]].freq = le32((a + 1u));
        V->pos += 6u;
        return;
    case 0x93:
        ds_start(a[0], le32((a + 1u)), a[5], le32((a + 6u)));
        V->pos += 11u;
        return;
    case 0x94:
        if ((a[0] == 0xFFu)) {
            for (unsigned s = 0; (s < MAX_STREAMS); (s++))
                V->ds[s].playing = false;
        } else if ((a[0] < MAX_STREAMS))
            V->ds[a[0]].playing = false;
        V->pos += 2u;
        return;
    case 0x95: { // 速い開始: バンクの中の何番目のブロックか
        const unsigned s = a[0], id = (unsigned)(a[1] | (a[2] << 8));
        if (((s < MAX_STREAMS) && V->ds[s].used)) {
            unsigned k = 0;
            for (unsigned i = 0; (i < V->nblk); (i++))
                if (((V->blk[i].type == (V->ds[s].bank & 0x3Fu)) &&
                     ((k++) == id))) {
                    V->ds[s].start = V->blk[i].bank_off;
                    V->ds[s].total =
                        ((V->blk[i].len /
                          (V->ds[s].step_size ? V->ds[s].step_size : 1u)));
                    ds_start(
                        s, 0xFFFFFFFFu,
                        (uint8_t)(((a[3] & 1u) ? 0x80u : 0u) | (a[3] & 0x10u)),
                        0);
                    break;
                }
        }
        V->pos += 5u;
        return;
    }
    default:
        break;
    }
    if (((c >= 0x70u) && (c <= 0x7Fu))) {
        V->wait_left += (((uint32_t)(c & 0x0Fu) + 1u));
        V->pos += 1u;
        return;
    }
    if (((c >= 0x80u) &&
         (c <=
          0x8Fu))) { // YM2612 の DAC（データバンク 0x00 から 1 バイト）+ 待ち
        if (V->have_ym2612) {
            const int b = bank_byte(0x00u, V->ym2612_dac_pos);
            if ((b >= 0))
                vgm_ym2612_dac(0, (uint8_t)b);
            V->ym2612_dac_pos++;
        }
        V->wait_left += ((c & 0x0Fu));
        V->pos += 1u;
        return;
    }
    // 鳴らさないチップの命令は、決まった長さで読み飛ばす（VGM 1.71 の表）
    if (((c == 0x4Fu) || (c == 0x50u)))
        V->pos += 2u;
    else if (((c >= 0x30u) && (c <= 0x3Fu)))
        V->pos += 2u;
    else if (((c >= 0x40u) && (c <= 0x4Eu)))
        V->pos += 3u;
    else if (((c >= 0x51u) && (c <= 0x5Fu)))
        V->pos += 3u;
    else if (((c >= 0xA1u) && (c <= 0xBFu)))
        V->pos += 3u;
    else if (((c >= 0xC1u) && (c <= 0xDFu)))
        V->pos += 4u;
    else if ((c >= 0xE0u))
        V->pos += 5u;
    else
        V->pos += 1u; // 知らない 1 バイト
}

// 音量（2026-11-07、ユーザー: 物足りない・Magical Sound Shower の PCM が小さい）: チップごとの倍率で混ぜ場へ足し、
// 24576 を超えた分は 1/4 に縮めて柔らかく抑える（チップごとに PT8211 を分けたので、ほかのチップと足し合わせて割れることは無い）
#define G_OPN 2 // YM2203（FM + SSG のモノラル）
#define G_OPM 2 // YM2151
#define G_SSG                                                                  \
    4 // YM2149（3 声を真ん中に混ぜるので小さめに出る。Sorcerian で RMS 1675 だった）
#define G_SPCM 4 // SegaPCM（16 チャンネルの和。以前は 1 倍で小さかった）
#define G_OKI                                                                  \
    1 // OKIM6258（2026-11-09: G=2 では X68000 の曲で YM2151 より大きく、libvgm の 2 倍あった）
#define G_SN 2 // SN76489
#define G_YM2612                                                               \
    3 // YM2612（6 声の和。2026-11-09: libvgm の 0.35 倍だった。SN 50% との比が合う）
#define G_YM2610                                                               \
    2 // YM2610/B（ymfm の OPNB は 13 ビットで、libvgm の 14 ビット出力の半分。2026-11-09）
#define G_YM2608 2 // YM2608（OPNA。YM2610 と同じ 13 ビット）
#define G_OPL3 1 // YMF262（OPL3。ymfm の出力が OPL2 の 2 倍ほどあるので 1 倍）
#define G_OPL2 2 // YM3812（OPL2）
#define G_OPL 2  // YM3526（OPL）
#define G_NES 1  // NES APU
#define G_C140 1 // C140（24 声の PCM。音量はレジスタ側で決まる）
#define G_FDS 2  // FDS（1 声。NES APU との比が libvgm と同じになるように 2 倍）
#define G_HUC6280                                                              \
    2 // HuC6280（6 声の波形。実曲で libvgm の 0.52 倍だったので 2 倍）
#define G_K051649                                                              \
    1 // K051649（5 声の波形。2 倍だと実曲でクリップしたので 1 倍）
#define G_OKIM6295 1 // OKIM6295（ADPCM 4 声）
#define G_K054539                                                              \
    5 // K054539（PCM 8 声。Salamander 2 で libvgm の 0.185 倍だったので 5 倍）
#define G_C352                                                                 \
    1 // C352（PCM 32 声。実曲で libvgm の 0.5 倍だったので下で 1/2 にする）
#define G_MSM 2  // MSM5205
#define G_RF5C 1 // RF5C68 / RF5C164（8 声の和を 16 ビットで切ったもの）
#define KNEE 24576
static int16_t clamp16(int32_t v) {
    if ((v > KNEE))
        v = ((KNEE + ((v - KNEE) / 4)));
    else if ((v < -KNEE))
        v = ((-KNEE + ((v + KNEE) / 4)));
    return (int16_t)((v > 32767) ? 32767 : ((v < -32768) ? -32768 : v));
}

// ymfm・SegaPCM の口は混ぜ場へ「足す」ので、いったん one に作ってから倍率を掛けて出力の混ぜ場へ足す
static void scale_add(int32_t *dst, const int32_t *src, unsigned n, int g) {
    for (unsigned i = 0; (i < (n * 2u)); (i++))
        dst[i] += ((src[i] * g));
}
static void scale_add_div(int32_t *dst, const int32_t *src, unsigned n, int g,
                          int div) {
    for (unsigned i = 0; (i < (n * 2u)); (i++))
        dst[i] += (((src[i] * g) / div));
}

static void render_block(int16_t *const outs[], unsigned n, bool mixed) {
    // V（PSRAM）から必要な状態とワーク（SRAM）を先に局所変数へ写し、チップ合成・合算・clamp の間は V に触れない（2026-11-24）。
    // これにより Mode 2〜4 の MPU 関所が閉じている間も、C352 事前コピー後〜OPM・他 SRAM チップ〜出力生成まで 100% SRAM 完結で並列実行する
    struct vgm_work *const w = V->w;
    const unsigned nout = ((mixed ? 1u : V->nout));
    const unsigned gain = ((V->gain ? V->gain : 100u));
    const bool h_sn0 = V->have_sn[0], h_sn1 = V->have_sn[1];
    const bool h_ym2612 = V->have_ym2612, h_ym2612_2 = V->have_ym2612_2;
    const bool h_rf0 = V->have_rf5c[0], h_rf1 = V->have_rf5c[1];
    const bool h_opn0 = V->have_opn, h_opn1 = V->have_opn2;
    const bool h_ym2610 = V->have_ym2610, h_ym2608 = V->have_ym2608;
    const bool h_nes = V->have_nes, h_c140 = V->have_c140;
    const bool h_fds = V->have_fds, h_huc = V->have_huc6280,
               h_k051 = V->have_k051649;
    const bool h_oki6295 = V->have_oki6295, h_k054539 = V->have_k054539,
               h_c352 = V->have_c352;
    const bool h_opm = V->have_opm, h_ymf262 = V->have_ymf262,
               h_ym3812 = V->have_ym3812, h_ym3526 = V->have_ym3526;
    const bool h_ssg0 = V->have_ssg[0], h_ssg1 = V->have_ssg[1],
               h_spcm = V->have_spcm;
    const bool h_oki = V->have_oki, h_msm = V->have_msm;
    const uint8_t oi_sn0 = V->oi_sn[0], oi_sn1 = V->oi_sn[1];
    const uint8_t oi_ym2612 = V->oi_ym2612, oi_ym2612_2 = V->oi_ym2612_2;
    const uint8_t oi_rf0 = V->oi_rf5c[0], oi_rf1 = V->oi_rf5c[1];
    const uint8_t oi_opn0 = V->oi_opn[0], oi_opn1 = V->oi_opn[1];
    const uint8_t oi_ym2610 = V->oi_ym2610, oi_ym2608 = V->oi_ym2608;
    const uint8_t oi_nes = V->oi_nes, oi_c140 = V->oi_c140;
    const uint8_t oi_fds = V->oi_fds, oi_huc = V->oi_huc6280,
                  oi_k051 = V->oi_k051649;
    const uint8_t oi_oki6295 = V->oi_oki6295, oi_k054539 = V->oi_k054539,
                  oi_c352 = V->oi_c352;
    const uint8_t oi_opm = V->oi_opm, oi_ymf262 = V->oi_ymf262,
                  oi_ym3812 = V->oi_ym3812, oi_ym3526 = V->oi_ym3526;
    const uint8_t oi_ssg = ((h_ssg0 ? V->oi_ssg[0] : V->oi_ssg[1]));
    const uint8_t oi_spcm = V->oi_spcm, oi_oki = V->oi_oki, oi_msm = V->oi_msm;
    bool any_ds = false;
    for (unsigned s = 0; (s < MAX_STREAMS); (s++))
        if (V->ds[s].playing) {
            any_ds = true;
            break;
        }

    for (unsigned k = 0; (k < nout); (k++))
        memset(w->mix[k], 0, ((sizeof(int32_t) * n) * 2u));
    int32_t *one = w->one;
#define MIX(oi) w->mix[mixed ? 0u : (oi)]
    // 1) PSRAM ROM を読むチップを先に済ませる（C352 は末尾で全声事前コピー後に SRAM 完結フェーズへ入る）
    if (h_ym2610) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ym2610_render(one, n);
        scale_add(MIX(oi_ym2610), one, n, G_YM2610);
    }
    if (h_ym2608) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ym2608_render(one, n);
        scale_add(MIX(oi_ym2608), one, n, G_YM2608);
    }
    if (h_c140) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_c140_render(one, n);
        scale_add(MIX(oi_c140), one, n, G_C140);
    }
    if (h_oki6295) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_oki6295_render(one, n);
        scale_add(MIX(oi_oki6295), one, n, G_OKIM6295);
    }
    if (h_k054539) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_k054539_render(one, n);
        scale_add(MIX(oi_k054539), one, n, G_K054539);
    }
    if (h_spcm) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_spcm_render(one, n);
        scale_add(MIX(oi_spcm), one, n, G_SPCM);
    }
    if (h_c352) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_c352_render(one, n);
        scale_add_div(MIX(oi_c352), one, n, G_C352, 2);
    }
    // 2) 以降は SRAM 完結チップ群（関所が閉じていても 302.4 MHz で連続実行）
    vgm_sram_phase(one);
    if (h_opm) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_opm_render(one, n);
        scale_add(MIX(oi_opm), one, n, G_OPM);
    }
    if (h_sn0) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_sn_render(0, one, n);
        scale_add(MIX(oi_sn0), one, n, G_SN);
    }
    if (h_sn1) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_sn_render(1, one, n);
        scale_add(MIX(oi_sn1), one, n, G_SN);
    }
    if (h_ym2612) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ym2612_render(0, one, n);
        scale_add(MIX(oi_ym2612), one, n, G_YM2612);
    }
    if (h_ym2612_2) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ym2612_render(1, one, n);
        scale_add(MIX(oi_ym2612_2), one, n, G_YM2612);
    }
    if (h_rf0) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_rf5c_render(0, one, n);
        scale_add(MIX(oi_rf0), one, n, G_RF5C);
    }
    if (h_rf1) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_rf5c_render(1, one, n);
        scale_add(MIX(oi_rf1), one, n, G_RF5C);
    }
    if (h_opn0) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_opn_render(0, one, n);
        scale_add(MIX(oi_opn0), one, n, G_OPN);
    }
    if (h_opn1) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_opn_render(1, one, n);
        scale_add(MIX(oi_opn1), one, n, G_OPN);
    }
    if (h_nes) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_nes_render(one, n);
        scale_add(MIX(oi_nes), one, n, G_NES);
    }
    if (h_fds) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_fds_render(one, n);
        scale_add(MIX(oi_fds), one, n, G_FDS);
    }
    if (h_huc) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_huc6280_render(one, n);
        scale_add(MIX(oi_huc), one, n, G_HUC6280);
    }
    if (h_k051) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_k051649_render(one, n);
        scale_add(MIX(oi_k051), one, n, G_K051649);
    }
    if (h_ymf262) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ymf262_render(one, n);
        scale_add(MIX(oi_ymf262), one, n, G_OPL3);
    }
    if (h_ym3812) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ym3812_render(one, n);
        scale_add(MIX(oi_ym3812), one, n, G_OPL2);
    }
    if (h_ym3526) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ym3526_render(one, n);
        scale_add(MIX(oi_ym3526), one, n, G_OPL);
    }
    if ((h_ssg0 || h_ssg1)) {
        memset(one, 0, ((sizeof(int32_t) * n) * 2u));
        vgm_ssg_render(one, n);
        const int g_ssg = (((h_ssg0 && h_ssg1) ? (G_SSG / 2) : G_SSG));
        scale_add(MIX(oi_ssg), one, n, g_ssg);
    }
    if (((any_ds || h_oki) || h_msm)) {
        int32_t *mo = ((h_oki ? MIX(oi_oki) : NULL));
        int32_t *mm = ((h_msm ? MIX(oi_msm) : NULL));
        for (unsigned i = 0; (i < n); (i++)) {
            if (any_ds)
                ds_tick();
            if (mo) {
                int32_t l = 0, r = 0;
                vgm_oki_frame((&l), (&r));
                mo[(i * 2u)] += ((l * G_OKI));
                mo[((i * 2u) + 1u)] += ((r * G_OKI));
            }
            if (mm) {
                int32_t l = 0, r = 0;
                vgm_msm_frame((&l), (&r));
                mm[(i * 2u)] += ((l * G_MSM));
                mm[((i * 2u) + 1u)] += ((r * G_MSM));
            }
        }
    }
    for (unsigned k = 0; (k < nout); (k++)) {
        const int32_t *m = w->mix[k];
        int16_t *o = outs[k];
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        if ((((uintptr_t)o >> 28) == 2u)) {
            if ((gain < 100u)) {
                for (unsigned i = 0; (i < (n * 2u)); (i++))
                    o[i] = (int16_t)(((int32_t)clamp16(m[i]) * (int32_t)gain) /
                                     100);
            } else {
                for (unsigned i = 0; (i < (n * 2u)); (i++))
                    o[i] = clamp16(m[i]);
            }
        } else {
            int16_t obuf[BLOCK * 2];
            if ((gain < 100u)) {
                for (unsigned i = 0; (i < (n * 2u)); (i++))
                    obuf[i] =
                        (int16_t)(((int32_t)clamp16(m[i]) * (int32_t)gain) /
                                  100);
            } else {
                for (unsigned i = 0; (i < (n * 2u)); (i++))
                    obuf[i] = clamp16(m[i]);
            }
            memcpy(o, obuf, ((sizeof(int16_t) * n) * 2u));
        }
#else
        if ((gain < 100u)) {
            for (unsigned i = 0; (i < (n * 2u)); (i++))
                o[i] =
                    (int16_t)(((int32_t)clamp16(m[i]) * (int32_t)gain) / 100);
        } else {
            for (unsigned i = 0; (i < (n * 2u)); (i++))
                o[i] = clamp16(m[i]);
        }
#endif
    }
#undef MIX
}

unsigned vgm_outputs(uint32_t chip_of_out[VGM_MAX_OUT]) {
    if ((!V))
        return 0;
    if (chip_of_out)
        for (unsigned k = 0; (k < VGM_MAX_OUT); (k++))
            chip_of_out[k] = (((k < V->nout) ? V->out_chip[k] : 0u));
    return V->nout;
}

// cppcheck-suppress constParameter   // out[k] の指す先へ render_block が書く（ポインタの配列は const にできない）
unsigned vgm_render_multi(int16_t *const out[], unsigned frames) {
    if ((!V))
        return 0;
    unsigned done = 0;
    while ((done < frames)) {
        for (unsigned guard = 0;
             (((!V->wait_left) && (!V->ended)) && (guard < 1000000u));
             (guard++))
            step_command();
        if ((!V->wait_left))
            break; // 終わった
        unsigned n = ((frames - done));
        if ((n > BLOCK))
            n = BLOCK;
        if ((n > V->wait_left))
            n = V->wait_left;
        int16_t *o[VGM_MAX_OUT];
        for (unsigned k = 0; (k < V->nout); (k++))
            o[k] = ((out[k] + (done * 2u)));
        render_block(o, n, false);
        V->wait_left -= n;
        done += n;
        V->played += n;
    }
    return done;
}

// 全部のチップを最初から 1 本に混ぜる（2026-11-10、1 I2S 用）。4 本に分けてから足すより、
// 混ぜ場・clamp・書き込みが 1 回で済む。vgm_render_multi は -local / -bench 用に残す。
unsigned vgm_render_mixed(int16_t *stereo, unsigned frames) {
    if (((!V) || (!stereo)))
        return 0;
    unsigned done = 0;
    while ((done < frames)) {
        for (unsigned guard = 0;
             (((!V->wait_left) && (!V->ended)) && (guard < 1000000u));
             (guard++))
            step_command();
        if ((!V->wait_left))
            break; // 終わった
        unsigned n = ((frames - done));
        if ((n > BLOCK))
            n = BLOCK;
        if ((n > V->wait_left))
            n = V->wait_left;
        int16_t *o[1] = {((stereo + (done * 2u)))};
        render_block(o, n, true);
        V->wait_left -= n;
        done += n;
        V->played += n;
    }
    return done;
}

unsigned vgm_render(int16_t *stereo, unsigned frames) {
    if ((!V))
        return 0;
    unsigned done = 0;
    while ((done < frames)) {
        unsigned n = ((((frames - done) < BLOCK) ? (frames - done) : BLOCK));
        int16_t *o[VGM_MAX_OUT] = {V->tmp[0], V->tmp[1], V->tmp[2], V->tmp[3]};
        n = vgm_render_multi(o, n);
        if ((!n))
            break;
        for (unsigned i = 0; (i < (n * 2u)); (i++)) {
            int32_t v = 0;
            for (unsigned k = 0; (k < V->nout); (k++))
                v += V->tmp[k][i];
            stereo[((done * 2u) + i)] = clamp16(v);
        }
        done += n;
    }
    return done;
}

void vgm_close(void) {
    if ((!V))
        return;
    vgm_ymfm_close();
    vgm_pcm_close();
    vgm_extra_close();
    vgm_extra2_close();
    vgm_rf5c_close();
    if (V->owned)
        vgm_free(V->owned);
    for (unsigned i = 0; (i < V->ncopies); (i++))
        vgm_free(V->copies[i]);
    if (V->head)
        vgm_free(V->head);
    if (V->pg_buf)
        vgm_free(V->pg_buf);
    if (V->pg_tag)
        vgm_free(V->pg_tag);
    vgm_free_fast(V->w);
    vgm_free(V);
    V = NULL;
}
