// 起動時のバナー（2026-10-10）: テキスト面に BANNER_SECONDS 秒（2026-10-18 から 8 秒）出してからファイラーに切り替える（main.c）
#ifndef SGNANO_APP_BANNER_H
#define SGNANO_APP_BANNER_H

#define BANNER_SECONDS                                                         \
    14u // 2026-11-16: 0〜7 秒はスペック、7〜14 秒は免責（ユーザーの依頼）
// バナーが字を置く行（2〜4 題字・6〜9・11・13〜21・27・29）。ローレゾ面を開く前にグリフを取っておく（text_keep_rows、2026-11-27）
#define BANNER_TEXT_ROWS 0x283FEBDCu
#define BANNER_SPEC_SECONDS 7u

// バナーを描く（アプリ時間に）。secs_left = ファイラーに切り替わるまでの秒数。phase = 0 スペック / 1 免責（13〜21 行目）。
// full = 全体を描く。phase が替わったときは下半分だけを描き直す。どちらでもなければ残り秒の行だけ
void banner_draw(unsigned secs_left, unsigned phase, bool full);
// タイトルの「Ａ」を 90 度回す（250ms ごとに main.c から。2026-10-29）
void banner_anim(void);

#endif
