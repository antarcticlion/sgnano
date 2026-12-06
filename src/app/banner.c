// 起動時のバナー（2026-10-10）。ユーザーの依頼: 起動時のバナーを 20 秒出してからファイラーに切り替える。
// それまでバナーは UART（app_banner）にしか出していなかったので、テキスト面に出す。フラッシュ・アプリ時間。
// 名前は倍角（縦横）で大きく。CPU・メモリ・映像・音源・USB・ストレージ・モニタ（EDID）・ビルドの日時を並べる
// 【2026-10-18】ユーザーの依頼: 全体を 4 桁左へ、名前は全角の「ＳＧＮＡＮＯ」、その下に「Creative Support Gear」を英語・カタカナ・ハングル・中文の 4 行（ハングルと中文は訳。ユーザー指示）、
// 待ちは 8 秒（BANNER_SECONDS）
// 【2026-11-16】ユーザーの依頼（HANDOFF_banner_2026-11-16.md）: 14 秒に。0〜7 秒はスペック、7〜14 秒は英語の免責、29 行目にボード、
// 画面モード 5 でローレゾのオブジェクトの星（banner_job.c）を右上から左下へ回しながら流す
#include <stdbool.h>
#include <stdio.h>
#include "app/banner.h"
#include "app/app.h"
#include "video/text.h"
#include "video/vga.h"
#include "video/timing.h"
#include "video/ddc.h"
#include "hardware/clocks.h"
#include "board/board.h"
#include "app/banner_job.h"

#define C_NAME                                                                 \
    (TATTR(14, 0) | TATTR_BG_TRANS | TATTR_DH | TATTR_DW | TATTR_BOLD)
#define C_SUB (TATTR(13, 0) | TATTR_BG_TRANS)
#define C_LABEL (TATTR(13, 0) | TATTR_BG_TRANS)
#define C_TEXT (TATTR(15, 0) | TATTR_BG_TRANS)
#define C_FOOT (TATTR(14, 0) | TATTR_BG_TRANS)

#define SHIFT 4u // 中央から左へ寄せる桁数

static void row(unsigned y, const char *label, const char *text) {
    text_puts(6, y, label, C_LABEL);
    text_puts_clip(16, y, text, (TEXT_COLS - 17u), C_TEXT);
}

// 中央から SHIFT 桁左に置く。幅は ASCII を 1 桁、ほか（ここで使う全角・ハングル・漢字）を 2 桁と数える
static void center(unsigned y, const char *s, uint32_t attr, unsigned scale) {
    unsigned w = 0;
    for (const unsigned char *p = (const unsigned char *)s; (*p); (p++)) {
        if (((*p) < 0x80))
            w++;
        else if ((((*p) & 0xC0) != 0x80))
            w += 2; // UTF-8 の先頭のバイトだけ数える
    }
    w *= scale;
    const unsigned x =
        ((((w + (2u * SHIFT)) < TEXT_COLS) ? (((TEXT_COLS - w) / 2u) - SHIFT)
                                           : 0u));
    text_puts(x, y, s, attr);
}

// タイトル（全角 6 文字。4 文字目の「Ａ」だけ回転する。2026-10-29）
static unsigned title_rot; // 0 = 0°, 1 = 90°, 2 = 180°, 3 = 270°
static void draw_title(void) {
    const unsigned x = 24u,
                   y = 3u; // center("ＳＧＮＡＮＯ", C_NAME, 2) と同じ位置
    const uint32_t rot =
        (((title_rot == 0u)
              ? 0u
              : ((title_rot == 1u)
                     ? TATTR_ROT90
                     : ((title_rot == 2u) ? TATTR_ROT180 : TATTR_ROT270))));
    text_puts(x, y, "ＳＧＮ", C_NAME);
    text_put((x + 12u), y, 0xFF21u,
             (C_NAME | rot)); // 全角の「Ａ」（横倍角で 4 セル）
    text_puts((x + 16u), y, "ＮＯ", C_NAME);
}

// 【2026-11-27】「Ａ」を次の向きへ。Core 0 のサブタスクが前もって描いた 8 セルを写すだけにする（bjob_title）。
// 以前は属性を替えて展開に任せていて、倍角の 8 セルの展開がフレームの途中で打ち切られると、上下・左右で向きの違う「Ａ」が
// 1 フレーム以上見えた（ティアリング。ユーザー報告）。描けていなければ（サブタスクが無い）今までの形
void banner_anim(void) {
    title_rot = (((title_rot + 1u) & 3u));
    unsigned n = 0;
    const text_cell_img_t *cells = bjob_title(title_rot, (&n));
    if ((cells && n)) {
        text_put_rendered((24u + 12u), 3u, cells, n);
        return;
    }
    draw_title();
}

// 免責（2026-11-16、ユーザーの決定: sgnano 本体のライセンスの免責事項をそのまま）。出所は公開用の LICENSE の
// 「2. 免責事項 / Disclaimer」の英語の段落（~/Project/sgnano-github/LICENSE）。文が変わったらここも合わせる。66 桁で折り返し
static const char *const DISCLAIMER[] = {
    "sgnano is provided \"AS IS\", without warranty of any kind, express",
    "or implied, including but not limited to the warranties of",
    "merchantability, fitness for a particular purpose and",
    "noninfringement. In no event shall the author be liable for any",
    "claim, damages or other liability, including loss of data or",
    "damage to hardware or media, arising from the use of or inability",
    "to use sgnano.",
};

static void clear_rows(unsigned y0, unsigned y1) {
    for (unsigned y = y0; (y <= y1); (y++))
        for (unsigned k = 0; (k < TEXT_COLS); (k++))
            text_put(k, y, ' ', TATTR_CLEAR);
}

// 29 行目: 見分けたボード（2026-11-16）
static void draw_board(void) {
    const unsigned rows = ((text_rows() ? text_rows() : 30u));
    clear_rows((rows - 1u), (rows - 1u));
    center((rows - 1u),
           (board_is_c() ? "Board: SGNANO C board (KEY on GP30/GP31 detected)"
                         : "Board: SGNANO F board"),
           C_SUB, 1);
}

static void draw_specs(void) {
    char s[96];
    const uint32_t mhz10 = (uint32_t)(clock_get_hz(clk_sys) / 100000u);
    snprintf(s, sizeof s, "RP2350B (Cortex-M33 x 2) at %lu.%lu MHz",
             (unsigned long)(mhz10 / 10u), (unsigned long)(mhz10 % 10u));
    row(13, "CPU", s);
    snprintf(s, sizeof s,
             "SRAM 512 KB, PSRAM 8 MB (framebuffer %u pages), flash 16 MB",
             app_fb_pages());
    row(14, "Memory", s);
    const vga_timing_t *t = vga_timing_current();
    snprintf(s, sizeof s, "%s, %s, text 80 x 30 (EmbFont16)",
             (t ? t->name : "?"), vga_mode_name(vga_get_mode()));
    row(15, "Video", s);
    snprintf(s, sizeof s, "PT8211 x %u voices (wavetable), CD audio 44.1 kHz",
             (unsigned)SGNANO_AUDIO_VOICES);
    row(16, "Audio", s);
    row(17, "USB host",
        "keyboard, mouse, gamepad, hubs, storage, floppy, CD/DVD");
    row(18, "Storage",
        "FAT12/16/32, exFAT, NTFS (read / write), ISO9660, audio CD");
    unsigned blocks;
    const char *why;
    const uint8_t *e = ddc_edid((&blocks), (&why));
    if (e) {
        char name[24];
        edid_name(e, name, sizeof name);
        snprintf(s, sizeof s, "%s (EDID, Shift+F4 in the filer)", name);
    } else
        snprintf(s, sizeof s, "no EDID (%s)", (why ? why : "?"));
    row(19, "Monitor", s);
    snprintf(s, sizeof s, "%s %s", __DATE__, __TIME__);
    row(20, "Build", s);
}

static void draw_disclaimer(void) {
    center(13, "DISCLAIMER", C_TEXT, 1); // 白・中央（2026-11-16 ユーザー）
    for (unsigned i = 0; (i < (sizeof DISCLAIMER / sizeof DISCLAIMER[0]));
         (i++))
        text_puts(6, (15u + i), DISCLAIMER[i], C_TEXT);
}

static unsigned shown_phase = (~0u);

void banner_draw(unsigned secs_left, unsigned phase, bool full) {
    char s[96];
    if (((!full) &&
         (phase !=
          shown_phase))) { // 段が替わった: 下半分（13〜21 行目）だけを描き直す（11 行目の副題は残す）
        clear_rows(13, 21);
        if (phase)
            draw_disclaimer();
        else
            draw_specs();
    }
    shown_phase = phase;
    if (full) {
        text_clear(TATTR_CLEAR);
        center(2, "The Personal Computer", C_TEXT,
               1);    // タイトルの上（白。2026-10-29）
        draw_title(); // 3・4 行目（全角 6 文字、Ａ は回転）
        center(6, "Creative Support Gear", C_TEXT, 1);
        center(7, "クリエイティブ・サポート・ギア", C_TEXT, 1);
        center(8, "창작 지원 장비", C_TEXT, 1);
        center(9, "创意支持装备", C_TEXT, 1);
        center(11, "analog RGB video console on the WeAct RP2350B core board",
               C_SUB, 1);
        if (phase)
            draw_disclaimer();
        else
            draw_specs();
        draw_board();
    }
    for (unsigned k = 0; (k < TEXT_COLS); (k++))
        text_put(k, 27, ' ', TATTR_CLEAR);
    snprintf(s, sizeof s, "Starting the filer in %u s (any key: now)",
             secs_left);
    center(27, s, C_FOOT, 1);
}
