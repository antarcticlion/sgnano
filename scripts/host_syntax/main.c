// 色分け（src/filer/fsyntax.c）のホスト試験の口（2026-11-13）。scripts/test_syntax.py から。
//   main LANG FILE      : 1 行ずつ分け、行ごとに「状態 種類の並び」を出す（種類は 0〜7 の字）。
//                         あわせてバイトの追跡（syn_track）の行の頭の状態が分け方の状態と一致するかを確かめ、違えば MISMATCH 行
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "filer/fsyntax.h"

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    const unsigned lang = (unsigned)atoi(argv[1]);
    FILE *f = fopen(argv[2], "rb"); if (!f) return 2;
    static uint8_t data[4 << 20];
    const size_t n = fread(data, 1, sizeof data, f); fclose(f);
    syn_track_t t; syn_track_reset(&t);
    uint8_t st = 0; unsigned line = 1, bad = 0;
    for (size_t i = 0; i < n; ) {
        size_t e = i; while (e < n && data[e] != '\n') e++;
        uint8_t c[SYN_LINE_MAX], k[SYN_LINE_MAX]; unsigned m = 0;
        for (size_t q = i; q < e && m < SYN_LINE_MAX; q++) {     // UTF-8 の続きのバイトは数えない（1 字 = 0x80）
            if ((data[q] & 0xC0u) == 0x80u) continue;
            if (data[q] == '\r') continue;
            c[m++] = data[q] < 0x80u ? data[q] : 0x80u;
        }
        const uint8_t tr = syn_unpack(syn_track_pack(&t), lang);
        if (tr != st && m < SYN_LINE_MAX) { printf("MISMATCH %u track=%u classify=%u\n", line, tr, st); bad++; }
        const uint8_t next = syn_classify(lang, c, m, st, k);
        printf("%u ", st); for (unsigned q = 0; q < m; q++) putchar('0' + k[q]); putchar('\n');
        st = next;
        for (size_t q = i; q <= e && q < n; q++) syn_track_byte(&t, data[q]);
        i = e + 1; line++;
        if (m >= SYN_LINE_MAX) { st = syn_unpack(syn_track_pack(&t), lang); }   // 長すぎる行の先は追跡に合わせる
    }
    return bad ? 1 : 0;
}
