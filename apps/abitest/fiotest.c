// SDK の C のファイルの口（fopen / fprintf / fgets / fread / fwrite / fseek / ftell / rename / remove、2026-11-06、ABI 4.1 の SDK）の試し。
// シェルから `fiotest.sgx フォルダ` で走らせる（書いてよい所）。結果の行は `FIOTEST RESULT: PASS n/m`。作ったファイルは消す
#include "sgx_api.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

extern const sgx_api_t *sgx;
static unsigned ok_n, all_n;
static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static bool check(bool c, const char *what) {
    char b[160];
    all_n++;
    if (c)
        ok_n++;
    snprintf(b, sizeof b, "%s %s\n", (c ? "  ok  " : "  NG  "), what);
    say(b);
    return c;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    if ((argc < 2)) {
        say("usage: fiotest.sgx DIR\n");
        return 2;
    }
    char a[220], b[220], line[128];
    snprintf(a, sizeof a, "%s/fio_a.txt", argv[1]);
    snprintf(b, sizeof b, "%s/fio_b.txt", argv[1]);
    remove(a);
    remove(b);
    FILE *f = fopen(a, "w");
    if (check((f != NULL), "fopen w")) {
        for (int i = 0; (i < 200); (i++))
            fprintf(f, "line %d %d\n", i, (i * i));
        check((fclose(f) == 0), "fclose (writes the file)");
    }
    struct stat st;
    check(
        (((stat(a, (&st)) == 0) && S_ISREG(st.st_mode)) && (st.st_size > 2000)),
        "stat size");
    f = fopen(a, "r");
    if (check((f != NULL), "fopen r")) {
        int n = 0;
        bool good = true;
        while (fgets(line, sizeof line, f)) {
            int x, y;
            if ((((sscanf(line, "line %d %d", (&x), (&y)) != 2) || (x != n)) ||
                 (y != (n * n))))
                good = false;
            n++;
        }
        check((good && (n == 200)), "fgets reads back 200 lines");
        check((feof(f) != 0), "feof");
        check(((fseek(f, 0, SEEK_END) == 0) && (ftell(f) == (long)st.st_size)),
              "fseek end / ftell");
        check(((fseek(f, 5, SEEK_SET) == 0) && (fgetc(f) == '0')),
              "fseek set / fgetc");
        fclose(f);
    }
    f = fopen(a, "a");
    if (check((f != NULL), "fopen a")) {
        fputs("tail\n", f);
        fclose(f);
    }
    f = fopen(a, "r");
    if (f) {
        fseek(f, -5, SEEK_END);
        check((fgets(line, sizeof line, f) && (!strcmp(line, "tail\n"))),
              "append kept the old content");
        fclose(f);
    }
    f = fopen(a, "r+");
    if (check((f != NULL), "fopen r+")) {
        fseek(f, 0, SEEK_SET);
        fwrite("LINE", 1, 4, f);
        fclose(f);
    }
    f = fopen(a, "rb");
    if (f) {
        char h[8] = {0};
        check(((fread(h, 1, 4, f) == 4) && (!memcmp(h, "LINE", 4))),
              "r+ overwrote in place");
        fclose(f);
    }
    check((rename(a, b) == 0), "rename");
    f = fopen(a, "r");
    check(((f == NULL) && (errno == ENOENT)), "old name is gone (ENOENT)");
    if (f)
        fclose(f);
    // 大きいファイル（256KB）の fwrite / fread
    f = fopen(b, "wb");
    static unsigned char big[4096];
    bool w = ((f != NULL));
    for (int k = 0; (f && (k < 64)); (k++)) {
        for (int i = 0; (i < 4096); (i++))
            big[i] = (unsigned char)((k * 7) + i);
        w &= ((fwrite(big, 1, 4096, f) == 4096));
    }
    if (f)
        fclose(f);
    check(w, "fwrite 256KB");
    f = fopen(b, "rb");
    bool r = ((f != NULL));
    for (int k = 0; ((f && (k < 64)) && r); (k++)) {
        r = ((fread(big, 1, 4096, f) == 4096));
        for (int i = 0; ((i < 4096) && r); (i++))
            r = ((big[i] == (unsigned char)((k * 7) + i)));
    }
    if (f) {
        check(((fread(big, 1, 1, f) == 0) && feof(f)), "fread hits the end");
        fclose(f);
    }
    check(r, "fread 256KB matches");
    check((remove(b) == 0), "remove");
    f = fopen("no/such/dir/x.txt", "r");
    check((f == NULL), "fopen of a missing path fails");
    if (f)
        fclose(f);
    char res[64];
    snprintf(res, sizeof res, "FIOTEST RESULT: %s %u/%u\n",
             ((ok_n == all_n) ? "PASS" : "FAIL"), ok_n, all_n);
    say(res);
    return (((ok_n == all_n) ? 0 : 1));
}
