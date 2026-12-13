// ホストでの動作確認。辞書を読んで、変換・文節・学習を一通り試す。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgnanoime.h"

static unsigned char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if ((!f))
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    unsigned char *p = (unsigned char *)malloc((size_t)n);
    if ((!p)) {
        fclose(f);
        return NULL;
    }
    if ((fread(p, 1, (size_t)n, f) != (size_t)n)) {
        free(p);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return p;
}

static void show(sgime_t *ime, const char *text) {
    printf("\n== %s ==\n", text);
    sgime_reset(ime);
    int r = sgime_set_composition(ime, text);
    if ((r != SGIME_OK)) {
        printf("set_composition: %s\n", sgime_strerror(r));
        return;
    }
    int n = sgime_convert(ime);
    printf("convert: %d candidates\n", n);
    for (int i = 0; ((i < n) && (i < 8)); (i++)) {
        printf("  [%d] %s  (cost %d)\n", i, sgime_candidate(ime, i),
               sgime_candidate_cost(ime, i));
        int nb = sgime_bunsetsu_count(ime, i);
        for (int b = 0; (b < nb); (b++)) {
            uint32_t st = 0, len = 0;
            sgime_bunsetsu_span(ime, i, b, (&st), (&len));
            printf("       bunsetsu %d: %s (%u,%u)\n", b,
                   sgime_bunsetsu_text(ime, i, b), st, len);
        }
    }
}

int main(int argc, char **argv) {
    const char *dict_path = (((argc > 1) ? argv[1] : "data/sgnanoime.dic"));
    size_t size = 0;
    unsigned char *data = read_file(dict_path, (&size));
    if ((!data)) {
        fprintf(stderr, "cannot read %s\n", dict_path);
        return 1;
    }
    sgime_dict_t *dict = sgime_dict_open_memory(data, size, NULL);
    if ((!dict)) {
        fprintf(stderr, "bad dictionary %s (%zu bytes)\n", dict_path, size);
        return 1;
    }
    printf("dictionary: %u entries, %u readings, %u classes, %zu bytes\n",
           sgime_dict_entry_count(dict), sgime_dict_reading_count(dict),
           sgime_dict_class_count(dict), size);
    printf("version: %s, dictionary revision: %s\n", sgime_version_string(),
           sgime_dict_revision(dict));

    sgime_config_t cfg = {0};
    cfg.dict = dict;
    cfg.load_learning = false;
    cfg.autosave_learning = false;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "sgime_create failed\n");
        return 1;
    }

    printf("\n== key input ==\n");
    sgime_reset(ime);
    const char *keys = "kanji";
    for (const char *p = keys; (*p); (p++))
        sgime_key(ime, (unsigned char)(*p));
    printf("preedit: %s\n", sgime_preedit(ime));
    sgime_key(ime, SGIME_KEY_SPACE);
    printf("candidate 0: %s\n", sgime_candidate(ime, 0));
    sgime_key(ime, SGIME_KEY_BACKSPACE); // 変換を取り消す
    printf("after backspace: %s\n", sgime_preedit(ime));
    sgime_key(ime, SGIME_KEY_ENTER);

    const char *tests[] = {
        "がっこう",
        "とうきょう",
        "かんじ",
        "へんかん",
        "たべる",
        "きょうはいいてんきですね",
        "にほんごのへんかん",
        "ありがとう",
        "こんにちは",
        "わたしはねこがすきです",
        "かんじへんかんのてすと",
    };
    for (size_t i = 0; (i < (sizeof tests / sizeof tests[0])); (i++))
        show(ime, tests[i]);

    // ユーザー辞書
    printf("\n== user dictionary ==\n");
    remove("host_sd/SystemSettings/SgnanoIME/user.tsv");
    sgime_io_t *uio = sgime_io_host_open("host_sd");
    sgime_config_t ucfg = {0};
    ucfg.dict = dict;
    ucfg.io = uio;
    ucfg.load_learning = false;
    sgime_t *uime = sgime_create((&ucfg));
    if ((!uime))
        return 1;
    int ui = sgime_user_add(uime, "さくら", "桜", "名詞/普通名詞", 500);
    printf("user_add: %d count=%d\n", ui, sgime_user_count(uime));
    sgime_user_save(uime);
    sgime_set_composition(uime, "さくら");
    sgime_convert(uime);
    printf("さくら -> %s\n", sgime_candidate(uime, 0));
    sgime_destroy(uime);

    sgime_t *uime2 = sgime_create((&ucfg));
    if ((!uime2))
        return 1;
    printf("after reload: count=%d", sgime_user_count(uime2));
    if ((sgime_user_count(uime2) > 0))
        printf(" reading=%s surface=%s cost=%d", sgime_user_reading(uime2, 0),
               sgime_user_surface(uime2, 0), sgime_user_cost(uime2, 0));
    printf("\n");
    sgime_set_composition(uime2, "さくら");
    sgime_convert(uime2);
    printf("さくら -> %s\n", sgime_candidate(uime2, 0));
    if ((sgime_user_count(uime2) > 0))
        sgime_user_remove(uime2, 0);
    sgime_user_save(uime2);
    printf("after remove: count=%d\n", sgime_user_count(uime2));
    sgime_destroy(uime2);
    sgime_io_host_dispose(uio);

    // 文節の再変換
    printf("\n== bunsetsu convert ==\n");
    sgime_set_composition(ime, "きょうはいいてんきですね");
    sgime_convert(ime);
    int nb = sgime_bunsetsu_count(ime, 0);
    printf("candidate0=%s bunsetsu=%d\n", sgime_candidate(ime, 0), nb);
    for (int b = 0; (b < nb); (b++)) {
        int n = sgime_convert_bunsetsu(ime, 0, b);
        printf("  bunsetsu %d: %s -> %d candidates", b,
               sgime_bunsetsu_text(ime, 0, b), n);
        for (int i = 0; ((i < n) && (i < 4)); (i++))
            printf(" %s", sgime_bunsetsu_candidate(ime, i));
        printf("\n");
    }

    // DOS ATOK 風の文節選択
    printf("\n== bunsetsu selection ==\n");
    sgime_set_composition(ime, "きょうはいいてんきですね");
    sgime_convert(ime);
    printf("selected bunsetsu: %d\n", sgime_bunsetsu_selected(ime));
    int bi = sgime_bunsetsu_next(ime);
    printf("next -> %d (%s)\n", bi, sgime_bunsetsu_text(ime, 0, bi));
    int ci = sgime_bunsetsu_candidate_next(ime);
    printf("candidate_next -> %d (%s)\n", ci,
           ((ci >= 0) ? sgime_bunsetsu_candidate(ime, ci) : "-"));
    printf("candidate now: %s\n", sgime_candidate(ime, 0));

    // 学習: 「かんじ」で 0 番でない候補を選び、保存して読み直す。
    printf("\n== learning test ==\n");
    remove("host_sd/SystemSettings/SgnanoIME/learn.dat");
    remove("host_sd/SystemSettings/SgnanoIME/learn.log");
    sgime_io_t *io = sgime_io_host_open("host_sd");
    sgime_config_t cfg2 = {0};
    cfg2.dict = dict;
    cfg2.io = io;
    cfg2.learn_path = "S:/SystemSettings/SgnanoIME/learn.dat";
    cfg2.load_learning = true;
    cfg2.autosave_learning = false;
    sgime_t *ime2 = sgime_create((&cfg2));
    if ((!ime2)) {
        fprintf(stderr, "sgime_create(io) failed\n");
        return 1;
    }
    sgime_set_composition(ime2, "かんじ");
    sgime_convert(ime2);
    printf("before: ");
    for (int i = 0; ((i < sgime_candidate_count(ime2)) && (i < 5)); (i++))
        printf("%s ", sgime_candidate(ime2, i));
    printf("\n");
    if ((sgime_candidate_count(ime2) > 1)) {
        sgime_select_candidate(ime2, 1);
        sgime_commit(ime2, 1);
    }
    sgime_learn_save(ime2);
    sgime_destroy(ime2);

    sgime_t *ime3 = sgime_create((&cfg2));
    if ((!ime3))
        return 1;
    sgime_set_composition(ime3, "かんじ");
    sgime_convert(ime3);
    printf("after:  ");
    for (int i = 0; ((i < sgime_candidate_count(ime3)) && (i < 5)); (i++))
        printf("%s ", sgime_candidate(ime3, i));
    printf("\nlearning: %u words, %u bigrams\n", sgime_learn_word_count(ime3),
           sgime_learn_bigram_count(ime3));

    sgime_destroy(ime3);
    sgime_io_host_dispose(io);
    sgime_destroy(ime);
    sgime_dict_close(dict);
    free(data);
    return 0;
}
