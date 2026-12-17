// SGX 共通の文字選択ダイアログ（ABI 5.41、2026-12-12、α4）。
// 一覧から入力字を選ぶ（記号・ひらがな・カタカナ・漢字・GJ の字）と、
// 1 つの字の異体字（IVS）を選ぶ。描く先は FB（モード 2・3・4・7）、
// 字は ipa_mj（GJ の字は Fonts.cfg の fallback）で描く。ファイラーの
// テキスト面の IME では ROM フォントで描くので、GJ の字も異体字も出せない。
// 中身は Fumit の文字一覧（F3）を写したもの。
#include "sgx_char_select.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define FB SGX_GFX_FB
#define CS_FONT "ipa_mj"
#define CS_GJ_MAX 16384u // 第 16 面の字の数の上限（GJ は 9,420）
#define CS_VS_MAX 64u    // 1 字の異体字の上限（ipa_mj の最多は 30 余り）

// 一覧の升（Fumit の文字一覧と同じ）
#define LCOLS 20u
#define LROWS 23u
#define LPER (LCOLS * LROWS)
#define LCELLX 32
#define LCELLY 18
#define LTOP 22

// 異体字の升
#define VCOLS 8u
#define VROWS 5u
#define VPER (VCOLS * VROWS)
#define VCELLX 76
#define VCELLY 80
#define VTOP 40

#define FOOT_Y 458

static const struct {
    uint32_t start, end;
    const char *name;
} BLOCKS[] = {
    {0x3000u, 0x303Fu, "記号"},
    {0x3041u, 0x309Fu, "ひらがな"},
    {0x30A1u, 0x30FFu, "カタカナ"},
    {0x4E00u, 0x9FFFu, "漢字"},
};
#define NBLOCK_BMP 4u
#define NBLOCK (NBLOCK_BMP + 1u) // 最後は第 16 面（GJ の字）

typedef struct {
    const sgx_api_t *api;
    const sgx_cs_env_t *env;
    uint32_t *pup; // 第 16 面の字（予備のフォントの cmap から）
    uint32_t npup;
    unsigned block;
    uint32_t sel; // ブロックの中の位置
} cs_t;

static unsigned utf8_put(uint32_t cp, char *o) {
    if ((cp < 0x80u)) {
        o[0] = (char)cp;
        return 1;
    }
    if ((cp < 0x800u)) {
        o[0] = (char)(0xC0u | (cp >> 6));
        o[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if ((cp < 0x10000u)) {
        o[0] = (char)(0xE0u | (cp >> 12));
        o[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        o[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    o[0] = (char)(0xF0u | (cp >> 18));
    o[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    o[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    o[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

static uint32_t col(const cs_t *s, unsigned r, unsigned g, unsigned b) {
    return s->api->gfx_rgb(FB, r, g, b);
}

static uint32_t block_size(const cs_t *s) {
    if ((s->block == NBLOCK_BMP))
        return s->npup;
    return (((BLOCKS[s->block].end - BLOCKS[s->block].start) + 1u));
}
static uint32_t block_cp(const cs_t *s, uint32_t i) {
    if ((s->block == NBLOCK_BMP))
        return s->pup[i];
    return ((BLOCKS[s->block].start + i));
}
static const char *block_name(const cs_t *s) {
    return (((s->block < NBLOCK_BMP) ? BLOCKS[s->block].name : "GJ"));
}

static void text(const cs_t *s, int x, int y, const char *t, uint32_t c) {
    s->api->gfx_text_color(FB, c, SGX_TA_LEFT, 0);
    s->api->gfx_text_out(FB, x, y, t, (uint32_t)strlen(t));
}

static int font(const cs_t *s, int h) {
    const int r = s->api->gfx_font_file(FB, CS_FONT, h, SGX_FW_NORMAL, 0, 0);
    s->api->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    return r;
}

static void footer(const cs_t *s, const char *t) {
    s->api->gfx_fill_rect(FB, 0, (FOOT_Y - 2), 640, 480, col(s, 0, 0, 16));
    text(s, 8, FOOT_Y, t, col(s, 31, 31, 31));
}

static void draw_list_header(const cs_t *s, const char *title) {
    const sgx_api_t *a = s->api;
    a->gfx_fill_rect(FB, 0, 0, 640, (LTOP - 1), col(s, 31, 31, 31));
    char b[160];
    const uint32_t n = block_size(s);
    const uint32_t page = ((s->sel / LPER));
    const uint32_t cur = block_cp(s, s->sel);
    // GJ の字は PUP の順に並べる。GJ 名の順とは GJ009175 から先が食い違うので、
    // GJ 名は出さない（名前の表は CC BY-SA のデータで、ファームに持たない）
    snprintf(b, sizeof b, "%s  [%s]  U+%04lX  %lu/%lu  (%lu/%lu)", title,
             block_name(s), (unsigned long)cur, (unsigned long)(page + 1u),
             (unsigned long)(((n + LPER) - 1u) / LPER),
             (unsigned long)(s->sel + 1u), (unsigned long)n);
    text(s, 8, 2, b, col(s, 0, 0, 0));
}

static void draw_list_cell(const cs_t *s, uint32_t i, uint32_t base,
                           bool fill_white) {
    const sgx_api_t *a = s->api;
    const uint32_t off = ((i - base));
    const uint32_t cp = block_cp(s, i);
    const int x = (int)((off % LCOLS) * LCELLX);
    const int y = (int)(LTOP + ((off / LCOLS) * LCELLY));
    const bool has_vs = ((s->env->ivs(cp, NULL, 0) > 0u));
    uint32_t fg = col(s, 0, 0, 0);
    if ((i == s->sel)) {
        a->gfx_fill_rect(FB, x, y, ((x + LCELLX) - 1), ((y + LCELLY) - 1),
                         col(s, 0, 0, 31));
        fg = col(s, 31, 31, 31);
    } else if (has_vs) { // 異体字のある字は淡い黄色
        a->gfx_fill_rect(FB, x, y, ((x + LCELLX) - 1), ((y + LCELLY) - 1),
                         col(s, 31, 30, 20));
    } else if (fill_white) {
        a->gfx_fill_rect(FB, x, y, ((x + LCELLX) - 1), ((y + LCELLY) - 1),
                         col(s, 31, 31, 31));
    }
    char u[4];
    const unsigned k = utf8_put(cp, u);
    a->gfx_text_color(FB, fg, SGX_TA_LEFT, 0);
    a->gfx_text_out(FB, (x + 8), (y + 1), u, k);
}

static void draw_list(const cs_t *s, const char *title) {
    const sgx_api_t *a = s->api;
    a->gfx_fill_rect(FB, 0, 0, 640, 480, col(s, 31, 31, 31));
    const uint32_t n = block_size(s);
    const uint32_t page = ((s->sel / LPER));
    const uint32_t base = ((page * LPER));
    draw_list_header(s, title);
    for (uint32_t off = 0; (off < LPER); (off++)) {
        const uint32_t i = ((base + off));
        if ((i >= n))
            break;
        draw_list_cell(s, i, base, false);
    }
    footer(s, "矢印 選ぶ  Tab 種類  PgUp/PgDn 頁  V 異体字（黄）  "
              "Enter 決定  ESC やめる");
}

static void draw_variant_cell(const cs_t *s, uint32_t cp, const uint32_t *vs,
                              unsigned i, unsigned page, unsigned sel) {
    const sgx_api_t *a = s->api;
    const unsigned off = ((i - (page * VPER)));
    const int x = (int)(8u + ((off % VCOLS) * VCELLX));
    const int y = (int)(VTOP + ((off / VCOLS) * VCELLY));
    const uint32_t bg = ((i == sel) ? col(s, 0, 0, 31) : col(s, 31, 31, 31));
    const uint32_t fg = ((i == sel) ? col(s, 31, 31, 31) : col(s, 0, 0, 0));
    a->gfx_fill_rect(FB, x, y, ((x + VCELLX) - 4), ((y + VCELLY) - 4), bg);
    font(s, 16);
    char b[32];
    if (i)
        snprintf(b, sizeof b, "VS%lu", (unsigned long)((vs[(i - 1u)] -
                                                        0xE0100u) + 17u));
    else
        snprintf(b, sizeof b, "基底");
    text(s, (x + 4), ((y + VCELLY) - 24), b, fg);
    font(s, 48);
    char u[8];
    unsigned k = utf8_put(cp, u);
    if (i)
        k += utf8_put(vs[(i - 1u)], (u + k));
    a->gfx_text_color(FB, fg, SGX_TA_LEFT, 0);
    a->gfx_text_out(FB, (x + 12), (y + 4), u, k);
    font(s, 16);
}

static void draw_variants(const cs_t *s, uint32_t cp, const uint32_t *vs,
                          unsigned nv, unsigned sel) {
    const sgx_api_t *a = s->api;
    a->gfx_fill_rect(FB, 0, 0, 640, 480, col(s, 31, 31, 31));
    font(s, 16);
    char b[160];
    snprintf(b, sizeof b, "異体字  U+%04lX  %u 件（先頭は基底の字）",
             (unsigned long)cp, nv);
    text(s, 8, 4, b, col(s, 0, 0, 0));
    const unsigned page = ((sel / VPER));
    for (unsigned off = 0; (off < VPER); (off++)) {
        const unsigned i = (((page * VPER) + off));
        if ((i > nv))
            break;
        const int x = (int)(8u + ((off % VCOLS) * VCELLX));
        const int y = (int)(VTOP + ((off / VCOLS) * VCELLY));
        uint32_t fg = col(s, 0, 0, 0);
        if ((i == sel)) {
            a->gfx_fill_rect(FB, x, y, ((x + VCELLX) - 4), ((y + VCELLY) - 4),
                             col(s, 0, 0, 31));
            fg = col(s, 31, 31, 31);
        }
        if (i)
            snprintf(b, sizeof b, "VS%lu", (unsigned long)((vs[(i - 1u)] -
                                                            0xE0100u) + 17u));
        else
            snprintf(b, sizeof b, "基底");
        text(s, (x + 4), ((y + VCELLY) - 24), b, fg);
    }
    font(s, 48);
    char u[8];
    for (unsigned off = 0; (off < VPER); (off++)) {
        const unsigned i = (((page * VPER) + off));
        if ((i > nv))
            break;
        const int x = (int)(8u + ((off % VCOLS) * VCELLX));
        const int y = (int)(VTOP + ((off / VCOLS) * VCELLY));
        unsigned k = utf8_put(cp, u);
        if (i)
            k += utf8_put(vs[(i - 1u)], (u + k));
        a->gfx_text_color(FB,
                          ((i == sel) ? col(s, 31, 31, 31) : col(s, 0, 0, 0)),
                          SGX_TA_LEFT, 0);
        a->gfx_text_out(FB, (x + 12), (y + 4), u, k);
    }
    font(s, 16);
    footer(s, "矢印 選ぶ  Enter 決定  ESC 戻る");
}

// 異体字を選ぶ。決めたら out に書いた長さ、やめたら 0、戻るなら -1
static int pick_variant(cs_t *s, uint32_t cp, char *out, uint32_t out_size,
                        bool back_ok) {
    uint32_t vs[CS_VS_MAX];
    const unsigned nv = s->env->ivs(cp, vs, CS_VS_MAX);
    if ((!nv))
        return -SGX_ENOENT; // -1 は back_ok 時の戻り値と同じ
    unsigned sel = 0; // 0 = 基底の字、1.. = 異体字
    unsigned prev_sel = 0;
    unsigned prev_page = 0xFFFFu;
    for (;;) {
        const unsigned page = ((sel / VPER));
        if ((page != prev_page)) {
            draw_variants(s, cp, vs, nv, sel);
            prev_page = page;
            prev_sel = sel;
        } else if ((sel != prev_sel)) {
            draw_variant_cell(s, cp, vs, prev_sel, page, sel);
            draw_variant_cell(s, cp, vs, sel, page, sel);
            prev_sel = sel;
        }
        int k = s->api->key(true);
        if (((k < 0) || s->api->stop_requested()))
            return 0;
        k &= 0xFFFF;
        if ((k == SGX_KEY_ESC))
            return ((back_ok ? -1 : 0));
        if (((k == SGX_KEY_LEFT) && (sel > 0u)))
            sel--;
        else if (((k == SGX_KEY_RIGHT) && (sel < nv)))
            sel++;
        else if (((k == SGX_KEY_UP) && (sel >= VCOLS)))
            sel -= VCOLS;
        else if ((k == SGX_KEY_DOWN))
            sel = ((((sel + VCOLS) <= nv) ? (sel + VCOLS) : nv));
        else if ((k == SGX_KEY_ENTER)) {
            char u[8];
            unsigned n = utf8_put(cp, u);
            if (sel)
                n += utf8_put(vs[(sel - 1u)], (u + n));
            if (((n + 1u) > out_size))
                return -SGX_EINVAL;
            memcpy(out, u, n);
            out[n] = '\0';
            return (int)n;
        }
    }
}

static void list_move(cs_t *s, int k) {
    const uint32_t n = block_size(s);
    if ((!n))
        return;
    if (((k == SGX_KEY_LEFT) && (s->sel > 0u)))
        s->sel--;
    else if (((k == SGX_KEY_RIGHT) && ((s->sel + 1u) < n)))
        s->sel++;
    else if (((k == SGX_KEY_UP) && (s->sel >= LCOLS)))
        s->sel -= LCOLS;
    else if (((k == SGX_KEY_DOWN) && ((s->sel + LCOLS) < n)))
        s->sel += LCOLS;
    else if ((k == SGX_KEY_PGUP))
        s->sel = (((s->sel >= LPER) ? (s->sel - LPER) : 0u));
    else if ((k == SGX_KEY_PGDN))
        s->sel = ((((s->sel + LPER) < n) ? (s->sel + LPER) : (n - 1u)));
    else if ((k == SGX_KEY_HOME))
        s->sel = 0;
    else if ((k == SGX_KEY_END))
        s->sel = ((n - 1u));
}

// 始めの字 cp のあるブロックと位置
static void list_start(cs_t *s, uint32_t cp) {
    s->block = 3; // 既定は漢字
    s->sel = 0;
    for (unsigned b = 0; (b < NBLOCK_BMP); (b++)) {
        if (((cp >= BLOCKS[b].start) && (cp <= BLOCKS[b].end))) {
            s->block = b;
            s->sel = ((cp - BLOCKS[b].start));
            return;
        }
    }
    for (uint32_t i = 0; (i < s->npup); (i++)) {
        if ((s->pup[i] == cp)) {
            s->block = NBLOCK_BMP;
            s->sel = i;
            return;
        }
    }
}

int sgx_char_select_run(const sgx_api_t *api, const sgx_cs_env_t *env,
                        const char *title, uint32_t cp, uint32_t flags,
                        char *out, uint32_t out_size) {
    if (((((!api) || (!env)) || (!out)) || (out_size < 2u)))
        return -SGX_EINVAL;
    out[0] = '\0';
    cs_t s;
    memset((&s), 0, sizeof s);
    s.api = api;
    s.env = env;
    api->gfx_reset(FB);
    api->gfx_aa(FB, true);
    const int fr = font((&s), 16);
    if (fr)
        return fr; // ipa_mj をインストールしていない（-SGX_ENOENT）など
    if ((flags & SGX_CS_VARIANTS)) {
        if ((!cp))
            return -SGX_EINVAL;
        return pick_variant((&s), cp, out, out_size, false);
    }
    // 第 16 面（GJ）の字は予備のフォントの cmap から並べる。
    // データの表をファームに持たない（GJ の表は CC BY-SA）
    const uint32_t np = env->pup_list(NULL, 0);
    if (np) {
        const uint32_t cap = (((np < CS_GJ_MAX) ? np : CS_GJ_MAX));
        s.pup = (uint32_t *)env->alloc((cap * sizeof(uint32_t)));
        if (s.pup)
            s.npup = env->pup_list(s.pup, cap);
        if ((s.npup > cap))
            s.npup = cap;
    }
    const unsigned nblock = ((s.npup ? NBLOCK : NBLOCK_BMP));
    list_start((&s), cp);
    if ((s.block >= nblock))
        s.block = 3;
    const char *t = ((title ? title : "文字の一覧"));
    int ret = 0;
    bool need_full = true;
    unsigned prev_block = s.block;
    uint32_t prev_page = 0xFFFFFFFFu;
    uint32_t prev_sel = s.sel;
    for (;;) {
        const uint32_t page = ((s.sel / LPER));
        if ((need_full || ((s.block != prev_block) || (page != prev_page)))) {
            draw_list((&s), t);
            need_full = false;
            prev_block = s.block;
            prev_page = page;
            prev_sel = s.sel;
        } else if ((s.sel != prev_sel)) {
            const uint32_t base = ((page * LPER));
            draw_list_header((&s), t);
            draw_list_cell((&s), prev_sel, base, true);
            draw_list_cell((&s), s.sel, base, true);
            prev_sel = s.sel;
        }
        int k = api->key(true);
        if (((k < 0) || api->stop_requested()))
            break;
        k &= 0xFFFF;
        if ((k == SGX_KEY_ESC))
            break;
        if ((k == SGX_KEY_TAB)) {
            s.block = (((s.block + 1u) % nblock));
            s.sel = 0;
        } else if (((k == 'v') || (k == 'V'))) {
            const uint32_t c = block_cp((&s), s.sel);
            const int r = pick_variant((&s), c, out, out_size, true);
            font((&s), 16);
            need_full = true;
            if ((r >= 0)) {
                ret = r;
                break;
            }
        } else if ((k == SGX_KEY_ENTER)) {
            char u[4];
            const unsigned n = utf8_put(block_cp((&s), s.sel), u);
            if (((n + 1u) > out_size)) {
                ret = -SGX_EINVAL;
                break;
            }
            memcpy(out, u, n);
            out[n] = '\0';
            ret = (int)n;
            break;
        } else {
            list_move((&s), k);
        }
    }
    if (s.pup)
        env->free(s.pup);
    return ret;
}
