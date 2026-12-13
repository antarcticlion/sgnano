// 学習の表・新しさ・ファイルの引き継ぎと、読めなかったときに上書きしないこと
#include "sgime_internal.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void check(bool ok, const char *what) {
    printf("%s: %s\n", (ok ? "ok" : "NG"), what);
    failures += ((ok ? 0 : 1));
}

// メモリの中の 2 つのファイル。fail を立てると読み出しだけ失敗する
typedef struct {
    uint8_t *data;
    size_t size;
} file_t;

static file_t F[2]; // 0 = learn.dat、1 = user.tsv
static bool g_fail_read;

static file_t *file_of(const char *path) {
    return (&F[(strstr(path, "user") ? 1 : 0)]);
}

static int m_read(void *ctx, const char *path, void *buf, size_t cap,
                  size_t *size) {
    (void)ctx;
    const file_t *f = file_of(path);
    if ((!f->data))
        return -1;
    *size = f->size;
    if ((!buf))
        return 0;
    if ((g_fail_read || (cap < f->size)))
        return -2;
    memcpy(buf, f->data, f->size);
    return 0;
}

static int m_write(void *ctx, const char *path, const void *buf, size_t size) {
    (void)ctx;
    file_t *f = file_of(path);
    free(f->data);
    f->data = malloc((size + 1u));
    memcpy(f->data, buf, size);
    f->size = size;
    return 0;
}

static int m_mkdir(void *ctx, const char *path) {
    (void)ctx;
    (void)path;
    return 0;
}

static sgime_io_t IO = {.read = m_read, .write = m_write, .mkdir = m_mkdir};

static size_t g_alloc_limit; // これより大きい頼みは断る（0 = 断らない）

static void *t_alloc(void *ctx, size_t n) {
    (void)ctx;
    return ((((g_alloc_limit != 0u) && (n > g_alloc_limit)) ? NULL : malloc(n)));
}

static void t_free(void *ctx, void *p) {
    (void)ctx;
    free(p);
}

static const sgime_alloc_t ALLOC = {t_alloc, t_free, NULL};

static sgime_t *new_ime(sgime_dict_t *d) {
    sgime_config_t cfg = {0};
    cfg.dict = d;
    cfg.io = (&IO);
    cfg.load_learning = true;
    cfg.alloc = (&ALLOC);
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime))
        exit(1);
    sgime_set_preview(ime, true);
    return ime;
}

static bool choose(sgime_t *ime, const char *yomi, const char *want) {
    sgime_set_composition(ime, yomi);
    if ((sgime_convert(ime) <= 0))
        return false;
    sgime_bunsetsu_select_index(ime, 0);
    const int n = sgime_convert_bunsetsu(ime, 0, 0);
    for (int i = 0; (i < n); (i++)) {
        if ((strcmp(sgime_bunsetsu_candidate(ime, i), want) == 0)) {
            sgime_bunsetsu_select(ime, i);
            return ((sgime_commit(ime, -1) == SGIME_OK));
        }
    }
    return false;
}

static bool top_is(sgime_t *ime, const char *yomi, const char *want) {
    sgime_set_composition(ime, yomi);
    const bool ok = (((sgime_convert(ime) > 0) &&
                     (strcmp(sgime_candidate(ime, 0), want) == 0)));
    sgime_reset(ime);
    return ok;
}

static bool has_user(const sgime_t *ime, const char *surface) {
    for (int i = 0; (i < sgime_user_count(ime)); (i++)) {
        if ((strcmp(sgime_user_surface(ime, i), surface) == 0))
            return true;
    }
    return false;
}

static void test_table(void) {
    sgime_learn_rec_t tab[8];
    uint32_t n = 0;
    for (uint32_t i = 0; (i < 8u); (i++)) {
        sgime_learn_table_insert(tab, (&n), 8u, (100u + i), 8192, 1u);
    }
    check((n == 8u), "table: full of words at the cap");
    // 102 だけ最近も使った
    sgime_learn_table_insert(tab, (&n), 8u, 102u, 6144, 900u);
    for (uint32_t i = 0; (i < 7u); (i++))
        sgime_learn_table_insert(tab, (&n), 8u, (500u + i), 6144, 901u);
    bool all = true;
    for (uint32_t i = 0; (i < 7u); (i++))
        all = ((all && (sgime_learn_table_get(tab, n, (500u + i)) == 6144u)));
    check(all, "table: new words replace old ones at the cap");
    check((sgime_learn_table_get(tab, n, 102u) == 8192u),
          "table: a word used recently stays");
    bool sorted = true;
    for (uint32_t i = 1; (i < n); (i++))
        sorted = ((sorted && (tab[(i - 1u)].hash < tab[i].hash)));
    check((sorted && (n == 8u)), "table: still sorted");
}

static void test_choice(sgime_dict_t *d) {
    static const char seq[] = "ABAABAABBAABBBABAB";
    const char *w[2] = {"貴社", "記者"};
    sgime_t *ime = new_ime(d);
    bool ok = true;
    for (unsigned k = 0; seq[k]; (k++)) {
        const char *s = w[(seq[k] - 'A')];
        ok = (((ok && choose(ime, "きしゃ", s)) && top_is(ime, "きしゃ", s)));
    }
    check(ok, "choice: the last chosen homophone comes first every time");
    // 助詞を何度確定しても、長い語は割れない
    for (unsigned k = 0; (k < 20u); (k++)) {
        sgime_set_composition(ime, "わたしはここにいます");
        sgime_convert(ime);
        sgime_commit(ime, -1);
    }
    check(top_is(ime, "にほんご", "日本語"), "choice: nihongo stays one word");
    check(top_is(ime, "はしる", "走る"), "choice: hashiru stays one word");
    // 通し番号を使い切っても順が崩れない
    ime->learn.now = UINT16_MAX;
    ok = ((((choose(ime, "きしゃ", "貴社") && top_is(ime, "きしゃ", "貴社")) &&
          choose(ime, "きしゃ", "記者")) && top_is(ime, "きしゃ", "記者")));
    check((ok && (ime->learn.now < 0x9000u)), "choice: the counter wraps");
    sgime_destroy(ime);
}

static void drop_files(void) {
    for (unsigned i = 0; (i < 2u); (i++)) {
        free(F[i].data);
        F[i].data = NULL;
        F[i].size = 0;
    }
}

static void test_file(sgime_dict_t *d, const char *out) {
    drop_files();
    sgime_t *ime = new_ime(d);
    choose(ime, "きしゃ", "貴社");
    choose(ime, "こうえん", "講演");
    check((sgime_user_add(ime, "さぐなの", "ＳＧＮＡＮＯ", NULL, 0) >= 0),
          "file: add a user word");
    for (uint32_t i = 0; (i < 3000u); (i++))
        sgime_learn_table_insert(ime->learn.words, (&ime->learn.n_words),
                                 ime->learn.cap_words, (i * 977u), 100,
                                 ime->learn.now);
    const uint32_t n = sgime_learn_word_count(ime);
    const uint16_t now = ime->learn.now;
    sgime_destroy(ime);
    check(((F[0].size > 0u) && (F[1].size > 0u)), "file: written");
    FILE *o = ((out ? fopen(out, "wb") : NULL)); // export_learned の試しに使う
    if (o) {
        fwrite(F[0].data, 1, F[0].size, o);
        fclose(o);
    }

    // 辞書を作り直したことにする（ヘッダの項目数だけが違う）
    F[0].data[20] ^= 0x55u;
    ime = new_ime(d);
    check((sgime_learn_word_count(ime) == n), "file: more than 2,048 words");
    check((ime->learn.now == now), "file: the age counter is restored");
    check(top_is(ime, "きしゃ", "貴社"),
          "file: learning survives a rebuilt dictionary");
    sgime_destroy(ime);

    uint8_t *keep = malloc(F[0].size);
    const size_t size = F[0].size;
    memcpy(keep, F[0].data, size);
    file_t user = {malloc(F[1].size), F[1].size};
    memcpy(user.data, F[1].data, user.size);

    // 読み出しの失敗
    g_fail_read = true;
    ime = new_ime(d);
    choose(ime, "きしゃ", "記者");
    sgime_user_add(ime, "てすと", "試験語", NULL, 0);
    check((sgime_learn_save(ime) != SGIME_OK), "fail: learn.dat is not saved");
    check((sgime_user_save(ime) != SGIME_OK), "fail: user.tsv is not saved");
    check(((F[0].size == size) && (memcmp(F[0].data, keep, size) == 0)),
          "fail: learn.dat is intact");
    check(((F[1].size == user.size) &&
           (memcmp(F[1].data, user.data, user.size) == 0)),
          "fail: user.tsv is intact");
    // 読めるようになったら、登録済みの語と合わせて書く
    g_fail_read = false;
    check((sgime_user_save(ime) == SGIME_OK), "fail: user.tsv saved later");
    check((has_user(ime, "ＳＧＮＡＮＯ") && has_user(ime, "試験語")),
          "fail: both user words are there");
    sgime_destroy(ime);
    check(((F[0].size == size) && (memcmp(F[0].data, keep, size) == 0)),
          "fail: learn.dat is intact after closing");

    // 学習の表が取れず、小さい表で動くとき
    g_alloc_limit = (((SGIME_LEARN_BIGRAMS * sizeof(sgime_learn_rec_t)) - 1u));
    ime = new_ime(d);
    check((ime->learn.cap_words == SGIME_LEARN_SMALL_WORDS),
          "small: the fallback table is used");
    choose(ime, "きしゃ", "記者");
    sgime_destroy(ime);
    g_alloc_limit = 0;
    check(((F[0].size == size) && (memcmp(F[0].data, keep, size) == 0)),
          "small: learn.dat is intact");

    // 壊れたファイルは捨てて作り直す
    F[0].data[(F[0].size - 1u)] ^= 0xFFu;
    ime = new_ime(d);
    check((sgime_learn_word_count(ime) == 0u), "broken: starts empty");
    choose(ime, "きしゃ", "貴社");
    check((sgime_learn_save(ime) == SGIME_OK), "broken: can be saved again");
    sgime_destroy(ime);
    free(keep);
    free(user.data);
    drop_files();
}

int main(int argc, char **argv) {
    if ((argc < 2))
        return 1;
    FILE *f = fopen(argv[1], "rb");
    if ((!f))
        return 1;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    void *image = malloc((size_t)size);
    if (((!image) || (fread(image, 1, (size_t)size, f) != (size_t)size)))
        return 1;
    fclose(f);
    sgime_dict_t *d = sgime_dict_open_memory(image, (size_t)size, NULL);
    if ((!d))
        return 1;
    test_table();
    test_choice(d);
    test_file(d, ((argc > 2) ? argv[2] : NULL));
    sgime_dict_close(d);
    free(image);
    printf("%d failure(s)\n", failures);
    return (((failures == 0) ? 0 : 1));
}
