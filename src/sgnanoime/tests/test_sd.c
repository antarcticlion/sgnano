// S: のスタブ（host_sd/）から辞書と学習を読み書きする試験。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "sgnanoime.h"

static long file_size(const char *path) {
    struct stat st;
    if ((stat(path, (&st)) != 0))
        return -1;
    return (long)st.st_size;
}

static void show_cands(sgime_t *ime, const char *text) {
    sgime_set_composition(ime, text);
    int n = sgime_convert(ime);
    printf("%s -> %d\n", text, n);
    for (int i = 0; ((i < n) && (i < 6)); (i++))
        printf("  [%d] %s (%d)\n", i, sgime_candidate(ime, i),
               sgime_candidate_cost(ime, i));
}

int main(void) {
    remove("host_sd/SystemSettings/SgnanoIME/learn.dat");
    remove("host_sd/SystemSettings/SgnanoIME/learn.log");
    sgime_io_t *io = sgime_io_host_open("host_sd");
    if ((!io)) {
        fprintf(stderr, "host io failed\n");
        return 1;
    }
    sgime_config_t cfg = {0};
    cfg.io = io;
    cfg.load_learning = true;
    cfg.autosave_learning = false;
    sgime_t *ime = sgime_create((&cfg));
    if ((!ime)) {
        fprintf(stderr, "sgime_create from S: failed (dictionary missing?)\n");
        sgime_io_host_dispose(io);
        return 1;
    }
    printf("dictionary from S: loaded\n");
    show_cands(ime, "かんじ");
    show_cands(ime, "きょうはいいてんきですね");

    // ローマ字から
    sgime_reset(ime);
    for (const char *p = "kanji"; (*p); (p++))
        sgime_key(ime, (unsigned char)(*p));
    printf("key preedit: %s\n", sgime_preedit(ime));
    sgime_key(ime, SGIME_KEY_SPACE);
    printf("key candidate 0: %s\n", sgime_candidate(ime, 0));
    sgime_key(ime, SGIME_KEY_ESC); // ここでは学習しない

    // 学習して保存
    sgime_set_composition(ime, "かんじ");
    sgime_convert(ime);
    if ((sgime_candidate_count(ime) > 1)) {
        printf("select: %s\n", sgime_candidate(ime, 1));
        sgime_commit(ime, 1);
    }
    int r = sgime_learn_save(ime);
    printf("learn_save: %s\n", sgime_strerror(r));
    printf("learn.dat: %ld bytes\n",
           file_size("host_sd/SystemSettings/SgnanoIME/learn.dat"));
    sgime_destroy(ime);

    // 読み直して、選択した候補が上がっているか
    sgime_t *ime2 = sgime_create((&cfg));
    if ((!ime2))
        return 1;
    printf("learning after reload: %u words, %u bigrams\n",
           sgime_learn_word_count(ime2), sgime_learn_bigram_count(ime2));
    show_cands(ime2, "かんじ");
    sgime_destroy(ime2);
    sgime_io_host_dispose(io);
    return 0;
}
