// Japanese prefix prediction tests.
#include "sgnanoime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

static void check(const char *what, int ok) {
    if ((!ok)) {
        fprintf(stderr, "FAIL %s\n", what);
        failures++;
    } else {
        printf("ok   %s\n", what);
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

static void type(sgime_t *ime, const char *s) {
    for (const char *p = s; (*p); (p++))
        sgime_key(ime, (unsigned char)(*p));
}

static int has_candidate(sgime_t *ime, const char *surface) {
    for (int i = 0; (i < sgime_candidate_count(ime)); (i++)) {
        const char *s = sgime_candidate(ime, i);
        if ((s && (strcmp(s, surface) == 0)))
            return 1;
    }
    return 0;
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
    if ((!dict))
        return 1;

    sgime_config_t cfg = {0};
    cfg.dict = dict;
    cfg.load_learning = false;
    cfg.autosave_learning = false;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime))
        return 1;

    type(ime, "kanji");
    check("prediction is active", sgime_is_predicting(ime));
    check("typed reading remains in preedit",
          (strcmp(sgime_preedit(ime), "かんじ") == 0));
    check("kanji is a prediction", has_candidate(ime, "漢字"));
    check("kanji has some candidates", (sgime_candidate_count(ime) > 0));

    sgime_key(ime, SGIME_KEY_TAB);
    check("Tab selects a prediction", (sgime_selected_candidate(ime) == 0));
    check("preedit becomes the selected word",
          (strcmp(sgime_preedit(ime), sgime_candidate(ime, 0)) == 0));

    sgime_key(ime, SGIME_KEY_SPACE);
    check("Space switches to normal conversion", (!sgime_is_predicting(ime)));
    check("normal conversion is active", sgime_is_converting(ime));
    check("normal conversion still gives kanji",
          (sgime_candidate(ime, 0) &&
           (strcmp(sgime_candidate(ime, 0), "漢字") == 0)));
    sgime_key(ime, SGIME_KEY_ENTER);

    type(ime, "toukyou");
    check("toukyou prediction is active", sgime_is_predicting(ime));
    check("Tokyo is a prediction", has_candidate(ime, "東京"));
    sgime_key(ime, SGIME_KEY_TAB);
    check("Tokyo can be selected", (strcmp(sgime_preedit(ime), "東京") == 0));
    sgime_key(ime, SGIME_KEY_ENTER);

    type(ime, "kanji");
    sgime_key(ime, SGIME_KEY_ESC);
    check("Esc closes prediction but keeps the reading",
          (((!sgime_is_predicting(ime)) && (!sgime_is_converting(ime))) &&
           (strcmp(sgime_preedit(ime), "かんじ") == 0)));
    sgime_key(ime, SGIME_KEY_BACKSPACE);
    check("backspace updates the reading",
          (strcmp(sgime_preedit(ime), "かん") == 0));
    check("prediction returns after backspace", sgime_is_predicting(ime));
    sgime_reset(ime);

    sgime_set_prediction(ime, false);
    type(ime, "kanji");
    check("prediction can be turned off", (!sgime_is_predicting(ime)));
    check("prediction off leaves direct reading",
          (strcmp(sgime_preedit(ime), "かんじ") == 0));
    sgime_key(ime, SGIME_KEY_SPACE);
    check("normal conversion works with prediction off",
          (sgime_candidate(ime, 0) &&
           (strcmp(sgime_candidate(ime, 0), "漢字") == 0)));
    sgime_set_prediction(ime, true);
    sgime_reset(ime);

    sgime_destroy(ime);
    sgime_dict_close(dict);
    free(data);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all Japanese prediction tests passed\n");
    return 0;
}
