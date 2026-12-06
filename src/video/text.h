// テキストプレーン（グラフィック画面へのオーバーレイ）
//
// 半角 80 x 30 文字（8x16 セル）= 640x480 ドットで、グラフィック画面にちょうど重なる。
//
// ---- VRAM ----
//   テキストVRAM  : 1セル 2バイト（UCS-16）。全角は隣接2セル・4バイトを UCS-32 として使う。
//                   左セルが下位16bit、右セルが上位16bit（リトルエンディアンで u32 として読める並び）。
//                   BMP（U+FFFF 以下）の全角なら右セルは 0 になる。
//   アトリビュートVRAM: 1セル 4バイト（2026-10-10 に 2 から広げた）。下の TATTR_* を参照。
//
// ---- 描画 ----
//   フォント ROM はフラッシュ上にあり、読み出すと QMI を PSRAM と奪い合う。そのため
//   ライン合成では ROM を触らず、あらかじめ SRAM 上のグリフ面（1セル16バイト）へ展開しておく。
//   展開は text_refresh() が変更のあったセルだけ行う（メインループから、できれば VBLANK 中に呼ぶ）。
//   回転・ボールド・5 つの線・色反転は展開のときにグリフへ焼き込む（ライン合成の手間は増やさない）。ブリンクだけはライン合成で
#ifndef SGNANO_VIDEO_TEXT_H
#define SGNANO_VIDEO_TEXT_H

#include <stdbool.h>
#include <stdint.h>

#define TEXT_COLS 80u
#define TEXT_ROWS 30u
#define TEXT_CELL_W 8u
#define TEXT_CELL_H 16u

// ---- アトリビュート（32bit。2026-10-10 に 16 から広げた。下位 16 ビットは以前と同じ）----
#define TATTR_FG_MASK 0x000Fu // bit0-3 : 文字色（16色パレット）
#define TATTR_BG_SHIFT 4
#define TATTR_BG_MASK 0x00F0u // bit4-7 : 背景色
#define TATTR_RIGHT 0x0100u   // bit8   : 全角の右側セル
#define TATTR_FG_TRANS                                                         \
    0x0200u // bit9   : 文字色を透過（グラフィック画面を残す）
#define TATTR_BG_TRANS 0x0400u // bit10  : 背景色を透過
#define TATTR_REVERSE                                                          \
    0x0800u // bit11  : 色反転（文字と背景を入れ替える。透過も入れ替わる）
#define TATTR_BLINK                                                            \
    0x1000u // bit12  : ブリンク（1Hz: 0.5 秒点いて 0.5 秒消える。消えている間は空白と同じ）
#define TATTR_UNDER 0x2000u  // bit13  : アンダーライン（いちばん下の行）
#define TATTR_STRIKE 0x4000u // bit14  : 取り消し線（真ん中の行）
#define TATTR_OVER 0x8000u   // bit15  : アッパーライン（いちばん上の行）
#define TATTR_BOLD                                                             \
    0x00010000u // bit16 : ボールド（行を 1 ビット右へずらして OR。全角は 16 ビットの行のまま）
#define TATTR_ROT_SHIFT 17
#define TATTR_ROT_MASK                                                         \
    0x00060000u // bit17-18 : 回転（時計回り）。半角は 90 を 0、270 を 180 として扱う
#define TATTR_ROT90 0x00020000u
#define TATTR_ROT180 0x00040000u
#define TATTR_ROT270 0x00060000u
// 倍角（2026-10-10）。回転・ボールドを済ませた字形を 2 倍に広げ、そのどの部分をこのセルに出すかを位置の印で示す。
// 線（アッパー・取り消し・アンダー・左・右）と色反転は、広げたあとのこのセルの 8x16 に引く（線は 1 ドット）。
// 2026-10-29: 倍角のアッパー・アンダー・左・右ラインは、倍角文字全体の外周のセルにだけ引く
// （半角の文字セルごとには引かない）。取り消し線だけは今までどおりセルごと。
// text_put に TATTR_DH / TATTR_DW を付けて渡すと、要るセルを全部置き（半角の横倍角は 2 セル、全角は 4 セル、縦倍角は次の行にも）、
// 位置の印（下半分・右半分）と全角の右側（TATTR_RIGHT）を自動で付ける
#define TATTR_DH 0x00080000u       // bit19 : 縦倍角
#define TATTR_DW 0x00100000u       // bit20 : 横倍角
#define TATTR_DH_LOWER 0x00200000u // bit21 : 縦倍角の下半分（0 = 上半分）
#define TATTR_DW_RIGHT                                                         \
    0x00400000u // bit22 : 横倍角の右半分（0 = 左半分。全角は、その中の左右を TATTR_RIGHT で）
// 左ライン・右ライン（2026-10-27）。画面の左端・右端の列に 1 ドットで引く。回転しても画面の左・右のまま
// （アッパーライン等と同じ）。全角は文字全体の外側の端（左右のセルの内側には引かない）。
// 倍角では、倍角文字全体の外周だけに引く（各セルの内側には引かない。2026-10-29）。
// 縦倍角で上だけ / 下だけ取り消し線にしたいときは、text_put_raw で上半分 / 下半分のセルだけに TATTR_STRIKE を置く
// （text_put は同じ属性を倍角の全セルに置く）
#define TATTR_LEFT_LINE 0x00800000u  // bit23 : 左ライン（画面の左端）
#define TATTR_RIGHT_LINE 0x01000000u // bit24 : 右ライン（画面の右端）

// 文字色 fg・背景色 bg（0..15）からアトリビュートを作る。透過等は | で足す
#define TATTR(fg, bg)                                                          \
    ((uint32_t)(((fg) & 0x0Fu) | (((bg) & 0x0Fu) << TATTR_BG_SHIFT)))

// 何も描かないセル（文字なし・背景も透過）
#define TATTR_CLEAR (TATTR_BG_TRANS)

// ---- API（メインループから呼ぶ）----
void text_init(void);           // VRAM クリア + PC-98 パレット設定
void text_clear(uint32_t attr); // 全セルを空白（コード0）+ 指定アトリビュートに
void text_clear_row(
    unsigned row,
    uint32_t
        attr); // 1 行を空白に（下書き中は下書きを。2026-10-10、エディタが行ごとに描き直すため）
void text_enable(bool on); // 面が閉じていれば断る（表示しない）
// 面を開く/閉じる（SPEC_vram_alloc.md の P3。大きい面は約44KB をアリーナから、文字と属性は PSRAM から）。
// 成功なら NULL。閉じると中身は消える。表示中は閉じられない。text_init() は開いてから表示する
const char *text_open(void); // 30 行（ファイラーなど）
const char *
text_open_small(void); // 25 行・グリフ 19 行（mplay のモード 7。2026-11-10）
const char *text_close(void);
unsigned text_trim(
    void); // 字の無い行のグリフ（1,280 B ずつ）を SRAM へ返す。アプリ時間に（2026-11-13）
bool text_is_open(void);
bool text_is_small(void);
unsigned text_rows(void); // 開いている面の行数（閉じていれば 0）
bool text_enabled(void);

// 1文字置く。全角なら右隣のセルにも TATTR_RIGHT 付きで書き込む。戻り値は進んだセル数（1 か 2。横倍角なら 2 か 4）。
// 縦倍角なら次の行にも置く（行は進めない）。左・右ラインは画面の左端・右端。倍角は拡大後の各セルに 1 ドットで引く
// （文字全体で 1 本にするのはテキストストリームの層の仕事）
unsigned text_put(unsigned col, unsigned row, uint32_t cp, uint32_t attr);
// 1 セルをそのまま置く（code = セルの字のコード、attr はそのまま。全角は左が cp の下位 16 ビット・右が上位 16 ビットで TATTR_RIGHT。2026-10-16、Ruby の端末）
void text_put_raw(unsigned col, unsigned row, uint16_t code, uint32_t attr);
// 【2026-11-27】前もって描いたセル（起動バナーの「Ａ」）。text_render_char はテキスト面に触らず out へ描く（どのコアからでも。フォント ROM を読む）、
// text_put_rendered はそれを写して置く（アプリ時間。字形を写すだけなので、そろって同じフレームで替わる）
typedef struct {
    uint8_t dx, dy;
    uint16_t ch;
    uint32_t at;
    uint8_t g[TEXT_CELL_H];
} text_cell_img_t;
unsigned text_render_char(uint32_t cp, uint32_t attr, text_cell_img_t *out,
                          unsigned max);
void text_put_rendered(unsigned col, unsigned row, const text_cell_img_t *cells,
                       unsigned n);
// mask の行のグリフを今のうちに取り、mask を 0 にするまで text_trim で返さない（2026-11-27、起動バナー）。取れた行の数
unsigned text_keep_rows(uint32_t mask);
bool text_get_raw(
    unsigned col, unsigned row, uint16_t *code,
    uint32_t *attr); // 1 セルをそのまま読む（text_put_raw で戻せる形）
// UTF-8 文字列を置く。戻り値は進んだセル数
unsigned text_puts(unsigned col, unsigned row, const char *utf8, uint32_t attr);
// UTF-8 文字列を max_cells セルまで置く（全角が収まらなければそこで止める）。戻り値は進んだセル数。
// 文字の幅はフォント ROM で決まる（text_cell_width）。どちらもフラッシュを読むので、アプリ時間に呼ぶこと
unsigned text_puts_clip(unsigned col, unsigned row, const char *utf8,
                        unsigned max_cells, uint32_t attr);
unsigned text_cell_width(uint32_t cp);
// 幅（1 か 2）を呼び出し側が決めて置く（フォント ROM を引かないので速い）。戻り値は進んだセル数
unsigned text_put_w(unsigned col, unsigned row, uint32_t cp, uint32_t attr,
                    unsigned width);
// 下書き: begin から end までの書き込み（text_clear・text_put など）は work に貯め、end で VRAM と比べて違うセルだけを
// 書き換える（展開の対象を減らす）。work は TEXT_COLS * TEXT_ROWS * 6 バイト（文字 2 + 属性 4）
#define TEXT_COMPOSE_BYTES (TEXT_COLS * TEXT_ROWS * 6u)
void text_compose_begin(void *work);
void text_compose_end(void);
void text_compose_drop(
    const void
        *work); // 下書きの置き場を返す前に、その下書きをやめる（2026-11-07）

// 変更のあったセルのグリフをフォント ROM から SRAM のグリフ面へ展開する。
// フラッシュを読むので、描画中に呼ぶと PSRAM と QMI を奪い合う。アプリ時間に呼ぶこと。
// max_cells に展開する最大セル数を渡す（0 = 制限なし）。戻り値は実際に展開したセル数。
unsigned text_refresh(unsigned max_cells);

// 同上。1セル展開するごとに should_stop() を確認し、true を返したらそこで止める
// （描画が始まったら QMI の奪い合いを避けて中断するため）。should_stop は NULL 可。
unsigned text_refresh_until(unsigned max_cells, bool (*should_stop)(void));

// 1フレームあたりに展開するセル数の上限（video_start_frame() が使う）。
// 【2026-10-05】64 -> 全セル。1セル約 1.3µs なので、アプリ時間の残りを見て止める（video.c の refresh_stop）
#define TEXT_REFRESH_MAX_CELLS (TEXT_COLS * TEXT_ROWS)

// 16色パレット（PC-98 準拠）。色は RGB() マクロで作ったネイティブ形式
void text_set_palette(unsigned index, uint16_t native_color);
uint16_t text_get_palette(unsigned index);

// ---- ライン合成（VGA のコピー割り込みから呼ぶ。SRAM のみ参照）----
// dst は1ライン分（640画素、ネイティブ16bit）、y は表示ライン 0..479
void text_overlay_line(uint16_t *dst, unsigned y);

void text_print_info(void);

#endif
