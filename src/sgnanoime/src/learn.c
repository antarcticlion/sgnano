// ユーザーの選択履歴（強化学習風の重み）。S: の learn.dat に保存する。
//
// 重みは「正 = その語を選びたい」「負 = 選びたくない」。Viterbi では
// コストから重みを引く（正の重みでコストが下がる）。
#include "sgime_internal.h"

#define LEARN_MAGIC "SGNIMEL1"
#define LEARN_HEADER 32u
#define LEARN_RECORD 12u
#define LEARN_MAX_BYTES (1024u * 1024u)
// 重みの大きさ（2026-11-15、sgnano のユーザー指示: ユーザーの語彙は少なく、選んだ語はこれからも高い確率で出したい）。
// 以前は 1 回の選択で語 +1536・2 語の並び +512、上限は語 2048・並び 2048 だった。辞書のコストは 5000〜12000 ほどなので、
// 1 回選べば辞書のどの語よりも先に出るくらいにする
#define LEARN_WEIGHT_MAX 8192
#define LEARN_BIGRAM_MAX 4096
#define LEARN_WORD_ADD 6144
#define LEARN_BIGRAM_ADD 2048

static sgime_learn_rec_t g_small_words[SGIME_LEARN_SMALL_WORDS];
static sgime_learn_rec_t g_small_bigrams[SGIME_LEARN_SMALL_BIGRAMS];

uint16_t sgime_learn_table_get(const sgime_learn_rec_t *tab, uint32_t n,
                               uint64_t hash) {
    uint32_t lo = 0, hi = n;
    while ((lo < hi)) {
        uint32_t mid = ((lo + ((hi - lo) / 2)));
        if ((tab[mid].hash < hash))
            lo = ((mid + 1));
        else
            hi = mid;
    }
    if (((lo < n) && (tab[lo].hash == hash)))
        return (uint16_t)tab[lo].weight;
    return 0;
}

static bool table_remove(sgime_learn_rec_t *tab, uint32_t *n, uint32_t idx) {
    if ((idx >= (*n)))
        return false;
    if (((idx + 1) < (*n)))
        memmove((tab + idx), ((tab + idx) + 1),
                ((size_t)(((*n) - idx) - 1) * sizeof *tab));
    (*n)--;
    return true;
}

bool sgime_learn_table_insert(sgime_learn_rec_t *tab, uint32_t *n, uint32_t cap,
                              uint64_t hash, uint16_t add) {
    if (((!tab) || (!cap)))
        return false;
    int32_t delta = (int16_t)add;
    uint32_t lo = 0, hi = (*n);
    while ((lo < hi)) {
        uint32_t mid = ((lo + ((hi - lo) / 2)));
        if ((tab[mid].hash < hash))
            lo = ((mid + 1));
        else
            hi = mid;
    }
    if (((lo < (*n)) && (tab[lo].hash == hash))) {
        int32_t w = ((tab[lo].weight + delta));
        if ((w > LEARN_WEIGHT_MAX))
            w = LEARN_WEIGHT_MAX;
        if ((w < -LEARN_WEIGHT_MAX))
            w = -LEARN_WEIGHT_MAX;
        tab[lo].weight = (int16_t)w;
        tab[lo].age = 0;
        return true;
    }
    if (((*n) >= cap)) {
        // いちばん弱い（|重み| が小さい）項目を追い出す。
        uint32_t victim = 0;
        int32_t weakest = 0x7FFFFFFF;
        for (uint32_t i = 0; (i < (*n)); (i++)) {
            int32_t w = tab[i].weight;
            if ((w < 0))
                w = (-w);
            if ((w < weakest)) {
                weakest = w;
                victim = i;
            }
        }
        if ((weakest >= LEARN_WEIGHT_MAX))
            return false;
        table_remove(tab, n, victim);
        // 位置を探し直す。
        lo = 0;
        hi = (*n);
        while ((lo < hi)) {
            uint32_t mid = ((lo + ((hi - lo) / 2)));
            if ((tab[mid].hash < hash))
                lo = ((mid + 1));
            else
                hi = mid;
        }
    }
    if ((lo < (*n)))
        memmove(((tab + lo) + 1), (tab + lo),
                ((size_t)((*n) - lo) * sizeof *tab));
    tab[lo].hash = hash;
    tab[lo].weight =
        (int16_t)((delta > LEARN_WEIGHT_MAX)
                      ? LEARN_WEIGHT_MAX
                      : ((delta < -LEARN_WEIGHT_MAX) ? -LEARN_WEIGHT_MAX
                                                     : delta));
    tab[lo].age = 0;
    (*n)++;
    return true;
}

bool sgime_learn_init(sgime_t *ime, uint32_t words, uint32_t bigrams) {
    sgime_learn_t *l = (&ime->learn);
    memset(l, 0, sizeof *l);
    if ((words == 0))
        words = SGIME_LEARN_WORDS;
    if ((bigrams == 0))
        bigrams = SGIME_LEARN_BIGRAMS;
    if (ime->alloc.alloc) {
        l->words = (sgime_learn_rec_t *)ime->alloc.alloc(
            ime->alloc.ctx, ((size_t)words * sizeof *l->words));
        l->bigrams = (sgime_learn_rec_t *)ime->alloc.alloc(
            ime->alloc.ctx, ((size_t)bigrams * sizeof *l->bigrams));
        if (((!l->words) || (!l->bigrams))) {
            if (l->words)
                ime->alloc.free(ime->alloc.ctx, l->words);
            if (l->bigrams)
                ime->alloc.free(ime->alloc.ctx, l->bigrams);
            l->words = NULL;
            l->bigrams = NULL;
        } else {
            l->owns_words = ((l->owns_bigrams = true));
            l->cap_words = words;
            l->cap_bigrams = bigrams;
            return true;
        }
    }
    l->words = g_small_words;
    l->bigrams = g_small_bigrams;
    l->cap_words = SGIME_LEARN_SMALL_WORDS;
    l->cap_bigrams = SGIME_LEARN_SMALL_BIGRAMS;
    l->owns_words = ((l->owns_bigrams = false));
    return true;
}

void sgime_learn_dispose(sgime_t *ime) {
    sgime_learn_t *l = (&ime->learn);
    if ((l->owns_words && l->words))
        ime->alloc.free(ime->alloc.ctx, l->words);
    if ((l->owns_bigrams && l->bigrams))
        ime->alloc.free(ime->alloc.ctx, l->bigrams);
    memset(l, 0, sizeof *l);
}

void sgime_learn_clear_internal(sgime_t *ime) {
    ime->learn.n_words = 0;
    ime->learn.n_bigrams = 0;
    ime->learn.dirty = true;
}

int16_t sgime_learn_word_bonus_hash(const sgime_t *ime, uint64_t h) {
    if (((!ime) || (!ime->learn.words)))
        return 0;
    uint16_t w = sgime_learn_table_get(ime->learn.words, ime->learn.n_words, h);
    int32_t b = (-(int16_t)w);
    if ((b > LEARN_WEIGHT_MAX))
        b = LEARN_WEIGHT_MAX;
    if ((b < -LEARN_WEIGHT_MAX))
        b = -LEARN_WEIGHT_MAX;
    return (int16_t)b;
}

int16_t sgime_learn_word_bonus(const sgime_t *ime, const char *reading,
                               size_t rlen, const char *surface, size_t slen) {
    if ((!ime))
        return 0;
    return sgime_learn_word_bonus_hash(
        ime, sgime_word_hash(reading, rlen, surface, slen));
}

int16_t sgime_learn_bigram_bonus_hash(const sgime_t *ime, uint64_t prev_hash,
                                      uint64_t surface_hash) {
    if ((((!ime) || (!ime->learn.bigrams)) || (!prev_hash)))
        return 0;
    uint64_t h = sgime_bigram_hash(prev_hash, surface_hash);
    uint16_t w =
        sgime_learn_table_get(ime->learn.bigrams, ime->learn.n_bigrams, h);
    int32_t b = (-(int16_t)w);
    if ((b > LEARN_BIGRAM_MAX))
        b = LEARN_BIGRAM_MAX;
    if ((b < -LEARN_BIGRAM_MAX))
        b = -LEARN_BIGRAM_MAX;
    return (int16_t)b;
}

int16_t sgime_learn_bigram_bonus(const sgime_t *ime, uint64_t prev_hash,
                                 const char *surface, size_t slen) {
    return sgime_learn_bigram_bonus_hash(ime, prev_hash,
                                         sgime_surface_hash(surface, slen));
}

static void learn_add_word(sgime_t *ime, const char *reading, size_t rlen,
                           const char *surface, size_t slen, int16_t delta) {
    if (((!ime) || (!ime->learn.words)))
        return;
    uint64_t h = sgime_word_hash(reading, rlen, surface, slen);
    if (sgime_learn_table_insert(ime->learn.words, (&ime->learn.n_words),
                                 ime->learn.cap_words, h, (uint16_t)delta))
        ime->learn.dirty = true;
}

void sgime_learn_add_word(sgime_t *ime, const char *reading, size_t rlen,
                          const char *surface, size_t slen) {
    learn_add_word(ime, reading, rlen, surface, slen, LEARN_WORD_ADD);
}

void sgime_learn_penalize_word(sgime_t *ime, const char *reading, size_t rlen,
                               const char *surface, size_t slen) {
    learn_add_word(ime, reading, rlen, surface, slen, -768);
}

static void learn_add_bigram(sgime_t *ime, const char *prev, size_t plen,
                             const char *surface, size_t slen, int16_t delta) {
    if (((!ime) || (!ime->learn.bigrams)))
        return;
    uint64_t ph = sgime_surface_hash(prev, plen);
    uint64_t h = sgime_bigram_hash(ph, sgime_surface_hash(surface, slen));
    if (sgime_learn_table_insert(ime->learn.bigrams, (&ime->learn.n_bigrams),
                                 ime->learn.cap_bigrams, h, (uint16_t)delta))
        ime->learn.dirty = true;
}

void sgime_learn_add_bigram(sgime_t *ime, const char *prev, size_t plen,
                            const char *surface, size_t slen) {
    learn_add_bigram(ime, prev, plen, surface, slen, LEARN_BIGRAM_ADD);
}

void sgime_learn_penalize_bigram(sgime_t *ime, const char *prev, size_t plen,
                                 const char *surface, size_t slen) {
    learn_add_bigram(ime, prev, plen, surface, slen, -256);
}

void sgime_learn_decay_internal(sgime_t *ime) {
    sgime_learn_t *l = (&ime->learn);
    for (uint32_t i = 0; (i < l->n_words); (i++)) {
        int32_t w = l->words[i].weight;
        w = (((w * 15) / 16));
        l->words[i].weight = (int16_t)w;
        if ((l->words[i].age < 0xFFFF))
            l->words[i].age++;
    }
    for (uint32_t i = 0; (i < l->n_bigrams); (i++)) {
        int32_t w = l->bigrams[i].weight;
        w = (((w * 15) / 16));
        l->bigrams[i].weight = (int16_t)w;
        if ((l->bigrams[i].age < 0xFFFF))
            l->bigrams[i].age++;
    }
    l->dirty = true;
}

// ---- ファイル ----

static inline uint16_t rd16(const void *p) {
    uint16_t v;
    memcpy((&v), p, 2);
    return v;
}
static inline uint32_t rd32(const void *p) {
    uint32_t v;
    memcpy((&v), p, 4);
    return v;
}
static inline void wr16(void *p, uint16_t v) {
    memcpy(p, (&v), 2);
}
static inline void wr32(void *p, uint32_t v) {
    memcpy(p, (&v), 4);
}
static inline void wr64(void *p, uint64_t v) {
    memcpy(p, (&v), 8);
}
static inline uint64_t rd64(const void *p) {
    uint64_t v;
    memcpy((&v), p, 8);
    return v;
}

static uint32_t learn_checksum(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; (i < n); (i++)) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

int sgime_learn_load_io(sgime_t *ime) {
    if ((((!ime) || (!ime->io)) || (!ime->io->read)))
        return SGIME_ERR_IO;
    size_t size = 0;
    int r = ime->io->read(ime->io->ctx, ime->learn_path, NULL, 0, (&size));
    if ((r == -1))
        return SGIME_OK; // まだ無い
    if ((((r != 0) || (size < LEARN_HEADER)) || (size > LEARN_MAX_BYTES)))
        return SGIME_ERR_IO;
    uint8_t *buf = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, size);
    if ((!buf))
        return SGIME_ERR_MEMORY;
    size_t got = 0;
    r = ime->io->read(ime->io->ctx, ime->learn_path, buf, size, (&got));
    if (((r != 0) || (got < size))) {
        ime->alloc.free(ime->alloc.ctx, buf);
        return SGIME_ERR_IO;
    }
    if ((((memcmp(buf, LEARN_MAGIC, 7) != 0) || (rd16((buf + 8)) != 1)) ||
         (rd16((buf + 10)) != LEARN_HEADER))) {
        ime->alloc.free(ime->alloc.ctx, buf);
        return SGIME_ERR_FORMAT;
    }
    uint32_t nw = rd32((buf + 12));
    uint32_t nb = rd32((buf + 16));
    uint32_t dict_entries = rd32((buf + 20));
    uint32_t sum = rd32((buf + 24));
    if (((((nw > ime->learn.cap_words) || (nb > ime->learn.cap_bigrams)) ||
          (size != (LEARN_HEADER + ((size_t)(nw + nb) * LEARN_RECORD)))) ||
         ((dict_entries != 0) && (dict_entries != ime->dict->n_entries)))) {
        ime->alloc.free(ime->alloc.ctx, buf);
        return SGIME_ERR_FORMAT;
    }
    if ((learn_checksum((buf + LEARN_HEADER), (size - LEARN_HEADER)) != sum)) {
        ime->alloc.free(ime->alloc.ctx, buf);
        return SGIME_ERR_FORMAT;
    }
    ime->learn.n_words = ((ime->learn.n_bigrams = 0));
    const uint8_t *p = ((buf + LEARN_HEADER));
    for (uint32_t i = 0; (i < nw); (i++), (p += LEARN_RECORD)) {
        uint64_t h = rd64(p);
        int16_t w = (int16_t)rd16((p + 8));
        sgime_learn_table_insert(ime->learn.words, (&ime->learn.n_words),
                                 ime->learn.cap_words, h, (uint16_t)w);
    }
    for (uint32_t i = 0; (i < nb); (i++), (p += LEARN_RECORD)) {
        uint64_t h = rd64(p);
        int16_t w = (int16_t)rd16((p + 8));
        sgime_learn_table_insert(ime->learn.bigrams, (&ime->learn.n_bigrams),
                                 ime->learn.cap_bigrams, h, (uint16_t)w);
    }
    ime->alloc.free(ime->alloc.ctx, buf);
    ime->learn.dirty = false;
    return SGIME_OK;
}

int sgime_learn_save_io(sgime_t *ime) {
    if ((((!ime) || (!ime->io)) || (!ime->io->write)))
        return SGIME_ERR_IO;
    if (ime->io->mkdir) {
        char dir[128];
        size_t n = strlen(ime->learn_path);
        if ((n >= sizeof dir))
            n = ((sizeof dir - 1));
        memcpy(dir, ime->learn_path, n);
        dir[n] = '\0';
        char *slash = strrchr(dir, '/');
        if (slash) {
            if ((slash == dir))
                slash[1] = '\0';
            else
                *slash = '\0';
            ime->io->mkdir(ime->io->ctx, dir);
        }
    }
    uint32_t nw = ime->learn.n_words;
    uint32_t nb = ime->learn.n_bigrams;
    size_t size = ((LEARN_HEADER + ((size_t)(nw + nb) * LEARN_RECORD)));
    uint8_t *buf = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, size);
    if ((!buf))
        return SGIME_ERR_MEMORY;
    memset(buf, 0, LEARN_HEADER);
    memcpy(buf, LEARN_MAGIC, 7);
    wr16((buf + 8), 1);
    wr16((buf + 10), LEARN_HEADER);
    wr32((buf + 12), nw);
    wr32((buf + 16), nb);
    wr32((buf + 20), (ime->dict ? ime->dict->n_entries : 0));
    uint8_t *p = ((buf + LEARN_HEADER));
    for (uint32_t i = 0; (i < nw); (i++), (p += LEARN_RECORD)) {
        wr64(p, ime->learn.words[i].hash);
        wr16((p + 8), (uint16_t)ime->learn.words[i].weight);
        wr16((p + 10), ime->learn.words[i].age);
    }
    for (uint32_t i = 0; (i < nb); (i++), (p += LEARN_RECORD)) {
        wr64(p, ime->learn.bigrams[i].hash);
        wr16((p + 8), (uint16_t)ime->learn.bigrams[i].weight);
        wr16((p + 10), ime->learn.bigrams[i].age);
    }
    wr32((buf + 24),
         learn_checksum((buf + LEARN_HEADER), (size - LEARN_HEADER)));
    int r = ime->io->write(ime->io->ctx, ime->learn_path, buf, size);
    ime->alloc.free(ime->alloc.ctx, buf);
    if ((r != 0))
        return SGIME_ERR_IO;
    ime->learn.dirty = false;
    return SGIME_OK;
}
