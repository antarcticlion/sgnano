// 知らせの窓の文を日本語にする（2026-10-24）。知らせ・ログは英語のまま作り、窓に出すときだけ直す。
// 当たる文が無ければ元のまま（日本語の文もそのまま通る）。フラッシュに置き、アプリ時間にだけ呼ぶ
#ifndef SGNANO_FILER_FJA_H
#define SGNANO_FILER_FJA_H

#define FJA_MAX 240u // 直した文の長さの上限（バイト、UTF-8）

void fja(const char *en, char *out, unsigned n); // 日本語へ

// 表（2026-10-25: ほかの言語はファイルから同じ形の表を読む。fstr.c）。en -> 訳。pattern の訳は %s を 1 つ（後ろの名前など）
typedef struct {
    const char *en, *ja;
} pair_t;
typedef struct {
    const pair_t *t;
    unsigned n;
} fja_tab_t;
typedef struct {
    fja_tab_t phrase, prefix, pattern, words;
} fja_tables_t;
extern const fja_tables_t fja_ja;
void fja_with(const fja_tables_t *T, const char *en, char *out, unsigned n);
// 組み込みアプリ（SGCALC など、SGX_F_LOCALIZE）の UI の日本語（2026-11-21。fja_apps.inc、scripts/make_fja_apps.py が ja.txt から作る）。
// 文そのもので引く。無ければ NULL
const char *fja_app(const char *en);

#endif
