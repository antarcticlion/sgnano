// USB/SD のランダム読み出し辞書の試験。
// 同じ辞書をメモリから開いた場合と、read_at 経由で開いた場合を比べる。
#include "sgime_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    FILE *f;
    uint64_t size;
    uint64_t bytes_read;
    uint32_t reads;
} file_storage_t;

static int fs_read_at(void *ctx, uint64_t off, void *buf, size_t len) {
    file_storage_t *s = (file_storage_t *)ctx;
    if (((!s) || (!s->f)))
        return -2;
    if (((off > s->size) || (len > (s->size - off))))
        return -1;
    if ((fseeko(s->f, (off_t)off, SEEK_SET) != 0))
        return -2;
    if ((fread(buf, 1, len, s->f) != len))
        return -2;
    s->bytes_read += len;
    s->reads++;
    return 0;
}

static int fs_size(void *ctx, uint64_t *out) {
    file_storage_t *s = (file_storage_t *)ctx;
    if (((!s) || (!out)))
        return -2;
    *out = s->size;
    return 0;
}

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

int main(int argc, char **argv) {
    const char *path = (((argc > 1) ? argv[1] : "data/sgnanoime.dic"));
    size_t size = 0;
    unsigned char *data = read_file(path, (&size));
    if ((!data)) {
        fprintf(stderr, "cannot read %s\n", path);
        return 1;
    }

    sgime_dict_t *mem = sgime_dict_open_memory(data, size, NULL);
    if ((!mem)) {
        fprintf(stderr, "memory dictionary failed\n");
        return 1;
    }

    file_storage_t fs = {0};
    fs.f = fopen(path, "rb");
    fs.size = (uint64_t)size;
    if ((!fs.f))
        return 1;
    const sgime_storage_t storage = {fs_read_at, fs_size, (&fs)};
    sgime_dict_t *usb = sgime_dict_open_storage((&storage), NULL);
    check("storage dictionary opens", (usb != NULL));
    if ((!usb))
        return 1;

    check("storage dictionary is valid", sgime_dict_valid(usb));
    check("entry count matches",
          (sgime_dict_entry_count(usb) == sgime_dict_entry_count(mem)));
    check("reading count matches",
          (sgime_dict_reading_count(usb) == sgime_dict_reading_count(mem)));
    check("class count matches",
          (sgime_dict_class_count(usb) == sgime_dict_class_count(mem)));
    check("revision matches",
          (strcmp(sgime_dict_revision(usb), sgime_dict_revision(mem)) == 0));

    const uint32_t n_entries = sgime_dict_entry_count(mem);
    const uint32_t n_readings = sgime_dict_reading_count(mem);
    const uint32_t samples[] = {0,
                                1,
                                100,
                                ((n_entries / 3)),
                                ((n_entries / 2)),
                                ((n_entries - 2)),
                                ((n_entries - 1))};
    for (size_t i = 0; (i < (sizeof samples / sizeof samples[0])); (i++)) {
        const uint32_t idx = samples[i];
        sgime_entry_t a, b;
        const int oka = sgime_dict_entry_at(mem, idx, (&a));
        const int okb = sgime_dict_entry_at(usb, idx, (&b));
        int same = (((((((oka && okb) && (a.surface_len == b.surface_len)) &&
                        (a.cost == b.cost)) &&
                       (a.class_id == b.class_id)) &&
                      (a.flags == b.flags)) &&
                     (memcmp(a.surface, b.surface, a.surface_len) == 0)));
        check("entry matches", same);
    }

    for (uint32_t idx = 0; (idx < n_readings); (idx += 20000)) {
        sgime_reading_t a, b;
        const int oka = sgime_dict_reading_at(mem, idx, (&a));
        const int okb = sgime_dict_reading_at(usb, idx, (&b));
        int same =
            ((((((oka && okb) && (a.len == b.len)) && (a.start == b.start)) &&
               (a.count == b.count)) &&
              (memcmp(a.text, b.text, a.len) == 0)));
        check("reading matches", same);
    }

    for (uint8_t c = 0; (c < 8); (c++)) {
        check("connection matches",
              (sgime_dict_conn(mem, c, (uint8_t)(7 - c)) ==
               sgime_dict_conn(usb, c, (uint8_t)(7 - c))));
    }

    sgime_config_t cfg = {0};
    cfg.dict = usb;
    cfg.load_learning = false;
    cfg.autosave_learning = false;
    sgime_t *ime = sgime_create((&cfg));
    check("IME with storage dictionary", (ime != NULL));
    if (ime) {
        type(ime, "kanji");
        check("storage prediction", sgime_is_predicting(ime));
        check("storage prediction candidate",
              (sgime_candidate(ime, 0) &&
               (strcmp(sgime_candidate(ime, 0), "漢字") == 0)));
        sgime_key(ime, SGIME_KEY_SPACE);
        check("storage conversion",
              (sgime_candidate(ime, 0) &&
               (strcmp(sgime_candidate(ime, 0), "漢字") == 0)));
        sgime_destroy(ime);
    }

    /* 開くときは行列・クラス名など小さい部分だけを読み、本文はページ単位で
       読む。辞書全体を読んでいたら 7MB 近くになるはず。 */
    check("does not read the whole dictionary",
          (fs.bytes_read < (1024u * 1024u)));
    printf("storage: %u reads, %llu bytes (dictionary %zu bytes)\n", fs.reads,
           (unsigned long long)fs.bytes_read, size);

    sgime_dict_close(usb);
    fclose(fs.f);
    sgime_dict_close(mem);
    free(data);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("all storage dictionary tests passed\n");
    return 0;
}
