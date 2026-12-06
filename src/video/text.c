// テキスト面の VRAM・グリフ展開・ライン合成（video/text.h）。
// フォント ROM はフラッシュにあり QMI を PSRAM と奪い合うため、ライン合成の熱い経路では
// ROM を触らない。text_refresh() が変更されたセルだけを SRAM のグリフ面へ展開し、
// 回転・ボールド・5 種の線・色反転はそのときにグリフへ焼き込む。ブリンクだけは合成時に行う。
// 属性は 32 ビット（2026-10-10）。関連: docs/notes/video.md。
#include "video/text.h"
#include "video/font.h"
#include "video/vga.h"

#include "mem/vmem.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "pico/time.h"

// ---- VRAM とグリフ面 ----
// 【2026-10-03】**面として開いたときだけアリーナから取る**（SPEC_vram_alloc.md の P3、約50KB）。
// 4つの配列を1つの構造体にまとめて1回で取る。使う側の書き方を変えないよう、名前はマクロで置き換える。
// 閉じているあいだ（tm == NULL）は、書き込みも展開も何もしない。
// 熱い経路（text_overlay_line）は enabled のときしか読まず、enabled は開いているときしか立たない。
// 閉じるのはアプリ時間（描画が止まっている間）だけなので、描画中に領域が消えることはない。
// 【2026-10-10】属性を 32 ビットに広げた（+4.8KB）。代わりに「再展開が必要」の印を 1 セル 1 ビットにした（2.4KB -> 300B）
// 【2026-11-10】mplay 用の小さい面（モード 7、25 行・グリフ 19 行）を足した。大きい面は従来どおり 30 行。
//   - 文字コード（ch）と 32bit 属性（at）は PSRAM。アプリ時間にしか触らない。
//   - 表示のホットパス（text_overlay_line）は SRAM の rat（下位 13bit だけの省略属性）とグリフだけを見る。
//   - グリフは行ごとに遅延して、面を開くときに取っておいたプールから配る（表示中にアリーナを触らない）。
// 【2026-11-13】プールをやめ、字のある行だけがアリーナの上の端から 1,280 B ずつ取る（SRAM 不足 #78、ユーザー判断）。30 行ぶん 38.4KB を
//   いつも持っていたので、モード 3〜6 で数行しか使わないプログラムでもローレゾ面と VGM の合成が SRAM に載らなかった。取る・返すのは
//   アプリ時間だけ（展開は video_start_frame、返すのは text_trim）なので、描画（text_overlay_line が glyph[row] を読む）とはぶつからない。
//   取る前に空きの最大を見て、足りなければ字の無い行を返す。それでも無ければ取らない（VGM の合成の区画を借りない。その行は次の機会に）
#define TEXT_ROWS_SMALL 25u
#define TEXT_GLYPH_ROWS_SMALL                                                  \
    19u // mplay が使う行は最大 18（通常 5 + F1 の 15 の和）

typedef struct {
    unsigned rows;       // 25（小） or 30（大）
    unsigned glyph_rows; // グリフの行の上限（小さい面は 19）
    unsigned glyph_used; // いま持っているグリフの行の数
    bool small;
    uint16_t (*ch)[TEXT_COLS];        // UCS-16（PSRAM）
    uint32_t (*at)[TEXT_COLS];        // アトリビュート 32bit（PSRAM）
    uint16_t (*rat)[TEXT_COLS];       // 表示用の省略属性（SRAM。下位 13bit）
    uint8_t (*dirty)[TEXT_COLS / 8u]; // 1 = 再展開が必要（SRAM）
    uint8_t *gptr
        [TEXT_ROWS]; // 行 -> その行のグリフ 1280 B（SRAM のアリーナ。NULL = まだ無い）
} text_mem_t;
static text_mem_t *tm;
#define vram_ch (tm->ch)
#define vram_at (tm->at)
#define vram_rat (tm->rat)
#define glyph (tm->gptr)
static inline bool is_dirty(unsigned r, unsigned c) {
    return (((tm->dirty[r][(c >> 3)] >> (c & 7u)) & 1u));
}
static inline void set_dirty_bit(unsigned r, unsigned c, bool on) {
    if (on)
        tm->dirty[r][(c >> 3)] |= (uint8_t)(1u << (c & 7u));
    else
        tm->dirty[r][(c >> 3)] &= (uint8_t)(~(1u << (c & 7u)));
}
// 表示にグリフのビットが要るセルか（コード 0 でも全角の右側・線・反転は要る）
static inline bool cell_needs_glyph(uint16_t c, uint32_t a) {
    return ((
        (c != 0u) ||
        ((a & ((((((TATTR_RIGHT | TATTR_REVERSE) | TATTR_OVER) | TATTR_STRIKE) |
                 TATTR_UNDER) |
                TATTR_LEFT_LINE) |
               TATTR_RIGHT_LINE)) != 0u)));
}
static inline void mark_dirty(unsigned row, unsigned col);
static uint8_t
    dirty_row[TEXT_ROWS]; // 行ごとの未展開セル数（0 の行は走査を飛ばす）
static uint16_t palette[16];
static bool enabled;
static unsigned dirty_scan_row; // text_refresh の走査を始める行
static unsigned dirty_count;    // 未展開セル数（0 なら走査を省ける）
static volatile bool
    blink_off; // ブリンクの消えている半周期（text_refresh_until が 1 フレームに 1 回決める）

// PC-98（アナログ16色）の既定パレットに合わせる。値は各成分 0..15。
// 下位8色は各成分 7（暗）、上位8色は 15（明）。色の並びは PC-98 のデジタル8色に準じる。
static const uint8_t pc98_rgb[16][3] = {
    {0, 0, 0},    //  0 黒
    {0, 0, 7},    //  1 青
    {7, 0, 0},    //  2 赤
    {7, 0, 7},    //  3 紫
    {0, 7, 0},    //  4 緑
    {0, 7, 7},    //  5 水
    {7, 7, 0},    //  6 黄
    {7, 7, 7},    //  7 白（灰）
    {0, 0, 0},    //  8 黒（明側）
    {0, 0, 15},   //  9 明青
    {15, 0, 0},   // 10 明赤
    {15, 0, 15},  // 11 明紫
    {0, 15, 0},   // 12 明緑
    {0, 15, 15},  // 13 明水
    {15, 15, 0},  // 14 明黄
    {15, 15, 15}, // 15 明白
};

void text_set_palette(unsigned index, uint16_t native_color) {
    if ((index < 16))
        palette[index] = native_color;
}
uint16_t text_get_palette(unsigned index) {
    return (((index < 16) ? palette[index] : 0));
}

void text_enable(bool on) {
    if ((on && (!tm))) {
        printf("[text] the text plane is not open\n");
        return;
    }
    enabled = on;
}
bool text_enabled(void) {
    return enabled;
}
bool text_is_open(void) {
    return ((tm != NULL));
}

// ---- 下書き（2026-10-05）: 画面全体を描き直すとき、変わったセルだけを展開の対象にする ----
// 下書きの間の書き込みは sh_ch / sh_at に貯め、終わりに VRAM と比べて違うセルだけを書く
// （消してから描き直すと、同じ値に戻ったセルまで「書き換えた」になり、展開が1フレーム 64 セルなので遅い）
static uint16_t (*sh_ch)[TEXT_COLS];
static uint32_t (*sh_at)[TEXT_COLS];
void text_compose_begin(void *work) {
    if (((!tm) || (!work)))
        return;
    sh_at = (uint32_t (*)[TEXT_COLS])
        work; // 属性（4 バイト）を先に置いて整列をそろえる
    sh_ch =
        (uint16_t (*)[TEXT_COLS])((uint32_t *)work + (TEXT_COLS * TEXT_ROWS));
    for (unsigned r = 0; (r < tm->rows); (r++))
        for (unsigned c = 0; (c < TEXT_COLS); (c++)) {
            sh_ch[r][c] = vram_ch[r][c];
            sh_at[r][c] = vram_at[r][c];
        }
}
// 下書きの置き場を返す前に（2026-11-07）: いまの下書きがその置き場なら下書きをやめ、以後の書き込みを VRAM へ戻す。
// ファイラーはタスクで描くので、描いている途中（begin と end の間）にアプリのタスクが置き場を返すことがある。
// 外さないと sh_ch / sh_at が返した PSRAM を指したまま書き込みが続き、そこに取られたもの（曲の写し）を壊した
void text_compose_drop(const void *work) {
    if ((work && ((const void *)sh_at == work))) {
        sh_ch = NULL;
        sh_at = NULL;
    }
}
static void put_cell(unsigned row, unsigned col, uint16_t ch, uint32_t at);
void text_compose_end(void) {
    uint16_t (*ch)[TEXT_COLS] = sh_ch;
    uint32_t (*at)[TEXT_COLS] = sh_at;
    sh_ch = NULL;
    sh_at = NULL;
    if ((!ch))
        return;
    for (unsigned r = 0; (r < tm->rows); (r++))
        for (unsigned c = 0; (c < TEXT_COLS); (c++))
            put_cell(r, c, ch[r][c], at[r][c]);
}

static size_t glyph_starve = SIZE_MAX; // 下の glyph_take の説明
static bool
    glyph_pass_fail; // この展開の回で、もう取れなかった（2026-11-13: 回の残りのセルで取り直さない）
void text_clear(uint32_t attr) {
    if ((!tm))
        return;
    glyph_starve =
        SIZE_MAX; // 字が減る: グリフの行を取り直してよい（2026-11-13）
    if (sh_ch) {  // 下書き中
        for (unsigned r = 0; (r < tm->rows); (r++))
            for (unsigned c = 0; (c < TEXT_COLS); (c++)) {
                sh_ch[r][c] = 0;
                sh_at[r][c] = attr;
            }
        return;
    }
    const uint16_t ratv = (uint16_t)(attr & 0x1FFFu);
    for (unsigned r = 0; (r < tm->rows); (r++)) {
        for (unsigned c = 0; (c < TEXT_COLS); (c++)) {
            vram_ch[r][c] = 0;
            vram_at[r][c] = attr;
            vram_rat[r][c] = ratv;
        }
        if (glyph[r])
            memset(glyph[r], 0,
                   (TEXT_COLS *
                    TEXT_CELL_H)); // 表示中でも中身を消すだけ（領域は返さない）
        dirty_row[r] = 0;
        memset(tm->dirty[r], 0, (TEXT_COLS / 8u));
    }
    dirty_count = 0;
    dirty_scan_row = 0;
    // めったにないが、線・反転などを付けた「空白」はグリフを作り直す
    if (cell_needs_glyph(0, attr))
        for (unsigned r = 0; (r < tm->rows); (r++))
            for (unsigned c = 0; (c < TEXT_COLS); (c++))
                mark_dirty(r, c);
}

// 1 行を空白に（2026-10-10）。アプリ時間にだけ呼ぶのでフラッシュに置く（TEXT_COLD は下で定義するので同じ印をここで書く）
__attribute__((section(".text.flashcold.text"), noinline)) void
text_clear_row(unsigned row, uint32_t attr) {
    if (((!tm) || (row >= tm->rows)))
        return;
    glyph_starve =
        SIZE_MAX; // 字が減る: グリフの行を取り直してよい（2026-11-13）
    if (sh_ch) {
        for (unsigned c = 0; (c < TEXT_COLS); (c++)) {
            sh_ch[row][c] = 0;
            sh_at[row][c] = attr;
        }
        return;
    }
    for (unsigned c = 0; (c < TEXT_COLS); (c++))
        put_cell(row, c, 0, attr);
}

// 行 r に字（グリフの要るセル）が無いか
static bool row_blank(unsigned r) {
    for (unsigned c = 0; (c < TEXT_COLS); (c++))
        if (cell_needs_glyph(vram_ch[r][c], vram_at[r][c]))
            return false;
    return true;
}
static void glyph_drop(unsigned r) {
    uint8_t *p = glyph[r];
    if ((!p))
        return;
    glyph[r] = NULL; // 先に描画から外す（アプリ時間 = 描画の合間に呼ぶ）
    vmem_free(p);
    if (tm->glyph_used)
        tm->glyph_used--;
}
// 字の無い行のグリフを返す（2026-11-13）。返した数。アプリ時間に呼ぶ（ローレゾ面を開く前・SRAM が足りないとき）
static uint32_t
    keep_rows; // text_keep_rows で取り置いた行（字が無くても text_trim が返さない）
unsigned text_trim(void) {
    if ((!tm))
        return 0;
    unsigned n = 0;
    for (unsigned r = 0; (r < tm->rows); (r++))
        if ((((glyph[r] && (dirty_row[r] == 0u)) &&
              (!((r < 32u) && ((keep_rows >> r) & 1u)))) &&
             row_blank(r))) {
            glyph_drop(r);
            n++;
        }
    return n;
}
#define GLYPH_ROW_BYTES (TEXT_COLS * TEXT_CELL_H)
// 取れなかったときのアリーナの空きの合計（SIZE_MAX = 取れなかったことは無い）。空きが増えるか、テキストを消すまで取りに行かない
// （2026-11-13: 取れないたびにセルごとに text_trim（30 行 x 80 桁を PSRAM から読む）をやり直し、アプリ時間を 2 秒はみ出して
// USB のタスクが回れず、負荷試験の書き込みが打ち切られた）
static uint8_t *glyph_take(unsigned row);
// 【2026-11-27】mask の行のグリフを今のうちに取り、mask を 0 にするまで text_trim で返さない（起動バナー: ローレゾ面（83KB）を
// 開くより先に、バナーが使う行を取っておく。後から取ろうとして SRAM が足りず、免責の後ろの行が出なかった）。取れた行の数
unsigned text_keep_rows(uint32_t mask) {
    keep_rows = mask;
    if ((!tm))
        return 0;
    unsigned n = 0;
    glyph_starve = SIZE_MAX;
    for (unsigned r = 0; ((r < tm->rows) && (r < 32u)); (r++)) {
        if ((!((mask >> r) & 1u)))
            continue;
        if (glyph[r]) {
            n++;
            continue;
        }
        // glyph_take は「最大の空き」を見て先に断る（VGM の合成の貸せる区画を借りないため）。取り置きは起動バナーの間だけで、
        // バナーの終わりに text_trim で返す（返すと区画は貸せる状態に戻る）ので、vmem_alloc に任せて区画も借りてよい
        if ((tm->glyph_used >= tm->glyph_rows))
            break;
        uint8_t *p =
            vmem_alloc(GLYPH_ROW_BYTES, 4, VMEM_PLANE_HIGH, "text glyph row");
        if ((!p))
            break;
        memset(p, 0, GLYPH_ROW_BYTES);
        glyph[r] = p;
        tm->glyph_used++;
        n++;
    }
    return n;
}

// グリフの行を取る（アプリ時間。展開から）。取れなければ NULL（セルは未展開の印のまま残り、次の機会に）
static uint8_t *glyph_take(unsigned row) {
    if (((!tm) || (row >= tm->rows)))
        return NULL;
    if (glyph[row])
        return glyph[row];
    if (glyph_pass_fail)
        return NULL; // この回はもう取れなかった
    if ((glyph_starve != SIZE_MAX)) {
        if ((vmem_free_total() < (glyph_starve + GLYPH_ROW_BYTES)))
            return NULL; // 1 行ぶん増えるまで
        glyph_starve = SIZE_MAX;
    }
    if (((tm->glyph_used >= tm->glyph_rows) && (!text_trim()))) {
        glyph_pass_fail = true;
        return NULL;
    }
    if ((vmem_free_largest() <
         (GLYPH_ROW_BYTES +
          8u))) { // 足りない: 字の無い行を返してから。貸せる区画（VGM）は借りない
        (void)text_trim();
        if ((vmem_free_largest() < (GLYPH_ROW_BYTES + 8u))) {
            static bool logged;
            if ((!logged)) {
                logged = true;
                printf("[text] no SRAM for a glyph row (rows %u)\n",
                       tm->glyph_used);
            }
            glyph_starve = vmem_free_total();
            glyph_pass_fail = true;
            return NULL;
        }
    }
    uint8_t *p =
        vmem_alloc(GLYPH_ROW_BYTES, 4, VMEM_PLANE_HIGH, "text glyph row");
    if ((!p)) {
        glyph_starve = vmem_free_total();
        glyph_pass_fail = true;
        return NULL;
    }
    memset(p, 0, GLYPH_ROW_BYTES);
    glyph[row] = p;
    tm->glyph_used++;
    return p;
}

#ifdef SGNANO_HOST_TEST
#define text_pmem_alloc vmem_alloc
#define text_pmem_free vmem_free
#else
#define text_pmem_alloc pmem_alloc
#define text_pmem_free pmem_free
#endif

static const char *text_open_layout(bool small) {
    if (tm)
        return NULL;
    const unsigned rows = ((small ? TEXT_ROWS_SMALL : TEXT_ROWS));
    const unsigned grows = ((small ? TEXT_GLYPH_ROWS_SMALL : rows));
    const size_t rat_bytes = ((((size_t)rows * TEXT_COLS) * sizeof(uint16_t)));
    const size_t dirty_bytes = (((size_t)rows * (TEXT_COLS / 8u)));
    const size_t need = ((((sizeof(text_mem_t) + rat_bytes) + dirty_bytes) +
                          64u)); // グリフは行ごとに後で（glyph_take）
    // 上の端から（2026-11-13）: アリーナの下の端には VGM の合成のオーバーレイの区画（本体・OPL）がある。テキスト面を上に置くと、OPL の区画が
    // ふだんの空き（ファイラーの一覧の跡）と隣り合い、足りないとき OPL の区画だけを貸して埋められる（モード 3〜6 と VGM を同時に）
    text_mem_t *m = vmem_alloc(need, 32, VMEM_PLANE_HIGH,
                               (small ? "text plane small" : "text plane"));
    if ((!m))
        return "not enough memory for the text plane";
    memset(m, 0, sizeof *m);
    uintptr_t p = (((uintptr_t)m + sizeof *m));
    p = (((p + 3u) & (~(uintptr_t)3u)));
    m->rat = (uint16_t (*)[TEXT_COLS])p;
    p += rat_bytes;
    m->dirty = (uint8_t (*)[TEXT_COLS / 8u]) p;

    const size_t at_bytes = ((((size_t)rows * TEXT_COLS) * sizeof(uint32_t)));
    const size_t ch_bytes = ((((size_t)rows * TEXT_COLS) * sizeof(uint16_t)));
    (void)ch_bytes;
    // 【2026-11-26】text chars (PSRAM) を起動時確保の最末尾プールで使い回す（再オープン時に空き PSRAM の中間へ入り断片化するのを防ぐ）
    static void *text_chars_pool = NULL;
    if ((!text_chars_pool)) {
        const size_t max_bytes = ((((size_t)TEXT_ROWS * TEXT_COLS) *
                                   (sizeof(uint32_t) + sizeof(uint16_t))));
        text_chars_pool = text_pmem_alloc(max_bytes, 32, VMEM_PLANE_HIGH,
                                          "text chars (PSRAM)");
    }
    void *pm = text_chars_pool;
    if ((!pm)) {
        vmem_free(m);
        return "not enough PSRAM for the text plane";
    }
    m->at = (uint32_t (*)[TEXT_COLS])pm;
    m->ch = (uint16_t (*)[TEXT_COLS])((uint8_t *)pm + at_bytes);
    m->rows = rows;
    m->glyph_rows = grows;
    m->small = small;
    tm = m;
    dirty_count = 0;
    dirty_scan_row = 0;
    for (unsigned r = 0; (r < TEXT_ROWS); (r++)) {
        dirty_row[r] = 0;
        m->gptr[r] = NULL;
    }
#ifndef SGNANO_HOST_TEST
    printf(
        "[text] %s plane: %u rows, glyph rows up to %u (SRAM %u B + %u B per row with text), chars %u B in PSRAM\n",
        (small ? "small" : "30-row"), rows, grows, (unsigned)need,
        (unsigned)GLYPH_ROW_BYTES, (unsigned)(at_bytes + ch_bytes));
#endif
    text_clear(TATTR_CLEAR);
    return NULL;
}

// 面を開く（30 行）。中身は空白・透過で、表示はまだしない（text_enable で出す）
const char *text_open(void) {
    return text_open_layout(false);
}
// mplay 用の小さい面（25 行・グリフ 19 行。モード 7）
const char *text_open_small(void) {
    return text_open_layout(true);
}
bool text_is_small(void) {
    return ((tm && tm->small));
}
unsigned text_rows(void) {
    return ((tm ? tm->rows : 0u));
}

// 面を閉じる（中身は消える）。表示中なら断る
const char *text_close(void) {
    if ((!tm))
        return NULL;
    if (enabled)
        return "the text plane is shown (turn it off first)";
    for (unsigned r = 0; (r < tm->rows); (r++))
        glyph_drop(r);
    // text chars (PSRAM) プールは最末尾に常駐させ、再オープン時の PSRAM 中間断片化を防ぐ
    vmem_free(tm);
    tm = NULL;
    dirty_count = 0;
    return NULL;
}

void text_init(void) {
    for (unsigned i = 0; (i < 16); (i++)) {
        // PC-98 の 0..15 を、こちらの 0..31 の各成分へ伸ばす
        const unsigned rr = (((pc98_rgb[i][0] * 31u) / 15u));
        const unsigned gg = (((pc98_rgb[i][1] * 31u) / 15u));
        const unsigned bb = (((pc98_rgb[i][2] * 31u) / 15u));
        palette[i] = RGB(rr, gg, bb);
    }
    const char *e = text_open();
    if (e) {
        printf("[text] %s\n", e);
        return;
    }
    enabled = true;
}

// ---- 文字の書き込み ----
// 1セルぶん書き込み、内容が変わったときだけ再展開の印をつける。
// 同じ内容の書き込みで印をつけると、毎フレーム同じ文字を置くアプリで無駄にフラッシュを読むことになる。
static inline void mark_dirty(unsigned row, unsigned col) {
    if ((((!tm) || (row >= tm->rows)) || (col >= TEXT_COLS)))
        return;
    if ((!is_dirty(row, col))) {
        set_dirty_bit(row, col, true);
        dirty_row[row]++;
        dirty_count++;
    }
}

// 展開しない（呼ぶ所が多く、展開すると SRAM のコードが 1KB 以上増えた。2026-10-10）
static void __attribute__((noinline)) put_cell(unsigned row, unsigned col,
                                               uint16_t ch, uint32_t at) {
    if ((((!tm) || (row >= tm->rows)) || (col >= TEXT_COLS)))
        return;
    if (sh_ch) {
        sh_ch[row][col] = ch;
        sh_at[row][col] = at;
        return;
    } // 下書き中
    if (((vram_ch[row][col] == ch) && (vram_at[row][col] == at)))
        return;
    const bool was_right = (((vram_at[row][col] & TATTR_RIGHT) != 0));
    vram_ch[row][col] = ch;
    vram_at[row][col] = at;
    vram_rat[row][col] = (uint16_t)(at & 0x1FFFu);
    if ((!cell_needs_glyph(
            ch, at))) { // 空白はグリフの行を取らず、そのセルだけ 0 にする
        if (is_dirty(row, col)) {
            set_dirty_bit(row, col, false);
            dirty_row[row]--;
            dirty_count--;
        }
        if (glyph[row])
            memset((glyph[row] + ((size_t)col * TEXT_CELL_H)), 0, TEXT_CELL_H);
    } else {
        mark_dirty(row, col);
    }
    // 【2026-10-05】全角は左右のセルの組で1文字。字形は組の両方のコードから作る（expand_cell）ので、片方が変われば
    // もう片方も展開し直す。BMP の全角の右側は（0, 属性 | RIGHT）でどの文字でも同じなので、左だけが別の全角に変わると
    // 右に印が付かず、前の文字の右半分が残った（テキストビュアーで Shift_JIS の文をスクロールして崩れた）
    if ((((col + 1) < TEXT_COLS) && (vram_at[row][(col + 1)] & TATTR_RIGHT)))
        mark_dirty(row, (col + 1));
    if (((col > 0) && (was_right || (at & TATTR_RIGHT))))
        mark_dirty(row, (col - 1));
}

// 倍角の文字を置く（2026-10-10）: 横は 1 文字の幅（半角 1、全角 2）の 2 倍、縦倍角なら次の行にも。位置の印と全角の右側を付ける
// フラッシュに置く（倍角を置くのはアプリ時間か、FB を出さないテスト用アプリだけ。SRAM が 420 B 増えたため）
__attribute__((section(".text.flashcold.text"), noinline)) static unsigned
put_doubled(unsigned col, unsigned row, uint32_t cp, uint32_t attr, bool half) {
    const unsigned w = ((half ? 1u : 2u)),
                   wc = (((attr & TATTR_DW) ? (2u * w) : w)),
                   hr = (((attr & TATTR_DH) ? 2u : 1u));
    const uint32_t base = ((
        attr & (~(uint32_t)((TATTR_RIGHT | TATTR_DH_LOWER) | TATTR_DW_RIGHT))));
    unsigned used = 0;
    for (unsigned k = 0; ((k < wc) && ((col + k) < TEXT_COLS)); (k++)) {
        const bool r = (((!half) && (k & 1u)));
        for (unsigned v = 0; ((v < hr) && ((row + v) < tm->rows)); (v++))
            put_cell(
                (row + v), (col + k),
                (uint16_t)(r ? (cp >> 16) : (cp & 0xFFFFu)),
                (((base | (r ? TATTR_RIGHT : 0u)) | (v ? TATTR_DH_LOWER : 0u)) |
                 (((attr & TATTR_DW) && (k >= w)) ? TATTR_DW_RIGHT : 0u)));
        used++;
    }
    return used;
}

// 1 セルをそのまま置く（字のコードと属性。全角の右側・倍角の位置の印は呼び手が付けたまま）。Ruby の端末がセルの写しを描くため（2026-10-16）
__attribute__((section(".text.flashcold.text"), noinline)) void
text_put_raw(unsigned col, unsigned row, uint16_t code, uint32_t attr) {
    if ((((!tm) || (col >= TEXT_COLS)) || (row >= tm->rows)))
        return;
    put_cell(row, col, code, attr);
}

// 1 セルをそのまま読む（2026-10-23、ファイラーの画面の写しが窓の下を戻すため）。下書き中は下書きを
__attribute__((section(".text.flashcold.text"), noinline)) bool
text_get_raw(unsigned col, unsigned row, uint16_t *code, uint32_t *attr) {
    if ((((!tm) || (col >= TEXT_COLS)) || (row >= tm->rows)))
        return false;
    if (sh_ch) {
        *code = sh_ch[row][col];
        *attr = sh_at[row][col];
    } else {
        *code = vram_ch[row][col];
        *attr = vram_at[row][col];
    }
    return true;
}

// 異体字セレクタ（IVS/SVS）。テキスト面は 1 セル 1 コードなので、基底字のセルに付ける
// ことはできない。選択子は表示しない（基底字の既定字形のまま）。
static bool text_is_vs(uint32_t cp) {
    return ((((cp >= 0xFE00u) && (cp <= 0xFE0Fu))) ||
            (((cp >= 0xE0100u) && (cp <= 0xE01EFu))));
}

unsigned text_put(unsigned col, unsigned row, uint32_t cp, uint32_t attr) {
    if ((((!tm) || (col >= TEXT_COLS)) || (row >= tm->rows)))
        return 0;
    if (text_is_vs(cp))
        return 0;

    const bool half = font_is_half(
        cp); // グリフの半角/全角のフラグ（ASCII は ROM を引かずに半角）
    if ((attr & (TATTR_DH | TATTR_DW)))
        return put_doubled(col, row, cp, attr, half);

    put_cell(row, col, (uint16_t)(cp & 0xFFFFu),
             (attr & (~(uint32_t)TATTR_RIGHT)));
    if (half)
        return 1;

    if (((col + 1) >= TEXT_COLS))
        return 1; // 右端で全角は置けない（左半分だけ残る）
    put_cell(row, (col + 1), (uint16_t)(cp >> 16), (attr | TATTR_RIGHT));
    return 2;
}

// 幅（1 か 2）を呼び出し側が決めて置く（フォント ROM を引かない。テキストビュアーが1画面ぶんを速く置くため、2026-10-05）。
// 幅は text_cell_width() で決めたものを渡すこと（索引の折り返しと置く幅が食い違わないよう）
unsigned text_put_w(unsigned col, unsigned row, uint32_t cp, uint32_t attr,
                    unsigned width) {
    if ((((!tm) || (col >= TEXT_COLS)) || (row >= tm->rows)))
        return 0;
    if ((attr & (TATTR_DH | TATTR_DW)))
        return put_doubled(col, row, cp, attr, (width < 2u));
    put_cell(row, col, (uint16_t)(cp & 0xFFFFu),
             (attr & (~(uint32_t)TATTR_RIGHT)));
    if (((width < 2u) || ((col + 1) >= TEXT_COLS)))
        return 1;
    put_cell(row, (col + 1), (uint16_t)(cp >> 16), (attr | TATTR_RIGHT));
    return 2;
}

// 文字の幅（セル数 1 か 2）。フォント ROM を引くのでアプリ時間に呼ぶ（2026-10-05）
unsigned text_cell_width(uint32_t cp) {
    if (text_is_vs(cp))
        return 0; // 異体字セレクタはセルを取らない
    return ((font_is_half(cp) ? 1u : 2u));
}

// UTF-8 を1文字ぶん取り出す。戻り値は進んだバイト数（0 = 終端）
static unsigned utf8_next(const char *s, uint32_t *cp) {
    const uint8_t *p = (const uint8_t *)s;
    if ((!p[0]))
        return 0;
    if ((p[0] < 0x80)) {
        *cp = p[0];
        return 1;
    }
    if ((((p[0] & 0xE0) == 0xC0) && ((p[1] & 0xC0) == 0x80))) {
        *cp = ((((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F)));
        return 2;
    }
    if (((((p[0] & 0xF0) == 0xE0) && ((p[1] & 0xC0) == 0x80)) &&
         ((p[2] & 0xC0) == 0x80))) {
        *cp = ((
            (((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6)) |
            (p[2] & 0x3F)));
        return 3;
    }
    if ((((((p[0] & 0xF8) == 0xF0) && ((p[1] & 0xC0) == 0x80)) &&
          ((p[2] & 0xC0) == 0x80)) &&
         ((p[3] & 0xC0) == 0x80))) {
        *cp = ((((((uint32_t)(p[0] & 0x07) << 18) |
                  ((uint32_t)(p[1] & 0x3F) << 12)) |
                 ((uint32_t)(p[2] & 0x3F) << 6)) |
                (p[3] & 0x3F)));
        return 4;
    }
    *cp = 0xFFFD; // 不正な並びは置換文字にする
    return 1;
}

// UTF-8 文字列を max_cells セルまで置く（全角が収まらなければそこで止める）。戻り値は進んだセル数（2026-10-05）
unsigned text_puts_clip(unsigned col, unsigned row, const char *utf8,
                        unsigned max_cells, uint32_t attr) {
    unsigned used = 0;
    for (;;) {
        uint32_t cp;
        const unsigned n = utf8_next(utf8, (&cp));
        if ((!n))
            break;
        if (text_is_vs(cp)) {
            utf8 += n;
            continue;
        }
        const unsigned w =
            ((text_cell_width(cp) * ((attr & TATTR_DW) ? 2u : 1u)));
        if ((((used + w) > max_cells) || (((col + used) + w) > TEXT_COLS)))
            break;
        used += text_put((col + used), row, cp, attr);
        utf8 += n;
    }
    return used;
}

unsigned text_puts(unsigned col, unsigned row, const char *utf8,
                   uint32_t attr) {
    unsigned start = col;
    uint32_t cp;
    unsigned n;
    while (((n = utf8_next(utf8, (&cp))) != 0)) {
        utf8 += n;
        if ((col >= TEXT_COLS))
            break;
        if (text_is_vs(cp))
            continue;
        col += text_put(col, row, cp, attr);
    }
    return ((col - start));
}

// ---- グリフ面への展開（フラッシュを読む。メインループから呼ぶ）----
// 【2026-10-27】倍角の線は、2 倍に広げたあとのこのセルに引く（1 ドット。倍にしても太くならない）。倍角でないときは
// 全角の左右のセルが、それぞれ自分の 8 ドットに引く（左ラインは左のセル、右ラインは右のセル）
// 【2026-10-10】属性の回転・ボールド・線・反転をここで焼き込む。手順:
//   1. 字形を 16 ビット幅の 16 行で用意する（半角は上位 8 ビット）。コード 0・読めない字は空白
//   2. 回転（時計回り）。全角は 16x16 で回し、半角は 90 を 0、270 を 180 とする（180 は上下左右を入れ替え）
//   3. ボールド: 各行に「1 ビット右へずらしたもの」を OR（全角は 16 ビットの行のまま。左のセルの端の点が右のセルへ渡る）
//   4. このセルの 8 ビットを取り出す（全角の左は上位、右は下位）。倍角なら 2 倍に広げてから、
//      アッパーライン（行 0）・取り消し線（行 8）・アンダーライン（行 15）・左ライン（列 0）・右ライン（列 7）を引く
//   5. 色反転: 全ビットを反転（文字色と背景色の塗り分けが入れ替わる。透過も入れ替わる）
// 全角の 2 セルは、それぞれ同じ字形と属性から自分の半分を作る（属性は左右で同じものを置く: text_put）
// 展開まわりはフラッシュに置く（フォント ROM を読むのでもともとアプリ時間にだけ動く。回転の処理で SRAM が約 3KB 増えたため）
#define TEXT_COLD __attribute__((section(".text.flashcold.text"), noinline))
TEXT_COLD static uint16_t rev16(uint16_t x) {
    x = (uint16_t)(((x & 0x5555u) << 1) | ((x >> 1) & 0x5555u));
    x = (uint16_t)(((x & 0x3333u) << 2) | ((x >> 2) & 0x3333u));
    x = (uint16_t)(((x & 0x0F0Fu) << 4) | ((x >> 4) & 0x0F0Fu));
    return (uint16_t)((x << 8) | (x >> 8));
}

// 16x16 の字形 rows（各行の bit15 が左端）を、時計回りに rot x 90 度回す
TEXT_COLD static void rotate16(uint16_t *rows, unsigned rot) {
    uint16_t t[16];
    if ((rot == 2u)) {
        for (unsigned y = 0; (y < 16u); (y++))
            t[y] = rev16(rows[(15u - y)]);
    } else {
        for (unsigned y = 0; (y < 16u); (y++))
            t[y] = 0;
        for (unsigned y = 0; (y < 16u); (y++))
            for (unsigned x = 0; (x < 16u); (x++)) {
                // 時計回り 90: 新しい (x, y) = 元の (y, 15 - x)。270: 新しい (x, y) = 元の (15 - y, x)
                const unsigned sx = (((rot == 1u) ? y : (15u - y))),
                               sy = (((rot == 1u) ? (15u - x) : x));
                if ((rows[sy] & (0x8000u >> sx)))
                    t[y] |= (uint16_t)(0x8000u >> x);
            }
    }
    for (unsigned y = 0; (y < 16u); (y++))
        rows[y] = t[y];
}

TEXT_COLD static void render_glyph(uint8_t *g, uint32_t cp, bool right,
                                   bool full_pair, uint32_t a);

TEXT_COLD static bool expand_cell(unsigned r, unsigned c) {
    uint8_t *g = glyph_take(r);
    if ((!g))
        return false; // プールが尽きた: 印を残して次の機会に
    g += (((size_t)c * TEXT_CELL_H));
    const uint32_t a = vram_at[r][c];
    uint32_t cp;
    bool right;
    if ((a & TATTR_RIGHT)) {
        cp = ((c ? ((uint32_t)vram_ch[r][(c - 1)] |
                    ((uint32_t)vram_ch[r][c] << 16))
                 : 0u)); // 左隣が無ければ空白
        right = true;
    } else {
        // 右隣が全角の右側セルなら、2セットで UCS-32 を作る
        const bool pair =
            ((((c + 1) < TEXT_COLS) && (vram_at[r][(c + 1)] & TATTR_RIGHT)));
        cp = (((uint32_t)vram_ch[r][c] |
               (pair ? ((uint32_t)vram_ch[r][(c + 1)] << 16) : 0u)));
        right = false;
    }
    // 全角の組か（字が読めないときも、左右のセルの印で全角と分かる）。左・右ラインを外側の端にだけ引くため
    const bool full = ((right || (((c + 1) < TEXT_COLS) &&
                                  (vram_at[r][(c + 1)] & TATTR_RIGHT))));
    render_glyph(g, cp, right, full, a);
    return true;
}

// 1 セルの字形を g（16 バイト）に作る（2026-11-27 に expand_cell から分けた。テキスト面の状態に触らないので、
// Core 0 のサブタスクから前もって描くのにも使う: text_render_char）
TEXT_COLD static void render_glyph(uint8_t *g, uint32_t cp, bool right,
                                   bool full, uint32_t a) {
    uint16_t rows[FONT_CELL_HEIGHT];
    bool half = true;
    if (((!cp) || (!font_get_glyph_fallback(cp, rows, (&half))))) {
        for (unsigned i = 0; (i < 16u); (i++))
            rows[i] = 0;
        half = (!right);
    } // コード0・規定文字も無いときは空白
    if ((half && right))
        for (unsigned i = 0; (i < 16u); (i++))
            rows[i] = 0; // 半角なのに右側セル指定 -> 空白
    unsigned rot = (((a & TATTR_ROT_MASK) >> TATTR_ROT_SHIFT));
    if (half) {
        if ((rot == 1u))
            rot = 0u; // 半角: 90 -> 0、270 -> 180
        if ((rot == 3u))
            rot = 2u;
        if ((rot == 2u)) { // 8x16 の 180 度（左半分の 8 ビットだけ使う）
            uint16_t t[16];
            for (unsigned y = 0; (y < 16u); (y++))
                t[y] = (uint16_t)(rev16((uint16_t)(rows[(15u - y)] & 0xFF00u))
                                  << 8);
            for (unsigned y = 0; (y < 16u); (y++))
                rows[y] = t[y];
        }
    } else if (rot)
        rotate16(rows, rot);
    const uint16_t wmask =
        ((half ? 0xFF00u : 0xFFFFu)); // 字形の幅（半角 8、全角 16 ドット）
    if ((a & TATTR_BOLD))
        for (unsigned y = 0; (y < 16u); (y++))
            rows[y] |= (((uint16_t)((rows[y] & wmask) >> 1) & wmask));
    // このセルに出す部分を切り出す。倍角なら、位置の印に従って字形の半分の行・列を 2 倍に広げる
    const bool dh = (((a & TATTR_DH) != 0)), dw = (((a & TATTR_DW) != 0));
    unsigned slice =
        ((right ? 1u : 0u)); // 8 ドット単位の横の位置（広げたあとの字形の中）
    if ((dw && (a & TATTR_DW_RIGHT)))
        slice += ((half ? 1u : 2u));
    for (unsigned y = 0; (y < TEXT_CELL_H); (y++)) {
        const uint16_t row =
            rows[(dh ? (((a & TATTR_DH_LOWER) ? 8u : 0u) + (y / 2u)) : y)];
        if ((!dw)) {
            g[y] = (uint8_t)(slice ? (row & 0xFFu) : (row >> 8));
            continue;
        }
        uint8_t o = 0;
        for (unsigned x = 0; (x < 8u); (x++))
            if ((row & (0x8000u >> (((slice * 8u) + x) / 2u))))
                o |= (uint8_t)(0x80u >> x);
        g[y] = o;
    }
    // 線と色反転は、倍角なら広げたあとのこのセルに引く（2026-10-27）。線は 1 ドットで、倍にしても太くならない。
    // 2026-10-29: 倍角のアッパー・アンダー・左・右ラインは、倍角文字全体の外周にだけ引く
    // （半角の文字セルごとではない）。位置の印（DW_RIGHT / DH_LOWER）で外周のセルを選ぶ。
    // 取り消し線（STRIKE）は今までどおりセルごと（上半分 / 下半分だけにも置ける）。
    const bool dw_right = (((a & TATTR_DW_RIGHT) != 0));
    const bool dh_lower = (((a & TATTR_DH_LOWER) != 0));
    const bool line_over = (((!dh) || (!dh_lower)));
    const bool line_under = (((!dh) || dh_lower));
    const bool line_left =
        ((dw ? ((!dw_right) && (half || (!right))) : (!right)));
    const bool line_right =
        ((dw ? (dw_right && (half || right)) : (right || (!full))));
    if (((a & TATTR_OVER) && line_over))
        g[0] = 0xFFu;
    if ((a & TATTR_STRIKE))
        g[8] = 0xFFu;
    if (((a & TATTR_UNDER) && line_under))
        g[15] = 0xFFu;
    if (((a & TATTR_LEFT_LINE) && line_left))
        for (unsigned y = 0; (y < TEXT_CELL_H); (y++))
            g[y] |= 0x80u;
    if (((a & TATTR_RIGHT_LINE) && line_right))
        for (unsigned y = 0; (y < TEXT_CELL_H); (y++))
            g[y] |= 0x01u;
    if ((a & TATTR_REVERSE))
        for (unsigned y = 0; (y < TEXT_CELL_H); (y++))
            g[y] = (uint8_t)(g[y] ^ 0xFFu);
}

// 【2026-11-27】1 文字ぶんのセルを、テキスト面に触らずに out へ描く（起動バナーの「Ａ」の回転。Core 0 のサブタスクで前もって描き、
// アプリ時間には text_put_rendered で写すだけにする。展開を 1 フレームの中で終えられず、倍角の 8 セルが別々のフレームで替わって
// ティアリングになっていた）。並べ方は text_put と同じ（倍角は put_doubled）。テキスト面の状態を読まないので、どのコアから呼んでもよい
TEXT_COLD unsigned text_render_char(uint32_t cp, uint32_t attr,
                                    text_cell_img_t *out, unsigned max) {
    if (text_is_vs(cp))
        return 0; // 異体字セレクタはセルを取らない
    const bool half = font_is_half(cp);
    const unsigned w = ((half ? 1u : 2u)),
                   wc = (((attr & TATTR_DW) ? (2u * w) : w)),
                   hr = (((attr & TATTR_DH) ? 2u : 1u));
    const uint32_t base = ((
        attr & (~(uint32_t)((TATTR_RIGHT | TATTR_DH_LOWER) | TATTR_DW_RIGHT))));
    unsigned n = 0;
    for (unsigned k = 0; (k < wc); (k++)) {
        const bool r = (((!half) && (k & 1u)));
        for (unsigned v = 0; (v < hr); (v++)) {
            if ((n >= max))
                return n;
            text_cell_img_t *o = (&out[(n++)]);
            o->dx = (uint8_t)k;
            o->dy = (uint8_t)v;
            o->ch = (uint16_t)(r ? (cp >> 16) : (cp & 0xFFFFu));
            o->at = ((
                ((base | (r ? TATTR_RIGHT : 0u)) | (v ? TATTR_DH_LOWER : 0u)) |
                (((attr & TATTR_DW) && (k >= w)) ? TATTR_DW_RIGHT : 0u)));
            render_glyph(o->g, cp, r, (!half), o->at);
        }
    }
    return n;
}

// text_render_char で描いたセルを置く（アプリ時間）。字形は写すだけなので、n セルが同じフレームでそろって替わる。
// グリフの行が取れない・下書き中・空白のセルは、ふつうの置き方（展開の印）にする
TEXT_COLD void text_put_rendered(unsigned col, unsigned row,
                                 const text_cell_img_t *cells, unsigned n) {
    if ((!tm))
        return;
    for (unsigned i = 0; (i < n); (i++)) {
        const text_cell_img_t *o = (&cells[i]);
        const unsigned r = ((row + o->dy)), c = ((col + o->dx));
        if (((r >= tm->rows) || (c >= TEXT_COLS)))
            continue;
        uint8_t *g =
            ((((!sh_ch) && cell_needs_glyph(o->ch, o->at)) ? glyph_take(r)
                                                           : NULL));
        if ((!g)) {
            put_cell(r, c, o->ch, o->at);
            continue;
        }
        vram_ch[r][c] = o->ch;
        vram_at[r][c] = o->at;
        vram_rat[r][c] = (uint16_t)(o->at & 0x1FFFu);
        memcpy((g + ((size_t)c * TEXT_CELL_H)), o->g, TEXT_CELL_H);
        if (is_dirty(r, c)) {
            set_dirty_bit(r, c, false);
            dirty_row[r]--;
            dirty_count--;
        }
    }
}

unsigned text_refresh_until(unsigned max_cells, bool (*should_stop)(void)) {
    glyph_pass_fail = false; // 回ごとに 1 度だけ取りに行く（glyph_take）
    blink_off =
        ((((time_us_32() / 500000u) & 1u) !=
          0)); // ブリンクの半周期（1 フレームに 1 回。ライン合成が読む）
    if (((!tm) || (!dirty_count)))
        return 0; // 未展開なしなら走査しない
    unsigned done = 0;
    // 行ごとの未展開数を持っているので、変更のない行は丸ごと飛ばせる。
    // 以前は 2400 セルを1つずつ見ていて、未展開1セルでも約190〜290us かかっていた。
    for (unsigned scanned = 0; (scanned < tm->rows); (scanned++)) {
        const unsigned r = dirty_scan_row;
        if (((++dirty_scan_row) >= tm->rows))
            dirty_scan_row = 0;
        if ((!dirty_row[r]))
            continue;
        for (unsigned c = 0; ((c < TEXT_COLS) && dirty_row[r]); (c++)) {
            if ((!is_dirty(r, c)))
                continue;
            // フラッシュを読むのは expand_cell だけなので、確認もその直前だけでよい
            if ((should_stop && should_stop()))
                return done;
            if ((!cell_needs_glyph(vram_ch[r][c], vram_at[r][c]))) {
                if (glyph[r])
                    memset((glyph[r] + ((size_t)c * TEXT_CELL_H)), 0,
                           TEXT_CELL_H);
            } else if ((!expand_cell(r, c))) {
                return done; // グリフのプールが尽きた（印は残す）
            }
            set_dirty_bit(r, c, false);
            dirty_row[r]--;
            dirty_count--;
            done++;
            if ((max_cells && (done >= max_cells)))
                return done;
        }
        if ((!dirty_count))
            break;
    }
    return done;
}

unsigned text_refresh(unsigned max_cells) {
    return text_refresh_until(max_cells, NULL);
}

// ---- ライン合成（割り込みから呼ばれる。SRAM のみ参照）----
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
void __not_in_flash_func(text_overlay_line)(uint16_t *dst, unsigned y) {
    if ((((!enabled) || (!tm)) || (y >= (tm->rows * TEXT_CELL_H))))
        return;
    const unsigned row = ((y / TEXT_CELL_H)), gy = ((y % TEXT_CELL_H));
    const uint8_t *g = glyph[row]; // NULL の行はグリフが未確保（下の bits=0）
    const uint16_t *a = vram_rat[row];
    const bool boff = blink_off;

    for (unsigned c = 0; (c < TEXT_COLS); (c++), (dst += TEXT_CELL_W)) {
        const uint16_t at = a[c];
        unsigned bits = ((g ? g[(((size_t)c * TEXT_CELL_H) + gy)]
                            : 0u)); // NULL の行は必ず 0（16B の配列を歩かない）
        if (((at & TATTR_BLINK) && boff))
            bits = (((at & TATTR_REVERSE)
                         ? 0xFFu
                         : 0u)); // 消えている半周期: 空白（反転なら塗りつぶし）
        // 空白（字形の無い）セルでも、属性（背景色・線・反転など）は描く。TATTR_CLEAR のセルだけ丸ごと飛ばす（2026-10-28 ユーザー指示）
        const bool bg_trans = (((at & TATTR_BG_TRANS) != 0));
        if (((!bits) && bg_trans))
            continue; // 何も描かないセルは丸ごと飛ばす
        const bool fg_trans = (((at & TATTR_FG_TRANS) != 0));

        if (((!fg_trans) && (!bg_trans))) { // 文字色・背景色とも描く
            const uint16_t fg = palette[(at & TATTR_FG_MASK)];
            const uint16_t bg =
                palette[((at & TATTR_BG_MASK) >> TATTR_BG_SHIFT)];
            for (unsigned b = 0; (b < TEXT_CELL_W); (b++))
                dst[b] = (((bits & (0x80u >> b)) ? fg : bg));
        } else if ((!fg_trans)) { // 背景は透過、文字だけ描く
            const uint16_t fg = palette[(at & TATTR_FG_MASK)];
            for (unsigned b = 0; (b < TEXT_CELL_W); (b++))
                if ((bits & (0x80u >> b)))
                    dst[b] = fg;
        } else if ((!bg_trans)) { // 文字は透過、背景だけ描く
            const uint16_t bg =
                palette[((at & TATTR_BG_MASK) >> TATTR_BG_SHIFT)];
            for (unsigned b = 0; (b < TEXT_CELL_W); (b++))
                if ((!(bits & (0x80u >> b))))
                    dst[b] = bg;
        }
    }
}

void text_print_info(void) {
    const unsigned rows = ((tm ? tm->rows : 0u)),
                   grows = ((tm ? tm->glyph_rows : 0u)),
                   used = ((tm ? tm->glyph_used : 0u));
    printf(
        "[text] %ux%u chars (%ux%u dots, cell %ux%u), %s, glyph rows %u/%u (%u B), %u dirty, %s\n",
        TEXT_COLS, rows, (TEXT_COLS * TEXT_CELL_W), (rows * TEXT_CELL_H),
        TEXT_CELL_W, TEXT_CELL_H,
        (tm ? (tm->small ? "small, chars in PSRAM" : "chars in PSRAM")
            : "closed"),
        used, grows, ((used * TEXT_COLS) * TEXT_CELL_H), dirty_count,
        (enabled ? "on" : "off"));
}
