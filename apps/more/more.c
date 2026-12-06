// more.sgx（2026-11-02）: 画面に 1 ページずつ出すページャ。S:/bin/more から PATH で呼ぶ。
//   more FILE
// Space / PgDn / Enter / ↓ = 次へ、b / PgUp / ↑ = 前へ、q = 終わる。ファイルは丸ごと PSRAM に読む（4MB まで）。
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define MORE_MAX (4u * 1024u * 1024u)

static const char *buf;
static uint32_t len;

static void say(const char *s, unsigned n) {
    sgx->term_write(s, n);
}
static void says(const char *s) {
    say(s, (unsigned)strlen(s));
}

static uint32_t line_end(uint32_t p) {
    while (((p < len) && (buf[p] != '\n')))
        p++;
    return p;
}

// pos の行の前の行の頭（前へ戻るとき）
static uint32_t prev_line(uint32_t pos) {
    if ((!pos))
        return 0;
    uint32_t q = ((pos - 1));
    while (((q > 0) && (buf[(q - 1)] != '\n')))
        q--;
    return q;
}

static uint32_t show(uint32_t pos, int rows) {
    for (int i = 0; ((i < rows) && (pos < len)); (i++)) {
        uint32_t e = line_end(pos);
        uint32_t n = ((e - pos));
        while ((n && (buf[((pos + n) - 1)] == '\r')))
            n--; // CRLF の CR は出さない
        say((buf + pos), n);
        says("\n");
        pos = (((e < len) ? (e + 1u) : len));
    }
    return pos;
}

// 1 ページ出したあとのキー。'n' = 次へ、'b' = 前へ、'q' = 終わる
static int more_key(void) {
    says("\r\x1b[K--More-- (Space: next, b: back, q: quit)");
    for (;;) {
        const int k = ((sgx->key(true) & (~SGX_KEY_UART)));
        if (((k == 'q') || (k == 'Q'))) {
            says("\r\x1b[K");
            return 'q';
        }
        if ((((((k == ' ') || (k == SGX_KEY_ENTER)) || (k == '\n')) ||
              (k == SGX_KEY_PGDN)) ||
             (k == SGX_KEY_DOWN))) {
            says("\r\x1b[K");
            return 'n';
        }
        if (((((k == 'b') || (k == 'B')) || (k == SGX_KEY_PGUP)) ||
             (k == SGX_KEY_UP))) {
            says("\r\x1b[K");
            return 'b';
        }
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    // ファイラーから走らせたときは argv[0] がプログラム自身。シェルからは argv[0] が最初の引数
    int first = 0;
    if ((((argc > 0) && argv[0]) &&
         (strcmp(argv[0], api->program_path()) == 0)))
        first = 1;
    if ((argc <= first)) {
        says("usage: more FILE\n");
        return 1;
    }
    const char *path = argv[first];

    sgx_stat_t st;
    int e = api->stat(path, (&st));
    if (e) {
        char b[300];
        snprintf(b, sizeof b, "more: %s: %s\n", path, api->strerror(e));
        says(b);
        return 1;
    }
    if (st.is_dir) {
        char b[300];
        snprintf(b, sizeof b, "more: %s: is a directory\n", path);
        says(b);
        return 1;
    }
    if ((st.size > MORE_MAX)) {
        char b[300];
        snprintf(b, sizeof b, "more: %s: too large (%lu bytes, %lu at most)\n",
                 path, (unsigned long)st.size, (unsigned long)MORE_MAX);
        says(b);
        return 1;
    }
    char *p = api->psram_alloc((st.size + 1u), 4);
    if ((!p)) {
        says("more: out of memory\n");
        return 1;
    }
    uint32_t got = 0;
    e = api->read_file(path, p, st.size, (&got));
    if (e) {
        char b[300];
        snprintf(b, sizeof b, "more: %s: %s\n", path, api->strerror(e));
        says(b);
        return 1;
    }
    p[got] = 0;
    buf = p;
    len = got;

    if ((!len)) {
        says("(empty)\n");
        return 0;
    }
    int rows = (((int)api->text_rows() - 2));
    if ((rows < 5))
        rows = 5;
    uint32_t pos = 0;
    for (;;) {
        pos = show(pos, rows);
        if ((pos >= len))
            break; // 終わりまで出した
        const int k = more_key();
        if ((k == 'q'))
            break;
        if ((k == 'b')) {
            pos = prev_line(pos); // いま出したページの頭へ
            for (int i = 1; ((i < rows) && (pos > 0)); (i++))
                pos = prev_line(pos);
        }
    }
    return 0;
}
