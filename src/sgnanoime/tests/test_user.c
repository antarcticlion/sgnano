// ユーザー辞書の一致が多いときの試験（2026-12-11）。
// 一致が 17 件以上で呼び手の 16 個の配列の外を読んだ不具合の戻り止め。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgnanoime.h"

#define POS "名詞/普通名詞/*"

static int failures;

static void check(bool ok, const char *what, int n) {
    printf("%s %s (%d)\n", (ok ? "ok  " : "FAIL"), what, n);
    if ((!ok))
        failures++;
}

static void *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if ((!f))
        return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    rewind(f);
    void *p = malloc((size_t)n);
    if ((p && (fread(p, 1, (size_t)n, f) != (size_t)n))) {
        free(p);
        p = NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return p;
}

static sgime_t *make_ime(sgime_dict_t *dict) {
    sgime_config_t cfg = {0};
    cfg.dict = dict;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime))
        exit(1);
    sgime_set_preview(ime, true);
    return ime;
}

static void add_many(sgime_t *ime, const char *reading, int n, int cost) {
    for (int i = 0; (i < n); (i++)) {
        char s[32];
        snprintf(s, sizeof s, "表記%d", i);
        sgime_user_add(ime, reading, s, POS, cost);
    }
}

// 文節 0 の候補に want があるか。
static bool has_candidate(sgime_t *ime, const char *want) {
    const int n = sgime_convert_bunsetsu(ime, 0, 0);
    for (int i = 0; (i < n); (i++)) {
        const char *s = sgime_bunsetsu_candidate(ime, i);
        if ((s && (strcmp(s, want) == 0)))
            return true;
    }
    return false;
}

// 同じ読みの語が n 個。文全体の変換と、文節の候補の両方の道を通す。
// 窓（48 個）を越えたら、同じ点数の語は新しく登録したものから残す
// （2026-12-13）ので、いちばん新しい語（表記 n-1）を見る
static void same_reading(sgime_dict_t *dict, int n) {
    char last[32];
    snprintf(last, sizeof last, "表記%d", (n - 1));
    sgime_t *ime = make_ime(dict);
    add_many(ime, "てすと", n, 1500);
    sgime_set_composition(ime, "てすと");
    check((sgime_convert(ime) > 0), "convert with same readings", n);
    check(has_candidate(ime, last), "bunsetsu has a user word", n);
    sgime_destroy(ime);

    ime = make_ime(dict); // 変換のあとに登録し、文節の候補の側だけを通す
    sgime_set_composition(ime, "てすと");
    sgime_convert(ime);
    add_many(ime, "てすと", n, 1500);
    check(has_candidate(ime, last), "bunsetsu after late add", n);
    sgime_destroy(ime);
}

// 頭が重なる短い語を先に n 個入れてから、読みがぴったりの語を足す。
// 新しく覚えた語が、数の上限で落ちないこと。
static void prefix_then_exact(sgime_dict_t *dict, int n) {
    sgime_t *ime = make_ime(dict);
    sgime_set_composition(ime, "てすと");
    sgime_convert(ime);
    add_many(ime, "て", (n / 2), 20000);
    add_many(ime, "てす", (n - (n / 2)), 20000);
    sgime_user_add(ime, "てすと", "新語", POS, 1);
    check(has_candidate(ime, "新語"), "exact word in bunsetsu", n);
    sgime_reset(ime);
    sgime_set_preview(ime, false); // 文全体の候補を 1 個に絞らない
    sgime_set_composition(ime, "てすと");
    const int c = sgime_convert(ime);
    bool found = false;
    for (int i = 0; (i < c); (i++))
        found = ((found || (strcmp(sgime_candidate(ime, i), "新語") == 0)));
    check(found, "exact word in sentence candidates", n);
    sgime_destroy(ime);
}

// 同じ読みのユーザー語が n 個あるところへ、もう 1 つ登録する（2026-12-13）。
// 文節の候補の窓（add_exact_words の 48 個）がいっぱいでも、新しく登録した語が
// 出ること。以前はいっぱいになると後ろ（新しい語）を捨てていた
static void late_user_word(sgime_dict_t *dict, int n) {
    sgime_t *ime = make_ime(dict);
    add_many(ime, "てすと", n, 1500);
    sgime_user_add(ime, "てすと", "新語", POS, 1500);
    sgime_set_composition(ime, "てすと");
    sgime_convert(ime);
    check(has_candidate(ime, "新語"), "newest user word in bunsetsu", n);
    sgime_destroy(ime);
}

// ユーザー辞書の語だけで節の上限（32,768）を越える数。変換は失敗しないこと。
static void node_limit(sgime_dict_t *dict) {
    sgime_t *ime = make_ime(dict);
    add_many(ime, "て", 3000, 1500);
    sgime_set_preview(ime, false);
    char s[128] = "";
    for (int i = 0; (i < 20); (i++))
        strcat(s, "て");
    sgime_set_composition(ime, s);
    check((sgime_convert(ime) > 0), "convert over the node limit", 3000);
    sgime_destroy(ime);
}

int main(int argc, char **argv) {
    const char *path = (((argc > 1) ? argv[1] : "data/sgnanoime.dic"));
    size_t size = 0;
    void *data = read_file(path, (&size));
    if ((!data)) {
        fprintf(stderr, "cannot read %s\n", path);
        return 1;
    }
    sgime_dict_t *dict = sgime_dict_open_memory(data, size, NULL);
    if ((!dict))
        return 1;
    static const int counts[] = {15, 16, 17, 47, 48, 60, 100};
    for (unsigned i = 0; (i < (sizeof counts / sizeof counts[0])); (i++)) {
        same_reading(dict, counts[i]);
        prefix_then_exact(dict, counts[i]);
        late_user_word(dict, counts[i]);
    }
    node_limit(dict);
    sgime_dict_close(dict);
    free(data);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all user dictionary tests passed\n");
    return 0;
}
