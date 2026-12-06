// ローレゾ面のデモ（第5段階 S4）。
//
// 表示資源（パターンRAM・マップ・パレット・スクロール位置）の書き換えは、すべて
// アプリ時間に行う（SPEC §3.3）。lrdemo_tick() は video_wait_render_done() のあと、
// video_start_frame() の前に呼ぶこと。

#include "video/lrdemo.h"
#include "video/video.h"

#include <stdio.h>
#include <string.h>
#include <math.h>
#include "pico/stdlib.h"
#include "video/lowres.h"
#include "video/video.h"
#include "video/fonts/font128.h"
#include "mem/vmem.h"
#include "video/timing.h"
#include "video/screen.h"
#include "video/vga.h"

// ---- パターンRAM の使い方 ----
// 単位 0..255   フォント256文字（1文字64バイト = 1タイル）
// 単位 256..319 オブジェクト 64x64（4096B = 64単位）
// 単位 320..335 オブジェクト 32x32（1024B = 16単位）
// 単位 336..339 オブジェクト 16x16（256B = 4単位）
// 単位 340      オブジェクト 8x8（64B = 1単位）
#define TILE_FONT_BASE 0u
#define SPR64_UNIT 256u
#define SPR32_UNIT 320u
#define SPR16_UNIT 336u
#define SPR8_UNIT 340u

// フォントの種類と、バイト値を CLUT7 の色番号へ直す方法
typedef enum {
    FONT_STYLE_TWO_TONE, // 0 以外はすべて同じ色（normal 用。0x00 / 0xFF の2値）
    FONT_STYLE_AS_IS, // 0 は透過、それ以外はバイトをそのまま CLUT7 の色番号にする（bold2_alt 用）
    FONT_STYLE_SHADE, // 0 は透過、それ以外は v>>1 を色番号にする（多値フォント用）
} font_style_t;

static const uint8_t (*const font_table[])[FONT128_BYTES] = {
    font128_set_bold2_alt,
    font128_set_normal,
    font128_set_bold_italic,
};
static const font_style_t font_style[] = {
    FONT_STYLE_AS_IS,
    FONT_STYLE_TWO_TONE,
    FONT_STYLE_SHADE,
};
static const char *const font_name[] = {"bold2_alt", "normal", "bold_italic"};

static unsigned cur_font;
static unsigned obj_demo; // 0=なし 1=通常デモ 2=負荷試験
// デモで動かすオブジェクトの数。実測で「320画素幅に約5重の重ね塗り」が限界なので、
// 既定は控えめにしておく（o キーで増やせる）。
#define LRDEMO_OBJ_DEFAULT 24u
static unsigned obj_count = LRDEMO_OBJ_DEFAULT;
static int8_t sintab[64];
static unsigned scroll_phase;
// スクロールの速さ。**毎秒この数だけ `scroll_phase` を進める**（T4）。
// 60 は従来の「1フレームに1」を 59.93Hz で置き換えた値（見た目が変わらないように選んだ）
#define SCROLL_UNITS_PER_SEC 60u
static uint32_t scroll_q16; // 16.16 固定小数の位相
static bool table_mode;     // true: フォント一覧（スクロールも反転もしない）
static bool scroll_on = true;

// フォントの読み込みは1フレームに少しずつ行う。アプリ時間（約1.1ms）で16KB分の
// フラッシュ読み出しを一度にやると期限を越えて fifo_stall が出るため（実機で確認）。
// 1フレームで読むフォントの文字数。1文字64バイトなので 16 文字 = 1KB。
// 【実測・2026-09-25】64文字(4KB)ではアプリ時間が 6651µs になり（窓は約1.47ms）、
// 表示が乱れて自動復帰が走った。フラッシュ読み出しは PSRAM の取得と QMI を奪い合うので、
// 1フレームぶんは小さく刻むこと。
#define FONT_LOAD_PER_FRAME 16u

// フォント切替のあとの不感期間。キーリピートで連打されると読み込みが
// 何度も先頭からやり直しになり、そのぶん重い状態が続くため。
#define FONT_SWITCH_DEAD_MS 5000u
static uint32_t font_next_ok_ms;
static unsigned font_load_left; // 残り文字数（0 = 読み込み中でない）
static unsigned font_load_pos;

// フォントをパターンRAMへ展開する（count 文字ぶん）。フォントはフラッシュ上にあるので、
// 表示を始める前か、アプリ時間にだけ呼ぶこと。
static void load_font_part(unsigned which, unsigned from, unsigned count) {
    const uint8_t (*const font)[FONT128_BYTES] = font_table[which];
    const font_style_t style = font_style[which];
    for (unsigned ch = from; ((ch < (from + count)) && (ch < FONT128_CHARS));
         (ch++)) {
        uint8_t *dst = (&lr_pattern[((TILE_FONT_BASE + ch) * 64u)]);
        const uint8_t *src = font[ch];
        for (unsigned i = 0; (i < FONT128_BYTES); (i++)) {
            const unsigned v = src[i];
            switch (style) {
            case FONT_STYLE_TWO_TONE:
                dst[i] = ((v ? 0x7Fu : LR_TRANSPARENT));
                break;
            // 【2026-10-04】bold2_alt の背景は 0x00（16384バイト中 7392）で、0x80（透過）は文字 0 にしか無い。
            // そのまま使うと背景が色番号0で塗られ、格子の BG0 の後ろが透けなかった。0 だけを透過に置き換える
            //（文字本体の 127 と、縁取り・陰影の 6 / 26 / 102 / 112 はそのまま）
            case FONT_STYLE_AS_IS:
                dst[i] = ((v ? (uint8_t)v : LR_TRANSPARENT));
                break;
            default:
                dst[i] = ((v ? (uint8_t)(v >> 1) : LR_TRANSPARENT));
                break;
            }
        }
    }
}

static void load_font_all(unsigned which) {
    load_font_part(which, 0, FONT128_CHARS);
}

// 読み込みを予約する（アプリ時間に少しずつ進める）
static void load_font_begin(unsigned which) {
    cur_font = which;
    font_load_pos = 0;
    font_load_left = FONT128_CHARS;
}

// オブジェクト用の絵を作る。中心が明るく、外へ行くほど暗くなる円（円の外は透過）。
static void build_disc(unsigned unit, unsigned size) {
    uint8_t *const p = (&lr_pattern[(unit * 64u)]);
    const int c = (((int)size / 2));
    const int rr = ((c * c));
    for (unsigned y = 0; (y < size); (y++))
        for (unsigned x = 0; (x < size); (x++)) {
            const int dx = (((int)x - c)), dy = (((int)y - c));
            const int d = (((dx * dx) + (dy * dy)));
            p[((y * size) + x)] =
                (((d >= rr) ? LR_TRANSPARENT
                            : (uint8_t)(127 - ((d * 127) / (rr ? rr : 1)))));
        }
}

static void make_sprites(void) {
    build_disc(SPR64_UNIT, 64);
    build_disc(SPR32_UNIT, 32);
    build_disc(SPR16_UNIT, 16);
    build_disc(SPR8_UNIT, 8);
}

// オブジェクトを並べる。heavy なら負荷試験（幅64・高さ64 を128個、同じ範囲に重ねる）
static void setup_objects(bool heavy) {
    const unsigned n = ((heavy ? LR_OBJ_COUNT : obj_count));
    for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++)) {
        uint8_t wc;
        uint16_t unit, h;
        if ((i >= n)) {
            lr_oam[i].attr = 0;
            continue;
        } // 表示しない
        if (heavy) {
            wc = 3;
            unit = SPR64_UNIT;
            h = 64;
        } else {
            const unsigned k = ((i % 4u));
            wc = (uint8_t)k;
            unit = (((k == 3u)
                         ? SPR64_UNIT
                         : ((k == 2u) ? SPR32_UNIT
                                      : ((k == 1u) ? SPR16_UNIT : SPR8_UNIT))));
            h = (uint16_t)(8u << k);
        }
        lr_obj_set((int)i, 0, 0, unit, wc, h, (uint8_t)(i % 3u),
                   (uint8_t)(1u + (i % 5u)), false, false, true);
    }
    lr_ctrl.obj_enable = true;
    obj_demo = ((heavy ? 2u : 1u));
}

// オブジェクトを動かす（アプリ時間に呼ぶ）
static void move_objects(void) {
    for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++)) {
        const unsigned w = ((8u << ((lr_oam[i].attr >> LR_OBJ_W_SHIFT) & 3u)));
        if ((obj_demo == 2u)) { // 負荷試験: 同じ範囲に重ねる
            lr_oam[i].x = (int16_t)(96 + ((int)(i % 8u) * 4));
            lr_oam[i].y = (int16_t)(72 + ((int)((i / 8u) % 8u) * 4));
        } else {
            const unsigned a =
                (((((scroll_phase * (1u + (i & 3u))) / 2u) + (i * 5u)) & 63u));
            const unsigned b =
                (((((scroll_phase * (1u + ((i >> 2) & 3u))) / 3u) + (i * 11u)) &
                  63u));
            lr_oam[i].x = (int16_t)((int)((LR_W / 2u) - (w / 2u)) +
                                    ((sintab[a] * 140) / 127));
            lr_oam[i].y = (int16_t)((int)((LR_H / 2u) - (w / 2u)) +
                                    ((sintab[b] * 100) / 127));
        }
    }
}

// 色番号 0..127 を、暗い色から明るい色への階調にする
static void make_ramp(unsigned pal, unsigned r, unsigned g, unsigned b) {
    if ((pal >= lr_palettes))
        return; // 本数を減らして開いたときは無いパレット
    for (unsigned c = 0; (c < LR_COLORS); (c++)) {
        const unsigned k = c; // 0..127
        lr_palette[pal][c] =
            RGB(((r * k) / 127u), ((g * k) / 127u), ((b * k) / 127u));
    }
}

// フォント一覧（16x16 の表）。反転もスクロールもしないので、字形をそのまま確認できる。
static void build_font_table(void) {
    if ((lr_planes < 2u))
        return; // 一覧は BG1 に描く。面数1なら描かない
    static const char hex[] = "0123456789ABCDEF";
    for (unsigned i = 0; (i < (LR_MAP_W * LR_MAP_H)); (i++))
        lr_map[1][i] = lr_map_entry((TILE_FONT_BASE + ' '), 0, false, false);
    for (unsigned n = 0; (n < 16); (n++)) {
        // 見出し: 上の行が下位ニブル、左の列が上位ニブル（パレット1 = 緑）
        lr_map[1][((1u * LR_MAP_W) + (3u + (n * 2u)))] =
            lr_map_entry((uint16_t)(TILE_FONT_BASE + (unsigned char)hex[n]), 1,
                         false, false);
        lr_map[1][(((3u + n) * LR_MAP_W) + 1u)] =
            lr_map_entry((uint16_t)(TILE_FONT_BASE + (unsigned char)hex[n]), 1,
                         false, false);
    }
    for (unsigned r = 0; (r < 16); (r++))
        for (unsigned c = 0; (c < 16); (c++))
            lr_map[1][(((3u + r) * LR_MAP_W) + (3u + (c * 2u)))] = lr_map_entry(
                (uint16_t)((TILE_FONT_BASE + (r * 16u)) + c), 0, false, false);
}

static void build_bg0(void);

// ---- 画面の左上に「いまのタイミングと画面モード」を出す（2026-10-02）----
// UART のログを見られない状況で、どのモードでちらつくかを画面だけで確かめるため。
// テキスト面はモード6 では出ないので、**ローレゾの BG0（格子のレイヤー）に文字タイルを置く**。
// BG0 は横にだけスクロールする（sy[0] = 0）ので、いま見えている左端のタイル列から書けば
// 画面上でほぼ同じ場所に留まる（1タイル = 8画素の範囲で左へ流れて戻る）。
// 文字のタイルは反転させない（格子は右半分が横反転、下半分が縦反転になっている）。
#define LABEL_ROW0 1u // マップの行（0 は格子の横線なので避ける）
#define LABEL_ROWS 2u
#define LABEL_MAX 31u                // 256幅（32タイル）にも収まる長さ
#define LABEL_PAL 0u                 // 白
static unsigned label_col = 0xFFFFu; // 前回書いた左端の列（変わったら書き直す）
static const void *label_key[2];     // 前回の内容（タイミングと画面モード）
static bool label_csync;

static uint32_t bg0_grid_entry(unsigned tx, unsigned ty) {
    unsigned ch = ' ';
    if ((((tx % 8u) == 0u) && ((ty % 8u) == 0u)))
        ch = '+';
    else if (((ty % 8u) == 0u))
        ch = '-';
    else if (((tx % 8u) == 0u))
        ch = '|';
    return lr_map_entry((uint16_t)(TILE_FONT_BASE + ch), 4, (tx >= 32u),
                        (ty >= 32u));
}

static void label_put(unsigned row, unsigned col, const char *str) {
    for (unsigned i = 0; ((i < LABEL_MAX) && str[i]); (i++)) {
        const unsigned tx = (((col + i) & (LR_MAP_W - 1u)));
        lr_map[0][((row * LR_MAP_W) + tx)] =
            lr_map_entry((uint16_t)(TILE_FONT_BASE + (unsigned char)str[i]),
                         LABEL_PAL, false, false);
    }
}

// アプリ時間に呼ぶ。位置か内容が変わったときだけ書き直す（128 エントリ程度）
static void label_update(void) {
    if (table_mode)
        return; // 一覧表示中は BG0 を使わない
    const vga_timing_t *t = vga_timing_current();
    const screen_mode_t m = screen_get_mode();
    const bool cs = vga_csync_active();
    // 見えている左端の列 + 1（左端の列は細かいスクロールで一部が欠けるため）
    const unsigned col = ((((lr_ctrl.sx[0] >> 3) + 1u) & (LR_MAP_W - 1u)));
    if (((((col == label_col) && (label_key[0] == (const void *)t)) &&
          (label_key[1] == (const void *)screen_mode_name(m))) &&
         (cs == label_csync)))
        return;
    for (unsigned r = LABEL_ROW0; (r < (LABEL_ROW0 + LABEL_ROWS));
         (r++)) // 格子に戻す
        for (unsigned tx = 0; (tx < LR_MAP_W); (tx++))
            lr_map[0][((r * LR_MAP_W) + tx)] = bg0_grid_entry(tx, r);
    char l2[LABEL_MAX + 1];
    snprintf(l2, sizeof l2, "MODE %s%s", screen_mode_name(m),
             (cs ? " CSYNC" : ""));
    label_put(LABEL_ROW0, col, t->name);
    label_put((LABEL_ROW0 + 1u), col, l2);
    label_col = col;
    label_key[0] = t;
    label_key[1] = screen_mode_name(m);
    label_csync = cs;
}

static void build_map(void) {
    static const char *const msg[] = {
        "SGNANO LOWRES BG PLANE  ", "320x240 CLUT7 128COLORS ",
        "64x64 TILEMAP 8x8 TILE  ", "SCROLL WRAPS AT 512PIX  ",
        "PALETTE 64 x 128 COLORS ", "TWO CORES RENDER PAIRS  ",
    };
    // 反転は**単語ごと**（2026-10-04）。単語に「そのまま -> 横反転 -> そのまま -> 縦反転」を順に割り当て、
    // 行ごとに始まりをずらす。横反転の単語は文字の並びも逆にして、単語全体が鏡に映ったように見せる
    //（各文字を左右反転するだけだと、文字の順が元のままで単語として反転して見えない）。空白は反転しない。
    for (unsigned ty = 0; ((ty < LR_MAP_H) && (lr_planes > 1u));
         (ty++)) { // BG1 は面数2のときだけ
        const char *line = msg[(ty % count_of(msg))];
        const unsigned len = (unsigned)strlen(line);
        const uint8_t pal = (uint8_t)(ty % 4u);
        for (unsigned tx = 0; (tx < LR_MAP_W); (tx++)) {
            const unsigned p = (((tx + ty) % len));
            unsigned ch = (unsigned char)line[p];
            bool hf = false, vf = false;
            if ((ch != ' ')) {
                unsigned s = p, e = p,
                         w = 0; // 単語の範囲 [s, e] と、行の中で何番目の単語か
                while (((s > 0) && (line[(s - 1)] != ' ')))
                    s--;
                while ((((e + 1) < len) && (line[(e + 1)] != ' ')))
                    e++;
                for (unsigned i = 0; (i < s); (i++))
                    if (((line[i] != ' ') &&
                         ((i == 0) || (line[(i - 1)] == ' '))))
                        w++;
                switch (((w + ty) % 4u)) {
                case 1:
                    hf = true;
                    ch = (unsigned char)line[((s + e) - p)];
                    break; // 単語ごと鏡に映す
                case 3:
                    vf = true;
                    break;
                default:
                    break;
                }
            }
            lr_map[1][((ty * LR_MAP_W) + tx)] =
                lr_map_entry((uint16_t)(TILE_FONT_BASE + ch), pal, hf, vf);
        }
    }
    build_bg0();
}

// BG0（手前）: 8タイルごとの格子。ほとんどが空白（全画素透過）なので BG1 が透けて見える。
// 右半分を横反転、下半分を縦反転にしてあるので、反転が効いていることが目で分かる。
static void build_bg0(void) {
    for (unsigned ty = 0; (ty < LR_MAP_H); (ty++))
        for (unsigned tx = 0; (tx < LR_MAP_W); (tx++))
            lr_map[0][((ty * LR_MAP_W) + tx)] = bg0_grid_entry(tx, ty);
    label_col = 0xFFFFu; // 格子を作り直したので、文字も書き直させる
}

// 開いた面へデモの中身を入れる。font_now なら一度に読む（表示開始前だけ）。
// 表示中に開き直したときは、アプリ時間を越えないようフォントを分けて読む（load_font_begin）
static void fill_demo(bool font_now) {
    make_ramp(0, 31, 31, 31); // 白
    make_ramp(1, 8, 31, 12);  // 緑
    make_ramp(2, 31, 22, 6);  // 橙
    make_ramp(3, 10, 18, 31); // 青
    make_ramp(4, 31, 10, 10); // 赤
    if (font_now)
        load_font_all(cur_font);
    else
        load_font_begin(cur_font);
    make_sprites();
    build_map();
}

// ローレゾ面を開き直す（閉じたあとに l / Ctrl-L で戻すとき）。中身は消えているので入れ直す
static bool reopen_plane(void) {
    const lr_config_t def = LR_CONFIG_DEFAULT;
    const char *e = lr_open((&def));
    if (e) {
        printf("[lr] %s\n", e);
        return false;
    }
    fill_demo(false);
    printf(
        "[lr] plane opened (128KB / 2 BG / 64 palettes), demo contents reloaded\n");
    return true;
}

void lrdemo_init(void) {
    lr_init();
    for (unsigned i = 0; (i < 64); (i++))
        sintab[i] = (int8_t)(127.0f *
                             sinf((((2.0f * 3.14159265f) * (float)i) / 64.0f)));
    fill_demo(true); // 表示開始前なので一度に読んでよい
    lr_ctrl.enable = true;
    lr_ctrl.bg_enable[0] = true; // S5: BG0（格子）と BG1（文字）の2面
    lr_ctrl.bg_enable[1] = true;
}

// アプリ時間に呼ぶ。スクロール位置を動かし、予約されたフォント読み込みを少しずつ進める
void lrdemo_tick(void) {
    if ((!lr_is_open()))
        return;           // 面が閉じているあいだは何も書かない
    if (font_load_left) { // 1フレームぶんだけ読む（期限を越えないように）
        const unsigned n =
            (((font_load_left < FONT_LOAD_PER_FRAME) ? font_load_left
                                                     : FONT_LOAD_PER_FRAME));
        load_font_part(cur_font, font_load_pos, n);
        font_load_pos += n;
        font_load_left -= n;
    }
    if (obj_demo)
        move_objects();
    label_update(); // 画面の左上にモード名（位置が変わったときだけ書く）
    if ((table_mode || (!scroll_on)))
        return; // 一覧表示中は位置を動かさない

    // 【T4】「1フレームに1つ」ではなく「毎秒いくつ」で進める。
    // フレームレートは周波数で変わる（31kHz 59.93 / 24kHz 56.43 / 15kHz 60.11 Hz）ので、
    // フレーム数で数えると切り替えた瞬間に速さが変わってしまう。
    scroll_q16 += video_per_second_q16(SCROLL_UNITS_PER_SEC);
    scroll_phase = ((scroll_q16 >> 16)); // オブジェクトの軌道もこれを使う
    // BG1（文字）は 2026-10-04 に倍の速さにした（以前は横 1/2・縦 1/8）
    lr_ctrl.sx[1] = (uint16_t)(scroll_phase & (LR_MAP_PIX - 1u));
    lr_ctrl.sy[1] = (uint16_t)((scroll_phase / 4u) & (LR_MAP_PIX - 1u));
    lr_ctrl.sx[0] =
        (uint16_t)((LR_MAP_PIX - (scroll_phase / 4u)) & (LR_MAP_PIX - 1u));
}

// キー処理（アプリ時間に呼ぶ）。扱ったら true
bool lrdemo_key(int key) {
    switch (key) {
    case 0x0C: { // Ctrl-L: 面の開閉（試験用）。閉じると中身は消え、約182KB がアリーナに戻る
        if (lr_is_open()) {
            const char *e = lr_close();
            if (e) {
                printf("[lr] %s\n", e);
                return false;
            }
            printf("[lr] plane closed, arena free %u B\n",
                   (unsigned)vmem_free_total());
        } else {
            reopen_plane();
        }
        return true;
    }
    case 0x0B: { // Ctrl-K: 小さい設定（32KB・BG 1面・パレット5本）で開き直す（試験用）
        if (lr_ctrl.enable) {
            printf(
                "[lr] the lowres plane is shown (turn it off with l first)\n");
            return false;
        }
        lr_close();
        const lr_config_t small = {((32u * 1024u)), 1u, 5u};
        const char *e = lr_open((&small));
        if (e) {
            printf("[lr] %s\n", e);
            return false;
        }
        fill_demo(false);
        printf(
            "[lr] plane opened small (32KB / 1 BG / 5 palettes), arena free %u B\n",
            (unsigned)vmem_free_total());
        return true;
    }
    case 'l':
        if ((((!lr_ctrl.enable) && (!lr_is_open())) && (!reopen_plane())))
            return true; // 閉じていれば開いてから出す
        lr_ctrl.enable = (!lr_ctrl.enable);
        printf("[lr] plane %s\n", (lr_ctrl.enable ? "on" : "off"));
        return true;
    case 'b': { // BG の表示を巡回（BG1のみ -> BG0のみ -> 両方 -> なし）
        const unsigned n = (((lr_ctrl.bg_enable[0] ? 1u : 0u) |
                             (lr_ctrl.bg_enable[1] ? 2u : 0u)));
        const unsigned next = (((n + 1u) % 4u)); // bit0=BG0, bit1=BG1
        lr_ctrl.bg_enable[0] = (((next & 1u) != 0));
        lr_ctrl.bg_enable[1] = (((next & 2u) != 0));
        printf("[lr] bg0=%d bg1=%d\n", (int)lr_ctrl.bg_enable[0],
               (int)lr_ctrl.bg_enable[1]);
        return true;
    }
    case 'f': { // フォントを巡回（パターンRAMへ入れ直す。数フレームに分けて読む）
        if ((!lr_is_open())) {
            printf("[lr] the lowres plane is not open\n");
            return false;
        }
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if ((font_next_ok_ms && ((int32_t)(now - font_next_ok_ms) < 0))) {
            printf("[lr] font switch ignored (%u ms to go)\n",
                   (unsigned)(font_next_ok_ms - now));
            return false;
        }
        font_next_ok_ms = ((now + FONT_SWITCH_DEAD_MS));
        load_font_begin(((cur_font + 1u) % count_of(font_table)));
        printf("[lr] font -> %s\n", font_name[cur_font]);
        return true;
    }
    case 'F': // フォント一覧（16x16 の表）と、スクロールするデモの切り替え
        if ((!lr_is_open())) {
            printf("[lr] the lowres plane is not open\n");
            return false;
        }
        table_mode = (!table_mode);
        if (table_mode) {
            build_font_table();
            lr_ctrl.sx[1] = ((lr_ctrl.sy[1] = 0));
            lr_ctrl.bg_enable[0] = false; // 一覧のときは手前の格子を消す
            lr_ctrl.bg_enable[1] = true;
        } else {
            build_map();
            lr_ctrl.bg_enable[0] = true;
        }
        printf("[lr] %s\n",
               (table_mode ? "font table (16x16, no flip, no scroll)"
                           : "scrolling demo map"));
        return true;
    case 'o': // オブジェクトのデモ。押すたびに個数を増やし、最後は消える
        if ((obj_demo != 1u)) {
            obj_count = LRDEMO_OBJ_DEFAULT;
            setup_objects(false);
        } else if ((obj_count >= LR_OBJ_COUNT)) {
            obj_demo = 0;
            lr_ctrl.obj_enable = false;
        } else {
            obj_count =
                ((((obj_count * 2u) > LR_OBJ_COUNT) ? LR_OBJ_COUNT
                                                    : (obj_count * 2u)));
            setup_objects(false);
        }
        if (obj_demo)
            printf("[lr] object demo on: %u objects (mixed size/priority)\n",
                   obj_count);
        else
            printf("[lr] object demo off\n");
        return true;
    case 'O': // 負荷試験（幅64・高さ64 を128個、同じ範囲に重ねる）
        if ((obj_demo == 2u)) {
            obj_demo = 0;
            lr_ctrl.obj_enable = false;
        } else
            setup_objects(true);
        printf("[lr] object load test %s\n",
               ((obj_demo == 2u) ? "on (128 x 64x64, overlapped)" : "off"));
        return true;
    case 'S': // スクロールを止める / 動かす
        scroll_on = (!scroll_on);
        printf("[lr] scroll %s\n", (scroll_on ? "on" : "off"));
        return true;
    default:
        return false;
    }
}

void lrdemo_print_info(void) {
    printf(
        "[lr] lowres plane: %ux%u CLUT7, %s: pattern %u KB (%u units), map %ux%u x%u, palette %ux%u\n",
        LR_W, LR_H, (lr_is_open() ? "open" : "closed"),
        (unsigned)(lr_pattern_bytes / 1024u), (unsigned)lr_pattern_units,
        LR_MAP_W, LR_MAP_H, (unsigned)lr_planes, (unsigned)lr_palettes,
        LR_COLORS);
    printf(
        "[lr] font in pattern RAM: %s (256 chars at unit %u), enable=%d bg0=%d bg1=%d, %s\n",
        font_name[cur_font], TILE_FONT_BASE, (int)lr_ctrl.enable,
        (int)lr_ctrl.bg_enable[0], (int)lr_ctrl.bg_enable[1],
        (table_mode ? "font table" : "scrolling demo map"));
    if ((obj_demo == 2u))
        printf("[lr] objects: load test (128 x 64x64, overlapped)\n");
    else if ((obj_demo == 1u))
        printf("[lr] objects: demo, %u objects (mixed size/priority)\n",
               obj_count);
    else
        printf("[lr] objects: off\n");
    printf("[lr] note: the scrolling demo map mixes hflip/vflip on purpose "
           "(every 8th tile). Press F for the plain font table.\n");
}
