// Fumit の UNDO と題の欄をホストで確かめる（2026-12-11）。fumit.c をそのまま
// 取り込み、画面には触らない関数だけを呼ぶ。
#include "../../apps/fumit/fumit.c"
#include <stdlib.h>

const sgx_api_t *sgx;

static int failures;
static void check(bool ok, const char *what) {
    printf("%s %s\n", (ok ? "ok  " : "FAIL"), what);
    if ((!ok))
        failures++;
}
static void doc_set(const char *s) {
    doc_len = (uint32_t)strlen(s);
    memcpy(doc, s, (doc_len + 1u));
    cursor = 0;
    undo_clear();
}
// 「あ」を n 個
static void kana(char *out, unsigned n) {
    for (unsigned i = 0; (i < n); (i++))
        memcpy((out + (i * 3u)), "あ", 3);
    out[(n * 3u)] = 0;
}
// 乱数のひらがなを n 個（位置のずれが見えるように）
static void kana_random(char *out, unsigned n) {
    kana(out, n);
    for (unsigned i = 0; (i < n); (i++))
        out[((i * 3u) + 2u)] = (char)(0x81 + (rand() % 0x3F));
}

static void test_long_insert(void) {
    static char s[1024], want[2048];
    for (unsigned n = 1; (n <= 300u); (n++)) {
        kana(s, n);
        doc_set("前後");
        do_insert(3, "x", 1);
        do_insert(4, s, (n * 3u));
        snprintf(want, sizeof want, "前x%s後", s);
        bool ok = ((strcmp(doc, want) == 0) && (cursor == (4u + (n * 3u))));
        undo_do(); // 長い挿入は 1 回で全部戻る
        ok = (ok && ((strcmp(doc, "前x後") == 0) && (cursor == 4u)));
        undo_do();
        ok = (ok && (strcmp(doc, "前後") == 0));
        redo_do();
        redo_do();
        ok = (ok && ((strcmp(doc, want) == 0) && (cursor == 4u)));
        if ((!ok)) {
            printf("  n=%u\n", n);
            check(false, "long insert, undo, redo");
            return;
        }
    }
    check(true, "long insert, undo, redo");
}

static void test_long_delete(void) {
    static char s[1024], keep[1024];
    kana(s, 200);
    doc_set(s);
    strcpy(keep, doc);
    do_delete(3, 594);
    bool ok = ((strcmp(doc, "ああ") == 0));
    undo_do();
    ok = (ok && (strcmp(doc, keep) == 0));
    redo_do();
    ok = (ok && (strcmp(doc, "ああ") == 0));
    check(ok, "long delete, undo, redo");
}

// 乱数の挿入・削除を積み、戻せるだけ戻しながら、途中の姿と毎回比べる。
#define STEPS 200
static void test_random(void) {
    static char snap[(STEPS + 1)][16384];
    static char s[1024];
    srand(1);
    for (int round = 0; (round < 50); (round++)) {
        doc_set("");
        snap[0][0] = 0;
        int n = 0;
        for (; (n < STEPS); (n++)) {
            if (((!doc_len) || ((doc_len < 12000u) && (rand() % 3)))) {
                const unsigned k = (1u + ((unsigned)rand() %
                                          ((rand() % 4) ? 10u : 300u)));
                kana_random(s, k);
                do_insert(((((uint32_t)rand() % ((doc_len / 3u) + 1u)) * 3u)),
                          s, (k * 3u));
            } else {
                const uint32_t c = (doc_len / 3u);
                const uint32_t a = ((uint32_t)rand() % c);
                const uint32_t k = (1u + ((uint32_t)rand() % (c - a)));
                do_delete((a * 3u), (k * 3u));
            }
            strcpy(snap[(n + 1)], doc);
        }
        int back = n;
        while (undo_i) {
            undo_do();
            back--;
            if ((strcmp(doc, snap[back]) != 0)) {
                check(false, "random undo");
                return;
            }
        }
        while ((undo_i < undo_n)) {
            redo_do();
            back++;
            if ((strcmp(doc, snap[back]) != 0)) {
                check(false, "random redo");
                return;
            }
        }
        if ((back != n)) {
            check(false, "random redo count");
            return;
        }
    }
    check(true, "random undo, redo");
}

// 64 件でも足りない操作は記録を捨てる（位置の合わない記録を残さない）。
static void test_too_long(void) {
    static char s[(UNDO_N * UNDO_DATA) + 8u];
    memset(s, 'a', (sizeof s - 1u));
    doc_set("z");
    do_insert(0, "y", 1);
    do_insert(0, s, (uint32_t)(sizeof s - 1u));
    const uint32_t len = doc_len;
    undo_do();
    check(((doc_len == len) && (undo_n == 0u)), "too long to record");
}

static void test_title(void) {
    static char s[1024];
    kana(s, 40); // 120 バイト
    title_buf[0] = 0;
    title_append("題");
    title_append(s);
    const size_t l = strlen(title_buf);
    check(((l == 93u) && (memcmp((title_buf + 90), "あ", 4) == 0)),
          "title is cut at a character");
}

int main(void) {
    doc = (char *)malloc(DOC_MAX);
    if ((!doc))
        return 1;
    check((sizeof commit_buf >= 385u), "commit buffer size");
    test_long_insert();
    test_long_delete();
    test_random();
    test_too_long();
    test_title();
    free(doc);
    return (failures ? 1 : 0);
}
