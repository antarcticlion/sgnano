// 追記の輪（learnlog.c）: 読み直して同じか、消去の数、途中で電源が切れた
// ときに前の保存の中身へ戻れるか
#include "sgime_internal.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void check(bool ok, const char *what) {
    printf("%s: %s\n", (ok ? "ok" : "NG"), what);
    failures += ((ok ? 0 : 1));
}

// ---- フラッシュの S: の模型 ----
// 消すのは 4KB ごと。書くのは 256 バイトごとで、1 -> 0 だけ
static uint8_t flash[SGIME_LOG_BYTES];
static bool log_there, dead;
static uint8_t *dat; // learn.dat
static size_t dat_size;
static uint32_t erases, programs, bytes;
static int32_t cut = -1; // あとこれだけ（消す・256 バイト書く）で電源が切れる

static uint32_t rnd(void) {
    static uint32_t x = 88172645u;
    x ^= ((x << 13));
    x ^= ((x >> 17));
    x ^= ((x << 5));
    return x;
}

static bool power(void) {
    if ((cut == 0))
        dead = true;
    else if ((cut > 0))
        cut--;
    return (!dead);
}

static int f_read(void *ctx, const char *path, void *buf, size_t cap,
                  size_t *size) {
    (void)ctx;
    if (strstr(path, "learn.dat")) {
        if ((!dat))
            return -1;
        *size = dat_size;
        if ((buf && (cap >= dat_size)))
            memcpy(buf, dat, dat_size);
        return 0;
    }
    if (((!strstr(path, "learn.log")) || (!log_there)))
        return -1;
    *size = sizeof flash;
    return 0;
}

static int f_write(void *ctx, const char *path, const void *buf, size_t n) {
    (void)ctx;
    if (dead)
        return -2;
    if (strstr(path, "learn.log")) {
        if ((n != sizeof flash))
            return -2;
        memcpy(flash, buf, n);
        log_there = true;
    }
    return 0;
}

static int f_mkdir(void *ctx, const char *path) {
    (void)ctx;
    (void)path;
    return 0;
}

static int f_read_at(void *ctx, const char *path, uint32_t off, void *buf,
                     uint32_t len) {
    (void)ctx;
    (void)path;
    memcpy(buf, (flash + off), len);
    return 0;
}

static int f_write_at(void *ctx, const char *path, uint32_t off,
                      const void *buf, uint32_t len) {
    (void)ctx;
    (void)path;
    const uint32_t b = (((off / 4096u) * 4096u));
    if ((((off % 512u) || (len % 512u)) || (((off - b) + len) > 4096u)))
        exit(2);
    uint8_t img[4096];
    memcpy(img, (flash + b), sizeof img);
    memcpy((img + (off - b)), buf, len);
    bool erase = false;
    for (uint32_t i = 0; (i < 4096u); (i++))
        erase = ((erase || ((img[i] & flash[(b + i)]) != img[i])));
    if (erase) {
        if ((!power()))
            return -2;
        memset((flash + b), 0xFF, 4096u);
        erases++;
    }
    for (uint32_t i = 0; (i < 4096u); (i += 256u)) {
        if ((memcmp((flash + (b + i)), (img + i), 256u) == 0))
            continue;
        if ((!power())) { // 書きかけ: ページの途中まで
            memcpy((flash + (b + i)), (img + i), (rnd() % 256u));
            return -2;
        }
        memcpy((flash + (b + i)), (img + i), 256u);
        programs++;
    }
    bytes += len;
    return 0;
}

static const sgime_io_t IO = {.read = f_read,
                              .write = f_write,
                              .mkdir = f_mkdir,
                              .read_at = f_read_at,
                              .write_at = f_write_at};

static sgime_t *new_ime(sgime_dict_t *d) {
    sgime_config_t cfg = {0};
    cfg.dict = d;
    cfg.io = (&IO);
    cfg.load_learning = true;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime))
        exit(1);
    return ime;
}

// 保存せずに捨てる（電源断）
static void drop(sgime_t *ime) {
    ime->io = NULL;
    sgime_destroy(ime);
}

// 頼んで消して、もう保存した語
static uint64_t gone[4000];
static uint32_t n_gone;
// 最後の保存のあとに消した語。また覚えていても、消した印だけ書けたところで
// 電源が切れれば無くなる
static uint64_t fresh[400];
static uint32_t n_fresh;

// ---- 表の写しと照らし合わせ ----
typedef struct {
    sgime_learn_rec_t *w, *b;
    uint32_t nw, nb, nu;
    uint64_t *u;
} snap_t;

static uint64_t uhash(const sgime_user_entry_t *e) {
    return ((sgime_word_hash((const char *)e->kana, e->kana_len, e->surface,
                            strlen(e->surface)) ^
            (((uint64_t)e->class_id << 32) ^ (uint64_t)(uint16_t)e->cost)));
}

static snap_t snap(const sgime_t *ime) {
    const sgime_learn_t *l = (&ime->learn);
    snap_t s = {.nw = l->n_words, .nb = l->n_bigrams, .nu = ime->n_users};
    s.w = malloc(((s.nw * sizeof *s.w) + 1u));
    s.b = malloc(((s.nb * sizeof *s.b) + 1u));
    s.u = malloc(((s.nu * sizeof *s.u) + 1u));
    memcpy(s.w, l->words, (s.nw * sizeof *s.w));
    memcpy(s.b, l->bigrams, (s.nb * sizeof *s.b));
    for (uint32_t i = 0; (i < s.nu); (i++))
        s.u[i] = uhash((&ime->users[i]));
    return s;
}

static void unsnap(snap_t *s) {
    free(s->w);
    free(s->b);
    free(s->u);
}

static const sgime_learn_rec_t *rec_of(const sgime_learn_rec_t *t, uint32_t n,
                                       uint64_t h) {
    for (uint32_t lo = 0, hi = n; (lo < hi);) {
        const uint32_t m = (((lo + hi) / 2u));
        if ((t[m].hash == h))
            return (&t[m]);
        if ((t[m].hash < h))
            lo = ((m + 1u));
        else
            hi = m;
    }
    return NULL;
}

static bool same_rec(const sgime_learn_rec_t *a, const sgime_learn_rec_t *b) {
    return ((((a && b) && (a->weight == b->weight)) && (a->stamp == b->stamp)));
}

static uint32_t tab_diff(const sgime_learn_rec_t *a, uint32_t na,
                         const sgime_learn_rec_t *b, uint32_t nb,
                         const sgime_learn_rec_t *got, uint32_t n) {
    uint32_t bad = 0, back = 0, lost = 0;
    // 表からあふれて忘れた語は、輪に残っている間は戻る。満杯なら、その数まで
    // 代わりに弱い語が落ちる。途中で切れた保存で、足した語だけ残り、忘れた語が
    // まだ消えていないときも同じ
    for (uint32_t i = 0; (i < n); (i++))
        back += ((((!rec_of(a, na, got[i].hash)) || (!rec_of(b, nb, got[i].hash)))
                     ? 1u
                     : 0u));
    for (uint32_t i = 0; (i < na); (i++)) {
        const sgime_learn_rec_t *g = rec_of(got, n, a[i].hash);
        const sgime_learn_rec_t *o = rec_of(b, nb, a[i].hash);
        // 保存の途中で表から落ちた語は、無くてもよい
        if (((!g) && o))
            lost++;
        if ((g && ((!same_rec(g, (&a[i]))) && (!same_rec(g, o)))))
            bad++;
    }
    return ((bad + ((lost > back) ? (lost - back) : 0u)));
}

static bool has_u(const snap_t *s, uint64_t h) {
    for (uint32_t i = 0; (i < s->nu); (i++)) {
        if ((s->u[i] == h))
            return true;
    }
    return false;
}

// 保存済みの a と、いまの b の、どちらかの値になっているか
static uint32_t diff(const snap_t *a, const snap_t *b, const sgime_t *ime) {
    const sgime_learn_t *l = (&ime->learn);
    uint32_t bad = tab_diff(a->w, a->nw, b->w, b->nw, l->words, l->n_words);
    bad += tab_diff(a->b, a->nb, b->b, b->nb, l->bigrams, l->n_bigrams);
    const uint32_t tabs = bad;
    snap_t got = snap(ime);
    uint32_t back = 0, lost = 0;
    for (uint32_t i = 0; (i < a->nu); (i++)) {
        bool asked = false;
        for (uint32_t k = 0; (k < n_fresh); (k++))
            asked = ((asked || (fresh[k] == a->u[i])));
        if ((((!asked) && has_u(b, a->u[i])) && (!has_u((&got), a->u[i]))))
            lost++;
    }
    for (uint32_t i = 0; (i < got.nu); (i++)) {
        back += ((((!has_u(a, got.u[i])) || (!has_u(b, got.u[i]))) ? 1u : 0u));
        // 頼んで消した語が戻ってはいけない（どちらの保存でも消えている語）
        for (uint32_t k = 0; (k < n_gone); (k++))
            bad += (((gone[k] == got.u[i]) ? 1u : 0u));
    }
    bad += (((lost > back) ? (lost - back) : 0u));
    if (bad)
        printf("   tables %u, learned words %u\n", (unsigned)tabs,
               (unsigned)(bad - tabs));
    unsnap((&got));
    return bad;
}

// ---- 確定の代わり ----
static uint64_t word_no(uint32_t n) {
    uint64_t h = (((n + 1u) * 0x9E3779B97F4A7C15ull));
    return ((h ^ (h >> 29)));
}

static void kana_word(uint32_t n, char *r, char *s) {
    static const char *K[16] = {"か", "き", "く", "け", "こ", "さ", "し", "す",
                                "せ", "そ", "た", "ち", "つ", "て", "と", "な"};
    r[0] = '\0';
    for (uint32_t i = 0; (i < 7u); (i++))
        strcat(r, K[((n >> (i * 2u)) & 15u)]);
    sprintf(s, "漢字%u号", n);
}

static void commit(sgime_t *ime, uint32_t vocab) {
    sgime_learn_t *l = (&ime->learn);
    sgime_learn_tick(ime);
    for (uint32_t i = 0; (i < 8u); (i++)) {
        // よく使う語と、まれな語
        const uint32_t n = (((rnd() & 1u) ? (rnd() % 200u) : (rnd() % vocab)));
        sgime_learn_table_insert(l->words, (&l->n_words), l->cap_words,
                                 word_no(n), 6144, l->now);
        sgime_learn_table_insert(l->bigrams, (&l->n_bigrams), l->cap_bigrams,
                                 word_no(((n * 7u) + 3u)), 2048, l->now);
    }
    l->dirty = true;
    char r[64], s[64];
    kana_word((rnd() % 3000u), r, s);
    const int at = sgime_user_learn(ime, r, s, "名詞", 1500);
    const int u = (((at >= 0) ? sgime_user_find(ime, r, s) : -1));
    for (uint32_t k = 0; ((u >= 0) && (k < n_gone)); (k++)) {
        if ((gone[k] == uhash((&ime->users[u])))) // また覚えた
            gone[k] = 0;
    }
    if ((((rnd() % 50u) == 0u) && ime->n_users)) {
        const uint32_t x = ((rnd() % ime->n_users));
        gone[((n_gone < 4000u) ? (n_gone++) : 0u)] = uhash((&ime->users[x]));
        fresh[((n_fresh < 400u) ? (n_fresh++) : 0u)] = uhash((&ime->users[x]));
        sgime_user_remove(ime, (int)x);
    }
}

static sgime_t *reopen(sgime_dict_t *d, sgime_t *ime) {
    drop(ime);
    return new_ime(d);
}

static void test_fill(sgime_dict_t *d) {
    sgime_t *ime = new_ime(d);
    uint32_t bad = 0, most = 0;
    for (uint32_t i = 0; (i < 6000u); (i++)) {
        commit(ime, 20000u);
        const uint32_t e0 = erases;
        if ((sgime_learn_save(ime) != SGIME_OK))
            bad++;
        if ((i > 4000u))
            most = ((((erases - e0) > most) ? (erases - e0) : most));
        if ((i == 4000u)) {
            erases = ((programs = ((bytes = 0))));
        } else if (((i % 500u) == 499u)) {
            snap_t s = snap(ime);
            ime = reopen(d, ime);
            bad += diff((&s), (&s), ime);
            unsnap((&s));
        }
    }
    printf("   full: words %u bigrams %u learned %u; per commit: erases %.3f, "
           "pages %.1f, bytes %.0f; worst %u erases\n",
           (unsigned)ime->learn.n_words, (unsigned)ime->learn.n_bigrams,
           (unsigned)ime->n_users, ((double)erases / 1999.0),
           ((double)programs / 1999.0), ((double)bytes / 1999.0),
           (unsigned)most);
    check((bad == 0u), "every reload gives back what was saved");
    check((erases < 1000u), "less than one erase per two commits");
    check((most <= 4u), "a commit never erases many blocks");

    // 全部を書き直す場面
    sgime_learn_decay(ime);
    check((sgime_learn_save(ime) == SGIME_OK), "decay: saved");
    snap_t s = snap(ime);
    ime = reopen(d, ime);
    check((diff((&s), (&s), ime) == 0u), "decay: reloaded");
    unsnap((&s));

    // 通し番号の一巡
    ime->learn.now = ((UINT16_MAX - 3u));
    for (uint32_t i = 0; (i < 8u); (i++)) {
        commit(ime, 20000u);
        bad += (((sgime_learn_save(ime) != SGIME_OK) ? 1u : 0u));
    }
    const uint16_t now = ime->learn.now;
    s = snap(ime);
    ime = reopen(d, ime);
    check(((diff((&s), (&s), ime) + bad) == 0u), "stamp wrap: reloaded");
    check((ime->learn.now == now), "stamp wrap: the counter goes on");
    unsnap((&s));

    // 消したものは戻らない
    sgime_learn_clear(ime);
    sgime_user_clear(ime);
    char r[64], t[64];
    kana_word(5u, r, t);
    sgime_user_learn(ime, r, t, "名詞", 1500);
    sgime_learn_save(ime);
    ime = reopen(d, ime);
    check((((ime->learn.n_words + ime->learn.n_bigrams) == 0u) &&
           (ime->n_users == 1u)),
          "cleared: only the word learned afterwards is back");
    for (uint32_t i = 0; (i < 300u); (i++)) {
        commit(ime, 20000u);
        sgime_learn_save(ime);
    }
    s = snap(ime);
    ime = reopen(d, ime);
    check((diff((&s), (&s), ime) == 0u), "cleared: learning goes on");
    unsnap((&s));
    drop(ime);
}

static void test_power(sgime_dict_t *d) {
    sgime_t *ime = new_ime(d);
    uint32_t bad = 0, cuts = 0;
    for (uint32_t k = 0; (k < 400u); (k++)) {
        const uint32_t n = ((rnd() % 12u));
        for (uint32_t i = 0; (i < n); (i++)) {
            commit(ime, 20000u);
            bad += (((sgime_learn_save(ime) != SGIME_OK) ? 1u : 0u));
        }
        snap_t a = snap(ime);
        const uint32_t m = ((1u + (rnd() % 60u))); // 1 度に多めに書かせる
        const uint32_t before = n_gone;
        n_fresh = 0;
        for (uint32_t i = 0; (i < m); (i++))
            commit(ime, 20000u);
        snap_t b = snap(ime);
        cut = (int32_t)(rnd() % 30u);
        const bool saved = ((sgime_learn_save(ime) == SGIME_OK));
        n_gone = (((saved) ? n_gone : before));
        if (saved) {
            unsnap((&a));
            a = snap(ime);
        } else {
            cuts++;
        }
        cut = -1;
        dead = false;
        ime = reopen(d, ime);
        const uint32_t e = ((diff((&a), (&b), ime) +
                            ((ime->learn.log.open && (!ime->learn.keep_file))
                                 ? 0u
                                 : 1u)));
        if ((e && (bad < 10u)))
            printf("   round %u: %u records wrong\n", (unsigned)k, (unsigned)e);
        bad += e;
        unsnap((&a));
        unsnap((&b));
    }
    printf("   %u power cuts\n", (unsigned)cuts);
    check(((bad == 0u) && (cuts > 100u)),
          "after a power cut, nothing saved before is lost");

    // 書けなかったあと、そのまま続けて書ける
    commit(ime, 20000u);
    dead = true;
    check((sgime_learn_save(ime) != SGIME_OK), "a failed write is reported");
    dead = false;
    commit(ime, 20000u);
    check((sgime_learn_save(ime) == SGIME_OK), "the next save succeeds");
    snap_t s = snap(ime);
    ime = reopen(d, ime);
    check((diff((&s), (&s), ime) == 0u), "and nothing is missing");
    unsnap((&s));
    drop(ime);
}

// 以前の learn.dat から移る
static void test_move(sgime_dict_t *d) {
    log_there = false;
    sgime_t *ime = new_ime(d);
    for (uint32_t i = 0; (i < 50u); (i++))
        commit(ime, 2000u);
    snap_t s = snap(ime);
    const uint32_t n = ((s.nw + s.nb));
    dat_size = ((32u + (n * 12u)));
    dat = calloc(1, dat_size);
    memcpy(dat, "SGNIMEL1", 7);
    dat[8] = 1;
    dat[10] = 32;
    memcpy((dat + 12), (&s.nw), 4);
    memcpy((dat + 16), (&s.nb), 4);
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; (i < n); (i++)) {
        const sgime_learn_rec_t *r = (((i < s.nw) ? (&s.w[i])
                                                 : (&s.b[(i - s.nw)])));
        uint8_t *p = (((dat + 32) + (i * 12u)));
        memcpy(p, (&r->hash), 8);
        memcpy((p + 8), (&r->weight), 2);
        memcpy((p + 10), (&r->stamp), 2);
        for (uint32_t k = 0; (k < 12u); (k++))
            h = (((h ^ p[k]) * 16777619u));
    }
    memcpy((dat + 24), (&h), 4);
    s.nu = 0;
    ime = reopen(d, ime);
    check((diff((&s), (&s), ime) == 0u), "learn.dat is read");
    check(((!log_there) && (!ime->learn.dirty)),
          "and nothing is written until something is learned");
    commit(ime, 2000u);
    sgime_learn_save(ime);
    unsnap((&s));
    s = snap(ime);
    free(dat);
    dat = NULL;
    ime = reopen(d, ime);
    check((diff((&s), (&s), ime) == 0u), "moved to learn.log");
    unsnap((&s));
    drop(ime);

    // 大きさの違うファイルは作り直す。中身の壊れたブロックは飛ばす
    memset(flash, 0x5A, sizeof flash);
    ime = new_ime(d);
    check((ime->learn.n_words == 0u), "a broken file reads as empty");
    commit(ime, 2000u);
    check((sgime_learn_save(ime) == SGIME_OK), "and can be written again");
    s = snap(ime);
    ime = reopen(d, ime);
    check((diff((&s), (&s), ime) == 0u), "and reloaded");
    unsnap((&s));
    drop(ime);
}

// 登録した語と、自動で覚えた語
static void test_words(sgime_dict_t *d) {
    log_there = false;
    sgime_t *ime = new_ime(d);
    sgime_user_learn(ime, "こうちょうせんせい", "校長先生", "名詞", 1500);
    check(((!ime->user_dirty) && ime->learn.dirty),
          "a learned word does not touch user.tsv");
    sgime_learn_save(ime);
    ime = reopen(d, ime);
    check((((ime->n_users == 1u) &&
           ((!strcmp(ime->users[0].reading, "こうちょうせんせい")) &&
            (!strcmp(ime->users[0].surface, "校長先生")))) &&
              (ime->users[0].cost == 1500)),
          "and comes back");
    sgime_user_add(ime, "こうちょうせんせい", "校長先生", "名詞", 2000);
    check(((ime->user_dirty && (!ime->users[0].learned)) &&
           (ime->n_users == 1u)),
          "registering it moves it to user.tsv");
    sgime_user_remove(ime, 0);
    sgime_learn_save(ime);
    ime = reopen(d, ime);
    check((ime->n_users == 0u), "removing it removes the learned record too");
    sgime_user_learn(ime, "こうちょうせんせい", "校長先生", "名詞", 1500);
    sgime_learn_save(ime);
    ime = reopen(d, ime);
    check((ime->n_users == 1u), "it can be learned again");
    drop(ime);
}

int main(int argc, char **argv) {
    if ((argc < 2))
        return 1;
    sgime_io_t *io = sgime_io_host_open(".");
    sgime_dict_t *d = sgime_dict_open_io(io, argv[1], NULL);
    if ((!d)) {
        printf("cannot open %s\n", argv[1]);
        return 1;
    }
    test_fill(d);
    test_power(d);
    test_move(d);
    test_words(d);
    sgime_dict_close(d);
    sgime_io_host_dispose(io);
    printf("%s\n", (failures ? "FAILED" : "all ok"));
    return ((failures ? 1 : 0));
}
