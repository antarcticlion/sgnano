// 学習と、自動で覚えた語を「追記の輪」で残す（2026-12-11）。
//
// 以前は learn.dat を確定 16 回ごとに丸ごと書き直していた。S: への上書きは
// 新しいほうを書いてから古いほうを消すので、ファイルの 2 倍の空きが要り、
// 変わったのが数十バイトでもフラッシュを 18 ブロック消していた。
//
// - ファイルは固定の大きさ（SGIME_LOG_BLOCKS x 4KB）で、初めに 1 度だけ 0xFF
//   で作る。あとは空いている所へ、変わった記録だけを書き足す。フラッシュは
//   1 -> 0 だけなら消さずに書けるので、ふだんは 1 ブロックも消さない
// - ブロックがいっぱいになったら、輪の次（いちばん古い）のブロックを消して
//   使う。そこにしか無い記録は、その前に新しいほうへ写しておく
// - 読むときは古い順にたどり、同じ語は後の記録を使う
//
// どの記録がどのブロックにあるかは、メモリの表の blk で分かる。写すときに
// 古いブロックを読み直さなくてよい。
//
// 途中で電源が切れても: 記録の束（フレーム）ごとに検査の値があり、書きかけの
// 束は捨てる。ブロックを替えるときの写しは、新しいブロックの頭に置いて、
// 頭の長さ（first）まで読めたときだけそのブロックを使う。読めなければ、
// 1 つ前のブロックまでの中身に戻る。
#include "sgime_internal.h"

#define LOG_MAGIC 0x474C4753u // "SGLG"
#define LOG_HEADER 16u
#define LOG_FRAME 8u
#define LOG_ENTRY 12u       // 語・並びの記録: ハッシュ 8・重み 2・通し番号 2
#define LOG_TOMB 8u         // 消した語の記録: ハッシュだけ
#define LOG_USER_HEAD 8u    // 覚えた語の記録の頭。後ろにかなと表記
#define LOG_USER_MAX (LOG_USER_HEAD + 24u + 64u)
#define LOG_END 0xFFu
// ふだんは 1 束の頭ぶん残す。次のブロックへ写すとき、K_WRAP を先に置いても
// 必ず全部入るように
#define LOG_LIMIT (SGIME_LOG_BLOCK - LOG_FRAME)
// 組み直すたびに通し番号を 1 つ進めると、よく使う語を毎回書くことになる。
// 覚えた語の新しさは、どれを捨てるかにしか使わないので粗くてよい
#define LOG_USER_TOUCH 64u

enum {
    K_WORD = 1,
    K_BIGRAM = 2,
    K_USER = 3,
    K_TOMB = 4,        // 覚えた語を 1 つ消した
    K_CLEAR_LEARN = 5, // ここより前の K_WORD・K_BIGRAM は無効
    K_CLEAR_USER = 6,  // ここより前の K_USER は無効
    K_WRAP = 7,        // ここより前の通し番号は sgime_learn_shift でずらす
};

static uint16_t rd16(const uint8_t *p) {
    uint16_t v;
    memcpy((&v), p, sizeof v);
    return v;
}
static uint32_t rd32(const uint8_t *p) {
    uint32_t v;
    memcpy((&v), p, sizeof v);
    return v;
}
static uint64_t rd64(const uint8_t *p) {
    uint64_t v;
    memcpy((&v), p, sizeof v);
    return v;
}
static void wr16(uint8_t *p, uint16_t v) {
    memcpy(p, (&v), sizeof v);
}
static void wr32(uint8_t *p, uint32_t v) {
    memcpy(p, (&v), sizeof v);
}
static void wr64(uint8_t *p, uint64_t v) {
    memcpy(p, (&v), sizeof v);
}

static uint32_t sum(uint32_t h, const uint8_t *p, uint32_t n) {
    for (uint32_t i = 0; (i < n); (i++)) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

// 束の検査の値。ブロックの通し番号も混ぜるので、消し残りの古い束に当たらない
static uint32_t frame_sum(uint32_t seq, const uint8_t *f, uint32_t len) {
    uint8_t s[4];
    wr32(s, seq);
    uint32_t h = sum(2166136261u, s, sizeof s);
    h = sum(h, f, 4u);
    return sum(h, (f + LOG_FRAME), len);
}

bool sgime_log_usable(const sgime_t *ime) {
    return ((((ime->io && ime->io->write) && ime->io->read) &&
            (ime->io->read_at && ime->io->write_at)));
}

// learn.dat の隣の learn.log
static bool log_path(const sgime_t *ime, char *out, size_t cap) {
    size_t n = strlen(ime->learn_path);
    if (((n > 4u) && (!strcmp(((ime->learn_path + n) - 4u), ".dat"))))
        n -= 4u;
    if (((n + 5u) > cap))
        return false;
    memcpy(out, ime->learn_path, n);
    memcpy((out + n), ".log", 5u);
    return true;
}

static bool image_ready(sgime_t *ime) {
    sgime_log_t *g = (&ime->learn.log);
    if ((!g->img))
        g->img = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, SGIME_LOG_BLOCK);
    return ((g->img != NULL));
}

void sgime_log_dispose(sgime_t *ime) {
    sgime_log_t *g = (&ime->learn.log);
    if (g->img)
        ime->alloc.free(ime->alloc.ctx, g->img);
    sgime_buf_free(ime, (&g->tombs));
    memset(g, 0, sizeof *g);
}

// ---- 覚えた語 ----

static uint64_t user_hash(const sgime_user_entry_t *e) {
    return sgime_word_hash((const char *)e->kana, e->kana_len, e->surface,
                           strlen(e->surface));
}

static uint32_t user_size(const sgime_user_entry_t *e) {
    return (((LOG_USER_HEAD + e->kana_len) + (uint32_t)strlen(e->surface)));
}

// 品詞は番号でなく名前のハッシュで残す。辞書を作り直すと番号は変わる
static uint16_t class_key(const sgime_t *ime, uint8_t class_id) {
    const char *name = sgime_dict_class_name_of(ime->dict, class_id);
    const uint32_t h =
        sum(2166136261u, (const uint8_t *)name, (uint32_t)strlen(name));
    return (uint16_t)(h ^ (h >> 16));
}

// 品詞の名前のハッシュの表。要らなくなったら free する（NULL なら取れない）
static uint16_t *class_keys(sgime_t *ime) {
    const uint32_t n = ((ime->dict ? ime->dict->n_classes : 0u));
    uint16_t *k = (uint16_t *)ime->alloc.alloc(
        ime->alloc.ctx, (((size_t)n + 1u) * sizeof *k));
    for (uint32_t i = 0; ((k != NULL) && (i < n)); (i++))
        k[i] = class_key(ime, (uint8_t)i);
    return k;
}

static uint8_t class_from_key(const sgime_t *ime, const uint16_t *keys,
                              uint16_t key) {
    if ((!ime->dict))
        return 0;
    for (uint32_t i = 0; (i < ime->dict->n_classes); (i++)) {
        if ((keys[i] == key))
            return (uint8_t)i;
    }
    return (uint8_t)ime->dict->unknown_class;
}

// 古い順（同じなら前の項目が先）
static bool user_older(const sgime_t *ime, uint32_t a, uint32_t b) {
    const uint16_t sa = ime->users[a].stamp, sb = ime->users[b].stamp;
    return (((sa != sb) ? (sa < sb) : (a < b)));
}

static void index_sort(const sgime_t *ime, uint32_t *v, uint32_t n) {
    uint32_t build = ((n / 2u)), end = n;
    while ((end > 1u)) {
        if (build) {
            build--;
        } else {
            end--;
            const uint32_t t = v[0];
            v[0] = v[end];
            v[end] = t;
        }
        const uint32_t x = v[build];
        uint32_t i = build;
        for (uint32_t c = ((2u * i) + 1u); (c < end); (c = (((2u * i) + 1u)))) {
            if ((((c + 1u) < end) && user_older(ime, v[c], v[(c + 1u)])))
                c++;
            if ((!user_older(ime, x, v[c])))
                break;
            v[i] = v[c];
            i = c;
        }
        v[i] = x;
        if (((end & 255u) == 0u))
            sgime_poll(ime);
    }
}

// 置き場の割り当てを越えたら、使っていない語から忘れる。古い順に並べて
// まとめて消す（1 語ずつ数え直して消すと、語の数 x 消す数の手間になり、
// 1,500 語の読み込みで 0.5 秒を越えてウォッチドッグが切れた）
static void user_trim(sgime_t *ime, uint32_t keep) {
    uint32_t bytes = 0, n = 0;
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        if (ime->users[i].learned) {
            bytes += user_size((&ime->users[i]));
            n++;
        }
    }
    if ((bytes <= SGIME_LOG_USER_BYTES))
        return;
    uint32_t *v = (uint32_t *)ime->alloc.alloc(
        ime->alloc.ctx, ((size_t)ime->n_users * sizeof *v));
    if ((!v)) { // メモリが無い: 1 語ずつ
        while ((bytes > SGIME_LOG_USER_BYTES)) {
            uint32_t old = UINT32_MAX;
            for (uint32_t i = 0; (i < ime->n_users); (i++)) {
                if (((ime->users[i].learned && (i != keep)) &&
                     ((old == UINT32_MAX) || user_older(ime, i, old))))
                    old = i;
            }
            if ((old == UINT32_MAX))
                return;
            bytes -= user_size((&ime->users[old]));
            sgime_user_drop(ime, old);
            if (((keep != UINT32_MAX) && (old < keep)))
                keep--;
        }
        return;
    }
    n = 0;
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        if ((ime->users[i].learned && (i != keep)))
            v[(n++)] = i;
    }
    index_sort(ime, v, n);
    // 消す語に印を付ける（learned を下ろし、かなの長さを 0 にする）
    for (uint32_t k = 0; ((k < n) && (bytes > SGIME_LOG_USER_BYTES)); (k++)) {
        sgime_user_entry_t *e = (&ime->users[v[k]]);
        bytes -= user_size(e);
        e->kana_len = 0;
    }
    ime->alloc.free(ime->alloc.ctx, v);
    uint32_t out = 0;
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        sgime_user_entry_t *e = (&ime->users[i]);
        if ((e->learned && (e->kana_len == 0))) {
            if (e->reading) // 表記とかなも同じ区画（user.c の append）
                ime->alloc.free(ime->alloc.ctx, e->reading);
            continue;
        }
        if ((out != i))
            ime->users[out] = (*e);
        out++;
    }
    ime->n_users = out;
}

int sgime_user_learn(sgime_t *ime, const char *reading, const char *surface,
                     const char *pos, int cost) {
    if ((!sgime_log_usable(ime)))
        return sgime_user_add_internal(ime, reading, surface, pos, cost);
    const int at = sgime_user_find(ime, reading, surface);
    if ((at >= 0)) {
        sgime_user_entry_t *e = (&ime->users[at]);
        if (e->learned) {
            if ((((uint32_t)e->stamp + LOG_USER_TOUCH) <= ime->learn.now)) {
                e->stamp = ime->learn.now;
                e->dirty = true;
                ime->learn.dirty = true;
            }
        } else if ((e->cost > cost)) {
            e->cost = (int16_t)cost;
            ime->user_dirty = true;
        }
        return at;
    }
    const bool was = ime->user_dirty;
    const int i = sgime_user_add_internal(ime, reading, surface, pos, cost);
    if ((i < 0))
        return i;
    ime->user_dirty = was; // user.tsv には書かない
    sgime_user_entry_t *e = (&ime->users[i]);
    e->learned = true;
    e->dirty = true;
    e->blk = SGIME_LOG_NONE;
    e->stamp = ime->learn.now;
    ime->learn.dirty = true;
    user_trim(ime, (uint32_t)i);
    return SGIME_OK;
}

// 語を消す前に呼ぶ。登録した語も、前に自動で覚えた記録が残っていると、次の
// 起動で戻ってしまうので控える
void sgime_log_forget(sgime_t *ime, const sgime_user_entry_t *e) {
    if ((!sgime_log_usable(ime)))
        return;
    const uint64_t h = user_hash(e);
    if (sgime_buf_append(ime, (&ime->learn.log.tombs), (&h), sizeof h))
        ime->learn.dirty = true;
}

void sgime_log_forget_all(sgime_t *ime) {
    if ((!sgime_log_usable(ime)))
        return;
    ime->learn.log.tombs.len = 0;
    ime->learn.log.clear_user = true;
    ime->learn.dirty = true;
}

// ---- 読む ----

// img のブロックを先頭からたどる。戻り値は、読めた最後の束の次の位置。
// 束が壊れていればそこまで。whole = 残りが全部 0xFF（続きを書ける）
typedef struct {
    uint32_t seq, at, len;
    uint8_t kind;
    const uint8_t *data;
} frame_t;

static bool frame_next(const uint8_t *img, frame_t *f) {
    const uint32_t at = f->at;
    if (((at + LOG_FRAME) > SGIME_LOG_BLOCK))
        return false;
    const uint8_t *p = ((img + at));
    const uint32_t len = rd16((p + 2));
    if (((p[0] == LOG_END) || (((at + LOG_FRAME) + len) > SGIME_LOG_BLOCK)))
        return false;
    if ((rd32((p + 4)) != frame_sum(f->seq, p, len)))
        return false;
    f->kind = p[0];
    f->len = len;
    f->data = ((p + LOG_FRAME));
    f->at = (((at + LOG_FRAME) + len));
    return true;
}

// img が使えるブロックなら通し番号、だめなら 0
static uint32_t block_seq(const uint8_t *img) {
    if (((rd32(img) != LOG_MAGIC) ||
         (rd32((img + 12)) != sum(2166136261u, img, 12u))))
        return 0;
    const uint32_t first = rd16((img + 8));
    frame_t f = {.seq = rd32((img + 4)), .at = LOG_HEADER};
    while (((f.at < first) && frame_next(img, (&f)))) {
    }
    return (((f.at == first) ? f.seq : 0));
}

static bool rest_is_blank(const uint8_t *img, uint32_t at) {
    while ((at < SGIME_LOG_BLOCK)) {
        if ((img[(at++)] != 0xFFu))
            return false;
    }
    return true;
}

// 読み込みの控え。sgime_learn_rec_t を使い回す: dirty = 種類、ord = 出た順。
// 覚えた語は weight = ブロックの中の位置（-1 = 消した印）
typedef struct {
    sgime_learn_rec_t *r;
    uint32_t n, cap;
    uint32_t ord;
    uint32_t after_learn, after_user; // これより前は無効
} refs_t;

static void ref_add(refs_t *s, uint8_t kind, uint64_t hash, int32_t weight,
                    uint16_t stamp, uint32_t blk) {
    if (((s->r) && (s->n < s->cap))) {
        sgime_learn_rec_t *r = (&s->r[s->n]);
        r->hash = hash;
        r->weight = (int16_t)weight;
        r->stamp = stamp;
        r->blk = (uint8_t)blk;
        r->kind = kind;
        r->ord = (uint16_t)s->ord;
    }
    s->n++;
    s->ord++;
}

static void refs_from_frame(refs_t *s, const frame_t *f, uint32_t blk,
                            const uint8_t *img) {
    const uint8_t *p = f->data, *end = ((f->data + f->len));
    if ((f->kind == K_CLEAR_LEARN)) {
        s->after_learn = s->ord;
    } else if ((f->kind == K_CLEAR_USER)) {
        s->after_user = s->ord;
    } else if ((f->kind == K_WRAP)) {
        for (uint32_t i = 0; ((s->r != NULL) && (i < s->n)); (i++))
            s->r[i].stamp = sgime_learn_shift(s->r[i].stamp);
    } else if (((f->kind == K_WORD) || (f->kind == K_BIGRAM))) {
        for (; ((p + LOG_ENTRY) <= end); (p += LOG_ENTRY))
            ref_add(s, f->kind, rd64(p), (int16_t)rd16((p + 8)),
                    rd16((p + 10)), blk);
    } else if ((f->kind == K_TOMB)) {
        for (; ((p + LOG_TOMB) <= end); (p += LOG_TOMB))
            ref_add(s, K_USER, rd64(p), -1, 0, blk);
    } else if ((f->kind == K_USER)) {
        while (((p + LOG_USER_HEAD) <= end)) {
            const uint32_t kl = p[0], sl = p[1];
            const uint8_t *k = ((p + LOG_USER_HEAD));
            if ((((k + kl) + sl) > end))
                return;
            ref_add(s, K_USER,
                    sgime_word_hash((const char *)k, kl,
                                    (const char *)(k + kl), sl),
                    (int32_t)(p - img), rd16((p + 6)), blk);
            p = (((k + kl) + sl));
        }
    }
}

static bool ref_less(const sgime_learn_rec_t *a, const sgime_learn_rec_t *b,
                     bool by_order) {
    if ((!by_order)) {
        if ((a->kind != b->kind))
            return ((a->kind < b->kind));
        if ((a->hash != b->hash))
            return ((a->hash < b->hash));
    }
    return ((a->ord < b->ord));
}

// ヒープソート。1 つずつ表へ差し込むと、表の詰め直しだけで数秒かかる
static void refs_sort(const sgime_t *ime, sgime_learn_rec_t *r, uint32_t n,
                      bool by_order) {
    uint32_t build = ((n / 2u)), end = n;
    while ((end > 1u)) {
        if (build) {
            build--;
        } else {
            end--;
            const sgime_learn_rec_t t = r[0];
            r[0] = r[end];
            r[end] = t;
        }
        const sgime_learn_rec_t v = r[build];
        uint32_t i = build;
        for (uint32_t c = ((2u * i) + 1u); (c < end); (c = (((2u * i) + 1u)))) {
            if ((((c + 1u) < end) && ref_less((&r[c]), (&r[(c + 1u)]),
                                              by_order)))
                c++;
            if ((!ref_less((&v), (&r[c]), by_order)))
                break;
            r[i] = r[c];
            i = c;
        }
        r[i] = v;
        if (((end & 255u) == 0u))
            sgime_poll(ime);
    }
}

// 全部のブロックを古い順に読んで控える。s->r が NULL なら数えるだけ
static void refs_scan(sgime_t *ime, const uint8_t *all, refs_t *s) {
    sgime_log_t *g = (&ime->learn.log);
    s->n = ((s->ord = 0));
    s->after_learn = ((s->after_user = 0));
    for (uint32_t k = 1; (k <= SGIME_LOG_BLOCKS); (k++)) {
        const uint32_t b = (((g->cur + k) % SGIME_LOG_BLOCKS));
        const uint32_t back = ((SGIME_LOG_BLOCKS - k));
        const uint8_t *img = ((all + (b * SGIME_LOG_BLOCK)));
        sgime_poll(ime);
        if (((g->seq <= back) || (block_seq(img) != (g->seq - back))))
            continue;
        frame_t f = {.seq = ((g->seq - back)), .at = LOG_HEADER};
        while (frame_next(img, (&f)))
            refs_from_frame(s, (&f), b, img);
        g->pos = (((rest_is_blank(img, f.at)) ? f.at : SGIME_LOG_BLOCK));
        g->flushed = g->pos;
    }
}

// 同じ語は最後の記録だけを残し、種類ごとに詰める
static uint32_t refs_latest(refs_t *s, uint8_t kind, uint32_t *at) {
    uint32_t i = (*at), out = (*at);
    while (((i < s->n) && (s->r[i].kind == kind))) {
        uint32_t last = i;
        while (((((last + 1u) < s->n) && (s->r[(last + 1u)].kind == kind)) &&
               (s->r[(last + 1u)].hash == s->r[i].hash)))
            last++;
        const uint32_t from =
            (((kind == K_USER) ? s->after_user : s->after_learn));
        if (((s->r[last].ord >= from) &&
             ((kind != K_USER) || (s->r[last].weight >= 0))))
            s->r[(out++)] = s->r[last];
        i = ((last + 1u));
    }
    const uint32_t n = ((out - (*at)));
    *at = i;
    return n;
}

static void load_learned(sgime_learn_rec_t *tab, uint32_t *n, uint32_t cap,
                         sgime_learn_rec_t *r, uint32_t count,
                         uint16_t now) {
    // 忘れた語は輪に残っている間、読み直すと戻る。余った分だけ弱い語から落とす
    if ((count > cap))
        sgime_learn_table_evict(r, (&count), (count - cap), now);
    for (uint32_t i = 0; (i < count); (i++)) {
        tab[i] = r[i];
        tab[i].dirty = false;
    }
    *n = count;
}

static int load_users(sgime_t *ime, const uint8_t *all, sgime_learn_rec_t *r,
                      uint32_t n) {
    const uint32_t registered = ime->n_users;
    uint16_t *keys = class_keys(ime);
    if ((!keys))
        return SGIME_ERR_MEMORY;
    int at = 0;
    refs_sort(ime, r, n, true); // 覚えた順
    for (uint32_t i = 0; ((i < n) && (at != SGIME_ERR_MEMORY)); (i++)) {
        sgime_poll(ime);
        const uint8_t *p =
            (((all + (r[i].blk * SGIME_LOG_BLOCK)) + r[i].weight));
        const uint32_t kl = p[0], sl = p[1];
        char reading[80], surface[72];
        const int rl = sgime_kana_decode((p + LOG_USER_HEAD), kl, reading,
                                         (sizeof reading - 1u));
        if (((rl <= 0) || (sl >= sizeof surface)))
            continue;
        reading[rl] = '\0';
        memcpy(surface, ((p + LOG_USER_HEAD) + kl), sl);
        surface[sl] = '\0';
        at = sgime_user_restore(ime, reading, surface, registered);
        if ((at < 0))
            continue; // 登録した語（user.tsv）が先
        sgime_user_entry_t *e = (&ime->users[at]);
        e->class_id = class_from_key(ime, keys, rd16((p + 2)));
        e->cost = (int16_t)rd16((p + 4));
        e->learned = true;
        e->dirty = false;
        e->blk = r[i].blk;
        e->stamp = r[i].stamp;
    }
    ime->alloc.free(ime->alloc.ctx, keys);
    if ((at == SGIME_ERR_MEMORY))
        return at;
    user_trim(ime, UINT32_MAX);
    return SGIME_OK;
}

static int load_refs(sgime_t *ime, const uint8_t *all, refs_t *s) {
    sgime_learn_t *l = (&ime->learn);
    refs_sort(ime, s->r, s->n, false);
    uint32_t at = 0;
    sgime_learn_rec_t *w = ((s->r + at));
    const uint32_t nw = refs_latest(s, K_WORD, (&at));
    sgime_learn_rec_t *b = ((s->r + at));
    const uint32_t nb = refs_latest(s, K_BIGRAM, (&at));
    sgime_learn_rec_t *u = ((s->r + at));
    const uint32_t nu = refs_latest(s, K_USER, (&at));
    l->now = 0;
    for (uint32_t i = 0; (i < nw); (i++))
        l->now = (((w[i].stamp > l->now) ? w[i].stamp : l->now));
    for (uint32_t i = 0; (i < nb); (i++))
        l->now = (((b[i].stamp > l->now) ? b[i].stamp : l->now));
    // 表が小さい（メモリ不足）ときに輪を回すと、載らなかった分が消える
    l->keep_file = (((!l->owns_words) &&
                    ((nw > l->cap_words) || (nb > l->cap_bigrams))));
    load_learned(l->words, (&l->n_words), l->cap_words, w, nw, l->now);
    load_learned(l->bigrams, (&l->n_bigrams), l->cap_bigrams, b, nb,
                 l->now);
    return load_users(ime, all, u, nu);
}

// ファイル全体 all から表を作る。g->seq と g->cur は決まっている
static int load_all(sgime_t *ime, const uint8_t *all) {
    refs_t s = {0};
    refs_scan(ime, all, (&s)); // 数えるだけ
    const uint32_t cap = s.n;
    if (cap) {
        s.r = (sgime_learn_rec_t *)ime->alloc.alloc(
            ime->alloc.ctx, ((size_t)cap * sizeof *s.r));
        if ((!s.r))
            return SGIME_ERR_MEMORY;
        s.cap = cap;
        refs_scan(ime, all, (&s));
    }
    sgime_user_drop_learned(ime);
    const int e = load_refs(ime, all, (&s));
    if (s.r)
        ime->alloc.free(ime->alloc.ctx, s.r);
    return e;
}

static int load_file(sgime_t *ime, const char *path, uint8_t *all) {
    sgime_learn_t *l = (&ime->learn);
    sgime_log_t *g = (&l->log);
    if ((ime->io->read_at(ime->io->ctx, path, 0, all, SGIME_LOG_BYTES) != 0))
        return SGIME_ERR_IO;
    g->seq = 0;
    for (uint32_t b = 0; (b < SGIME_LOG_BLOCKS); (b++)) {
        const uint32_t seq = block_seq((all + (b * SGIME_LOG_BLOCK)));
        if ((seq > g->seq)) {
            g->seq = seq;
            g->cur = b;
        }
        sgime_poll(ime);
    }
    g->made = true;
    if ((!g->seq)) { // 作ったまま何も書いていない
        g->cur = ((SGIME_LOG_BLOCKS - 1u));
        g->pos = ((g->flushed = SGIME_LOG_BLOCK));
        l->keep_file = false;
        return SGIME_OK;
    }
    const int e = load_all(ime, all);
    if ((e != SGIME_OK)) {
        l->keep_file = true;
        return e;
    }
    // 続きを書くので、いまのブロックの中身を持っておく
    memcpy(g->img, (all + (g->cur * SGIME_LOG_BLOCK)), SGIME_LOG_BLOCK);
    g->open = true;
    l->dirty = false;
    return SGIME_OK;
}

// 戻り値 SGIME_OK で g->open が偽なら、まだ無い（learn.dat から移す）
int sgime_log_load(sgime_t *ime) {
    sgime_learn_t *l = (&ime->learn);
    sgime_log_t *g = (&l->log);
    char path[sizeof ime->learn_path];
    size_t size = 0;
    g->open = ((g->made = false));
    g->clear_learn = ((g->clear_user = ((g->wrap = false))));
    g->tombs.len = 0;
    g->frame = 0;
    if ((!log_path(ime, path, sizeof path)))
        return SGIME_ERR_ARGUMENT;
    const int r = ime->io->read(ime->io->ctx, path, NULL, 0, (&size));
    if ((r == -1))
        return SGIME_OK;
    l->keep_file = true; // 読めずに終わったら、書きもしない
    if ((r != 0))
        return SGIME_ERR_IO;
    if ((size != SGIME_LOG_BYTES)) { // 知らない形: 作り直す
        l->keep_file = false;
        return SGIME_OK;
    }
    if ((!image_ready(ime)))
        return SGIME_ERR_MEMORY;
    // 丸ごと読む。1 ブロックずつだと、語の並びが散っていて何度も読み直す
    uint8_t *all =
        (uint8_t *)ime->alloc.alloc(ime->alloc.ctx, SGIME_LOG_BYTES);
    if ((!all))
        return SGIME_ERR_MEMORY;
    const int e = load_file(ime, path, all);
    ime->alloc.free(ime->alloc.ctx, all);
    return e;
}

// ---- 書く ----

// 開いている束を閉じる
static void frame_close(sgime_log_t *g) {
    if ((!g->frame))
        return;
    uint8_t *f = ((g->img + g->frame));
    const uint32_t len = (((g->pos - g->frame) - LOG_FRAME));
    wr16((f + 2), (uint16_t)len);
    wr32((f + 4), frame_sum(g->seq, f, len));
    g->frame = 0;
}

static bool put(sgime_log_t *g, uint8_t kind, const uint8_t *p, uint32_t n,
                uint32_t limit) {
    const bool same = (((g->frame != 0u) && (g->img[g->frame] == kind)));
    const uint32_t need = ((n + ((same) ? 0u : LOG_FRAME)));
    if (((g->pos + need) > limit))
        return false;
    if ((!same)) {
        frame_close(g);
        g->frame = g->pos;
        memset((g->img + g->pos), 0, LOG_FRAME);
        g->img[g->pos] = kind;
        g->pos += LOG_FRAME;
    }
    if (n)
        memcpy((g->img + g->pos), p, n);
    g->pos += n;
    return true;
}

static uint32_t limit_of(uint32_t only) {
    return (((only == SGIME_LOG_NONE) ? LOG_LIMIT : SGIME_LOG_BLOCK));
}

// blk が only の記録（SGIME_LOG_NONE なら、変わった記録）を書く。入りきら
// なければ偽。ここでは待たない: 途中でほかのタスクが表を動かさないように
static bool put_table(sgime_log_t *g, uint8_t kind, sgime_learn_rec_t *tab,
                      uint32_t n, uint32_t only) {
    const uint32_t limit = limit_of(only);
    for (uint32_t i = 0; (i < n); (i++)) {
        sgime_learn_rec_t *r = (&tab[i]);
        if ((!((only == SGIME_LOG_NONE) ? r->dirty : (r->blk == only))))
            continue;
        uint8_t b[LOG_ENTRY];
        wr64(b, r->hash);
        wr16((b + 8), (uint16_t)r->weight);
        wr16((b + 10), r->stamp);
        if ((!put(g, kind, b, sizeof b, limit)))
            return false;
        r->dirty = false;
        r->blk = (uint8_t)g->cur;
    }
    return true;
}

static bool put_users(sgime_t *ime, uint32_t only) {
    sgime_log_t *g = (&ime->learn.log);
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        sgime_user_entry_t *e = (&ime->users[i]);
        if (((!e->learned) ||
             (!((only == SGIME_LOG_NONE) ? e->dirty : (e->blk == only)))))
            continue;
        uint8_t b[LOG_USER_MAX];
        const uint32_t sl = (uint32_t)strlen(e->surface);
        b[0] = e->kana_len;
        b[1] = (uint8_t)sl;
        wr16((b + 2), class_key(ime, e->class_id));
        wr16((b + 4), (uint16_t)e->cost);
        wr16((b + 6), e->stamp);
        memcpy((b + LOG_USER_HEAD), e->kana, e->kana_len);
        memcpy(((b + LOG_USER_HEAD) + e->kana_len), e->surface, sl);
        if ((!put(g, K_USER, b, ((LOG_USER_HEAD + e->kana_len) + sl),
                  limit_of(only))))
            return false;
        e->dirty = false;
        e->blk = (uint8_t)g->cur;
    }
    return true;
}

static bool put_records(sgime_t *ime, uint32_t only) {
    sgime_learn_t *l = (&ime->learn);
    return (((put_table((&l->log), K_WORD, l->words, l->n_words, only) &&
             put_table((&l->log), K_BIGRAM, l->bigrams, l->n_bigrams, only)) &&
            put_users(ime, only)));
}

// 消した印。同じ語をまた覚えたときに備えて、記録より先に書く
static bool put_wrap(sgime_log_t *g, uint32_t limit) {
    if ((g->wrap && put(g, K_WRAP, NULL, 0, limit)))
        g->wrap = false;
    return (!g->wrap);
}

static bool put_marks(sgime_log_t *g) {
    if ((!put_wrap(g, LOG_LIMIT)))
        return false;
    if (g->clear_learn) {
        if ((!put(g, K_CLEAR_LEARN, NULL, 0, LOG_LIMIT)))
            return false;
        g->clear_learn = false;
    }
    if (g->clear_user) {
        if ((!put(g, K_CLEAR_USER, NULL, 0, LOG_LIMIT)))
            return false;
        g->clear_user = false;
    }
    uint32_t done = 0;
    while (((done + LOG_TOMB) <= g->tombs.len)) {
        if ((!put(g, K_TOMB, ((const uint8_t *)g->tombs.p + done), LOG_TOMB,
                  LOG_LIMIT)))
            break;
        done += LOG_TOMB;
    }
    const uint32_t left = (((uint32_t)g->tombs.len - done));
    if ((done && left))
        memmove(g->tombs.p, (g->tombs.p + done), left);
    g->tombs.len = left;
    return ((left == 0u));
}

// img の、まだ書いていない所を書く。失敗したら flushed が進まないので、次の
// 保存で同じ所からやり直す
static int flush(sgime_t *ime, const char *path) {
    sgime_log_t *g = (&ime->learn.log);
    frame_close(g);
    if ((g->flushed >= g->pos))
        return SGIME_OK;
    const uint32_t from = ((g->flushed & (~511u)));
    // 新しいブロックは残りの 0xFF まで書く。古い中身が残っていると、続きを書く
    // たびに消すことになり、その間に電源が切れると書いた分まで失う
    const uint32_t to =
        (((g->flushed) ? ((g->pos + 511u) & (~511u)) : SGIME_LOG_BLOCK));
    if ((ime->io->write_at(ime->io->ctx, path,
                           ((g->cur * SGIME_LOG_BLOCK) + from),
                           (g->img + from), (to - from)) != 0))
        return SGIME_ERR_IO;
    g->flushed = g->pos;
    return SGIME_OK;
}

// 輪の次のブロックへ。次の次にしか無い記録を先に写してから、まとめて書く。
// 1 ブロックの中身は必ず 1 ブロックに入る
static void advance(sgime_t *ime) {
    sgime_log_t *g = (&ime->learn.log);
    g->cur = (((g->cur + 1u) % SGIME_LOG_BLOCKS));
    g->seq++;
    memset(g->img, 0xFF, SGIME_LOG_BLOCK);
    g->pos = LOG_HEADER;
    g->flushed = 0;
    g->frame = 0;
    (void)put_wrap(g, SGIME_LOG_BLOCK); // ずらした番号の記録より先に
    (void)put_records(ime, ((g->cur + 1u) % SGIME_LOG_BLOCKS));
    frame_close(g);
    wr32(g->img, LOG_MAGIC);
    wr32((g->img + 4), g->seq);
    wr16((g->img + 8), (uint16_t)g->pos);
    wr16((g->img + 10), 0);
    wr32((g->img + 12), sum(2166136261u, g->img, 12u));
}

static int create(sgime_t *ime, const char *path) {
    sgime_log_t *g = (&ime->learn.log);
    uint8_t *all = (uint8_t *)ime->alloc.alloc(ime->alloc.ctx,
                                               SGIME_LOG_BYTES);
    if ((!all))
        return SGIME_ERR_MEMORY;
    memset(all, 0xFF, SGIME_LOG_BYTES);
    sgime_make_parent(ime, path);
    const int r = ime->io->write(ime->io->ctx, path, all, SGIME_LOG_BYTES);
    ime->alloc.free(ime->alloc.ctx, all);
    if ((r != 0))
        return SGIME_ERR_IO;
    g->seq = 0;
    g->cur = ((SGIME_LOG_BLOCKS - 1u));
    g->pos = ((g->flushed = SGIME_LOG_BLOCK));
    g->frame = 0;
    g->made = true;
    return SGIME_OK;
}

static int log_save(sgime_t *ime, const char *path) {
    sgime_learn_t *l = (&ime->learn);
    sgime_log_t *g = (&l->log);
    if ((!image_ready(ime)))
        return SGIME_ERR_MEMORY;
    if ((!g->made)) {
        const int r = create(ime, path);
        if ((r != SGIME_OK))
            return r;
    }
    if ((!g->open)) { // どこにも書いていない: 全部書く
        for (uint32_t i = 0; (i < l->n_words); (i++))
            l->words[i].dirty = true;
        for (uint32_t i = 0; (i < l->n_bigrams); (i++))
            l->bigrams[i].dirty = true;
        g->open = true;
    }
    // 生きている記録は全体の 7 割までなので、輪を 2 周もすれば必ず書き終わる
    for (uint32_t i = 0; (i < (3u * SGIME_LOG_BLOCKS)); (i++)) {
        int r = flush(ime, path); // 前に書き損ねた分も
        if ((r != SGIME_OK))
            return r;
        l->dirty = false; // 書いている間に変わった分は、次の保存に回る
        const bool all = ((put_marks(g) && put_records(ime, SGIME_LOG_NONE)));
        r = flush(ime, path);
        if (((r != SGIME_OK) || all))
            return r;
        advance(ime);
    }
    return SGIME_ERR_STATE;
}

int sgime_log_save(sgime_t *ime) {
    sgime_learn_t *l = (&ime->learn);
    char path[sizeof ime->learn_path];
    if (l->keep_file)
        return SGIME_ERR_STATE;
    if ((!log_path(ime, path, sizeof path)))
        return SGIME_ERR_ARGUMENT;
    // 書いている間はほかのタスクが動く。そこから呼ばれても重ねない
    if (l->log.saving)
        return SGIME_OK;
    l->log.saving = true;
    const int r = log_save(ime, path);
    l->log.saving = false;
    if ((r != SGIME_OK))
        l->dirty = true;
    return r;
}
