// フォント ROM のライセンスとクレジット（2026-10-24、ファイラーの Shift+F7。ユーザー指示）。フラッシュ・アプリ時間だけ。
// ROM（EmbFont16、src/video/font.h）の頭にある名前・版・文字数、出所のフォントの名前の表（v2.0 は 0x4000 から 64 バイト x 16。v1 は 0x3000）、
// クレジットの区画（頭の credits_offset / credits_size。いまの ROM は GNU Unifont の SIL OFL 1.1 の知らせ）を並べる。
// 【2026-11-05】ROM に入っていないフォントのクレジットは出さない（組み込んだものだけを表示する。ユーザー指示）。
// 【2026-11-08】後ろに、ファームに組み込んだソフトウェア（音のライブラリ: ymfm・miniz・stb_vorbis・minimp3）の
// ライセンスの文を足した（ユーザー指示。BSD・MIT は配るときに著作権表示と許諾文を添える決まり）。文は各 LICENSE から
// scripts/make_license_sw.py が作る flicense_sw.inc（フラッシュ）。
// 【2026-11-15】ファームに組み込んだ部品のライセンスを全部（Pico SDK・TinyUSB・lwIP・Mbed TLS・mruby・MicroPython・
// SG BASIC・sgnanoime・フォントの OFL の全文など。ユーザー指示: 必要な表記はファームにも LICENSE ファイルにもすべて）。
// テキストビュアーで見せる
#include "filer/fstr.h"
#include "filer/fview.h"
#include "video/font.h"
#include "mem/appmem.h"
#include "video/vga.h"
#include <stdio.h>
#include <string.h>
#include "pico.h" // __in_flash（flicense_sw.inc の表）

#define NAME_AREA 0x4000u // ROM の形式 v2.0（EmbFont16、2026-11-16）
#define NAME_SIZE 64u
#define NAME_MAX 16u
#define TEXT_CAP                                                               \
    (192u *                                                                    \
     1024u) // フォントのクレジット（約 5KB）+ ソフトウェアのライセンス（2026-11-15 に全部の部品で約 100KB）。PSRAM から取る

#include "filer/flicense_sw.inc"

// ROM の頭（EmbFont16 の FontHeader）
// cppcheck-suppress-begin unusedStructMember   // ROM の形のまま（読まない欄もある）
typedef struct __attribute__((packed)) {
    uint32_t magic, version, char_count, reserved1;
    uint8_t font_name[64];
    uint32_t credits_offset, credits_size;
} rom_head_t;
// cppcheck-suppress-end unusedStructMember

static unsigned put(char *b, unsigned at, const char *s, unsigned n) {
    while ((((n--) && (*s)) && ((at + 1u) < TEXT_CAP)))
        b[(at++)] = (*(s++));
    b[at] = 0;
    return at;
}

bool flicense_open(const char **why) {
    if ((!font_available())) {
        *why = "the font ROM is not there";
        return false;
    }
    const rom_head_t *h = (const rom_head_t *)(uintptr_t)FONT_ROM_BASE;
    char *b = app_alloc_psram(
        TEXT_CAP, 4,
        "license text"); // 書き終えたらビュアーに預ける（写し終えたら返す）
    if ((!b)) {
        *why = "no memory";
        return false;
    }
    // 約 100KB を PSRAM へ書くので、アプリ時間に収まらない。書く間は FB を隠す（fassoc.c と同じ。2026-11-15）
    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(false);
    char line[160];
    unsigned at = 0;
    char nm[65];
    memcpy(nm, h->font_name, 64);
    nm[64] = 0;
    snprintf(
        line, sizeof line,
        L("フォント ROM のライセンスとクレジット\n\nROM: %s（版 %lu.%lu、%lu 文字、フラッシュの 0x%08lX から）\n\n"),
        (nm[0] ? nm : "EmbFont16"), (unsigned long)(h->version >> 16),
        (unsigned long)(h->version & 0xFFFFu), (unsigned long)h->char_count,
        (unsigned long)FONT_ROM_BASE);
    at = put(b, at, line, sizeof line);
    at = put(b, at, L("== 収めているフォント（ROM の出所の表）==\n"), 200);
    const char *names = (const char *)(uintptr_t)(FONT_ROM_BASE + NAME_AREA);
    unsigned listed = 0;
    for (unsigned i = 0; (i < NAME_MAX); (i++)) {
        const char *e = ((names + (i * NAME_SIZE)));
        if (((!e[0]) || ((uint8_t)e[0] == 0xFFu)))
            continue;
        char one[NAME_SIZE + 1];
        memcpy(one, e, NAME_SIZE);
        one[NAME_SIZE] = 0;
        snprintf(line, sizeof line, "  %2u  %s\n", i, one);
        at = put(b, at, line, sizeof line);
        listed++;
    }
    if ((!listed))
        at = put(b, at, L("  （表が無い ROM）\n"), 200);
    at = put(b, at, L("\n== ROM のクレジットの区画 ==\n\n"), 200);
    const uint32_t co = h->credits_offset, cs = h->credits_size;
    if (((co && cs) && ((co + cs) <= FONT_ROM_SIZE))) {
        const char *c = (const char *)(uintptr_t)(FONT_ROM_BASE + co);
        unsigned n = 0;
        while ((((n < cs) && c[n]) && ((uint8_t)c[n] != 0xFFu)))
            n++;
        at = put(b, at, c, n);
        if ((n && (c[(n - 1)] != '\n')))
            at = put(b, at, "\n", 2);
    } else
        at = put(b, at, L("（区画が無い）\n"), 200);
    at = put(b, at, L("\n== 組み込んだソフトウェアのライセンス ==\n"), 200);
    for (unsigned i = 0; (i < (sizeof SW_LICENSES / sizeof SW_LICENSES[0]));
         (i++)) {
        const sw_license_t *w = (&SW_LICENSES[i]);
        snprintf(line, sizeof line, "\n--- %s: %s (%s) ---\n\n", w->name,
                 w->use, w->license);
        at = put(b, at, line, sizeof line);
        at = put(b, at, w->text, TEXT_CAP);
    }
    if (fb)
        vga_set_fb_visible(true);
    return ftext_open_mem(
        "LICENSES", (uint8_t *)b, at,
        why); // b は預ける（写し終えたらビュアーが返す。2026-11-15）
}
