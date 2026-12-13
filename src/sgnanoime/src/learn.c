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
// 選んだ語の次に並ぶ語との点の差。品詞の違いで付く連接の差を越えるため
#define LEARN_RIVAL_MARGIN 256
// 表が満杯のとき、確定 1 回ぶん古い項目を |重み| いくつぶん弱く見るか。
// 4 なら、いちばん強い語（8192）も 512 回使わなければ、新しく選んだ語
// （6144）より先に追い出される
#define LEARN_AGE_COST 4
// かなのままの助詞・助動詞に効かせる上限
#define LEARN_FUNCTION_MAX 1000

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

// hash の入る位置（並びは hash の昇順）
static uint32_t table_pos(const sgime_learn_rec_t *tab, uint32_t n,
                          uint64_t hash) {
    uint32_t lo = 0, hi = n;
    while ((lo < hi)) {
        uint32_t mid = ((lo + ((hi - lo) / 2)));
        if ((tab[mid].hash < hash))
            lo = ((mid + 1));
        else
            hi = mid;
    }
    return lo;
}

static int16_t clamp_weight(int32_t w) {
    if ((w > LEARN_WEIGHT_MAX))
        w = LEARN_WEIGHT_MAX;
    if ((w < -LEARN_WEIGHT_MAX))
        w = -LEARN_WEIGHT_MAX;
    return (int16_t)w;
}

// |重み| が小さく長く使っていない項目を want 個捨てる。
// 1 つずつ探して詰めると、1 語ごとに表を 2 周することになり、長い文の確定が
// 0.4 秒延びた（実機、2026-12-11）。満杯なら 1/32 ほどをまとめて、点の分布を
// 数えて境目を決め、1 回で詰める
#define LEARN_EVICT_SHIFT 5u
#define LEARN_EVICT_BINS 64u
static int32_t table_score(const sgime_learn_rec_t *r, uint16_t now) {
    const int32_t w = (((r->weight < 0) ? (-r->weight) : r->weight));
    const int32_t idle = (((r->stamp < now) ? (now - r->stamp) : 0));
    return ((w - (idle * LEARN_AGE_COST)));
}

void sgime_learn_table_evict(sgime_learn_rec_t *tab, uint32_t *n,
                             uint32_t want, uint16_t now) {
    uint16_t count[LEARN_EVICT_BINS] = {0};
    int32_t lo = INT32_MAX, hi = INT32_MIN;
    for (uint32_t i = 0; (i < (*n)); (i++)) {
        const int32_t s = table_score((&tab[i]), now);
        lo = (((s < lo) ? s : lo));
        hi = (((s > hi) ? s : hi));
    }
    const int32_t step = ((((hi - lo) / (int32_t)LEARN_EVICT_BINS) + 1));
    for (uint32_t i = 0; (i < (*n)); (i++))
        count[((table_score((&tab[i]), now) - lo) / step)]++;
    // 境目の組は、要る数になるまでだけ捨てる
    uint32_t below = 0, bin = 0;
    while (((below + count[bin]) < want))
        below += count[(bin++)];
    uint32_t edge = ((want - below)), out = 0;
    for (uint32_t i = 0; (i < (*n)); (i++)) {
        const uint32_t k =
            (uint32_t)((table_score((&tab[i]), now) - lo) / step);
        if ((k < bin))
            continue;
        if (((k == bin) && edge)) {
            edge--;
            continue;
        }
        if ((out != i))
            tab[out] = tab[i];
        out++;
    }
    (*n) = out;
}

static void table_put(sgime_learn_rec_t *tab, uint32_t *n, uint32_t cap,
                      uint64_t hash, int32_t weight, uint16_t stamp,
                      uint16_t now) {
    if (((*n) >= cap))
        sgime_learn_table_evict(tab, n, ((cap >> LEARN_EVICT_SHIFT) + 1u),
                                now);
    const uint32_t at = table_pos(tab, (*n), hash);
    if ((at < (*n)))
        memmove(((tab + at) + 1), (tab + at),
                ((size_t)((*n) - at) * sizeof *tab));
    tab[at].hash = hash;
    tab[at].weight = clamp_weight(weight);
    tab[at].stamp = stamp;
    tab[at].blk = SGIME_LOG_NONE;
    tab[at].dirty = true;
    (*n)++;
}

// hash の重みに add を足す。無ければ入れる。now は確定の通し番号
bool sgime_learn_table_insert(sgime_learn_rec_t *tab, uint32_t *n, uint32_t cap,
                              uint64_t hash, int32_t add, uint16_t now) {
    if (((!tab) || (!cap)))
        return false;
    const uint32_t at = table_pos(tab, (*n), hash);
    if (((at < (*n)) && (tab[at].hash == hash))) {
        tab[at].weight = clamp_weight((tab[at].weight + add));
        tab[at].stamp = now;
        tab[at].dirty = true;
        return true;
    }
    table_put(tab, n, cap, hash, add, now, now);
    return true;
}

uint16_t sgime_learn_shift(uint16_t stamp) {
    return (uint16_t)((stamp > 0x8000u) ? (stamp - 0x8000u) : 0u);
}

// 確定 1 回ぶん、通し番号を進める。16 ビットを使い切ったら全体をずらす
void sgime_learn_tick(sgime_t *ime) {
    sgime_learn_t *l = (&ime->learn);
    if ((l->now < UINT16_MAX)) {
        l->now++;
        return;
    }
    for (uint32_t i = 0; (i < l->n_words); (i++))
        l->words[i].stamp = sgime_learn_shift(l->words[i].stamp);
    for (uint32_t i = 0; (i < l->n_bigrams); (i++))
        l->bigrams[i].stamp = sgime_learn_shift(l->bigrams[i].stamp);
    for (uint32_t i = 0; (i < ime->n_users); (i++))
        ime->users[i].stamp = sgime_learn_shift(ime->users[i].stamp);
    l->now = (uint16_t)(sgime_learn_shift(l->now) + 1u);
    l->log.wrap = true; // 書いてある記録は、読むときに同じだけずらす
}

bool sgime_learn_init(sgime_t *ime, uint32_t words, uint32_t bigrams) {
    sgime_learn_t *l = (&ime->learn);
    memset(l, 0, sizeof *l);
    if ((words == 0))
        words = SGIME_LEARN_WORDS;
    if ((bigrams == 0))
        bigrams = SGIME_LEARN_BIGRAMS;
    if (ime->alloc.alloc) {
        const size_t seen =
            (((size_t)(SGIME_SEEN_SETS * SGIME_SEEN_WAYS) * sizeof *l->seen));
        l->seen = (sgime_seen_t *)ime->alloc.alloc(ime->alloc.ctx, seen);
        if (l->seen)
            memset(l->seen, 0, seen);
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
    sgime_log_dispose(ime);
    if (l->seen)
        ime->alloc.free(ime->alloc.ctx, l->seen);
    if ((l->owns_words && l->words))
        ime->alloc.free(ime->alloc.ctx, l->words);
    if ((l->owns_bigrams && l->bigrams))
        ime->alloc.free(ime->alloc.ctx, l->bigrams);
    memset(l, 0, sizeof *l);
}

void sgime_learn_clear_internal(sgime_t *ime) {
    ime->learn.n_words = 0;
    ime->learn.n_bigrams = 0;
    ime->learn.now = 0;
    ime->learn.keep_file = false;
    ime->learn.log.clear_learn = true;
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

// 点に足す値（負 = 出やすい）。かなのままの助詞・助動詞は小さく抑える。
// 「は」「に」「で」が強くなりすぎて「はいる」が「は|入る」に割れた。「位」
// 「程」のように漢字で書く助詞は、選ぶ意味があるのでそのまま効かせる
int32_t sgime_learn_bonus(const sgime_t *ime, uint8_t flags,
                          const char *reading, size_t rlen, const char *surface,
                          size_t slen, uint64_t word_hash) {
    const int32_t b = sgime_learn_word_bonus_hash(ime, word_hash);
    const bool function =
        (((((flags & (SGIME_FLAG_PARTICLE | SGIME_FLAG_AUX)) != 0u) &&
         (rlen == slen)) && (memcmp(reading, surface, rlen) == 0)));
    if ((function && (b < -LEARN_FUNCTION_MAX)))
        return -LEARN_FUNCTION_MAX;
    return b;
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
                                 ime->learn.cap_words, h, delta,
                                 ime->learn.now))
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

// 読みの入る組（SGIME_SEEN_WAYS 個の先頭）
static sgime_seen_t *seen_set(const sgime_t *ime, uint64_t reading) {
    const uint32_t set = (uint32_t)(reading % SGIME_SEEN_SETS);
    return (&ime->learn.seen[(set * SGIME_SEEN_WAYS)]);
}

// 学習済みの語を変換の途中で見たら控える。cost は学習前のもの
void sgime_learn_note(const sgime_t *ime, const char *reading, size_t rlen,
                      uint64_t word, int32_t cost) {
    if ((!ime->learn.seen))
        return;
    const uint64_t rh = sgime_surface_hash(reading, rlen);
    sgime_seen_t *set = seen_set(ime, rh);
    sgime_seen_t *e = NULL;
    for (uint32_t i = 0; ((i < SGIME_SEEN_WAYS) && (!e)); (i++)) {
        if (((set[i].word == word) && (set[i].reading == rh)))
            e = (&set[i]);
    }
    if (e) { // ユーザー辞書にも同じ語があれば、安いほう
        if ((cost < e->cost))
            e->cost = (int16_t)cost;
        return;
    }
    e = (&set[set->next]);
    set->next = (uint8_t)((set->next + 1u) % SGIME_SEEN_WAYS);
    e->reading = rh;
    e->word = word;
    e->cost = (int16_t)cost;
}

// 選んだ語が次も先に出るよう、同じ読みで学習済みの語を、選んだ語のすぐ
// 後ろまで下げる（2026-12-11）。重みには上限があるので、以前は 2 語とも
// 上限に届くと辞書のコストの順に固まり、選び直しても先頭が変わらなかった。
// 下げるのは追い越すのに要る分だけで、学習していない語は動かさない。
// cost は選んだ語の節のコスト。初めて選んだ語なら、学習前のコストと同じ
void sgime_learn_settle_rivals(sgime_t *ime, const char *reading, size_t rlen,
                               const char *surface, size_t slen,
                               int32_t cost) {
    sgime_learn_t *l = (&ime->learn);
    if (((!l->seen) || (!l->n_words)))
        return;
    const uint64_t rh = sgime_surface_hash(reading, rlen);
    const uint64_t chosen = sgime_word_hash(reading, rlen, surface, slen);
    const sgime_seen_t *set = seen_set(ime, rh);
    for (uint32_t i = 0; (i < SGIME_SEEN_WAYS); (i++)) {
        if (((set[i].word == chosen) && (set[i].reading == rh)))
            cost = set[i].cost;
    }
    cost -= (int16_t)sgime_learn_table_get(l->words, l->n_words, chosen);
    for (uint32_t i = 0; (i < SGIME_SEEN_WAYS); (i++)) {
        const sgime_seen_t *e = (&set[i]);
        if ((((!e->word) || (e->reading != rh)) || (e->word == chosen)))
            continue;
        const uint32_t at = table_pos(l->words, l->n_words, e->word);
        if (((at >= l->n_words) || (l->words[at].hash != e->word)))
            continue;
        const int32_t limit = ((e->cost - (cost + LEARN_RIVAL_MARGIN)));
        const int32_t w = l->words[at].weight;
        if (((w <= 0) || (w <= limit)))
            continue;
        l->words[at].weight = (int16_t)((limit > 0) ? limit : 0);
        l->words[at].dirty = true;
        l->dirty = true;
    }
}

static void learn_add_bigram(sgime_t *ime, const char *prev, size_t plen,
                             const char *surface, size_t slen, int16_t delta) {
    if (((!ime) || (!ime->learn.bigrams)))
        return;
    uint64_t ph = sgime_surface_hash(prev, plen);
    uint64_t h = sgime_bigram_hash(ph, sgime_surface_hash(surface, slen));
    if (sgime_learn_table_insert(ime->learn.bigrams, (&ime->learn.n_bigrams),
                                 ime->learn.cap_bigrams, h, delta,
                                 ime->learn.now))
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
        l->words[i].dirty = true;
    }
    for (uint32_t i = 0; (i < l->n_bigrams); (i++)) {
        int32_t w = l->bigrams[i].weight;
        w = (((w * 15) / 16));
        l->bigrams[i].weight = (int16_t)w;
        l->bigrams[i].dirty = true;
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

// 記録を表へ入れる。表に入りきらなければ弱く古いものから落とす
static void load_table(sgime_learn_rec_t *tab, uint32_t *n, uint32_t cap,
                       const uint8_t *p, uint32_t count, uint16_t now) {
    *n = 0;
    for (uint32_t i = 0; (i < count); (i++), (p += LEARN_RECORD)) {
        const uint64_t h = rd64(p);
        const uint32_t at = table_pos(tab, (*n), h);
        if (((at < (*n)) && (tab[at].hash == h)))
            continue;
        table_put(tab, n, cap, h, (int16_t)rd16((p + 8)), rd16((p + 10)), now);
    }
}

static int learn_parse(sgime_t *ime, const uint8_t *buf, size_t size) {
    sgime_learn_t *l = (&ime->learn);
    if ((((memcmp(buf, LEARN_MAGIC, 7) != 0) || (rd16((buf + 8)) != 1)) ||
         (rd16((buf + 10)) != LEARN_HEADER)))
        return SGIME_ERR_FORMAT;
    const uint32_t nw = rd32((buf + 12));
    const uint32_t nb = rd32((buf + 16));
    const uint32_t room = ((LEARN_MAX_BYTES / LEARN_RECORD));
    if ((((nw > room) || (nb > room)) ||
         (size != (LEARN_HEADER + ((size_t)(nw + nb) * LEARN_RECORD)))))
        return SGIME_ERR_FORMAT;
    if ((learn_checksum((buf + LEARN_HEADER), (size - LEARN_HEADER)) !=
         rd32((buf + 24))))
        return SGIME_ERR_FORMAT;
    // 辞書の項目数（buf + 20）は見ない。記録は読みと表記のハッシュだけなので
    // 辞書を作り直しても効く。無くなった語は当たらず、古い順に追い出される
    const uint8_t *p = ((buf + LEARN_HEADER));
    l->now = 0;
    for (uint32_t i = 0; (i < (nw + nb)); (i++)) {
        const uint16_t s = rd16(((p + ((size_t)i * LEARN_RECORD)) + 10));
        if ((s > l->now))
            l->now = s;
    }
    load_table(l->words, (&l->n_words), l->cap_words, p, nw, l->now);
    load_table(l->bigrams, (&l->n_bigrams), l->cap_bigrams,
               (p + ((size_t)nw * LEARN_RECORD)), nb, l->now);
    // 表が小さくて落としたときに保存すると、ファイルの学習まで消える
    l->keep_file = (((nw > l->cap_words) || (nb > l->cap_bigrams)));
    l->dirty = false;
    return SGIME_OK;
}

void sgime_make_parent(sgime_t *ime, const char *path) {
    char dir[128];
    size_t n = strlen(path);
    if (((!ime->io->mkdir) || (n >= sizeof dir)))
        return;
    memcpy(dir, path, (n + 1));
    char *slash = strrchr(dir, '/');
    if ((!slash))
        return;
    if ((slash == dir))
        slash[1] = '\0';
    else
        *slash = '\0';
    ime->io->mkdir(ime->io->ctx, dir);
}

int sgime_learn_load_io(sgime_t *ime) {
    if ((((!ime) || (!ime->io)) || (!ime->io->read)))
        return SGIME_ERR_IO;
    if (sgime_log_usable(ime)) {
        const int e = sgime_log_load(ime);
        if (((e != SGIME_OK) || ime->learn.log.open))
            return e;
        // まだ無い。以前の learn.dat があれば読み、次の保存で写す。learn.dat は
        // 残すので、前の版のファームに戻しても、そこまでの学習は使える
    }
    size_t size = 0;
    int r = ime->io->read(ime->io->ctx, ime->learn_path, NULL, 0, (&size));
    if ((r == -1))
        return SGIME_OK; // まだ無い
    // ここから先、読めずに終わったら保存もしない。空の表で上書きすると、
    // 一時的なメモリ不足や読み出しの失敗で学習が全部消える
    ime->learn.keep_file = true;
    if ((r != 0))
        return SGIME_ERR_IO;
    if (((size < LEARN_HEADER) || (size > LEARN_MAX_BYTES)))
        return SGIME_ERR_FORMAT;
    uint8_t *buf = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, size);
    if ((!buf))
        return SGIME_ERR_MEMORY;
    size_t got = 0;
    r = ime->io->read(ime->io->ctx, ime->learn_path, buf, size, (&got));
    r = ((((r != 0) || (got < size)) ? SGIME_ERR_IO
                                    : learn_parse(ime, buf, size)));
    ime->alloc.free(ime->alloc.ctx, buf);
    return r;
}

int sgime_learn_save_io(sgime_t *ime) {
    if ((((!ime) || (!ime->io)) || (!ime->io->write)))
        return SGIME_ERR_IO;
    if (sgime_log_usable(ime))
        return sgime_log_save(ime);
    if (ime->learn.keep_file)
        return SGIME_ERR_STATE;
    sgime_make_parent(ime, ime->learn_path);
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
        wr16((p + 10), ime->learn.words[i].stamp);
    }
    for (uint32_t i = 0; (i < nb); (i++), (p += LEARN_RECORD)) {
        wr64(p, ime->learn.bigrams[i].hash);
        wr16((p + 8), (uint16_t)ime->learn.bigrams[i].weight);
        wr16((p + 10), ime->learn.bigrams[i].stamp);
    }
    wr32((buf + 24),
         learn_checksum((buf + LEARN_HEADER), (size - LEARN_HEADER)));
    // 写し終えたので、書いている間に変わった分は次の保存に回す
    ime->learn.dirty = false;
    int r = ime->io->write(ime->io->ctx, ime->learn_path, buf, size);
    ime->alloc.free(ime->alloc.ctx, buf);
    if ((r != 0)) {
        ime->learn.dirty = true;
        return SGIME_ERR_IO;
    }
    return SGIME_OK;
}
