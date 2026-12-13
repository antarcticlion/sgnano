// API の約束を確かめる試験（表示はしない）。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgnanoime.h"

static int failures;

static void check(bool ok, const char *what) {
    if (ok) {
        printf("ok   %s\n", what);
    } else {
        fprintf(stderr, "FAIL %s\n", what);
        failures++;
    }
}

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

static void clear_files(void) {
    remove("host_sd_test/SystemSettings/SgnanoIME/learn.dat");
    remove("host_sd_test/SystemSettings/SgnanoIME/learn.log");
    remove("host_sd_test/SystemSettings/SgnanoIME/user.tsv");
}

int main(int argc, char **argv) {
    const char *path = (((argc > 1) ? argv[1] : "data/sgnanoime.dic"));
    size_t size = 0;
    unsigned char *data = read_file(path, (&size));
    if ((!data)) {
        fprintf(stderr, "cannot read %s\n", path);
        return 1;
    }
    sgime_dict_t *dict = sgime_dict_open_memory(data, size, NULL);
    if ((!dict))
        return 1;

    check((strncmp(sgime_version_string(), "sgnanoime R", 11) == 0),
          "version string");
    check((strcmp(sgime_dict_revision(dict), "R01.007") == 0),
          "dictionary revision");
    check((sgime_dict_language(dict) == SGIME_LANG_JA), "dictionary language");
    check((sgime_dict_open_storage(NULL, NULL) == NULL),
          "storage dictionary stub");

    sgime_io_t *io = sgime_io_host_open("host_sd_test");
    if ((!io))
        return 1;
    clear_files();

    sgime_config_t cfg = {0};
    cfg.dict = dict;
    cfg.io = io;
    cfg.load_learning = true;
    cfg.autosave_learning = false;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime))
        return 1;

    // ローマ字の未確定
    sgime_reset(ime);
    sgime_key(ime, 'k');
    check((strcmp(sgime_romaji_pending(ime), "k") == 0), "pending romaji");
    sgime_reset(ime);

    // 連文節
    sgime_set_composition(ime, "きょうはいいてんきですね");
    int n = sgime_convert(ime);
    check((n > 0), "convert returns candidates");
    check((strcmp(sgime_candidate(ime, 0), "今日は良い天気ですね") == 0),
          "sentence conversion");

    // 文節
    check((sgime_bunsetsu_count(ime, 0) >= 3), "three or more bunsetsu");
    int b = sgime_bunsetsu_next(ime);
    check((b == 0), "bunsetsu_next selects 0");
    check((sgime_bunsetsu_selected(ime) == 0), "bunsetsu_selected");
    check((sgime_bunsetsu_text(ime, 0, 0) && sgime_bunsetsu_text(ime, 0, 0)[0]),
          "bunsetsu_text");
    int bc = sgime_bunsetsu_candidate_next(ime);
    check((bc >= 0), "bunsetsu_candidate_next");
    check((sgime_bunsetsu_candidate(ime, bc) != NULL),
          "bunsetsu_candidate text");
    int before_extend = sgime_bunsetsu_count(ime, 0);
    int ext = sgime_bunsetsu_extend_right(ime);
    check((ext >= 0), "bunsetsu_extend_right");
    check((sgime_bunsetsu_selected(ime) == ext), "extend keeps selection");
    int after_extend = sgime_bunsetsu_count(ime, 0);
    int shr = sgime_bunsetsu_shrink_right(ime);
    check((shr >= 0), "bunsetsu_shrink_right");
    check((sgime_bunsetsu_selected(ime) == shr), "shrink keeps selection");
    check((sgime_bunsetsu_count(ime, 0) >= after_extend),
          "shrink gives the word back");
    check((sgime_candidate(ime, 0) && sgime_candidate(ime, 0)[0]),
          "boundary change keeps candidate text");
    (void)before_extend;
    sgime_reset(ime);

    // 言語の構造（日本語は Jinenjyo、英語は予測補完、ほかは直接入力）
    check((sgime_language_count() >= 4), "language count");
    check((sgime_engine_name(SGIME_LANG_JA) &&
           (strcmp(sgime_engine_name(SGIME_LANG_JA), "Jinenjyo") == 0)),
          "Jinenjyo engine name");
    check((sgime_engine_name(SGIME_LANG_EN) &&
           (strcmp(sgime_engine_name(SGIME_LANG_EN), "Prediction") == 0)),
          "English prediction engine name");
    check(sgime_language_implemented(SGIME_LANG_EN), "English implemented");
    check((sgime_language_info_by_code("ja") != NULL), "language ja");
    check((sgime_language_info_by_code("en") != NULL), "language en");
    check((sgime_language_from_code("zh") == SGIME_LANG_ZH), "language zh");
    sgime_config_t ecfg = {0};
    ecfg.language = SGIME_LANG_EN;
    sgime_t *en = sgime_create((&ecfg));
    check((en != NULL), "create English IME without dictionary");
    if (en) {
        check((sgime_language(en) == SGIME_LANG_EN), "English selected");
        check((sgime_feed_utf8(en, "th") == SGIME_OK), "English feed");
        check((sgime_convert(en) > 1), "English completions");
        check((sgime_candidate(en, 0) &&
               (strcmp(sgime_candidate(en, 0), "the") == 0)),
              "English first completion");
        check((sgime_commit(en, -1) == SGIME_OK), "English commit");
        check((sgime_set_language(en, SGIME_LANG_JA) == SGIME_ERR_NOT_FOUND),
              "English cannot switch to Japanese without dictionary");
        sgime_destroy(en);
    }

    // 辞書なしのフォールバック（かな入力のみ）
    sgime_config_t kcfg = {0};
    kcfg.language = SGIME_LANG_JA;
    kcfg.load_learning = false;
    kcfg.autosave_learning = false;
    sgime_t *kana = sgime_create((&kcfg));
    check((kana != NULL), "create kana-only Japanese IME");
    if (kana) {
        check(sgime_kana_only(kana), "kana_only flag");
        check((sgime_set_composition(kana, "かんじ") == SGIME_OK),
              "kana-only composition");
        check((sgime_convert(kana) == 1), "kana-only one candidate");
        check((strcmp(sgime_candidate(kana, 0), "かんじ") == 0),
              "kana-only candidate is kana");
        check((sgime_commit(kana, -1) == SGIME_OK), "kana-only commit");
        sgime_destroy(kana);
    }

    // 学習
    sgime_set_composition(ime, "かんじ");
    sgime_convert(ime);
    check((strcmp(sgime_candidate(ime, 0), "漢字") == 0),
          "kanji before learning");
    if ((sgime_candidate_count(ime) > 1)) {
        sgime_commit(ime, 1);
        sgime_learn_save(ime);
    }
    check((sgime_learn_word_count(ime) > 0), "learning has words");
    sgime_destroy(ime);

    sgime_t *ime2 = sgime_create((&cfg));
    if ((!ime2))
        return 1;
    check((sgime_learn_word_count(ime2) > 0), "learning reload");
    sgime_set_composition(ime2, "かんじ");
    sgime_convert(ime2);
    check((strcmp(sgime_candidate(ime2, 0), "感じ") == 0),
          "learned candidate is first");
    sgime_destroy(ime2);

    // ユーザー辞書
    clear_files();
    sgime_t *ime3 = sgime_create((&cfg));
    if ((!ime3))
        return 1;
    int u = sgime_user_add(ime3, "さくら", "桜", "名詞/普通名詞", 500);
    check((u >= 0), "user_add");
    check((sgime_user_count(ime3) == 1), "user_count");
    check((sgime_user_save(ime3) == SGIME_OK), "user_save");
    sgime_set_composition(ime3, "さくら");
    sgime_convert(ime3);
    check((strcmp(sgime_candidate(ime3, 0), "桜") == 0), "user word converts");
    sgime_destroy(ime3);

    sgime_t *ime4 = sgime_create((&cfg));
    if ((!ime4))
        return 1;
    check((sgime_user_count(ime4) == 1), "user reload");
    check((strcmp(sgime_user_surface(ime4, 0), "桜") == 0), "user surface");
    check((strstr(sgime_user_pos(ime4, 0), "名詞/普通名詞") != NULL),
          "user pos");
    check((sgime_user_remove(ime4, 0) == SGIME_OK), "user_remove");
    check((sgime_user_count(ime4) == 0), "user count after remove");
    int uhigh =
        sgime_user_add(ime4, "おおきい", "大きい", "名詞/普通名詞", 50000);
    check((uhigh >= 0), "user cost high add");
    check((sgime_user_cost(ime4, uhigh) == SGIME_USER_COST_MAX),
          "user cost high clamp");
    int udef = sgime_user_add(ime4, "ぜろ", "零", "名詞/普通名詞", 0);
    check((udef >= 0), "user cost default add");
    check((sgime_user_cost(ime4, udef) == SGIME_USER_COST_DEFAULT),
          "user cost default");
    sgime_destroy(ime4);

    sgime_io_host_dispose(io);
    sgime_dict_close(dict);
    free(data);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all API tests passed\n");
    return 0;
}
