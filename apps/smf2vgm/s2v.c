// SMF -> VGM の変換の中身（2026-11-14）。scripts/smf2vgm.py・scripts/sf2.py と同じ規則・同じ順で計算する。
// 関数と型の名前は Python 版の名前に合わせた（照らし合わせやすいように）。
#include "s2v.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 44100

// ================================================================ 小物
static double pyround(double x) { // Python の round（半分は偶数へ）
    const double f = floor(x), d = ((x - f));
    if ((d > 0.5))
        return ((f + 1.0));
    if ((d < 0.5))
        return f;
    return (((fmod(f, 2.0) == 0.0) ? f : (f + 1.0)));
}
static int iround(double x) {
    return (int)pyround(x);
}
static double dmin(double a, double b) {
    return (((a < b) ? a : b));
}
static double dmax(double a, double b) {
    return (((a > b) ? a : b));
}
static int floordiv(int a, int b) {
    int q = ((a / b));
    if (((a % b) && ((a < 0) != (b < 0))))
        q--;
    return q;
}
static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t le32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}
static uint32_t be32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
              ((uint32_t)p[2] << 8)) |
             p[3]));
}
static void set32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// ================================================================ 包絡線の決まり（run で引数から決める）
#define ENV_TICK 0.002
#define ENV_FLOOR_CB 960.0
#define ENV_CUT_CB 600.0
#define SF2_ATTENUATION_SCALE 0.4
#define SF2_PEAK_ATTENUATION 960.0
#define SEGA_VOICE_LIMIT 14

// ================================================================ SMF
typedef struct {
    uint32_t tick, us;
} tempo_t;
typedef struct {
    const uint8_t *b;
    uint32_t len, i, tick;
    uint8_t running;
    bool done;
    // 次のイベント（取り出せたもの）
    bool have;
    uint32_t ev_tick;
    uint8_t typ, ch, d0, d1;
    uint32_t oi;
} trk_t;
typedef struct {
    double t;
    uint8_t typ, ch, d0, d1;
} ev_t; // 取り出したイベント（秒）
typedef struct {
    uint32_t tick;
    uint8_t prio, typ, ch, d0, d1;
} gev_t;

typedef struct {
    uint8_t *data;
    uint32_t size;
    unsigned div, ntrk;
    trk_t *trk;
    tempo_t *tm;
    unsigned ntm;
    double *prefix;
    // 同じ tick のまとまり（prio で並べ直す）
    gev_t *grp;
    unsigned ngrp, cgrp, gpos;
    bool peeked;
    ev_t peek;
} smf_t;

static int vlq(const uint8_t *b, uint32_t len, uint32_t *i, uint32_t *out) {
    uint32_t v = 0;
    for (;;) {
        if (((*i) >= len))
            return -1;
        const uint8_t c = b[((*i)++)];
        v = (((v << 7) | (c & 0x7Fu)));
        if ((!(c & 0x80u))) {
            *out = v;
            return 0;
        }
    }
}

// 1 つのトラックの次のイベント（チャンネルの音・CC・プログラム・ベンドだけ。テンポは tempo_cb へ）
static void trk_next(trk_t *t, void (*tempo_cb)(void *, uint32_t, uint32_t),
                     void *u) {
    t->have = false;
    while ((!t->done)) {
        uint32_t dt;
        if (vlq(t->b, t->len, (&t->i), (&dt))) {
            t->done = true;
            return;
        }
        t->tick += dt;
        if ((t->i >= t->len)) {
            t->done = true;
            return;
        }
        const uint8_t b = t->b[t->i];
        const uint32_t oi = (t->oi++);
        if ((b == 0xFFu)) {
            t->i++;
            if ((t->i >= t->len)) {
                t->done = true;
                return;
            }
            const uint8_t typ = t->b[(t->i++)];
            uint32_t l;
            if (vlq(t->b, t->len, (&t->i), (&l))) {
                t->done = true;
                return;
            }
            const uint32_t
                s = t->i,
                n = (((l < (t->len - s))
                          ? l
                          : (t->len -
                             s))); // 中身（ファイルの終わりで切れることがある）
            if (((tempo_cb && (typ == 0x51u)) && (n >= 3u)))
                tempo_cb(u, t->tick,
                         ((((uint32_t)t->b[s] << 16) |
                           ((uint32_t)t->b[(s + 1)] << 8)) |
                          t->b[(s + 2)]));
            t->i = ((s + n));
            continue;
        }
        if (((b == 0xF0u) || (b == 0xF7u))) {
            t->i++;
            uint32_t l;
            if (vlq(t->b, t->len, (&t->i), (&l))) {
                t->done = true;
                return;
            }
            t->i = (((l < (t->len - t->i)) ? (t->i + l) : t->len));
            continue;
        }
        uint8_t status;
        if ((b & 0x80u)) {
            t->i++;
            status = b;
            t->running = status;
        } else
            status = t->running;
        uint8_t typ = ((status & 0xF0u));
        const uint8_t ch = ((status & 0x0Fu));
        const uint32_t n = ((((typ == 0xC0u) || (typ == 0xD0u)) ? 1u : 2u));
        const uint32_t avail = ((((t->len - t->i) < n) ? (t->len - t->i) : n));
        const uint8_t d0 = (((avail > 0) ? t->b[t->i] : 0)),
                      d1 = (((avail > 1) ? t->b[(t->i + 1)] : 0));
        t->i += avail;
        if ((((((typ != 0x80u) && (typ != 0x90u)) && (typ != 0xB0u)) &&
              (typ != 0xC0u)) &&
             (typ != 0xE0u)))
            continue;
        if (((typ == 0x90u) && ((avail < 2) || ((d1 & 0x7Fu) == 0))))
            typ = 0x80u; // ベロシティ 0 は離す（足りないときも）
        t->have = true;
        t->ev_tick = t->tick;
        t->typ = typ;
        t->ch = ch;
        t->d0 = d0;
        t->d1 = d1;
        t->oi = oi;
        return;
    }
}

typedef struct {
    tempo_t *v;
    unsigned n, cap;
    bool oom;
} tlist_t;
static void tempo_add(void *u, uint32_t tick, uint32_t us) {
    tlist_t *l = u;
    if ((l->n == l->cap)) {
        const unsigned nc = ((l->cap ? (l->cap * 2u) : 16u));
        tempo_t *q = realloc(l->v, (nc * sizeof *q));
        if ((!q)) {
            l->oom = true;
            return;
        }
        l->v = q;
        l->cap = nc;
    }
    l->v[l->n].tick = tick;
    l->v[l->n].us = us;
    l->n++;
}

static void smf_rewind(smf_t *m) {
    uint32_t pos = ((8u + be32((m->data + 4))));
    for (unsigned k = 0; (k < m->ntrk); (k++)) {
        trk_t *t = (&m->trk[k]);
        memset(t, 0, sizeof *t);
        if ((((pos + 8u) > m->size) || memcmp((m->data + pos), "MTrk", 4))) {
            t->done = true;
            continue;
        }
        const uint32_t ln = be32(((m->data + pos) + 4));
        t->b = (((m->data + pos) + 8u));
        t->len =
            (((ln < (m->size - (pos + 8u))) ? ln : (m->size - (pos + 8u))));
        pos += ((8u + ln));
        trk_next(t, NULL, NULL);
    }
    m->ngrp = ((m->gpos = 0));
    m->peeked = false;
}

static double smf_seconds(const smf_t *m, uint32_t tick) {
    // bisect_right(ticks, tick) - 1
    unsigned lo = 0, hi = m->ntm;
    while ((lo < hi)) {
        const unsigned mid = (((lo + hi) / 2u));
        if ((m->tm[mid].tick <= tick))
            lo = ((mid + 1u));
        else
            hi = mid;
    }
    int i = (((int)lo - 1));
    if ((i < 0))
        i = 0;
    const int64_t dt = (((int64_t)tick - (int64_t)m->tm[i].tick));
    return ((m->prefix[i] +
             (((double)(dt * (int64_t)m->tm[i].us) / 1e6) / (double)m->div)));
}

static int tempo_cmp(const void *a, const void *b) {
    const tempo_t *x = a, *y = b;
    if ((x->tick != y->tick))
        return (((x->tick < y->tick) ? -1 : 1));
    return (((x->us < y->us) ? -1 : ((x->us > y->us) ? 1 : 0)));
}

static const char *smf_load(smf_t *m, uint8_t *data, uint32_t size) {
    memset(m, 0, sizeof *m);
    m->data = data;
    m->size = size;
    if (((size < 14u) || memcmp(data, "MThd", 4)))
        return "not a Standard MIDI File";
    const uint32_t hlen = be32((data + 4));
    const unsigned fmt = (unsigned)((data[8] << 8) | data[9]);
    m->ntrk = (unsigned)((data[10] << 8) | data[11]);
    m->div = (unsigned)((data[12] << 8) | data[13]);
    if ((fmt > 1u))
        return "SMF format 2 is not supported";
    if ((m->div & 0x8000u))
        return "SMPTE time division is not supported";
    if ((!m->div))
        return "bad time division";
    if (((8u + hlen) > size))
        return "bad MThd";
    // トラックの頭が揃っているか（Python 版は 'bad MTrk' で止まる）
    uint32_t pos = ((8u + hlen));
    for (unsigned k = 0; (k < m->ntrk); (k++)) {
        if ((((pos + 8u) > size) || memcmp((data + pos), "MTrk", 4)))
            return "bad MTrk";
        pos += ((8u + be32(((data + pos) + 4))));
    }
    m->trk = calloc((m->ntrk ? m->ntrk : 1u), sizeof *m->trk);
    if ((!m->trk))
        return "out of memory (tracks)";
    // テンポ（全トラックを読み、(tick, us) で並べ、同じ tick は最後のもの）
    tlist_t tl = {0};
    smf_rewind(m);
    for (unsigned k = 0; (k < m->ntrk); (k++)) {
        trk_t *t = (&m->trk[k]);
        // 頭からもう一度、テンポだけを拾う
        const uint8_t *b = t->b;
        const uint32_t len = t->len;
        memset(t, 0, sizeof *t);
        t->b = b;
        t->len = len;
        t->done = (!b);
        while ((!t->done))
            trk_next(t, tempo_add, (&tl));
    }
    if (tl.oom) {
        free(tl.v);
        return "out of memory (tempo)";
    }
    if ((!tl.n))
        tempo_add((&tl), 0, 500000u);
    if (tl.oom)
        return "out of memory (tempo)";
    qsort(tl.v, tl.n, sizeof *tl.v, tempo_cmp);
    unsigned w = 0;
    for (unsigned i = 0; (i < tl.n); (i++)) {
        if ((w && (tl.v[(w - 1)].tick == tl.v[i].tick)))
            tl.v[(w - 1)] = tl.v[i];
        else
            tl.v[(w++)] = tl.v[i];
    }
    m->tm = tl.v;
    m->ntm = w;
    m->prefix = malloc((w * sizeof *m->prefix));
    if ((!m->prefix))
        return "out of memory (tempo)";
    m->prefix[0] = 0.0;
    for (unsigned i = 1; (i < w); (i++)) {
        const int64_t dt =
            (((int64_t)m->tm[i].tick - (int64_t)m->tm[(i - 1)].tick));
        m->prefix[i] = ((m->prefix[(i - 1)] +
                         (((double)(dt * (int64_t)m->tm[(i - 1)].us) / 1e6) /
                          (double)m->div)));
    }
    smf_rewind(m);
    return NULL;
}

static unsigned ev_prio(uint8_t typ) {
    return (((((typ == 0xB0u) || (typ == 0xC0u)) || (typ == 0xE0u))
                 ? 0u
                 : ((typ == 0x80u) ? 1u : 2u)));
}

// 次のイベント（Python の midi_events と同じ順: (tick, prio, トラック, トラックの中の順)）
static bool smf_fill_group(smf_t *m) {
    // まだ残っているトラックのうち、tick が最小のもの
    bool any = false;
    uint32_t tick = 0;
    for (unsigned k = 0; (k < m->ntrk); (k++))
        if ((m->trk[k].have && ((!any) || (m->trk[k].ev_tick < tick)))) {
            tick = m->trk[k].ev_tick;
            any = true;
        }
    if ((!any))
        return false;
    m->ngrp = ((m->gpos = 0));
    for (unsigned k = 0; (k < m->ntrk); (k++)) {
        trk_t *t = (&m->trk[k]);
        while ((t->have && (t->ev_tick == tick))) {
            if ((m->ngrp == m->cgrp)) {
                const unsigned nc = ((m->cgrp ? (m->cgrp * 2u) : 64u));
                gev_t *q = realloc(m->grp, (nc * sizeof *q));
                if ((!q))
                    return false;
                m->grp = q;
                m->cgrp = nc;
            }
            gev_t *g = (&m->grp[(m->ngrp++)]);
            g->tick = tick;
            g->prio = (uint8_t)ev_prio(t->typ);
            g->typ = t->typ;
            g->ch = t->ch;
            g->d0 = t->d0;
            g->d1 = t->d1;
            trk_next(t, NULL, NULL);
        }
    }
    // 同じ tick の中を prio で並べ直す（安定。トラックの順・トラックの中の順はそのまま）
    for (unsigned i = 1; (i < m->ngrp); (i++)) {
        const gev_t x = m->grp[i];
        unsigned j = i;
        while (((j > 0) && (m->grp[(j - 1)].prio > x.prio))) {
            m->grp[j] = m->grp[(j - 1)];
            j--;
        }
        m->grp[j] = x;
    }
    return true;
}
static bool smf_peek(smf_t *m, ev_t *out) {
    if ((!m->peeked)) {
        if (((m->gpos >= m->ngrp) && (!smf_fill_group(m))))
            return false;
        const gev_t *g = (&m->grp[(m->gpos++)]);
        m->peek.t = smf_seconds(m, g->tick);
        m->peek.typ = g->typ;
        m->peek.ch = g->ch;
        m->peek.d0 = g->d0;
        m->peek.d1 = g->d1;
        m->peeked = true;
    }
    *out = m->peek;
    return true;
}
static void smf_pop(smf_t *m) {
    m->peeked = false;
}

// ================================================================ SoundFont 2
typedef struct {
    uint32_t start, end, ls, le, rate;
    uint8_t root;
    int8_t corr;
    uint16_t link, type;
} sample_t;

typedef struct {
    int32_t delay, attack, hold, decay, release;
    int32_t fine, coarse, atten, pan, sustain, key_hold, key_decay;
    uint16_t sample, sample2; // sample2 = 0xFFFF（無し）
    uint8_t key_lo, key_hi, vel_lo, vel_hi, root, loop;
    double boost; // 捨てた層の音量を足す倍率（0 は 1 と同じ。layer_boost）
} zone_t;

typedef struct {
    uint16_t bank, program;
    zone_t *z;
    unsigned n;
} preset_t;

typedef struct {
    void *fh;
    uint32_t smpl_body, smpl_frames;
    sample_t *smp;
    unsigned nsmp;
    uint8_t *pdta; // phdr・pbag・pgen・inst・ibag・igen を読んだもの
    const uint8_t *phdr, *pbag, *pgen, *inst, *ibag, *igen;
    uint32_t phdr_n, pbag_n, pgen_size, inst_n, ibag_n,
        igen_size; // _n は EOP / EOI を除いた見出しの数・袋の数
    preset_t *pre;
    unsigned npre, cpre; // 作った preset の zone の控え
    char *inam, *icop,
        *icmt; // INFO の名前・著作権表示・注釈（GD3 の注釈に入れる。無ければ NULL）
} sf2_t;

#define GEN_N 64
typedef struct {
    int32_t v[GEN_N];
    uint64_t have;
} gens_t;
static bool g_has(const gens_t *g, unsigned op) {
    return (((op < GEN_N) && ((g->have >> op) & 1u)));
}
static int32_t g_sgn(const gens_t *g, unsigned op, int32_t def) {
    if ((!g_has(g, op)))
        return def;
    const int32_t v = g->v[op];
    return (((v & 0x8000) ? (v - 0x10000) : v));
}
static void g_merge(gens_t *dst, const gens_t *src) {
    for (unsigned op = 0; (op < GEN_N); (op++))
        if (((src->have >> op) & 1u))
            dst->v[op] = src->v[op];
    dst->have |= src->have;
}
static void g_read(gens_t *g, const uint8_t *body, uint32_t size, uint32_t i0,
                   uint32_t i1) {
    memset(g, 0, sizeof *g);
    for (uint32_t i = i0; (i < i1); (i++)) {
        const uint32_t o = ((i * 4u));
        if (((o + 4u) > size))
            break;
        const uint16_t op = le16((body + o)), amt = le16(((body + o) + 2u));
        if ((op < GEN_N)) {
            g->v[op] = amt;
            g->have |= (((uint64_t)1 << op));
        }
    }
}
static void g_range(const gens_t *g, unsigned op, uint8_t *lo, uint8_t *hi) {
    if ((!g_has(g, op))) {
        *lo = 0;
        *hi = 127;
        return;
    }
    *lo = (uint8_t)(g->v[op] & 0x7F);
    *hi = (uint8_t)((g->v[op] >> 8) & 0x7F);
}

static int sf_rd(const s2v_plat_t *pl, void *fh, uint32_t off, void *dst,
                 uint32_t len) {
    return pl->read(fh, off, dst, len);
}

// LIST の中を走って欲しい小包を探す
static bool find_list(const s2v_plat_t *pl, void *fh, uint32_t start,
                      uint32_t end, const char *kind, uint32_t *b0,
                      uint32_t *b1) {
    uint32_t p = start;
    uint8_t h[12];
    while (((p + 8u) <= end)) {
        if (sf_rd(pl, fh, p, h, 12))
            return false;
        const uint32_t size = le32((h + 4)), body = ((p + 8u));
        if (((body + size) > end))
            break;
        if (((!memcmp(h, "LIST", 4)) && (!memcmp((h + 8), kind, 4)))) {
            *b0 = ((body + 4u));
            *b1 = ((body + size));
            return true;
        }
        p = (((body + size) + (size & 1u)));
    }
    return false;
}

static const char *sf2_load(sf2_t *sf, const s2v_plat_t *pl, const char *path) {
    memset(sf, 0, sizeof *sf);
    uint32_t fsize = 0;
    sf->fh = pl->open(path, (&fsize));
    if ((!sf->fh))
        return "cannot open the SoundFont";
    uint8_t h[12];
    if (((((fsize < 12u) || sf_rd(pl, sf->fh, 0, h, 12)) ||
          memcmp(h, "RIFF", 4)) ||
         memcmp((h + 8), "sfbk", 4)))
        return "not a SoundFont 2 file";
    const uint32_t riff_end =
        ((((8u + le32((h + 4))) < fsize) ? (8u + le32((h + 4))) : fsize));
    uint32_t p0, p1, s0, s1;
    { // INFO（名前・著作権表示・注釈 = ライセンス文）。変換した VGM の GD3 の注釈に入れる（2026-11-14）
        uint32_t i0, i1;
        if (find_list(pl, sf->fh, 12, riff_end, "INFO", (&i0), (&i1))) {
            for (uint32_t p = i0; ((p + 8u) <= i1);) {
                if (sf_rd(pl, sf->fh, p, h, 8))
                    break;
                const uint32_t size = le32((h + 4));
                if ((((p + 8u) + size) > i1))
                    break;
                char **dst =
                    (((!memcmp(h, "INAM", 4))
                          ? (&sf->inam)
                          : ((!memcmp(h, "ICOP", 4))
                                 ? (&sf->icop)
                                 : ((!memcmp(h, "ICMT", 4)) ? (&sf->icmt)
                                                            : NULL))));
                if (((dst && size) && (size < 65536u))) {
                    char *t = malloc((size + 1u));
                    if ((t && (!sf_rd(pl, sf->fh, (p + 8u), t, size)))) {
                        t[size] = 0;
                        free((*dst));
                        *dst = t;
                    } else
                        free(t);
                }
                p += (((8u + size) + (size & 1u)));
            }
        }
    }
    if (((!find_list(pl, sf->fh, 12, riff_end, "pdta", (&p0), (&p1))) ||
         (!find_list(pl, sf->fh, 12, riff_end, "sdta", (&s0), (&s1)))))
        return "no pdta/sdta";
    // sdta の smpl
    bool have_smpl = false;
    for (uint32_t p = s0; ((p + 8u) <= s1);) {
        if (sf_rd(pl, sf->fh, p, h, 8))
            return "read error";
        const uint32_t size = le32((h + 4));
        if ((((p + 8u) + size) > s1))
            break;
        if ((!memcmp(h, "smpl", 4))) {
            sf->smpl_body = ((p + 8u));
            sf->smpl_frames = (((size & (~1u)) / 2u));
            have_smpl = true;
        }
        p += (((8u + size) + (size & 1u)));
    }
    // pdta を丸ごと（276KB ほど。pmod / imod は読まない）
    struct {
        const char *id;
        uint32_t body, size;
    } ch[7] = {{"phdr", 0, 0}, {"pbag", 0, 0}, {"pgen", 0, 0}, {"inst", 0, 0},
               {"ibag", 0, 0}, {"igen", 0, 0}, {"shdr", 0, 0}};
    uint32_t total = 0;
    for (uint32_t p = p0; ((p + 8u) <= p1);) {
        if (sf_rd(pl, sf->fh, p, h, 8))
            return "read error";
        const uint32_t size = le32((h + 4));
        if ((((p + 8u) + size) > p1))
            break;
        for (unsigned k = 0; (k < 7); (k++))
            if ((!memcmp(h, ch[k].id, 4))) {
                ch[k].body = ((p + 8u));
                ch[k].size = size;
            }
        p += (((8u + size) + (size & 1u)));
    }
    if (((!have_smpl) || (!ch[6].body)))
        return "no smpl/shdr";
    for (unsigned k = 0; (k < 6); (k++)) {
        if ((!ch[k].body))
            return "no preset data";
        total += ch[k].size;
    }
    sf->pdta = malloc((total ? total : 1u));
    if ((!sf->pdta))
        return "out of memory (pdta)";
    const uint8_t *ptr[6];
    uint32_t o = 0;
    for (unsigned k = 0; (k < 6); (k++)) {
        if ((ch[k].size &&
             sf_rd(pl, sf->fh, ch[k].body, (sf->pdta + o), ch[k].size)))
            return "read error";
        ptr[k] = ((sf->pdta + o));
        o += ch[k].size;
    }
    // shdr: 46 バイトずつ、EOS まで
    const unsigned ns = ((ch[6].size / 46u));
    sf->smp = malloc(((ns ? ns : 1u) * sizeof *sf->smp));
    if ((!sf->smp))
        return "out of memory (samples)";
    uint8_t *sh = malloc((ch[6].size ? ch[6].size : 1u));
    if ((!sh))
        return "out of memory (shdr)";
    if ((ch[6].size && sf_rd(pl, sf->fh, ch[6].body, sh, ch[6].size))) {
        free(sh);
        return "read error";
    }
    for (unsigned i = 0; (i < ns); (i++)) {
        const uint8_t *d = ((sh + (i * 46u)));
        if (((!strncmp((const char *)d, "EOS", 20)) && (d[3] == 0)))
            break;
        sample_t *s = (&sf->smp[sf->nsmp]);
        uint32_t start = le32((d + 20)), end = le32((d + 24)),
                 ls = le32((d + 28)), le = le32((d + 32));
        s->rate = le32((d + 36));
        s->root = d[40];
        s->corr = (int8_t)d[41];
        s->link = le16((d + 42));
        s->type = le16((d + 44));
        if ((end > sf->smpl_frames))
            end = sf->smpl_frames;
        if ((start > end))
            start = end;
        ls = (((ls < start) ? start : ls));
        ls = (((ls > end) ? end : ls));
        le = (((le < ls) ? ls : le));
        le = (((le > end) ? end : le));
        s->start = start;
        s->end = end;
        s->ls = ls;
        s->le = le;
        sf->nsmp++;
    }
    free(sh);
    // 見出しの数（名前が EOP / EOI で終わり）
    sf->phdr = ptr[0];
    sf->pbag = ptr[1];
    sf->pgen = ptr[2];
    sf->inst = ptr[3];
    sf->ibag = ptr[4];
    sf->igen = ptr[5];
    for (uint32_t i = 0; (((i + 1u) * 38u) <= ch[0].size); (i++)) {
        const uint8_t *d = ((sf->phdr + (i * 38u)));
        if (((!strncmp((const char *)d, "EOP", 20)) && (d[3] == 0)))
            break;
        sf->phdr_n++;
    }
    for (uint32_t i = 0; (((i + 1u) * 22u) <= ch[3].size); (i++)) {
        const uint8_t *d = ((sf->inst + (i * 22u)));
        if (((!strncmp((const char *)d, "EOI", 20)) && (d[3] == 0)))
            break;
        sf->inst_n++;
    }
    sf->pbag_n = ((ch[1].size / 4u));
    sf->ibag_n = ((ch[4].size / 4u));
    sf->pgen_size = ch[2].size;
    sf->igen_size = ch[5].size;
    return NULL;
}

static void sf2_free(sf2_t *sf, const s2v_plat_t *pl) {
    if (sf->fh)
        pl->close(sf->fh);
    for (unsigned i = 0; (i < sf->npre); (i++))
        free(sf->pre[i].z);
    free(sf->pre);
    free(sf->pdta);
    free(sf->smp);
    free(sf->inam);
    free(sf->icop);
    free(sf->icmt);
    memset(sf, 0, sizeof *sf);
}

static bool zl_push(zone_t **v, unsigned *n, unsigned *cap, const zone_t *z) {
    if (((*n) == (*cap))) {
        const unsigned nc = (((*cap) ? ((*cap) * 2u) : 16u));
        zone_t *q = realloc((*v), (nc * sizeof *q));
        if ((!q))
            return false;
        *v = q;
        *cap = nc;
    }
    (*v)[((*n)++)] = (*z);
    return true;
}

// 1 つの preset（bank, program）の zone を全部作る（Python の _parse_presets を、この preset の分だけ）
static bool sf2_build_preset(sf2_t *sf, uint16_t bank, uint16_t program,
                             zone_t **out, unsigned *nout) {
    zone_t *v = NULL;
    unsigned n = 0, cap = 0;
    for (uint32_t pi = 0; (pi < sf->phdr_n); (pi++)) {
        const uint8_t *ph = ((sf->phdr + (pi * 38u)));
        if (((le16((ph + 20)) != program) || (le16((ph + 22)) != bank)))
            continue;
        const uint32_t z0 = le16((ph + 24));
        const uint32_t z1 = ((((pi + 1u) < sf->phdr_n) ? le16(((ph + 38u) + 24))
                                                       : (sf->pbag_n - 1u)));
        gens_t pglobal;
        memset((&pglobal), 0, sizeof pglobal);
        for (uint32_t z = z0; (z < z1); (z++)) {
            if (((z + 1u) >= sf->pbag_n))
                break;
            gens_t g;
            g_read((&g), sf->pgen, sf->pgen_size, le16((sf->pbag + (z * 4u))),
                   le16((sf->pbag + ((z + 1u) * 4u))));
            if ((!g_has((&g), 41))) {
                g_merge((&pglobal), (&g));
                continue;
            }
            gens_t mp = pglobal;
            g_merge((&mp), (&g));
            const uint32_t ii = (uint32_t)mp.v[41];
            if ((ii >= sf->inst_n))
                continue;
            // instrument の zone
            const uint32_t i0 = le16(((sf->inst + (ii * 22u)) + 20));
            const uint32_t i1 =
                ((((ii + 1u) < sf->inst_n)
                      ? le16(((sf->inst + ((ii + 1u) * 22u)) + 20))
                      : (sf->ibag_n - 1u)));
            gens_t iglobal;
            memset((&iglobal), 0, sizeof iglobal);
            for (uint32_t iz = i0; (iz < i1); (iz++)) {
                if (((iz + 1u) >= sf->ibag_n))
                    break;
                gens_t gi;
                g_read((&gi), sf->igen, sf->igen_size,
                       le16((sf->ibag + (iz * 4u))),
                       le16((sf->ibag + ((iz + 1u) * 4u))));
                if ((!g_has((&gi), 53))) {
                    g_merge((&iglobal), (&gi));
                    continue;
                }
                gens_t ig = iglobal;
                g_merge((&ig), (&gi));
                const uint32_t sid = (uint32_t)gi.v[53];
                if ((sid >= sf->nsmp))
                    continue;
                uint8_t pk0, pk1, pv0, pv1, ik0, ik1, iv0, iv1;
                g_range((&mp), 43, (&pk0), (&pk1));
                g_range((&mp), 44, (&pv0), (&pv1));
                g_range((&ig), 43, (&ik0), (&ik1));
                g_range((&ig), 44, (&iv0), (&iv1));
                zone_t zz;
                memset((&zz), 0, sizeof zz);
                zz.key_lo = (((pk0 > ik0) ? pk0 : ik0));
                zz.key_hi = (((pk1 < ik1) ? pk1 : ik1));
                zz.vel_lo = (((pv0 > iv0) ? pv0 : iv0));
                zz.vel_hi = (((pv1 < iv1) ? pv1 : iv1));
                if (((zz.key_lo > zz.key_hi) || (zz.vel_lo > zz.vel_hi)))
                    continue;
                const sample_t *s = (&sf->smp[sid]);
#define ADD_S(op, def) (g_sgn(&ig, op, def) + g_sgn(&mp, op, 0))
                int32_t root = g_sgn((&ig), 58, -1);
                if ((root < 0))
                    root = s->root;
                zz.root = (uint8_t)(root & 0x7F);
                zz.fine = ((ADD_S(52, 0) + s->corr));
                zz.coarse = ADD_S(51, 0);
                zz.loop = (uint8_t)((g_has((&ig), 54) ? ig.v[54] : 0) & 1);
                {
                    const int32_t a = ADD_S(48, 0);
                    zz.atten = (((a < 0) ? 0 : a));
                }
                {
                    const int32_t su = ADD_S(37, 0);
                    zz.sustain = (((su < 0) ? 0 : ((su > 1000) ? 1000 : su)));
                }
                zz.pan = ADD_S(17, 0);
                zz.delay = ADD_S(33, -12000);
                zz.attack = ADD_S(34, -12000);
                zz.hold = ADD_S(35, -12000);
                zz.decay = ADD_S(36, -12000);
                zz.release = ADD_S(38, -12000);
                zz.key_hold = ADD_S(39, 0);
                zz.key_decay = ADD_S(40, 0);
#undef ADD_S
                zz.sample = (uint16_t)sid;
                zz.sample2 = 0xFFFFu;
                if ((!zl_push((&v), (&n), (&cap), (&zz)))) {
                    free(v);
                    return false;
                }
            }
        }
    }
    *out = v;
    *nout = n;
    return true;
}

static const preset_t *sf2_preset(sf2_t *sf, uint16_t bank, uint16_t program,
                                  bool *oom) {
    for (unsigned i = 0; (i < sf->npre); (i++))
        if (((sf->pre[i].bank == bank) && (sf->pre[i].program == program)))
            return (&sf->pre[i]);
    if ((sf->npre == sf->cpre)) {
        const unsigned nc = ((sf->cpre ? (sf->cpre * 2u) : 32u));
        preset_t *q = realloc(sf->pre, (nc * sizeof *q));
        if ((!q)) {
            *oom = true;
            return NULL;
        }
        sf->pre = q;
        sf->cpre = nc;
    }
    preset_t *p = (&sf->pre[sf->npre]);
    p->bank = bank;
    p->program = program;
    p->z = NULL;
    p->n = 0;
    if ((!sf2_build_preset(sf, bank, program, (&p->z), (&p->n)))) {
        *oom = true;
        return NULL;
    }
    sf->npre++;
    return p;
}

#define ZMAX 64 // 1 つの音に鳴らす zone の上限（重なった層と L/R）

static int iabs(int x) {
    return (((x < 0) ? (-x) : x));
}

// _merge_stereo
static unsigned merge_stereo(const sf2_t *sf, const zone_t *const *in,
                             unsigned n, zone_t *out) {
    bool used[ZMAX];
    memset(used, 0, sizeof used);
    unsigned m = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        if (used[i])
            continue;
        const zone_t *z = in[i];
        const sample_t *s = (&sf->smp[z->sample]);
        if ((((s->type == 2) || (s->type == 4)) && s->link)) {
            int best = -1;
            int bc = 0;
            for (unsigned k = 0; (k < n); (k++)) {
                if ((used[k] || (in[k]->sample != s->link)))
                    continue;
                const zone_t *o = in[k];
                const int c = (((((((iabs((o->atten - z->atten)) +
                                     iabs((o->attack - z->attack))) +
                                    iabs((o->release - z->release))) +
                                   iabs((o->key_lo - z->key_lo))) +
                                  iabs((o->key_hi - z->key_hi))) +
                                 iabs((o->vel_lo - z->vel_lo))) +
                                iabs((o->vel_hi - z->vel_hi))));
                if (((best < 0) || (c < bc))) {
                    best = (int)k;
                    bc = c;
                }
            }
            if (((best >= 0) &&
                 (sf->smp[in[best]->sample].link == z->sample))) {
                zone_t zz = (*z);
                zz.sample2 = in[best]->sample;
                zz.pan = floordiv((z->pan + in[best]->pan), 2);
                zz.atten = floordiv((z->atten + in[best]->atten), 2);
                out[(m++)] = zz;
                used[i] = true;
                used[best] = true;
                continue;
            }
        }
        out[(m++)] = (*z);
        used[i] = true;
    }
    return m;
}

// find_all（1 つの SF2）。返り値は zone の数（out へ）
static unsigned sf2_find_all(sf2_t *sf, unsigned bank, unsigned program,
                             unsigned note, unsigned vel, zone_t *out,
                             bool *oom) {
    const unsigned fb[4][2] = {
        {bank, program}, {0, program}, {bank, 0}, {0, 0}};
    for (unsigned k = 0; (k < 4); (k++)) {
        const preset_t *p =
            sf2_preset(sf, (uint16_t)fb[k][0], (uint16_t)fb[k][1], oom);
        if (((!p) || (!p->n)))
            continue;
        const zone_t *sel[ZMAX];
        unsigned ns = 0;
        for (unsigned i = 0; ((i < p->n) && (ns < ZMAX)); (i++)) {
            const zone_t *z = (&p->z[i]);
            if (((((z->key_lo <= note) && (note <= z->key_hi)) &&
                  (z->vel_lo <= vel)) &&
                 (vel <= z->vel_hi)))
                sel[(ns++)] = z;
        }
        if (ns)
            return merge_stereo(sf, sel, ns, out);
    }
    return 0;
}

// ================================================================ サンプルの置き場
#define BANK 0x10000u
typedef struct {
    uint32_t used;
} bank_t;
typedef struct {
    bank_t *b;
    unsigned n, cap, max_banks;
    uint32_t limit;
    unsigned truncated, overflow;
    bool sega;
} builder_t;

typedef struct {
    uint16_t bank;
    uint32_t start, length, play_len;
    bool loop;
    uint32_t loop_start, loop_end;
    int32_t next;             // 同じ plan の中の番号（-1 で終わり）
    uint32_t src_off, copy_n; // 加工した標本のどこから何バイトを置いたか
    uint32_t plan;
} seg_t;

typedef struct {
    // キー
    uint8_t font;
    uint16_t sample, sample2;
    uint32_t ls, le;
    bool loopflag;
    // 中身（none = 置けなかった）
    bool none;
    uint32_t seg0, nseg; // segs の中
    bool loop;
    uint32_t total_len, factor;
    uint32_t raw_len; // 加工の前の長さ（L）
    // --rom-budget の下調べ（collect のときだけ）
    uint32_t c_len, c_ls, c_rate, c_f;
    bool c_loop;
    int32_t c_u;
} plan_t;

typedef struct {
    double rate;
    int32_t root, fine, coarse, atten, pan, delay, attack, hold, decay, sustain,
        release, key_hold, key_decay;
    uint32_t plan;
    bool loop;
} info_t;

static int bld_new_bank(builder_t *b) {
    if ((b->n == b->cap)) {
        const unsigned nc = ((b->cap ? (b->cap * 2u) : 16u));
        bank_t *q = realloc(b->b, (nc * sizeof *q));
        if ((!q))
            return -1;
        b->b = q;
        b->cap = nc;
    }
    b->b[b->n].used = 0;
    b->n++;
    return 0;
}

// BankBuilder.add / SegaBankBuilder.add（長さだけで置く）。戻り: 0 = 置いた、1 = 置けない、-1 = メモリ
static int bld_add(builder_t *b, uint32_t n, bool loop, uint32_t *bank,
                   uint32_t *start, uint32_t *length, uint32_t *ls,
                   uint32_t *le) {
    if ((n < 2u))
        return 1;
    if ((!b->sega)) {
        uint32_t lstart = 0, lend = 0;
        if (loop) {
            lend = n; // n >= 2 here, so the loop span is always valid
            lstart = 0;
        }
        if ((n > BANK)) {
            n = BANK;
            b->truncated++;
        }
        const uint32_t pad = 0;
        if (((!b->n) || (((b->b[(b->n - 1)].used + pad) + n) > b->limit))) {
            if ((b->n >= b->max_banks)) {
                b->overflow++;
                return 1;
            }
            if (bld_new_bank(b))
                return -1;
        }
        *start = b->b[(b->n - 1)].used;
        b->b[(b->n - 1)].used = (((*start) + n));
        *bank = ((b->n - 1));
        *length = n;
        *ls = lstart;
        *le = lend;
        return 0;
    }
    // SegaPCM（256 バイト単位）
    const uint32_t MAX = 0xFF00u, LIMIT = 0xFF00u, ALIGN = 0x100u;
    uint32_t len = 0, lstart = 0;
    if (loop) {
        uint32_t lend = (((n / ALIGN) * ALIGN));
        if ((lend < ALIGN))
            loop = false;
        else {
            if ((lend > MAX)) {
                lend = MAX;
                b->truncated++;
            }
            len = lend;
            lstart = 0;
        }
    }
    if ((!loop)) {
        len = (((((n + ALIGN) - 1u) / ALIGN) * ALIGN));
        if ((len > MAX))
            len = MAX;
        if ((n > MAX))
            b->truncated++;
        lstart = 0;
    }
    if ((len < 2u))
        return 1;
    if (((!b->n) && bld_new_bank(b)))
        return -1;
    uint32_t pad =
        ((((((b->b[(b->n - 1)].used + ALIGN) - 1u) / ALIGN) * ALIGN) -
          b->b[(b->n - 1)].used));
    if ((((b->b[(b->n - 1)].used + pad) + len) > LIMIT)) {
        if ((b->n >= b->max_banks)) {
            b->overflow++;
            return 1;
        }
        if (bld_new_bank(b))
            return -1;
        pad = 0;
    }
    *bank = ((b->n - 1));
    *start = ((b->b[(b->n - 1)].used + pad));
    b->b[(b->n - 1)].used = (((*start) + len));
    *length = len;
    *ls = lstart;
    *le = 0;
    return 0;
}

// ================================================================ 包絡線
enum { ST_DELAY, ST_ATTACK, ST_HOLD, ST_DECAY, ST_SUSTAIN, ST_RELEASE };
typedef struct {
    double delay, attack, hold, decay, release_t, sustain, cb, release_from,
        phase_t0;
    int state;
    bool done;
} env_t;

typedef struct {
    double min_tick, max_tick;
    int volume_step;
} envcfg_t;

static double tc_to_sec(double tc) {
    tc = dmax(-12000.0, dmin(8000.0, tc));
    return pow(2.0, (tc / 1200.0));
}

static double env_advance(env_t *e, double t) {
    if (e->done)
        return e->cb;
    for (int k = 0; (k < 12); (k++)) {
        const int st = e->state;
        if ((st == ST_DELAY)) {
            const double end = ((e->phase_t0 + e->delay));
            if ((t < end)) {
                e->cb = ENV_FLOOR_CB;
                return e->cb;
            }
            e->state = ST_ATTACK;
            e->phase_t0 = end;
            continue;
        }
        if ((st == ST_ATTACK)) {
            const double end = ((e->phase_t0 + e->attack));
            if ((t < end)) {
                double p = (((t - e->phase_t0) / e->attack));
                p = dmax(p, 1e-4);
                e->cb = dmin(ENV_FLOOR_CB, (-200.0 * log10(p)));
                return e->cb;
            }
            e->state = ST_HOLD;
            e->phase_t0 = end;
            continue;
        }
        if ((st == ST_HOLD)) {
            const double end = ((e->phase_t0 + e->hold));
            if ((t < end)) {
                e->cb = 0.0;
                return e->cb;
            }
            e->state = ST_DECAY;
            e->phase_t0 = end;
            continue;
        }
        if ((st == ST_DECAY)) {
            const double end = ((e->phase_t0 + e->decay));
            if ((t < end)) {
                const double p = (((t - e->phase_t0) / e->decay));
                e->cb = ((e->sustain * p));
                return e->cb;
            }
            e->cb = e->sustain;
            e->state = ST_SUSTAIN;
            e->phase_t0 = end;
            if ((e->sustain >= ENV_FLOOR_CB))
                e->done = true;
            return e->cb;
        }
        if ((st == ST_SUSTAIN)) {
            e->cb = e->sustain;
            if ((e->sustain >= ENV_FLOOR_CB))
                e->done = true;
            return e->cb;
        }
        if ((st == ST_RELEASE)) {
            const double end = ((e->phase_t0 + e->release_t));
            if (((t < end) && (e->release_t > 0.0))) {
                const double p = (((t - e->phase_t0) / e->release_t));
                e->cb = ((e->release_from +
                          ((ENV_FLOOR_CB - e->release_from) * p)));
                return e->cb;
            }
            e->cb = ENV_FLOOR_CB;
            e->done = true;
            return e->cb;
        }
        e->done = true;
        return e->cb;
    }
    return e->cb;
}

static void env_init(env_t *e, const info_t *info, int note, double t0) {
    memset(e, 0, sizeof *e);
    e->delay = tc_to_sec(info->delay);
    e->attack = tc_to_sec(info->attack);
    e->hold = tc_to_sec((double)(info->hold + ((note - 60) * info->key_hold)));
    e->decay =
        tc_to_sec((double)(info->decay + ((note - 60) * info->key_decay)));
    e->release_t = tc_to_sec(info->release);
    e->sustain = dmax(0.0, dmin(ENV_FLOOR_CB, (double)info->sustain));
    e->cb = ENV_FLOOR_CB;
    e->done = false;
    e->release_from = ENV_FLOOR_CB;
    if (((e->delay <= 0.0) && (e->attack <= ENV_TICK)))
        e->state = ST_HOLD;
    else
        e->state = (((e->delay > 0.0) ? ST_DELAY : ST_ATTACK));
    e->phase_t0 = t0;
    (void)env_advance(e, t0);
}
static double env_gain(env_t *e, double t) {
    return pow(10.0, ((-env_advance(e, t)) / 200.0));
}
static void env_release(env_t *e, double t) {
    if (e->done)
        return;
    e->cb = env_advance(e, t);
    e->release_from = e->cb;
    e->state = ST_RELEASE;
    e->phase_t0 = t;
    if (((e->cb < ENV_CUT_CB) && (ENV_FLOOR_CB > e->cb))) {
        const double cut =
            (((e->release_t * (ENV_CUT_CB - e->cb)) / (ENV_FLOOR_CB - e->cb)));
        if ((cut < e->release_t))
            e->release_t = cut;
    }
    if (((e->release_t <= ENV_TICK) || (e->cb >= ENV_CUT_CB))) {
        e->cb = ENV_FLOOR_CB;
        e->done = true;
    }
}
// 次の区切り（無ければ false）
static bool env_next_change(const env_t *e, double *out) {
    if (e->done)
        return false;
    switch (e->state) {
    case ST_DELAY:
        *out = ((e->phase_t0 + e->delay));
        return true;
    case ST_ATTACK:
        *out = ((e->phase_t0 + e->attack));
        return true;
    case ST_HOLD:
        *out = ((e->phase_t0 + e->hold));
        return true;
    case ST_DECAY:
        *out = ((e->phase_t0 + e->decay));
        return true;
    case ST_RELEASE:
        *out = ((e->phase_t0 + e->release_t));
        return true;
    default:
        return false;
    }
}
static bool env_next_interval(const env_t *e, const envcfg_t *c, double *out) {
    if (e->done)
        return false;
    double rate = 0.0;
    if ((e->state == ST_ATTACK)) {
        if ((e->attack <= 0.0))
            return false;
        *out = dmax(c->min_tick, (e->attack / 255.0));
        return true;
    }
    if ((e->state == ST_DECAY)) {
        if ((e->decay <= 0.0))
            return false;
        rate = ((e->sustain / e->decay));
    } else if ((e->state == ST_RELEASE)) {
        if ((e->release_t <= 0.0))
            return false;
        rate = (((ENV_FLOOR_CB - e->release_from) / e->release_t));
    } else
        return false;
    if ((rate <= 0.0))
        return false;
    const double amp = pow(10.0, ((-e->cb) / 200.0));
    const double slope = ((((rate * log(10.0)) / 200.0) * amp));
    if ((slope <= 1e-9)) {
        *out = c->max_tick;
        return true;
    }
    *out = dmax(c->min_tick, dmin(c->max_tick, ((1.0 / 255.0) / slope)));
    return true;
}

// ================================================================ 出力（VGM の命令）
typedef struct {
    s2v_sink_t sink;
    void *ctx;      // NULL = 数えるだけ
    uint32_t bytes; // 命令の部分（0x100 の後ろ）の数
    uint32_t samples;
    int err;
    uint8_t buf[512];
    unsigned nbuf;
} vgm_t;

static void vgm_flush(vgm_t *v) {
    if (((v->nbuf && v->sink) && (!v->err)))
        v->err = v->sink(v->ctx, v->buf, v->nbuf);
    v->nbuf = 0;
}
static void vgm_put(vgm_t *v, const uint8_t *p, uint32_t n) {
    v->bytes += n;
    if ((!v->sink))
        return;
    while (n) {
        uint32_t c = ((sizeof v->buf - v->nbuf));
        if ((c > n))
            c = n;
        memcpy((v->buf + v->nbuf), p, c);
        v->nbuf += c;
        p += c;
        n -= c;
        if ((v->nbuf == sizeof v->buf))
            vgm_flush(v);
    }
}
static void vgm_cmd(vgm_t *v, unsigned n, ...) {
    uint8_t b[8];
    if ((n > sizeof b))
        n = sizeof b;
    if ((!n))
        return;
    va_list ap;
    va_start(ap, n);
    for (unsigned i = 0; (i < n); (i++))
        b[i] = (uint8_t)va_arg(ap, int);
    va_end(ap);
    vgm_put(v, b, n);
}
static void vgm_wait(vgm_t *v, uint32_t n) {
    if ((!n))
        return;
    v->samples += n;
    while (n) {
        const uint32_t k = (((n < 65535u) ? n : 65535u));
        vgm_cmd(v, 3, 0x61, (int)(k & 0xFF), (int)(k >> 8));
        n -= k;
    }
}

// ================================================================ チップ
typedef struct {
    s2v_chip_t chip;
    const char *name, *system;
    uint32_t clock;
    unsigned voices;
    builder_t bld;
    // YM2151
    int ym_note[8];
} target_t;

static void tgt_init(target_t *t, s2v_chip_t chip, int max_banks) {
    memset(t, 0, sizeof *t);
    t->chip = chip;
    switch (chip) {
    case S2V_C352:
        t->name = "c352";
        t->system = "Namco C352";
        t->clock = 24576000u;
        t->voices = 32;
        t->bld.max_banks = (((max_banks > 0) ? (unsigned)max_banks : 128u));
        t->bld.limit = 0x10000u;
        break;
    case S2V_C140:
        t->name = "c140";
        t->system = "Namco C140";
        t->clock = 24576000u;
        t->voices = 24;
        t->bld.max_banks = (((max_banks > 0) ? (unsigned)max_banks : 128u));
        t->bld.limit = 0xFFFFu;
        break;
    case S2V_SEGAPCM:
        t->name = "segapcm";
        t->system = "SegaPCM";
        t->clock = 8000000u;
        t->voices = 16;
        t->bld.max_banks = ((
            ((max_banks > 0) && (max_banks < 32)) ? (unsigned)max_banks : 32u));
        t->bld.sega = true;
        break;
    default:
        t->chip = S2V_YM2151;
        t->name = "ym2151";
        t->system = "YM2151";
        t->clock = 3579545u;
        t->voices = 8;
        break;
    }
    for (unsigned i = 0; (i < 8); (i++))
        t->ym_note[i] = -1;
}

static bool tgt_has_q(const target_t *t) {
    return ((t->chip != S2V_YM2151));
}
static void tgt_qpair(const target_t *t, double gl, double gr, int *l, int *r) {
    const double k = (((t->chip == S2V_SEGAPCM) ? 32.0 : 255.0));
    *l = iround((dmax(0.0, dmin(1.0, gl)) * k));
    *r = iround((dmax(0.0, dmin(1.0, gr)) * k));
}
static int tgt_freq(const target_t *t, const info_t *info, int note,
                    double bend) {
    const double rate = ((
        info->rate * pow(2.0, ((((double)((note - info->root) + info->coarse) +
                                 (info->fine / 100.0)) +
                                bend) /
                               12.0))));
    if ((t->chip == S2V_SEGAPCM)) {
        const int f = iround(((rate * 32768.0) / (double)t->clock));
        return (((f < 1) ? 1 : ((f > 255) ? 255 : f)));
    }
    const double native = (((double)t->clock / 288.0));
    const int f = iround(((rate / native) * 65536.0));
    return (((f < 1) ? 1 : ((f > 65535) ? 65535 : f)));
}
static double tgt_play_rate(const target_t *t, int freq) {
    if ((t->chip == S2V_SEGAPCM))
        return (((double)((int64_t)freq * t->clock) / 32768.0));
    return ((((double)freq * ((double)t->clock / 288.0)) / 65536.0));
}

static void c352_wr(vgm_t *v, unsigned addr, unsigned val) {
    vgm_cmd(v, 5, 0xE1, (int)((addr >> 8) & 0xFF), (int)(addr & 0xFF),
            (int)((val >> 8) & 0xFF), (int)(val & 0xFF));
}
static void c140_wr(vgm_t *v, unsigned addr, unsigned val) {
    vgm_cmd(v, 4, 0xD4, (int)((addr >> 8) & 0xFF), (int)(addr & 0xFF),
            (int)(val & 0xFF));
}
static void sega_wr(vgm_t *v, unsigned addr, unsigned val) {
    vgm_cmd(v, 4, 0xC0, (int)(addr & 0xFF), (int)((addr >> 8) & 0xFF),
            (int)(val & 0xFF));
}
static unsigned sega_control(const seg_t *s) {
    return ((((s->bank & 0x1Fu) << 3) | (s->loop ? 0u : 2u)));
}

static void tgt_note_on(const target_t *t, vgm_t *v, unsigned voice,
                        const seg_t *seg, int freq, double gl, double gr) {
    int lo, ro;
    tgt_qpair(t, gl, gr, (&lo), (&ro));
    if ((t->chip == S2V_C352)) {
        const unsigned b = ((voice * 8u));
        c352_wr(v, (b + 0), (unsigned)((lo << 8) | ro));
        c352_wr(v, (b + 1), 0);
        c352_wr(v, (b + 2), (unsigned)freq);
        c352_wr(v, (b + 3), (0x4000u | (seg->loop ? 0x0002u : 0u)));
        c352_wr(v, (b + 4), seg->bank);
        c352_wr(v, (b + 5), seg->start);
        c352_wr(v, (b + 6), ((seg->start + seg->length) - 1u));
        c352_wr(v, (b + 7), (seg->loop ? (seg->start + seg->loop_start) : 0u));
        c352_wr(v, 0x202, 1);
    } else if ((t->chip == S2V_C140)) {
        const unsigned b = ((voice * 16u));
        c140_wr(v, (b + 0), (unsigned)ro);
        c140_wr(v, (b + 1), (unsigned)lo);
        c140_wr(v, (b + 2), (((unsigned)freq >> 8) & 0xFF));
        c140_wr(v, (b + 3), ((unsigned)freq & 0xFF));
        c140_wr(v, (b + 4), seg->bank);
        c140_wr(v, (b + 6), ((seg->start >> 8) & 0xFF));
        c140_wr(v, (b + 7), (seg->start & 0xFF));
        const uint32_t end = ((seg->start + seg->length));
        c140_wr(v, (b + 8), ((end >> 8) & 0xFF));
        c140_wr(v, (b + 9), (end & 0xFF));
        const uint32_t loop =
            ((seg->loop ? (seg->start + seg->loop_start) : seg->start));
        c140_wr(v, (b + 10), ((loop >> 8) & 0xFF));
        c140_wr(v, (b + 11), (loop & 0xFF));
        c140_wr(v, (b + 5), (0x80u | (seg->loop ? 0x10u : 0u)));
    } else if ((t->chip == S2V_SEGAPCM)) {
        const unsigned b = ((voice * 8u));
        const uint32_t loop =
            ((seg->loop ? (seg->start + seg->loop_start) : seg->start));
        sega_wr(v, (b + 0x86), 1);
        sega_wr(v, (b + 2), (unsigned)lo);
        sega_wr(v, (b + 3), (unsigned)ro);
        sega_wr(v, (b + 4), (loop & 0xFF));
        sega_wr(v, (b + 5), ((loop >> 8) & 0xFF));
        const int e = (((int)((seg->start + seg->length) >> 8) - 1));
        sega_wr(v, (b + 6), ((unsigned)((e < 0) ? 0 : e) & 0xFF));
        sega_wr(v, (b + 7), (unsigned)freq);
        sega_wr(v, (b + 0x84), (seg->start & 0xFF));
        sega_wr(v, (b + 0x85), ((seg->start >> 8) & 0xFF));
        sega_wr(v, (b + 0x86), sega_control(seg));
    }
}
static void tgt_note_off(target_t *t, vgm_t *v, unsigned voice,
                         const seg_t *seg) {
    if ((t->chip == S2V_C352)) {
        c352_wr(v, ((voice * 8u) + 3), (0x2000u | (seg->loop ? 0x0002u : 0u)));
        c352_wr(v, 0x202, 1);
    } else if ((t->chip == S2V_C140))
        c140_wr(v, ((voice * 16u) + 5), 0);
    else if ((t->chip == S2V_SEGAPCM))
        sega_wr(v, ((voice * 8u) + 0x86), (sega_control(seg) | 1u));
    else if ((voice < 8u)) {
        vgm_cmd(v, 3, 0x54, 0x08, (int)(voice & 7u));
        t->ym_note[voice] = -1;
    }
}
static int ym_tl(double gl) {
    const double lv = ((dmax(0.0, dmin(1.0, gl)) * 127.0));
    const int tl = ((iround(((127.0 - lv) / 2.0)) - 8));
    return (((tl < 0) ? 0 : ((tl > 127) ? 127 : tl)));
}
static void tgt_set_volume(const target_t *t, vgm_t *v, unsigned voice,
                           double gl, double gr) {
    if ((t->chip == S2V_YM2151)) {
        if ((voice < 8u))
            vgm_cmd(v, 3, 0x54, (int)(0x60u + voice), ym_tl(gl));
        return;
    }
    int lo, ro;
    tgt_qpair(t, gl, gr, (&lo), (&ro));
    if ((t->chip == S2V_C352))
        c352_wr(v, (voice * 8u), (unsigned)((lo << 8) | ro));
    else if ((t->chip == S2V_C140)) {
        c140_wr(v, ((voice * 16u) + 0), (unsigned)ro);
        c140_wr(v, ((voice * 16u) + 1), (unsigned)lo);
    } else {
        sega_wr(v, ((voice * 8u) + 2), (unsigned)lo);
        sega_wr(v, ((voice * 8u) + 3), (unsigned)ro);
    }
}
static void tgt_set_freq(const target_t *t, vgm_t *v, unsigned voice,
                         int freq) {
    if ((t->chip == S2V_C352))
        c352_wr(v, ((voice * 8u) + 2), (unsigned)freq);
    else if ((t->chip == S2V_C140)) {
        c140_wr(v, ((voice * 16u) + 2), (((unsigned)freq >> 8) & 0xFF));
        c140_wr(v, ((voice * 16u) + 3), ((unsigned)freq & 0xFF));
    } else if ((t->chip == S2V_SEGAPCM))
        sega_wr(v, ((voice * 8u) + 7), (unsigned)freq);
}
static const uint8_t OPM_NOTE[12] = {14, 0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13};
static int opm_kc(int note) {
    int octv = ((floordiv(note, 12) - 1));
    const int k = ((((note % 12) + 12) % 12));
    if ((k == 0))
        octv -= 1;
    octv = (((octv < 0) ? 0 : ((octv > 7) ? 7 : octv)));
    return (((octv << 4) | OPM_NOTE[k]));
}
static void ym_setup(vgm_t *v) {
    for (unsigned ch = 0; (ch < 8); (ch++)) {
        vgm_cmd(v, 3, 0x54, (int)(0x20 + ch), ((0xC0 | (4 << 3)) | 7));
        for (unsigned op = 0; (op < 4); (op++)) {
            const unsigned s = ((ch + (8u * op)));
            vgm_cmd(v, 3, 0x54, (int)(0x40 + s), 0x01);
            vgm_cmd(v, 3, 0x54, (int)(0x60 + s), (op ? 0x7F : 0x20));
            vgm_cmd(v, 3, 0x54, (int)(0x80 + s), 0x1F);
            vgm_cmd(v, 3, 0x54, (int)(0xA0 + s), ((op == 0) ? 0x00 : 0x7F));
            vgm_cmd(v, 3, 0x54, (int)(0xC0 + s), 0x00);
            vgm_cmd(v, 3, 0x54, (int)(0xE0 + s), ((op == 0) ? 0x0C : 0x0A));
        }
    }
    vgm_cmd(v, 3, 0x54, 0x08, 0x00);
}
static void ym_note_on(target_t *t, vgm_t *v, unsigned ch, double gl,
                       int note) {
    t->ym_note[ch] = note;
    const int tl = ym_tl(gl);
    vgm_cmd(v, 3, 0x54, (int)(0x28 + ch), opm_kc(note));
    vgm_cmd(v, 3, 0x54, (int)(0x30 + ch), 0);
    vgm_cmd(v, 3, 0x54, (int)(0x60 + ch), tl);
    vgm_cmd(v, 3, 0x54, 0x08, (int)(0x08 | ch));
}

// ================================================================ 全体
typedef struct {
    uint8_t bank_msb, bank_lsb, program, vol, expr, pan;
    bool sustain;
    double bend, bend_range;
    uint8_t rpn_msb, rpn_lsb;
} channel_t;

typedef struct {
    bool active;
    int channel, note;
    bool has_info;
    info_t info;
    zone_t zone;
    bool has_zone;
    double gl, gr;
    int freq;
    double started;
    bool held;
    int vel;
    double base, panl, panr;
    bool has_env;
    env_t env;
    int last_l, last_r;
    bool pedal_held;
    uint32_t seg_index; // plan の中の番号
    uint32_t
        seg; // いま鳴らしている区間（segs の番号。segs は後から伸びることがあるのでポインタで持たない）
    bool has_seg;
    bool has_seg_next;
    double seg_next;
    double rate_hz;
    bool has_env_next;
    double env_next;
} voice_t;

struct s2v {
    const s2v_plat_t *pl;
    s2v_opts_t o;
    envcfg_t ec;
    char title[128];
    smf_t smf;
    sf2_t sf[S2V_MAX_SF2];
    unsigned nsf;
    target_t tgt;
    // 置いたもの
    plan_t *plans;
    unsigned nplans, cplans;
    uint32_t *ph;
    unsigned phcap; // plan の索引（open addressing、番号 + 1）
    seg_t *segs;
    unsigned nsegs, csegs;
    // --rom-budget: 下調べの最中か・決めた倍率（plan の番号で引く。1 以下は 0）
    bool collect;
    uint8_t *force;
    unsigned nforce;
    // 凍らせた ROM（scan の後）
    unsigned frozen_banks, frozen_segs;
    uint32_t *frozen_used;
    // シーケンサー
    channel_t ch[16];
    voice_t v[32];
    unsigned nv;
    unsigned steals;
    bool oom;
    // 数えた結果
    uint32_t data_len, samples, rom_bytes;
    uint8_t *gd3;
    uint32_t gd3_len;
    // ROM を作る作業場
    uint8_t *bankbuf;
    uint8_t *rawbuf;
    uint8_t *rawbuf2;
    char err[160];
};

void s2v_default_opts(s2v_opts_t *o) {
    memset(o, 0, sizeof *o);
    o->chip = S2V_C352;
    o->tail = 2.0;
    o->env_ms = 3.0;
    o->env_max_ms = 50.0;
    o->volume_step = 1;
    o->author = "";
}

static void msgf(const s2v_t *s, const char *fmt, ...) {
    if ((!s->pl->msg))
        return;
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    s->pl->msg(b);
}

static void channels_reset(s2v_t *s) {
    for (unsigned i = 0; (i < 16); (i++)) {
        channel_t *c = (&s->ch[i]);
        memset(c, 0, sizeof *c);
        c->vol = 100;
        c->expr = 127;
        c->pan = 64;
        c->bend = 0.0;
        c->bend_range = 2.0;
        c->rpn_msb = ((c->rpn_lsb = 127));
    }
}

// ---- 捨てた層の音量（--layers、2026-11-14。Python の layer_boost と同じ計算）----
static double layer_g(const zone_t *z) {
    return pow(10.0, ((-SF2_ATTENUATION_SCALE * (double)z->atten) / 200.0));
}
static bool same_layer(const zone_t *a,
                       const zone_t *b) { // 同じ音として重なる層（振幅で足す）
    return (((((((a->sample == b->sample) && (a->sample2 == b->sample2)) &&
                (a->root == b->root)) &&
               (a->fine == b->fine)) &&
              (a->coarse == b->coarse)) &&
             (a->pan == b->pan)));
}

// Sequencer.find_zones。sf は見つけた SF2 の番号
static unsigned find_zones(s2v_t *s, int ch, int note, int vel, zone_t *out,
                           unsigned *sf_out) {
    const channel_t *c = (&s->ch[ch]);
    unsigned bank, program;
    // ドラムのキットはプログラムチェンジで選ぶ（GS / GM2。2026-11-20: 以前は 0 = スタンダードに決め打ちで、キットの指定が効かなかった）。
    // そのキットに音が無ければスタンダードへ戻す（GS の決まり）
    const bool drum = (((ch == 9) || (c->bank_msb == 127)));
    if (drum) {
        bank = 128;
        program = c->program;
    } else {
        bank = (unsigned)((c->bank_msb << 7) | c->bank_lsb);
        program = c->program;
    }
    unsigned n = 0, sfi = 0;
    for (unsigned k = 0; ((k < s->nsf) && (!n)); (k++)) {
        n = sf2_find_all((&s->sf[k]), bank, program, (unsigned)note,
                         (unsigned)vel, out, (&s->oom));
        sfi = k;
    }
    if ((((!n) && drum) && (program != 0)))
        for (unsigned k = 0; ((k < s->nsf) && (!n)); (k++)) {
            n = sf2_find_all((&s->sf[k]), 128, 0, (unsigned)note, (unsigned)vel,
                             out, (&s->oom));
            sfi = k;
        }
    if (((!n) && (ch != 9)))
        for (unsigned k = 0; ((k < s->nsf) && (!n)); (k++)) {
            n = sf2_find_all((&s->sf[k]), 0, program, (unsigned)note,
                             (unsigned)vel, out, (&s->oom));
            sfi = k;
        }
    if (((s->o.layers > 0) && (n > (unsigned)s->o.layers))) {
        // attenuation の小さい順（安定）に並べて頭から
        unsigned ord[ZMAX];
        for (unsigned i = 0; (i < n); (i++))
            ord[i] = i;
        for (unsigned i = 1; (i < n); (i++)) {
            const unsigned x = ord[i];
            unsigned j = i;
            while (((j > 0) && (out[ord[(j - 1)]].atten > out[x].atten))) {
                ord[j] = ord[(j - 1)];
                j--;
            }
            ord[j] = x;
        }
        const unsigned keep = (unsigned)s->o.layers;
        zone_t kept[ZMAX];
        for (unsigned i = 0; (i < keep); (i++))
            kept[i] = out[ord[i]];
        if ((!s->o.no_layer_gain)) { // 捨てた層の音量を足す（Python の layer_boost）
            for (unsigned i = 0; (i < keep); (i++)) {
                double amp = layer_g((&kept[i])), power = 0.0;
                for (unsigned d = keep; (d < n); (d++)) {
                    const zone_t *dz = (&out[ord[d]]);
                    unsigned owner = 0;
                    for (unsigned k = 0; (k < keep); (k++))
                        if (same_layer((&kept[k]), dz)) {
                            owner = k;
                            break;
                        }
                    if ((owner != i))
                        continue;
                    if (same_layer((&kept[i]), dz))
                        amp += layer_g(dz);
                    else
                        power += ((layer_g(dz) * layer_g(dz)));
                }
                const double boost =
                    ((sqrt(((amp * amp) + power)) / layer_g((&kept[i]))));
                if ((boost != 1.0))
                    kept[i].boost = boost;
            }
        }
        for (unsigned i = 0; (i < keep); (i++))
            out[i] = kept[i];
        n = keep;
    }
    *sf_out = sfi;
    return n;
}

// ---- plan（build_segments）----
static uint32_t plan_hash(unsigned font, unsigned smp, unsigned smp2,
                          uint32_t ls, uint32_t le, bool loop) {
    uint32_t h = 2166136261u;
    const uint32_t k[6] = {font, smp, smp2, ls, le, ((loop ? 1u : 0u))};
    for (unsigned i = 0; (i < 6); (i++)) {
        h ^= k[i];
        h *= 16777619u;
    }
    return h;
}
static bool ph_grow(s2v_t *s) {
    const unsigned nc = ((s->phcap ? (s->phcap * 2u) : 1024u));
    uint32_t *q = calloc(nc, sizeof *q);
    if ((!q))
        return false;
    for (unsigned i = 0; (i < s->nplans); (i++)) {
        const plan_t *p = (&s->plans[i]);
        uint32_t h = ((plan_hash(p->font, p->sample, p->sample2, p->ls, p->le,
                                 p->loopflag) &
                       (nc - 1u)));
        while (q[h])
            h = (((h + 1u) & (nc - 1u)));
        q[h] = ((i + 1u));
    }
    free(s->ph);
    s->ph = q;
    s->phcap = nc;
    return true;
}

static int seg_push(s2v_t *s, const seg_t *g) {
    if ((s->nsegs == s->csegs)) {
        const unsigned nc = ((s->csegs ? (s->csegs * 2u) : 256u));
        seg_t *q = realloc(s->segs, (nc * sizeof *q));
        if ((!q))
            return -1;
        s->segs = q;
        s->csegs = nc;
    }
    s->segs[(s->nsegs++)] = (*g);
    return 0;
}

// place(off, n, is_loop): 戻り 0 = 置いた、1 = 置けない（None）、-1 = メモリ
static int place(s2v_t *s, uint32_t plan, uint32_t off, uint32_t n,
                 bool is_loop) {
    if ((n < 2u))
        return 1;
    uint32_t bank, start, length, pls, ple;
    const int r = bld_add((&s->tgt.bld), n, is_loop, (&bank), (&start),
                          (&length), (&pls), (&ple));
    if (r)
        return r;
    seg_t g;
    memset((&g), 0, sizeof g);
    g.bank = (uint16_t)bank;
    g.start = start;
    g.length = length;
    g.play_len = (((n < length) ? n : length));
    g.loop = is_loop;
    g.loop_start = pls;
    g.loop_end = ple;
    g.next = -1;
    g.src_off = off;
    g.copy_n = (((n < length) ? n : length));
    g.plan = plan;
    return ((seg_push(s, (&g)) ? -1 : 0));
}

// build_segments（長さだけで計算する。中身は ROM を書くときに SF2 から作る）
static bool build_segments(s2v_t *s, plan_t *p, const sample_t *sa,
                           const zone_t *z, uint32_t data_len, uint32_t max_seg,
                           uint32_t force) {
    const uint32_t pi = (uint32_t)(p - s->plans);
    bool loop = ((z->loop && (sa->le > (sa->ls + 1u))));
    uint32_t ls = ((loop ? (sa->ls - sa->start) : 0)),
             le = ((loop ? (sa->le - sa->start) : 0));
    uint32_t len = data_len;
    if (loop) {
        if ((len > le))
            len = le;
        le = len;
        if ((le <= (ls + 1u)))
            loop = false;
    }
    p->raw_len = len;
    uint32_t factor = 1;
    const uint32_t max_sample =
        (((s->o.max_sample > 0) ? (uint32_t)s->o.max_sample : 0u));
    const bool limited = ((max_sample && (len > max_sample)));
    if (force)
        factor = force; // --rom-budget が決めた倍率（自動の倍率選びはしない）
    else if (limited) {
        if (s->o.resample) {
            while (((((len + factor) - 1u) / factor) > max_sample))
                factor *= 2u;
        } else if ((loop && (ls >= max_sample))) {
            while (((int64_t)(ls / factor) >= ((int64_t)max_sample - 256)))
                factor *= 2u;
        }
    }
    if ((limited || force)) {
        if ((factor > 1u)) {
            len = ((len / factor));
            ls /= factor;
            le = len;
            if ((loop && (le <= (ls + 1u)))) {
                loop = false;
                ls = ((le = 0));
            }
        }
        if (((max_sample && (!s->o.resample)) && (len > max_sample))) {
            len = max_sample;
            if ((loop && (ls >= len))) {
                loop = false;
                ls = ((le = 0));
            } else if (loop)
                le = len;
        }
    }
    p->factor = factor;
    p->seg0 = s->nsegs;
    uint32_t total_len;
    if (loop) {
        uint32_t off = 0;
        while ((off < ls)) {
            const uint32_t n =
                (((max_seg < (ls - off)) ? max_seg : (ls - off)));
            const int r = place(s, pi, off, n, false);
            if ((r < 0))
                return false;
            if (r)
                break;
            off += n;
        }
        const uint32_t prefix_end = ((s->nsegs - p->seg0));
        const uint32_t loop_first = prefix_end;
        const uint32_t loop_len = ((le - ls));
        if ((loop_len <= max_seg)) {
            const int r = place(s, pi, ls, loop_len, true);
            if ((r < 0))
                return false;
            if (r) {
                p->none = true;
                return true;
            }
        } else {
            off = ls;
            while ((off < le)) {
                const uint32_t n =
                    (((max_seg < (le - off)) ? max_seg : (le - off)));
                const int r = place(s, pi, off, n, false);
                if ((r < 0))
                    return false;
                if (r)
                    break;
                off += n;
            }
            const uint32_t cnt = ((s->nsegs - p->seg0));
            for (uint32_t i = loop_first; ((i + 1u) < cnt); (i++))
                s->segs[(p->seg0 + i)].next = (int32_t)(i + 1u);
            if ((cnt > loop_first))
                s->segs[((p->seg0 + cnt) - 1u)].next = (int32_t)loop_first;
        }
        const uint32_t cnt = ((s->nsegs - p->seg0));
        for (uint32_t i = 0; ((i + 1u) < prefix_end); (i++))
            s->segs[(p->seg0 + i)].next = (int32_t)(i + 1u);
        if (((prefix_end > 0) && (loop_first < cnt)))
            s->segs[((p->seg0 + prefix_end) - 1u)].next = (int32_t)loop_first;
        total_len = le;
    } else {
        uint32_t off = 0;
        while ((off < len)) {
            const uint32_t n =
                (((max_seg < (len - off)) ? max_seg : (len - off)));
            const int r = place(s, pi, off, n, false);
            if ((r < 0))
                return false;
            if (r)
                break;
            off += n;
        }
        const uint32_t cnt = ((s->nsegs - p->seg0));
        for (uint32_t i = 0; ((i + 1u) < cnt); (i++))
            s->segs[(p->seg0 + i)].next = (int32_t)(i + 1u);
        total_len = len;
    }
    p->nseg = ((s->nsegs - p->seg0));
    if ((!p->nseg)) {
        p->none = true;
        return true;
    }
    p->loop = loop;
    p->total_len = total_len;
    return true;
}

// add_zone: zone の plan を引く（無ければ作る）。info を作って返す（false = 鳴らせない）
static bool add_zone(s2v_t *s, unsigned font, const zone_t *z, int note,
                     info_t *info) {
    if ((s->tgt.chip == S2V_YM2151))
        return false;
    sf2_t *sf = (&s->sf[font]);
    const sample_t *sa = (&sf->smp[z->sample]);
    const bool lf = ((z->loop != 0));
    if (((((s->nplans + 1u) * 2u) > s->phcap) && (!ph_grow(s)))) {
        s->oom = true;
        return false;
    }
    uint32_t h = ((plan_hash(font, z->sample, z->sample2, sa->ls, sa->le, lf) &
                   (s->phcap - 1u)));
    plan_t *p = NULL;
    while (s->ph[h]) {
        plan_t *q = (&s->plans[(s->ph[h] - 1u)]);
        if (((((((q->font == font) && (q->sample == z->sample)) &&
                (q->sample2 == (uint16_t)z->sample2)) &&
               (q->ls == sa->ls)) &&
              (q->le == sa->le)) &&
             (q->loopflag == lf))) {
            p = q;
            break;
        }
        h = (((h + 1u) & (s->phcap - 1u)));
    }
    if ((!p)) {
        if ((s->nplans == s->cplans)) {
            const unsigned nc = ((s->cplans ? (s->cplans * 2u) : 256u));
            plan_t *q = realloc(s->plans, (nc * sizeof *q));
            if ((!q)) {
                s->oom = true;
                return false;
            }
            s->plans = q;
            s->cplans = nc;
        }
        p = (&s->plans[s->nplans]);
        memset(p, 0, sizeof *p);
        p->font = (uint8_t)font;
        p->sample = z->sample;
        p->sample2 = z->sample2;
        p->ls = sa->ls;
        p->le = sa->le;
        p->loopflag = lf;
        s->ph[h] = ((s->nplans + 1u));
        s->nplans++;
        uint32_t dlen = ((sa->end - sa->start));
        if ((z->sample2 != 0xFFFFu)) {
            const sample_t *sb = (&sf->smp[z->sample2]);
            const uint32_t l2 = ((sb->end - sb->start));
            if ((l2 < dlen))
                dlen = l2;
        }
        if (s->collect) { // 下調べ: 置かずに長さ・ループ・速さを控える（Python の rom_budget_factors）
            bool loop = ((z->loop && (sa->le > (sa->ls + 1u))));
            const uint32_t ls = ((loop ? (sa->ls - sa->start) : 0u));
            if (loop) {
                const uint32_t le = ((sa->le - sa->start));
                if ((dlen > le))
                    dlen = le;
                if ((dlen <= (ls + 1u)))
                    loop = false;
            }
            p->c_len = dlen;
            p->c_ls = ls;
            p->c_loop = loop;
            p->c_rate = sa->rate;
            p->c_f = 1;
            p->c_u = (((((note - (int)z->root) + z->coarse) * 100) + z->fine));
        } else {
            const uint32_t pi = (uint32_t)(p - s->plans);
            const uint32_t force =
                (((s->force && (pi < s->nforce)) ? s->force[pi] : 0u));
            if ((!build_segments(
                    s, p, sa, z, dlen,
                    ((s->tgt.chip == S2V_SEGAPCM) ? 0xFF00u : 0x7F00u),
                    force))) {
                s->oom = true;
                return false;
            }
        }
    }
    if (s->collect) {
        const int32_t u =
            (((((note - (int)z->root) + z->coarse) * 100) + z->fine));
        if ((u < p->c_u))
            p->c_u = u;
        return false;
    }
    if (p->none)
        return false;
    memset(info, 0, sizeof *info);
    info->rate = (((double)sa->rate / (double)p->factor));
    info->root = z->root;
    info->fine = z->fine;
    info->coarse = z->coarse;
    info->atten = z->atten;
    info->pan = z->pan;
    info->delay = z->delay;
    info->attack = z->attack;
    info->hold = z->hold;
    info->decay = z->decay;
    info->sustain = z->sustain;
    info->release = z->release;
    info->key_hold = z->key_hold;
    info->key_decay = z->key_decay;
    info->plan = (uint32_t)(p - s->plans);
    info->loop = p->loop;
    return true;
}

// ---- 音量とパン ----
static double concave_att(int value) {
    value = (((value < 0) ? 0 : ((value > 127) ? 127 : value)));
    if ((value <= 0))
        return 1.0;
    if ((value >= 127))
        return 0.0;
    return (((-(5.0 / 12.0)) * log10(((double)value / 127.0))));
}
static double make_gain(int32_t atten, int vel, const channel_t *c) {
    double att = ((SF2_ATTENUATION_SCALE * (double)atten));
    att += ((SF2_PEAK_ATTENUATION * ((concave_att(vel) + concave_att(c->vol)) +
                                     concave_att(c->expr))));
    att = dmax(0.0, dmin(1440.0, att));
    return pow(10.0, ((-att) / 200.0));
}
static void make_pan(int32_t zpan, const channel_t *c, double *l, double *r) {
    const int cc = (((c->pan > 127) ? 127 : c->pan));
    double pan_mod;
    if ((cc >= 127))
        pan_mod = (((500.0 * 127.0) / 128.0));
    else
        pan_mod = ((-500.0 + ((1000.0 * (double)cc) / 128.0)));
    const double pan = dmax(-500.0, dmin(500.0, ((double)zpan + pan_mod)));
    const double th = (((((pan + 500.0) / 1000.0) * 3.141592653589793) / 2.0));
    *l = cos(th);
    *r = sin(th);
}

// ---- 声 ----
static voice_t *alloc_voice(s2v_t *s, uint32_t exclude) {
    for (unsigned i = 0; (i < s->nv); (i++))
        if (((!s->v[i].active) && (!((exclude >> i) & 1u))))
            return (&s->v[i]);
    voice_t *best = NULL;
    int bk = 0;
    double bt = 0;
    for (unsigned i = 0; (i < s->nv); (i++)) {
        voice_t *v = (&s->v[i]);
        if (((!v->active) || ((exclude >> i) & 1u)))
            continue;
        const int k = ((v->held ? 1 : 0));
        if ((((!best) || (k < bk)) || ((k == bk) && (v->started < bt)))) {
            best = v;
            bk = k;
            bt = v->started;
        }
    }
    if (best)
        s->steals++;
    return best;
}
static unsigned vidx(const s2v_t *s, const voice_t *v) {
    return (unsigned)(v - s->v);
}
static const seg_t *vseg(const s2v_t *s, const voice_t *v) {
    return ((v->has_seg ? (&s->segs[v->seg]) : NULL));
}

static void set_gain(voice_t *v, double t) {
    const double eg = ((v->has_env ? env_gain((&v->env), t) : 1.0));
    v->gl = (((v->panl * v->base) * eg));
    v->gr = (((v->panr * v->base) * eg));
}
static void write_volume(s2v_t *s, vgm_t *g, voice_t *v) {
    if (((!v->has_info) || (!tgt_has_q((&s->tgt))))) {
        tgt_set_volume((&s->tgt), g, vidx(s, v), v->gl, v->gr);
        return;
    }
    int ql, qr;
    tgt_qpair((&s->tgt), v->gl, v->gr, (&ql), (&qr));
    const int step = s->ec.volume_step;
    if (((iabs((ql - v->last_l)) >= step) ||
         (iabs((qr - v->last_r)) >= step))) {
        tgt_set_volume((&s->tgt), g, vidx(s, v), v->gl, v->gr);
        v->last_l = ql;
        v->last_r = qr;
    }
}
static void schedule(s2v_t *s, voice_t *v, double t) {
    double nxt = 0;
    bool have = false;
    if (v->has_env) {
        have = env_next_change((&v->env), (&nxt));
        double iv;
        if (env_next_interval((&v->env), (&s->ec), (&iv))) {
            const double cand = ((t + iv));
            nxt = (((!have) ? cand : dmin(nxt, cand)));
            have = true;
        }
    }
    if ((have && (nxt <= (t + 1e-9))))
        nxt = ((t + s->ec.min_tick));
    v->has_env_next = have;
    v->env_next = nxt;
}
static void start_segment(s2v_t *s, vgm_t *g, voice_t *v, double t,
                          uint32_t index) {
    const plan_t *p = (&s->plans[v->info.plan]);
    v->seg_index = index;
    v->seg = ((p->seg0 + index));
    v->has_seg = true;
    const seg_t *sg = vseg(s, v);
    tgt_note_on((&s->tgt), g, vidx(s, v), sg, v->freq, v->gl, v->gr);
    if (tgt_has_q((&s->tgt)))
        tgt_qpair((&s->tgt), v->gl, v->gr, (&v->last_l), (&v->last_r));
    if (sg->loop)
        v->has_seg_next = false;
    else {
        v->has_seg_next = true;
        v->seg_next = ((t + ((double)sg->play_len / dmax(1.0, v->rate_hz))));
    }
}
static bool advance_segment(s2v_t *s, vgm_t *g, voice_t *v, double t) {
    const int32_t nxt = vseg(s, v)->next;
    if ((nxt < 0)) {
        tgt_note_off((&s->tgt), g, vidx(s, v), vseg(s, v));
        v->active = false;
        v->has_env_next = ((v->has_seg_next = false));
        return false;
    }
    start_segment(s, g, v, t, (uint32_t)nxt);
    return true;
}
static void release_voice(s2v_t *s, vgm_t *g, voice_t *v, double t) {
    v->held = false;
    v->pedal_held = false;
    if ((!v->has_env)) {
        tgt_note_off((&s->tgt), g, vidx(s, v), vseg(s, v));
        v->active = false;
        return;
    }
    env_release((&v->env), t);
    if (v->env.done) {
        v->gl = ((v->gr = 0.0));
        write_volume(s, g, v);
        tgt_note_off((&s->tgt), g, vidx(s, v), vseg(s, v));
        v->active = false;
        return;
    }
    schedule(s, v, t);
}

static void seq_note_on(s2v_t *s, vgm_t *g, double t, int ch, int note,
                        int vel) {
    const channel_t *c = (&s->ch[ch]);
    if ((s->tgt.chip == S2V_YM2151)) {
        const double gg = (((((double)vel / 127.0) * ((double)c->vol / 127.0)) *
                            ((double)c->expr / 127.0)));
        double gl, gr;
        make_pan(0, c, (&gl), (&gr));
        gl *= gg;
        gr *= gg;
        voice_t *v = alloc_voice(s, 0);
        if ((!v))
            return;
        v->active = true;
        v->channel = ch;
        v->note = note;
        v->has_info = false;
        v->has_zone = false;
        v->gl = gl;
        v->gr = gr;
        v->freq = 0;
        v->started = t;
        v->held = true;
        v->pedal_held = false;
        v->vel = vel;
        v->has_env = false;
        v->last_l = ((v->last_r = -1));
        v->has_seg = false;
        v->has_seg_next = false;
        v->has_env_next = false;
        ym_note_on((&s->tgt), g, vidx(s, v), gl, note);
        return;
    }
    zone_t zs[ZMAX];
    unsigned sfi;
    const unsigned n = find_zones(s, ch, note, vel, zs, (&sfi));
    uint32_t used = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        info_t info;
        if ((!add_zone(s, sfi, (&zs[i]), note, (&info))))
            continue;
        voice_t *v = alloc_voice(s, used);
        if ((!v))
            break;
        used |= ((1u << vidx(s, v)));
        double panl, panr;
        make_pan(zs[i].pan, c, (&panl), (&panr));
        const double base = ((make_gain(zs[i].atten, vel, c) *
                              ((zs[i].boost != 0.0) ? zs[i].boost : 1.0)));
        v->has_env = true;
        env_init((&v->env), (&info), note, t);
        const int freq = tgt_freq((&s->tgt), (&info), note, c->bend);
        const double rate_hz = tgt_play_rate((&s->tgt), freq);
        v->active = true;
        v->channel = ch;
        v->note = note;
        v->has_info = true;
        v->info = info;
        v->has_zone = true;
        v->zone = zs[i];
        v->base = base;
        v->panl = panl;
        v->panr = panr;
        v->freq = freq;
        v->started = t;
        v->held = true;
        v->pedal_held = false;
        v->vel = vel;
        v->rate_hz = dmax(1.0, rate_hz);
        v->has_env_next = false;
        set_gain(v, t);
        start_segment(s, g, v, t, 0);
        schedule(s, v, t);
    }
}

static void seq_note_off(s2v_t *s, vgm_t *g, double t, int ch, int note) {
    const channel_t *c = (&s->ch[ch]);
    for (unsigned i = 0; (i < s->nv); (i++)) {
        voice_t *v = (&s->v[i]);
        if ((!(((v->active && (v->channel == ch)) && (v->note == note)) &&
               v->held)))
            continue;
        v->held = false;
        if (((((ch == 9) || (c->bank_msb == 127)) && v->has_info) &&
             (!v->info.loop)))
            continue;
        if (c->sustain)
            v->pedal_held = true;
        else
            release_voice(s, g, v, t);
    }
}
static void seq_pedal(s2v_t *s, vgm_t *g, double t, int ch, bool down) {
    s->ch[ch].sustain = down;
    if (down)
        return;
    for (unsigned i = 0; (i < s->nv); (i++)) {
        voice_t *v = (&s->v[i]);
        if (((v->active && (v->channel == ch)) && v->pedal_held))
            release_voice(s, g, v, t);
    }
}
static void update_channel(s2v_t *s, vgm_t *g, double t, int ch) {
    const channel_t *c = (&s->ch[ch]);
    for (unsigned i = 0; (i < s->nv); (i++)) {
        voice_t *v = (&s->v[i]);
        if ((!(v->active && (v->channel == ch))))
            continue;
        v->base =
            ((make_gain((v->has_zone ? v->zone.atten : 0), v->vel, c) *
              ((v->has_zone && (v->zone.boost != 0.0)) ? v->zone.boost : 1.0)));
        make_pan((v->has_zone ? v->zone.pan : 0), c, (&v->panl), (&v->panr));
        set_gain(v, t);
        write_volume(s, g, v);
        if (v->has_zone) {
            const double old_rate = v->rate_hz;
            v->freq = tgt_freq((&s->tgt), (&v->info), v->note, c->bend);
            const double new_rate = tgt_play_rate((&s->tgt), v->freq);
            if ((new_rate > 0)) {
                if ((((old_rate > 0) && v->has_seg_next) && (t < v->seg_next)))
                    v->seg_next =
                        ((t + (((v->seg_next - t) * old_rate) / new_rate)));
                v->rate_hz = new_rate;
            }
            tgt_set_freq((&s->tgt), g, vidx(s, v), v->freq);
        }
    }
}
static void seq_tick(s2v_t *s, vgm_t *g, double t) {
    for (unsigned i = 0; (i < s->nv); (i++)) {
        voice_t *v = (&s->v[i]);
        if (((!v->active) || (!v->has_env)))
            continue;
        const bool due_env = ((v->has_env_next && (v->env_next <= (t + 1e-9))));
        const bool due_seg = ((v->has_seg_next && (v->seg_next <= (t + 1e-9))));
        if (((!due_env) && (!due_seg)))
            continue;
        set_gain(v, t);
        if (v->env.done) {
            v->gl = ((v->gr = 0.0));
            write_volume(s, g, v);
            tgt_note_off((&s->tgt), g, vidx(s, v), vseg(s, v));
            v->active = false;
            v->has_env_next = ((v->has_seg_next = false));
            continue;
        }
        if ((due_seg && (!advance_segment(s, g, v, t))))
            continue;
        write_volume(s, g, v);
        schedule(s, v, t);
    }
}
static bool next_env_time(const s2v_t *s, double *out) {
    bool have = false;
    double best = 0;
    for (unsigned i = 0; (i < s->nv); (i++)) {
        const voice_t *v = (&s->v[i]);
        if ((!v->active))
            continue;
        if ((v->has_env_next && ((!have) || (v->env_next < best)))) {
            best = v->env_next;
            have = true;
        }
        if ((v->has_seg_next && ((!have) || (v->seg_next < best)))) {
            best = v->seg_next;
            have = true;
        }
    }
    *out = best;
    return have;
}
static void stop_all(s2v_t *s, vgm_t *g, double t) {
    for (unsigned i = 0; (i < s->nv); (i++))
        if (s->v[i].active)
            release_voice(s, g, (&s->v[i]), t);
}
static void hard_stop(s2v_t *s, vgm_t *g) {
    for (unsigned i = 0; (i < s->nv); (i++))
        if (s->v[i].active) {
            tgt_note_off((&s->tgt), g, i, vseg(s, (&s->v[i])));
            s->v[i].active = false;
        }
}

// ---- scan（使う標本をバンクへ置く）----
static void scan(s2v_t *s) {
    channels_reset(s);
    smf_rewind((&s->smf));
    ev_t e;
    while (smf_peek((&s->smf), (&e))) {
        smf_pop((&s->smf));
        channel_t *c = (&s->ch[e.ch]);
        if ((e.typ == 0x90u)) {
            zone_t zs[ZMAX];
            unsigned sfi;
            const unsigned n =
                find_zones(s, e.ch, (e.d0 & 0x7F), (e.d1 & 0x7F), zs, (&sfi));
            for (unsigned i = 0; (i < n); (i++)) {
                info_t info;
                (void)add_zone(s, sfi, (&zs[i]), (e.d0 & 0x7F), (&info));
            }
            if (s->oom)
                return;
        } else if ((e.typ == 0xC0u))
            c->program = ((e.d0 & 0x7F));
        else if ((e.typ == 0xB0u)) {
            if ((e.d0 == 0))
                c->bank_msb = e.d1;
            else if ((e.d0 == 32))
                c->bank_lsb = e.d1;
        }
    }
    channels_reset(s);
}

// ---- ROM の予算（--rom-budget。Python の rom_budget_factors と同じ計算。整数だけ）----
#define ROM_MAX_FACTOR 64u
#define ROM_FLOOR_CENTS (-3600)
#define ROM_MIN_LOOP 16u
#define ROM_MIN_LEN 64u
static int icents(uint32_t x) { // floor(1200 * log2(x))
    int n = 31;
    while (((n > 0) && (!(x >> n))))
        n--;
    uint64_t m = (((uint64_t)x << (31 - n))); // Q31、[2^31, 2^32)
    uint32_t frac = 0;
    for (int i = 0; (i < 24); (i++)) {
        m = (((m * m) >> 31));
        frac <<= 1;
        if ((m >= ((uint64_t)1 << 32))) {
            m >>= 1;
            frac |= 1u;
        }
    }
    return (((n * 1200) + (int)(((uint64_t)frac * 1200u) >> 24)));
}
static uint32_t bud_size(const s2v_t *s, const plan_t *p, uint32_t f) {
    uint32_t n = ((p->c_len / f));
    if ((((s->o.max_sample > 0) && (!s->o.resample)) &&
         (n > (uint32_t)s->o.max_sample)))
        n = (uint32_t)s->o.max_sample;
    return n;
}
static int bud_margin(const plan_t *p, uint32_t f, int c441) {
    int lg = 0;
    while (((1u << (lg + 1)) <= f))
        lg++;
    return ((((icents((p->c_rate ? p->c_rate : 1u)) + p->c_u) - c441) -
             (1200 * lg)));
}
static bool bud_allowed(const plan_t *p, uint32_t f, bool use_floor, int c441) {
    if ((f > ROM_MAX_FACTOR))
        return false;
    const uint32_t n = ((p->c_len / f));
    if (p->c_loop) {
        if ((((int64_t)n - (int64_t)(p->c_ls / f)) < (int64_t)ROM_MIN_LOOP))
            return false;
    } else if ((n < ROM_MIN_LEN))
        return false;
    return (((!use_floor) || (bud_margin(p, f, c441) >= ROM_FLOOR_CENTS)));
}
static void scan(s2v_t *s);
// 下調べ -> 倍率を決める -> 置き場を空に戻す（このあとの scan が同じ順で plan を作り直し、force[番号] の倍率で置く）
static bool rom_budget(s2v_t *s) {
    s->collect = true;
    scan(s);
    s->collect = false;
    if (s->oom)
        return false;
    const int c441 = icents(44100);
    uint64_t total = 0;
    for (unsigned i = 0; (i < s->nplans); (i++))
        total += bud_size(s, (&s->plans[i]), 1);
    const uint64_t before = total;
    bool below = false;
    for (int pass = 0; (pass < 2); (pass++)) {
        while ((total > (uint64_t)s->o.rom_budget)) {
            int best = -1, bm = 0;
            uint32_t bs = 0;
            for (unsigned i = 0; (i < s->nplans); (i++)) {
                const plan_t *p = (&s->plans[i]);
                const uint32_t f2 = ((p->c_f * 2u));
                if ((!bud_allowed(p, f2, (pass == 0), c441)))
                    continue;
                const int m = bud_margin(p, f2, c441);
                const uint32_t sz = bud_size(s, p, p->c_f);
                if ((((best < 0) || (m > bm)) || ((m == bm) && (sz > bs)))) {
                    best = (int)i;
                    bm = m;
                    bs = sz;
                } // 同点は番号の小さいほう
            }
            if ((best < 0))
                break;
            plan_t *p = (&s->plans[best]);
            total -= ((bud_size(s, p, p->c_f) - bud_size(s, p, (p->c_f * 2u))));
            p->c_f *= 2u;
            if ((pass == 1))
                below = true;
        }
    }
    free(s->force);
    s->force = malloc((s->nplans ? s->nplans : 1u));
    if ((!s->force))
        return false;
    s->nforce = s->nplans;
    unsigned shrunk = 0;
    for (unsigned i = 0; (i < s->nplans); (i++)) {
        s->force[i] =
            (((s->plans[i].c_f > 1u) ? (uint8_t)s->plans[i].c_f : 0u));
        if (s->force[i])
            shrunk++;
    }
    msgf(s,
         "rom budget: %lu -> %lu bytes (budget %d), %u of %u samples reduced",
         (unsigned long)before, (unsigned long)total, s->o.rom_budget, shrunk,
         s->nplans);
    if (below)
        msgf(
            s,
            "warning: some samples were reduced below the quality floor to fit the ROM budget");
    if ((total > (uint64_t)s->o.rom_budget))
        msgf(s, "warning: the samples do not fit in the ROM budget");
    s->nplans = 0;
    s->nsegs = 0;
    if (s->ph)
        memset(s->ph, 0, (s->phcap * sizeof *s->ph));
    return true;
}

// voice_demand（auto で SegaPCM にしてよいか）
typedef struct {
    uint8_t *n;
    unsigned len, cap;
} stk_t;
static unsigned voice_demand(s2v_t *s) {
    stk_t *act = calloc((16u * 128u), sizeof *act);
    if ((!act)) {
        s->oom = true;
        return 0;
    }
    int pedal_sum[16] = {0};
    bool pedal[16] = {false};
    int cur = 0, peak = 0;
    channels_reset(s);
    smf_rewind((&s->smf));
    ev_t e;
    while (smf_peek((&s->smf), (&e))) {
        smf_pop((&s->smf));
        channel_t *c = (&s->ch[e.ch]);
        if ((e.typ == 0xC0u))
            c->program = ((e.d0 & 0x7F));
        else if ((e.typ == 0xB0u)) {
            const int cc = e.d0, val = e.d1;
            if ((cc == 0))
                c->bank_msb = (uint8_t)val;
            else if ((cc == 32))
                c->bank_lsb = (uint8_t)val;
            else if ((cc == 64)) {
                if (((val < 64) && pedal[e.ch])) {
                    pedal[e.ch] = false;
                    cur -= pedal_sum[e.ch];
                    pedal_sum[e.ch] = 0;
                } else if ((val >= 64))
                    pedal[e.ch] = true;
            }
        } else if ((e.typ == 0x90u)) {
            const int note = ((e.d0 & 0x7F));
            zone_t zs[ZMAX];
            unsigned sfi;
            const unsigned n =
                find_zones(s, e.ch, note, (e.d1 & 0x7F), zs, (&sfi));
            if (n) {
                stk_t *k = (&act[((e.ch * 128u) + (unsigned)note)]);
                if ((k->len == k->cap)) {
                    const unsigned nc = ((k->cap ? (k->cap * 2u) : 4u));
                    uint8_t *q = realloc(k->n, nc);
                    if ((!q)) {
                        s->oom = true;
                        break;
                    }
                    k->n = q;
                    k->cap = nc;
                }
                k->n[(k->len++)] = (uint8_t)n;
                cur += (int)n;
                if ((cur > peak))
                    peak = cur;
            }
        } else if ((e.typ == 0x80u)) {
            stk_t *k = (&act[((e.ch * 128u) + (unsigned)(e.d0 & 0x7F))]);
            if (k->len) {
                const int n = k->n[(--k->len)];
                if (pedal[e.ch])
                    pedal_sum[e.ch] += n;
                else
                    cur -= n;
            }
        }
    }
    for (unsigned i = 0; (i < (16u * 128u)); (i++))
        free(act[i].n);
    free(act);
    channels_reset(s);
    return (unsigned)peak;
}

// ---- 走らせる（1 回の書き出し）----
static void handle(s2v_t *s, vgm_t *g, double t, const ev_t *e) {
    channel_t *c = (&s->ch[e->ch]);
    const int ch = e->ch;
    if ((e->typ == 0x90u))
        seq_note_on(s, g, t, ch, (e->d0 & 0x7F), (e->d1 & 0x7F));
    else if ((e->typ == 0x80u))
        seq_note_off(s, g, t, ch, (e->d0 & 0x7F));
    else if ((e->typ == 0xC0u))
        c->program = ((e->d0 & 0x7F));
    else if ((e->typ == 0xB0u)) {
        const int cc = e->d0, val = e->d1;
        if ((cc == 0))
            c->bank_msb = (uint8_t)val;
        else if ((cc == 32))
            c->bank_lsb = (uint8_t)val;
        else if ((cc == 7)) {
            c->vol = (uint8_t)val;
            update_channel(s, g, t, ch);
        } else if ((cc == 11)) {
            c->expr = (uint8_t)val;
            update_channel(s, g, t, ch);
        } else if ((cc == 10)) {
            c->pan = (uint8_t)val;
            update_channel(s, g, t, ch);
        } else if ((cc == 64))
            seq_pedal(s, g, t, ch, (val >= 64));
        else if (((cc == 120) || (cc == 123)))
            stop_all(s, g, t);
        else if ((cc == 121)) {
            c->bend = 0.0;
            c->vol = 100;
            c->expr = 127;
            c->pan = 64;
            c->sustain = false;
            c->rpn_msb = ((c->rpn_lsb = 127));
            update_channel(s, g, t, ch);
        } else if ((cc == 101))
            c->rpn_msb = (uint8_t)val;
        else if ((cc == 100))
            c->rpn_lsb = (uint8_t)val;
        else if ((((cc == 6) && (c->rpn_msb == 0)) && (c->rpn_lsb == 0)))
            c->bend_range = (double)val;
        else if ((((cc == 38) && (c->rpn_msb == 0)) && (c->rpn_lsb == 0)))
            c->bend_range = dmax(0.0, (c->bend_range + ((double)val / 100.0)));
    } else if ((e->typ == 0xE0u)) {
        const int b = (((((e->d1 & 0x7F) << 7) | (e->d0 & 0x7F)) - 8192));
        c->bend = ((((double)b / 8192.0) * c->bend_range));
        update_channel(s, g, t, ch);
    }
}

typedef struct {
    uint32_t smp;
    double t;
} clk_t;
static void wait_to(vgm_t *g, clk_t *k, double t) {
    const double x = pyround((t * RATE));
    const uint32_t smp = (((x <= 0) ? 0u : (uint32_t)x));
    if ((smp > k->smp)) {
        vgm_wait(g, (smp - k->smp));
        k->smp = smp;
    }
    k->t = t;
}

static bool canceled(const s2v_t *s) {
    return ((s->pl->cancel && s->pl->cancel()));
}

// 命令の部分（ROM の後ろ）を走らせる
static int run_events(s2v_t *s, vgm_t *g) {
    channels_reset(s);
    memset(s->v, 0, sizeof s->v);
    s->nv = s->tgt.voices;
    s->steals = 0;
    for (unsigned i = 0; (i < 8); (i++))
        s->tgt.ym_note[i] = -1;
    clk_t k = {0, 0.0};
    smf_rewind((&s->smf));
    ev_t e;
    unsigned cnt = 0;
    while (smf_peek((&s->smf), (&e))) {
        if (g->err)
            return g->err;
        if (((((++cnt) & 1023u) == 0) && canceled(s)))
            return -2;
        const double te = e.t;
        double env_t;
        if ((next_env_time(s, (&env_t)) && ((env_t + 1e-9) < te))) {
            wait_to(g, (&k), env_t);
            seq_tick(s, g, env_t);
            continue;
        }
        wait_to(g, (&k), te);
        ev_t x;
        while ((smf_peek((&s->smf), (&x)) && (x.t <= (te + 1e-9)))) {
            smf_pop((&s->smf));
            handle(s, g, te, (&x));
        }
        for (;;) {
            if (((!next_env_time(s, (&env_t))) || (env_t > (te + 1e-9))))
                break;
            seq_tick(s, g, te);
        }
        if (s->oom)
            return -1;
    }
    stop_all(s, g, k.t);
    const double end_t = ((k.t + dmax(0.0, s->o.tail)));
    for (;;) {
        double env_t;
        if (((!next_env_time(s, (&env_t))) || (env_t > (end_t + 1e-9))))
            break;
        wait_to(g, (&k), env_t);
        seq_tick(s, g, env_t);
    }
    hard_stop(s, g);
    return ((s->oom ? -1 : g->err));
}

// ---- ROM ----
// 加工した標本（plan の中身）の [off, off + n) を dst へ（SegaPCM は 0x80 中心）
#define E_READ (-10) // SF2 を読めない
static int plan_read(s2v_t *s, const plan_t *p, uint32_t off, uint32_t n,
                     uint8_t *dst) {
    sf2_t *sf = (&s->sf[p->font]);
    const sample_t *sa = (&sf->smp[p->sample]);
    const sample_t *sb =
        (((p->sample2 != 0xFFFFu) ? (&sf->smp[p->sample2]) : NULL));
    const uint32_t f = p->factor;
    const bool sega = ((s->tgt.chip == S2V_SEGAPCM));
    enum { CH = 2048 }; // 一度に読む元の標本の数（16 ビット x 2 = 4KB）
    uint32_t done = 0;
    while ((done < n)) {
        uint32_t cnt = ((n - done)); // 作る数
        if (((cnt * f) > CH))
            cnt = (((CH / f) ? (CH / f) : 1u));
        const uint32_t j0 = (((off + done) * f)), nr = ((cnt * f));
        if (s->pl->read(sf->fh, (sf->smpl_body + ((sa->start + j0) * 2u)),
                        s->rawbuf, (nr * 2u)))
            return E_READ;
        if ((sb &&
             s->pl->read(sf->fh, (sf->smpl_body + ((sb->start + j0) * 2u)),
                         s->rawbuf2, (nr * 2u))))
            return E_READ;
        for (uint32_t i = 0; (i < cnt); (i++)) {
            int total = 0;
            for (uint32_t k = 0; (k < f); (k++)) {
                const uint32_t j = (((i * f) + k));
                int x = (int8_t)s->rawbuf[((j * 2u) + 1u)];
                if (sb) {
                    const int y = (int8_t)s->rawbuf2[((j * 2u) + 1u)];
                    x = (int8_t)(uint8_t)(floordiv((x + y), 2) & 0xFF);
                }
                total += x;
            }
            int b = (((f > 1u) ? floordiv(total, (int)f) : total));
            dst[(done + i)] = (uint8_t)((b + (sega ? 128 : 0)) & 0xFF);
        }
        done += cnt;
        if (canceled(s))
            return -2;
    }
    return 0;
}

// 1 つのバンク（64KB）を作る
static int make_bank(s2v_t *s, unsigned bank) {
    memset(s->bankbuf, ((s->tgt.chip == S2V_SEGAPCM) ? 0x80 : 0xFF), BANK);
    for (unsigned i = 0; (i < s->frozen_segs); (i++)) {
        const seg_t *g = (&s->segs[i]);
        if ((g->bank != bank))
            continue;
        const int r = plan_read(s, (&s->plans[g->plan]), g->src_off, g->copy_n,
                                (s->bankbuf + g->start));
        if (r)
            return r;
    }
    return 0;
}

static uint32_t rom_size(const s2v_t *s) {
    if ((s->tgt.chip == S2V_YM2151))
        return 0;
    if ((s->tgt.chip == S2V_SEGAPCM)) {
        const uint32_t raw = ((s->frozen_banks * BANK));
        uint32_t size = 0x10000u;
        while (((size < raw) && (size < 0x400000u)))
            size <<= 1;
        return (((7u + 8u) + size));
    }
    uint32_t total = 0;
    for (unsigned i = 0; (i < s->frozen_banks); (i += 8u)) {
        const unsigned j =
            ((((i + 8u) < s->frozen_banks) ? (i + 8u) : s->frozen_banks));
        total += ((((7u + 8u) + (((j - 1u) - i) * BANK)) +
                   s->frozen_used[(j - 1u)]));
    }
    return total;
}

static int write_rom(s2v_t *s, vgm_t *g) {
    if ((s->tgt.chip == S2V_YM2151))
        return 0;
    if ((!g->sink)) {
        g->bytes += rom_size(s);
        return 0;
    }
    if ((s->tgt.chip == S2V_SEGAPCM)) {
        uint32_t raw = ((s->frozen_banks * BANK)), size = 0x10000u;
        while (((size < raw) && (size < 0x400000u)))
            size <<= 1;
        uint8_t h[15] = {0x67, 0x66, 0x80};
        set32((h + 3), (8u + size));
        set32((h + 7), size);
        set32((h + 11), 0);
        vgm_put(g, h, sizeof h);
        for (unsigned b = 0; ((b < s->frozen_banks) && ((b * BANK) < size));
             (b++)) {
            const int r = make_bank(s, b);
            if (r)
                return r;
            vgm_put(g, s->bankbuf, BANK);
        }
        if ((raw < size)) {
            memset(s->bankbuf, 0x80, BANK);
            for (uint32_t left = (size - raw); left;) {
                const uint32_t c = (((left < BANK) ? left : BANK));
                vgm_put(g, s->bankbuf, c);
                left -= c;
            }
        }
        return g->err;
    }
    const uint8_t typ = (((s->tgt.chip == S2V_C352) ? 0x92 : 0x8D));
    for (unsigned i = 0; (i < s->frozen_banks); (i += 8u)) {
        const unsigned j =
            ((((i + 8u) < s->frozen_banks) ? (i + 8u) : s->frozen_banks));
        const uint32_t payload =
            (((((j - 1u) - i) * BANK) + s->frozen_used[(j - 1u)]));
        uint8_t h[15] = {0x67, 0x66, typ};
        set32((h + 3), (8u + payload));
        set32((h + 7), 0x1000000u);
        set32((h + 11), (i * BANK));
        vgm_put(g, h, sizeof h);
        for (unsigned k = i; (k < j); (k++)) {
            const int r = make_bank(s, k);
            if (r)
                return r;
            vgm_put(g, s->bankbuf,
                    ((k == (j - 1u)) ? s->frozen_used[k] : BANK));
            if (g->err)
                return g->err;
        }
        msgf(s, "ROM %u / %u banks", j, s->frozen_banks);
    }
    return g->err;
}

// ---- GD3 ----
static uint32_t
utf8_to_16(const char *s,
           uint8_t *out) { // out が NULL なら数えるだけ（NUL も入れる）
    uint32_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while ((*p)) {
        uint32_t c = (*(p++));
        if ((((c >= 0xC0) && (c < 0xE0)) && (((*p) & 0xC0) == 0x80))) {
            c = ((((c & 0x1F) << 6) | ((*(p++)) & 0x3F)));
        } else if (((((c >= 0xE0) && (c < 0xF0)) && ((p[0] & 0xC0) == 0x80)) &&
                    ((p[1] & 0xC0) == 0x80))) {
            c = (((((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6)) | (p[1] & 0x3F)));
            p += 2;
        } else if (((((c >= 0xF0) && ((p[0] & 0xC0) == 0x80)) &&
                     ((p[1] & 0xC0) == 0x80)) &&
                    ((p[2] & 0xC0) == 0x80))) {
            c = ((((((c & 0x07) << 18) | ((p[0] & 0x3F) << 12)) |
                   ((p[1] & 0x3F) << 6)) |
                  (p[2] & 0x3F)));
            p += 3;
            c -= 0x10000;
            if (out) {
                out[n] = (uint8_t)(0xD800 + (c >> 10));
                out[(n + 1)] = (uint8_t)((0xD800 + (c >> 10)) >> 8);
            }
            n += 2;
            c = ((0xDC00 + (c & 0x3FF)));
        }
        if (out) {
            out[n] = (uint8_t)c;
            out[(n + 1)] = (uint8_t)(c >> 8);
        }
        n += 2;
    }
    if (out) {
        out[n] = 0;
        out[(n + 1)] = 0;
    }
    return ((n + 2));
}
#define SF2_NOTE_MAX                                                           \
    6000u // GD3 の注釈に入れる ICMT（ライセンス文）の上限（バイト）
// 注釈: 使ったサウンドフォントごとに「SoundFont: 名前 / 著作権表示 / 注釈」（Python の sf2_notes と同じ）。malloc して返す
static char *sf2_notes(const s2v_t *s) {
    size_t cap = 1;
    for (unsigned i = 0; (i < s->nsf); (i++)) {
        const sf2_t *sf = (&s->sf[i]);
        cap += (((((16u + strlen((sf->inam ? sf->inam : s->o.sf2[i]))) +
                   (sf->icop ? strlen(sf->icop) : 0u)) +
                  SF2_NOTE_MAX) +
                 8u));
    }
    char *t = malloc(cap);
    if ((!t))
        return NULL;
    size_t o = 0;
    for (unsigned i = 0; ((i < s->nsf) && (s->tgt.chip != S2V_YM2151)); (i++)) {
        const sf2_t *sf = (&s->sf[i]);
        const char *name =
            (((sf->inam && sf->inam[0]) ? sf->inam : s->o.sf2[i]));
        if ((!(sf->inam && sf->inam[0]))) {
            const char *b = strrchr(name, '/');
            if (b)
                name = ((b + 1));
        }
        if (i) {
            t[(o++)] = '\n';
            t[(o++)] = '\n';
        }
        o += (size_t)sprintf((t + o), "SoundFont: %s", name);
        if ((sf->icop && sf->icop[0]))
            o += (size_t)sprintf((t + o), "\n%s", sf->icop);
        if ((sf->icmt && sf->icmt[0])) {
            size_t n = strlen(sf->icmt);
            if ((n > SF2_NOTE_MAX))
                n = SF2_NOTE_MAX;
            t[(o++)] = '\n';
            memcpy((t + o), sf->icmt, n);
            o += n;
        }
    }
    t[o] = 0;
    return t;
}
static bool make_gd3(s2v_t *s) {
    char *notes = sf2_notes(s);
    if ((!notes))
        return false;
    const char *strs[11] = {
        s->title,
        "",
        "smf2vgm conversion",
        "",
        s->tgt.system,
        "",
        ((s->o.author ? s->o.author : "")),
        "",
        ((s->o.date ? s->o.date : "2026/11/13")),
        ((s->o.converter ? s->o.converter : "scripts/smf2vgm.py")),
        notes};
    uint32_t len = 0;
    for (unsigned i = 0; (i < 11); (i++))
        len += utf8_to_16(strs[i], NULL);
    free(s->gd3);
    s->gd3 = malloc((12u + len));
    if ((!s->gd3)) {
        free(notes);
        return false;
    }
    memcpy(s->gd3, "Gd3 ", 4);
    set32((s->gd3 + 4), 0x100);
    set32((s->gd3 + 8), len);
    uint32_t o = 12;
    for (unsigned i = 0; (i < 11); (i++))
        o += utf8_to_16(strs[i], (s->gd3 + o));
    s->gd3_len = o;
    free(notes);
    return true;
}

static void make_header(const s2v_t *s, uint8_t h[0x100]) {
    memset(h, 0, 0x100);
    memcpy(h, "Vgm ", 4);
    set32((h + 0x08), 0x171);
    set32((h + 0x34), (0x100 - 0x34));
    switch (s->tgt.chip) {
    case S2V_C352:
        set32((h + 0xDC), (s->tgt.clock / 72u));
        h[0xD6] = 1;
        break;
    case S2V_C140:
        set32((h + 0xA8), s->tgt.clock);
        h[0x96] = 3;
        break;
    case S2V_SEGAPCM:
        set32((h + 0x38), s->tgt.clock);
        set32((h + 0x3C), 0x00F8000Du);
        break;
    default:
        set32((h + 0x30), s->tgt.clock);
        break;
    }
    const uint32_t body = ((0x100u + s->data_len));
    set32((h + 0x14), (body - 0x14u));
    set32((h + 0x18), s->samples);
    set32((h + 0x1C), (s->o.loop ? (0x100u - 0x1Cu) : 0u));
    set32((h + 0x20), (s->o.loop ? s->samples : 0u));
    set32((h + 0x04), ((body + s->gd3_len) - 4u));
}

// 頭から終わりまで（sink が NULL なら数えるだけ）
static int emit(s2v_t *s, vgm_t *g) {
    if (g->sink) {
        uint8_t h[0x100];
        make_header(s, h);
        g->bytes = 0;
        if ((g->err = g->sink(g->ctx, h, sizeof h)))
            return g->err;
    }
    g->bytes = 0;
    g->samples = 0;
    if ((s->tgt.chip == S2V_YM2151))
        ym_setup(g);
    int r = write_rom(s, g);
    if (r)
        return r;
    r = run_events(s, g);
    if (r)
        return r;
    vgm_cmd(g, 1, 0x66);
    if (g->sink) {
        vgm_put(g, NULL, 0);
        vgm_flush(g);
        if ((!g->err))
            g->err = g->sink(g->ctx, s->gd3, s->gd3_len);
    }
    return g->err;
}

// ================================================================ 口
static void basename_noext(const char *path, char *out, size_t n) {
    const char *b = path;
    for (const char *p = path; (*p); (p++))
        if (((((*p) == '/') || ((*p) == '\\')) || ((*p) == ':')))
            b = ((p + 1));
    snprintf(out, n, "%s", b);
    char *dot = strrchr(out, '.');
    if ((dot && (dot != out)))
        *dot = 0;
}

static void fail_to(char *err, size_t n, const char *m) {
    if ((err && n))
        snprintf(err, n, "%s", m);
}

s2v_t *s2v_open(const s2v_plat_t *pl, const char *midi_path,
                const s2v_opts_t *opts, char *err, size_t err_len) {
    s2v_t *s = calloc(1, sizeof *s);
    if ((!s)) {
        fail_to(err, err_len, "out of memory");
        return NULL;
    }
    s->pl = pl;
    s->o = (*opts);
    if (s->o.compact) {
        if ((!s->o.layers))
            s->o.layers = 1;
        if ((!s->o.max_sample))
            s->o.max_sample = 65536;
        if ((!s->o.max_banks))
            s->o.max_banks = 64;
        s->o.resample = true;
    }
    s->ec.min_tick = dmax(0.001, (s->o.env_ms / 1000.0));
    s->ec.max_tick = dmax(s->ec.min_tick, (s->o.env_max_ms / 1000.0));
    s->ec.volume_step = (((s->o.volume_step > 1) ? s->o.volume_step : 1));
    if (s->o.title)
        snprintf(s->title, sizeof s->title, "%s", s->o.title);
    else
        basename_noext(midi_path, s->title, sizeof s->title);
    const char *e = NULL;
    // SMF
    uint32_t msize = 0;
    void *mh = pl->open(midi_path, (&msize));
    if ((!mh)) {
        fail_to(err, err_len, "cannot open the MIDI file");
        s2v_close(s);
        return NULL;
    }
    uint8_t *md = malloc((msize ? msize : 1u));
    if (((!md) || (msize && pl->read(mh, 0, md, msize)))) {
        pl->close(mh);
        free(md);
        fail_to(err, err_len,
                (md ? "cannot read the MIDI file" : "out of memory (MIDI)"));
        s2v_close(s);
        return NULL;
    }
    pl->close(mh);
    if ((e = smf_load((&s->smf), md, msize))) {
        fail_to(err, err_len, e);
        s2v_close(s);
        return NULL;
    }
    // SF2
    s2v_chip_t chip = s->o.chip;
    if ((chip != S2V_YM2151)) {
        if ((!s->o.nsf2)) {
            fail_to(err, err_len, "no SoundFont (use --sf2)");
            s2v_close(s);
            return NULL;
        }
        for (unsigned i = 0; ((i < s->o.nsf2) && (i < S2V_MAX_SF2)); (i++)) {
            if ((e = sf2_load((&s->sf[i]), pl, s->o.sf2[i]))) {
                snprintf(s->err, sizeof s->err, "%s: %s", s->o.sf2[i], e);
                fail_to(err, err_len, s->err);
                s->nsf = ((i + 1u));
                s2v_close(s);
                return NULL;
            }
            s->nsf = ((i + 1u));
            msgf(s, "SoundFont %s: %u samples", s->o.sf2[i], s->sf[i].nsmp);
        }
    }
    s->bankbuf = malloc(BANK);
    s->rawbuf = malloc(8192);
    s->rawbuf2 = malloc(8192);
    if ((((!s->bankbuf) || (!s->rawbuf)) || (!s->rawbuf2))) {
        fail_to(err, err_len, "out of memory (ROM work area)");
        s2v_close(s);
        return NULL;
    }
    const bool autosel = ((chip == S2V_AUTO));
    if (autosel) {
        const unsigned demand = voice_demand(s);
        chip = (((demand <= SEGA_VOICE_LIMIT) ? S2V_SEGAPCM : S2V_C352));
        msgf(s, "auto: max %u voices -> %s", demand,
             ((chip == S2V_SEGAPCM) ? "segapcm" : "c352"));
    }
    tgt_init((&s->tgt), chip, s->o.max_banks);
    if ((((chip != S2V_YM2151) && (s->o.rom_budget > 0)) && (!rom_budget(s)))) {
        fail_to(err, err_len, "out of memory (ROM budget)");
        s2v_close(s);
        return NULL;
    }
    if ((chip != S2V_YM2151))
        scan(s);
    if ((((autosel && (chip == S2V_SEGAPCM)) && s->tgt.bld.overflow) &&
         (!s->oom))) {
        msgf(s, "auto: SegaPCM ROM (2MB) overflow -> c352");
        free(s->tgt.bld.b);
        s->nplans = 0;
        s->nsegs = 0;
        memset(s->ph, 0, (s->phcap * sizeof *s->ph));
        chip = S2V_C352;
        tgt_init((&s->tgt), chip, s->o.max_banks);
        scan(s);
    }
    if (s->oom) {
        fail_to(err, err_len, "out of memory while placing the samples");
        s2v_close(s);
        return NULL;
    }
    if (s->tgt.bld.truncated)
        msgf(s, "warning: %u sample segment(s) were truncated",
             s->tgt.bld.truncated);
    if (s->tgt.bld.overflow)
        msgf(s, "warning: %u sample layer(s) did not fit in the ROM banks",
             s->tgt.bld.overflow);
    // ROM を凍らせる（この後で置かれたものは ROM に入れない。Python 版も write_rom の後に置いた分は書かない）
    s->frozen_banks = s->tgt.bld.n;
    s->frozen_segs = s->nsegs;
    s->frozen_used = malloc(
        ((s->frozen_banks ? s->frozen_banks : 1u) * sizeof *s->frozen_used));
    if ((!s->frozen_used)) {
        fail_to(err, err_len, "out of memory");
        s2v_close(s);
        return NULL;
    }
    for (unsigned i = 0; (i < s->frozen_banks); (i++))
        s->frozen_used[i] = s->tgt.bld.b[i].used;
    s->rom_bytes = 0;
    for (unsigned i = 0; (i < s->frozen_banks); (i++))
        s->rom_bytes += s->frozen_used[i];
    if ((!make_gd3(s))) {
        fail_to(err, err_len, "out of memory");
        s2v_close(s);
        return NULL;
    }
    // 数える
    vgm_t g;
    memset((&g), 0, sizeof g);
    const int r = emit(s, (&g));
    if (r) {
        fail_to(err, err_len,
                ((r == -2) ? "canceled"
                           : (s->oom ? "out of memory" : "conversion failed")));
        s2v_close(s);
        return NULL;
    }
    s->data_len = g.bytes;
    s->samples = g.samples;
    return s;
}

uint32_t s2v_size(const s2v_t *s) {
    return (((0x100u + s->data_len) + s->gd3_len));
}

int s2v_emit(s2v_t *s, s2v_sink_t sink, void *ctx, char *err, size_t err_len) {
    vgm_t g;
    memset((&g), 0, sizeof g);
    g.sink = sink;
    g.ctx = ctx;
    const int r = emit(s, (&g));
    if (r) {
        fail_to(err, err_len,
                ((r == -2) ? "canceled"
                           : ((r == E_READ) ? "cannot read the SoundFont"
                                            : (s->oom ? "out of memory"
                                                      : "write failed"))));
        return r;
    }
    if (((g.bytes != s->data_len) || (g.samples != s->samples))) {
        fail_to(err, err_len, "internal error: the second pass differs");
        return -3;
    }
    return 0;
}

void s2v_close(s2v_t *s) {
    if ((!s))
        return;
    for (unsigned i = 0; (i < s->nsf); (i++))
        sf2_free((&s->sf[i]), s->pl);
    free(s->smf.data);
    free(s->smf.trk);
    free(s->smf.tm);
    free(s->smf.prefix);
    free(s->smf.grp);
    free(s->tgt.bld.b);
    free(s->plans);
    free(s->ph);
    free(s->segs);
    free(s->frozen_used);
    free(s->gd3);
    free(s->bankbuf);
    free(s->rawbuf);
    free(s->rawbuf2);
    free(s->force);
    free(s);
}

const char *s2v_chip_name(const s2v_t *s) {
    return s->tgt.name;
}
uint32_t s2v_samples(const s2v_t *s) {
    return s->samples;
}
unsigned s2v_voices(const s2v_t *s) {
    return s->tgt.voices;
}
unsigned s2v_steals(const s2v_t *s) {
    return s->steals;
}
uint32_t s2v_rom_bytes(const s2v_t *s) {
    return s->rom_bytes;
}
