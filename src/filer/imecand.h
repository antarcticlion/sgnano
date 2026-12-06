// IME の候補の窓（2026-11-15、ユーザー指示）。エディタ・ファイラーの名前の欄・ビュアーの検索で同じものを使う。
//
// 変換はインライン（打った場所に未確定の文字を出し、選んでいる文節を反転）に固定し、候補は下の行に並べず
// ポップアップから上下で選ぶ:
// - ふだんの窓: インラインの変換の行のすぐ下（画面の下 1/3 にあるときは上）に、候補 5 個と色を変えた「→→→」。
//   上下で選ぶ（選んだ候補はすぐインラインに出る）。「→→→」で Enter・Space・→ を押すと大きな窓を開く。
// - 大きな窓: 2 列 x 8 行 = 16 個ずつ。上下で選び、左右で 16 個ずつ全部の候補を切り替える。Enter で決めて閉じる、ESC で閉じる。
// 候補が 5 個以下なら「→→→」は出さない。
// 呼び手は、変換中のキーを ime_key() より先に imecand_key() へ渡し、扱われたら ime_key() に渡さない。
// 描くのはアプリ時間（フラッシュのコード）。
#ifndef IMECAND_H
#define IMECAND_H

#include <stdbool.h>
#include <stdint.h>

// 変換中のキーを先に見る。扱ったら true（ime_key に渡さない）。変換していなければ何もしない
bool imecand_key(int key);
// 窓が要るか（変換中で候補がある）
bool imecand_wanted(void);
// 大きな窓を開いているか
bool imecand_big(void);
// 窓を描く。(col, row) はインラインの変換の頭（選んでいる文節の頭）の桁と行。
// 描いた範囲を返す（描き直しのため。描かなかったら w = h = 0）
void imecand_draw(unsigned col, unsigned row, unsigned *x, unsigned *y,
                  unsigned *w, unsigned *h);
// 描かずに範囲だけ求める（描き直しの範囲を決めるため）
void imecand_rect(unsigned col, unsigned row, unsigned *x, unsigned *y,
                  unsigned *w, unsigned *h);
// 未確定の文字列を (col, row) から max 桁まで描く。変換中は文節ごとに分け、選んでいる文節を反転する。
// 描いた桁数を返し、*anchor に候補の窓を出す桁（選んでいる文節の頭、無ければ頭）を入れる
unsigned imecand_inline(unsigned col, unsigned row, const char *pre,
                        unsigned max, uint32_t attr, unsigned *anchor);
// 変換中の状態をそろえる（変換した直後は先頭の文節を選ぶ・文節の候補を作る）。インラインを描く前に呼ぶ
void imecand_sync(void);
// 変換が終わったら状態を捨てる（imecand_key・imecand_draw が自分でも見る）
void imecand_reset(void);
// 【2026-12-04、SGX ABI 5.35】アプリが自分で候補の窓を描くための読み出し。キー（imecand_key）が動かしているのと
// 同じ並び（文節を選んでいればその文節の候補、でなければ文全体・予測）。窓の形: 0 = 無し、1 = ふだんの窓
// （IMECAND_SMALL_N 個ずつ）、2 = ふだんの窓で「→→→」を選んでいる、3 = 大きな窓（IMECAND_BIG_N 個ずつ・2 列）
#define IMECAND_SMALL_N 5
#define IMECAND_BIG_N 16
int imecand_view_count(void);
const char *imecand_view_item(int i);
int imecand_view_selected(void);
int imecand_view_select(int i);
int imecand_view_window(void);

// 描く先を差し替える（NULL = テキスト面）。SGX のプログラムの IME（sgx_ime.c、2026-11-15）
typedef struct {
    void (*put)(unsigned col, unsigned row, uint32_t cp, uint32_t attr);
    unsigned (*puts_clip)(unsigned col, unsigned row, const char *utf8,
                          unsigned max_cells, uint32_t attr);
    void (*frame)(unsigned x, unsigned y, unsigned w,
                  unsigned h); // 外周のセルに上・下・左・右の線の属性を足す
    unsigned (*rows)(void);
} imecand_out_t;
void imecand_set_out(const imecand_out_t *out);

#endif
