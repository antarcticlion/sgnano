// 乱れた入力でも落ちないことの確認。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgnanoime.h"

static const char *kana[] = {
    "あ", "い", "う", "え", "お", "か", "き", "く", "け", "こ",
    "さ", "し", "す", "せ", "そ", "た", "ち", "つ", "て", "と",
    "な", "に", "ぬ", "ね", "の", "は", "ひ", "ふ", "へ", "ほ",
    "ま", "み", "む", "め", "も", "や", "ゆ", "よ", "ら", "り",
    "る", "れ", "ろ", "わ", "を", "ん", "ー", "・", "ぁ", "っ",
};

int main(int argc, char **argv) {
    const char *path = (((argc > 1) ? argv[1] : "data/sgnanoime.dic"));
    FILE *f = fopen(path, "rb");
    if ((!f))
        return 1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    unsigned char *data = (unsigned char *)malloc((size_t)n);
    if ((!data))
        return 1;
    if ((fread(data, 1, (size_t)n, f) != (size_t)n))
        return 1;
    fclose(f);
    sgime_dict_t *dict = sgime_dict_open_memory(data, (size_t)n, NULL);
    if ((!dict))
        return 1;
    sgime_config_t cfg = {0};
    cfg.dict = dict;
    cfg.max_candidates = 16;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime))
        return 1;

    srand(12345);
    for (int iter = 0; (iter < 300); (iter++)) {
        char buf[256];
        size_t len = 0;
        int chars = ((1 + (rand() % 24)));
        for (int i = 0; (i < chars); (i++)) {
            const char *k = kana[(rand() % (sizeof kana / sizeof kana[0]))];
            size_t kl = strlen(k);
            if ((((len + kl) + 1) >= sizeof buf))
                break;
            memcpy((buf + len), k, kl);
            len += kl;
        }
        buf[len] = '\0';
        sgime_reset(ime);
        if ((sgime_set_composition(ime, buf) != SGIME_OK))
            return 1;
        int c = sgime_convert(ime);
        if ((c <= 0)) {
            printf("no candidate for %s\n", buf);
            return 1;
        }
        for (int i = 0; ((i < c) && (i < 4)); (i++)) {
            if ((!sgime_candidate(ime, i)))
                return 1;
            int nb = sgime_bunsetsu_count(ime, i);
            for (int b = 0; (b < nb); (b++)) {
                uint32_t st, ln;
                if ((sgime_bunsetsu_span(ime, i, b, (&st), (&ln)) != SGIME_OK))
                    return 1;
                if ((!sgime_bunsetsu_text(ime, i, b)))
                    return 1;
            }
        }
        if (((iter % 7) == 0))
            sgime_reject_candidate(ime, 0);
        if (((iter % 11) == 0))
            sgime_commit(ime, 0);
    }
    printf("fuzz ok\n");
    sgime_destroy(ime);
    sgime_dict_close(dict);
    free(data);
    return 0;
}
