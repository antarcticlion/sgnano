// learn.dat（学習）の中身を、読める語に戻して書き出す（2026-12-11）。
//
//   export_learned [-n 数] 辞書 learn.log [user.tsv] > learned.tsv
//
// 以前の learn.dat も読める。どちらも、学習は読みと表記のハッシュだけを持つので、辞書とユーザー辞書の語の
// ハッシュを全部作って照らし合わせる。出力は user.tsv と同じ 4 列（読み・
// 表記・品詞・コスト）で、後ろに重みを注釈の列として足す。user.tsv の読み手は
// 4 列目の数字だけを見るので、要る行を選べばそのまま使える。
// 連接は、学習済みの語どうしの組だけが分かる（読みと表記をつないで出す）。
#include "sgime_internal.h"
#include <stdio.h>
#include <stdlib.h>

#define COST_WORD 3000 // user.tsv の既定
#define MAX_SHOWN 100000u

typedef struct {
    char reading[80];
    char surface[260];
    const char *pos;
    int weight;
    unsigned stamp;
} row_t;

typedef struct {
    row_t *v;
    uint32_t n, cap;
} rows_t;

static void *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if ((!f))
        return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    rewind(f);
    char *p = (((n >= 0) ? malloc(((size_t)n + 1u)) : NULL));
    if ((p && (fread(p, 1, (size_t)n, f) != (size_t)n))) {
        free(p);
        p = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return p;
}

static const char *g_learn, *g_user;
static bool g_is_log;

static int x_read(void *ctx, const char *path, void *buf, size_t cap,
                  size_t *size) {
    (void)ctx;
    const char *real = NULL;
    if (strstr(path, "user.tsv"))
        real = g_user;
    else if (((strstr(path, "learn.log") != NULL) == g_is_log))
        real = g_learn;
    size_t n = 0;
    char *p = ((real ? read_file(real, (&n)) : NULL));
    if ((!p))
        return -1;
    *size = n;
    if ((buf && (n <= cap)))
        memcpy(buf, p, n);
    free(p);
    return 0;
}

static int x_read_at(void *ctx, const char *path, uint32_t off, void *buf,
                     uint32_t len) {
    (void)ctx;
    (void)path;
    size_t n = 0;
    char *p = read_file(g_learn, (&n));
    const bool ok = (((p != NULL) && (((size_t)off + len) <= n)));
    if (ok)
        memcpy(buf, (p + off), len);
    free(p);
    return ((ok ? 0 : -2));
}

// 書く口は全部、断る（輪を読むには口がそろっている要がある）
static int x_write(void *ctx, const char *path, const void *buf, size_t n) {
    (void)ctx;
    (void)path;
    (void)buf;
    (void)n;
    return -2;
}

static int x_write_at(void *ctx, const char *path, uint32_t off,
                      const void *buf, uint32_t len) {
    (void)ctx;
    (void)path;
    (void)off;
    (void)buf;
    (void)len;
    return -2;
}

static const sgime_learn_rec_t *find(const sgime_learn_rec_t *t, uint32_t n,
                                     uint64_t h) {
    uint32_t lo = 0, hi = n;
    while ((lo < hi)) {
        const uint32_t mid = ((lo + ((hi - lo) / 2u)));
        if ((t[mid].hash < h))
            lo = ((mid + 1u));
        else
            hi = mid;
    }
    return ((((lo < n) && (t[lo].hash == h)) ? (&t[lo]) : NULL));
}

static void add(rows_t *r, const char *reading, size_t rlen, const char *s,
                size_t slen, const char *pos, const sgime_learn_rec_t *rec) {
    if (((rlen >= sizeof r->v->reading) || (slen >= sizeof r->v->surface)))
        return;
    if ((r->n >= r->cap)) {
        r->cap = (((r->cap != 0u) ? (r->cap * 2u) : 256u));
        r->v = realloc(r->v, ((size_t)r->cap * sizeof *r->v));
        if ((!r->v))
            exit(1);
    }
    row_t *w = (&r->v[(r->n++)]);
    memcpy(w->reading, reading, rlen);
    w->reading[rlen] = '\0';
    memcpy(w->surface, s, slen);
    w->surface[slen] = '\0';
    w->pos = pos;
    w->weight = rec->weight;
    w->stamp = rec->stamp;
}

static void visit_word(const sgime_t *ime, rows_t *r, const char *reading,
                       size_t rlen, const char *s, size_t slen,
                       const char *pos) {
    const sgime_learn_rec_t *rec =
        find(ime->learn.words, ime->learn.n_words,
             sgime_word_hash(reading, rlen, s, slen));
    if (((!rec) || (rec->weight <= 0)))
        return;
    // 同じ読みと表記で品詞だけ違う語は、続けて並ぶ。1 つだけ出す
    for (uint32_t i = r->n; (i > 0u); (i--)) {
        const row_t *p = (&r->v[(i - 1u)]);
        if (((strlen(p->reading) != rlen) ||
             (memcmp(p->reading, reading, rlen) != 0)))
            break;
        if (((strlen(p->surface) == slen) &&
             (memcmp(p->surface, s, slen) == 0)))
            return;
    }
    add(r, reading, rlen, s, slen, pos, rec);
}

static void collect_words(const sgime_t *ime, rows_t *r) {
    const sgime_dict_t *d = ime->dict;
    for (uint32_t i = 0; (i < d->n_readings); (i++)) {
        sgime_reading_t rd;
        char y[256];
        if ((!sgime_dict_reading_at(d, i, (&rd))))
            continue;
        const size_t ylen = sgime_kana_to_utf8(rd.text, rd.len, y, sizeof y);
        for (uint32_t k = 0; ((ylen != 0u) && (k < rd.count)); (k++)) {
            sgime_entry_t e;
            if (sgime_dict_entry_at(d, (rd.start + k), (&e)))
                visit_word(ime, r, y, ylen, e.surface, e.surface_len,
                           sgime_dict_class_name_of(d, e.class_id));
        }
    }
    for (int i = 0; (i < sgime_user_count(ime)); (i++)) {
        const char *y = sgime_user_reading(ime, i);
        const char *s = sgime_user_surface(ime, i);
        visit_word(ime, r, y, strlen(y), s, strlen(s), sgime_user_pos(ime, i));
    }
}

static void collect_pairs(const sgime_t *ime, const rows_t *w, rows_t *out) {
    for (uint32_t a = 0; (a < w->n); (a++)) {
        const row_t *p = (&w->v[a]);
        const uint64_t ph = sgime_surface_hash(p->surface, strlen(p->surface));
        for (uint32_t b = 0; (b < w->n); (b++)) {
            const row_t *q = (&w->v[b]);
            const sgime_learn_rec_t *rec = find(
                ime->learn.bigrams, ime->learn.n_bigrams,
                sgime_bigram_hash(
                    ph, sgime_surface_hash(q->surface, strlen(q->surface))));
            if (((!rec) || (rec->weight <= 0)))
                continue;
            char y[160], s[520];
            snprintf(y, sizeof y, "%s%s", p->reading, q->reading);
            snprintf(s, sizeof s, "%s%s", p->surface, q->surface);
            add(out, y, strlen(y), s, strlen(s), p->pos, rec);
        }
    }
}

// 自動で覚えた語（続けて選んだ 2 つの文節をつないだ語）。learn.log にだけある
static void collect_learned(const sgime_t *ime, rows_t *r) {
    for (uint32_t i = 0; (i < ime->n_users); (i++)) {
        if ((!ime->users[i].learned))
            continue;
        const char *y = sgime_user_reading(ime, (int)i);
        const char *s = sgime_user_surface(ime, (int)i);
        const sgime_learn_rec_t rec = {.stamp = ime->users[i].stamp};
        add(r, y, strlen(y), s, strlen(s), sgime_user_pos(ime, (int)i),
            (&rec));
    }
}

static int by_weight(const void *a, const void *b) {
    const row_t *x = a;
    const row_t *y = b;
    if ((x->weight != y->weight))
        return (((x->weight > y->weight) ? -1 : 1));
    if ((x->stamp != y->stamp))
        return (((x->stamp > y->stamp) ? -1 : 1));
    return strcmp(x->reading, y->reading);
}

static void print_rows(const char *title, rows_t *r, uint32_t max) {
    if ((r->n > 1u))
        qsort(r->v, r->n, sizeof *r->v, by_weight);
    printf("# %s: %u\n", title, r->n);
    for (uint32_t i = 0; ((i < r->n) && (i < max)); (i++)) {
        const row_t *w = (&r->v[i]);
        printf("%s\t%s\t%s\t%d\t# weight %d, last used %u\n", w->reading,
               w->surface, w->pos, COST_WORD, w->weight, w->stamp);
    }
    free(r->v);
}

int main(int argc, char **argv) {
    uint32_t max = MAX_SHOWN;
    int a = 1;
    if (((argc > 2) && (strcmp(argv[1], "-n") == 0))) {
        max = (uint32_t)strtoul(argv[2], NULL, 10);
        a = 3;
    }
    if (((argc - a) < 2)) {
        fprintf(stderr,
                "usage: export_learned [-n N] DICT learn.log [user.tsv]\n");
        return 2;
    }
    size_t size = 0;
    void *image = read_file(argv[a], (&size));
    sgime_dict_t *d =
        ((image ? sgime_dict_open_memory(image, size, NULL) : NULL));
    if ((!d)) {
        fprintf(stderr, "cannot open the dictionary %s\n", argv[a]);
        return 1;
    }
    g_learn = argv[(a + 1)];
    g_user = ((((argc - a) > 2) ? argv[(a + 2)] : NULL));
    free(read_file(g_learn, (&size)));
    g_is_log = ((size == SGIME_LOG_BYTES));
    sgime_io_t io = {.read = x_read,
                     .write = x_write,
                     .read_at = x_read_at,
                     .write_at = x_write_at};
    sgime_config_t cfg = {0};
    cfg.dict = d;
    cfg.io = (&io);
    sgime_t *ime = sgime_create((&cfg));
    if ((((!ime) || (sgime_learn_load(ime) != SGIME_OK)) ||
         (sgime_learn_word_count(ime) == 0u))) {
        fprintf(stderr, "cannot read %s, or it is empty\n", g_learn);
        return 1;
    }
    rows_t words = {0}, pairs = {0}, learned = {0};
    collect_words(ime, (&words));
    collect_pairs(ime, (&words), (&pairs));
    collect_learned(ime, (&learned));
    fprintf(stderr, "words %u of %u, pairs %u of %u\n", words.n,
            sgime_learn_word_count(ime), pairs.n,
            sgime_learn_bigram_count(ime));
    print_rows("words", (&words), max);
    print_rows("pairs", (&pairs), max);
    print_rows("learned", (&learned), max);
    sgime_destroy(ime);
    sgime_dict_close(d);
    free(image);
    return 0;
}
