// 確定 716 字の GJ 一覧（2026-12-03、α3）。
// 基底と GJ（PUP 第 16 面）の字形を並べ、選んだ PUP を下の入力行へ差し込む。
// 字形は IPAmj（Fonts.cfg の ipa_mj）と、fallback=（acgjm.ttf）で描く。
// 表は docs/data/gj_base_verified.tsv から scripts/make_gjlist.py で作る。
// データは CC BY-SA 2.1 JP（docs/data/LICENSE）。アプリのコードは samples/ と同じ MIT。
#include "sgx_api.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define FB SGX_GFX_FB
#define TA_LT 0

#include "gj716.h"

#define COLS 5
#define ROWS 6
#define PER_PAGE (COLS * ROWS)
#define CELL_W 122
#define CELL_H 58
#define GRID_X 12
#define GRID_Y 48

static uint32_t C(unsigned r, unsigned g, unsigned b) {
    return sgx->gfx_rgb(FB, r, g, b);
}

static const uint32_t BLACK = 0;
static uint32_t white;

static char input[128];
static unsigned input_len;
static unsigned sel;
static unsigned page;

static unsigned utf8_put(uint32_t cp, char *out) {
    if ((cp < 0x80u)) {
        out[0] = (char)cp;
        return 1;
    }
    if ((cp < 0x800u)) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if ((cp < 0x10000u)) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

static void rom(int x, int y, int h, unsigned weight, const char *s,
                uint32_t color) {
    sgx->gfx_font(FB, SGX_FONT_ROM, h, weight, 0, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_text_color(FB, color, TA_LT, 0);
    sgx->gfx_text_out(FB, x, y, s, (uint32_t)strlen(s));
}

static void ttf(const char *file, int x, int y, int h, const char *s,
                uint32_t color) {
    sgx->gfx_font_file(FB, file, h, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_text_color(FB, color, TA_LT, 0);
    sgx->gfx_text_out(FB, x, y, s, (uint32_t)strlen(s));
}

static void cell_rect(unsigned i, int *x, int *y) {
    const unsigned k = (i - (page * PER_PAGE));
    *x = (GRID_X + ((int)(k % COLS) * CELL_W));
    *y = (GRID_Y + ((int)(k / COLS) * CELL_H));
}

// ラベルは ROM（TTF を読み直さないよう、字を描く前にまとめて描く）
static void draw_cell_label(unsigned i) {
    int x, y;
    cell_rect(i, (&x), (&y));
    const gj_entry_t *e = (&GJ716[i]);
    char s[24];
    snprintf(s, sizeof s, "GJ%06u", (unsigned)e->num);
    rom(x + 4, y + 34, 12, SGX_FW_NORMAL, s, C(8, 8, 8));
    snprintf(s, sizeof s, "%06X", (unsigned)e->pup);
    rom(x + 64, y + 34, 12, SGX_FW_NORMAL, s, C(12, 12, 12));
}

static void draw_cell_glyphs(unsigned i) {
    int x, y;
    cell_rect(i, (&x), (&y));
    const gj_entry_t *e = (&GJ716[i]);
    char b[8], p[8];
    unsigned n = utf8_put(e->base, b);
    b[n] = 0;
    n = utf8_put(e->pup, p);
    p[n] = 0;
    ttf("ipa_mj", x + 4, y + 2, 28, b, BLACK);
    ttf("ipa_mj", x + 40, y + 2, 28, p, BLACK);
}

static void draw_border(unsigned i, uint32_t color) {
    int x, y;
    cell_rect(i, (&x), (&y));
    sgx->gfx_pen(FB, color, 2, SGX_PS_SOLID);
    sgx->gfx_brush(FB, 0, SGX_BS_NULL);
    sgx->gfx_rectangle(FB, x + 2, y + 2, (x + CELL_W) - 4, (y + CELL_H) - 4);
}

static void draw_detail(void) {
    const gj_entry_t *e = (&GJ716[sel]);
    char b[8], s[160];
    const unsigned n = utf8_put(e->base, b);
    b[n] = 0;
    if ((e->strokes))
        snprintf(s, sizeof s,
                 "GJ%06u  PUP U+%06X  base %s (U+%04X)  %u strokes",
                 (unsigned)e->num, (unsigned)e->pup, b, (unsigned)e->base,
                 (unsigned)e->strokes);
    else
        snprintf(s, sizeof s, "GJ%06u  PUP U+%06X  base %s (U+%04X)",
                 (unsigned)e->num, (unsigned)e->pup, b, (unsigned)e->base);
    sgx->gfx_fill_rect(FB, 0, 406, 640, 430, white);
    ttf("ipa_mj", 12, 408, 14, s, C(0, 0, 0));
}

static void draw_input(void) {
    sgx->gfx_fill_rect(FB, 0, 432, 640, 480, white);
    ttf("ipa_mj", 12, 438, 14, "Input:", C(8, 8, 8));
    if ((input_len))
        ttf("ipa_mj", 70, 432, 24, input, C(0, 0, 0));
    else
        ttf("ipa_mj", 70, 440, 12,
            "Enter inserts the selected PUP   BS deletes   ESC quits",
            C(18, 18, 18));
}

static void draw_header(void) {
    char s[32];
    sgx->gfx_fill_rect(FB, 0, 0, 640, 40, white);
    rom(12, 2, 18, SGX_FW_BOLD, "GJ list (verified 716)", C(0, 0, 0));
    snprintf(s, sizeof s, "page %u / %u", page + 1u,
             ((GJ716_COUNT + PER_PAGE) - 1u) / PER_PAGE);
    rom(520, 4, 14, SGX_FW_NORMAL, s, C(8, 8, 8));
    rom(12, 24, 12, SGX_FW_NORMAL,
        "arrows: select   PgUp/PgDn: page   Enter: insert   BS: delete   ESC: quit",
        C(12, 12, 12));
}

static void draw_page(void) {
    draw_header();
    sgx->gfx_fill_rect(FB, 0, 40, 640, 406, white);
    for (unsigned i = 0; (i < PER_PAGE); i++) {
        const unsigned k = ((page * PER_PAGE) + i);
        if ((k >= GJ716_COUNT))
            break;
        draw_cell_label(k);
    }
    for (unsigned i = 0; (i < PER_PAGE); i++) {
        const unsigned k = ((page * PER_PAGE) + i);
        if ((k >= GJ716_COUNT))
            break;
        draw_cell_glyphs(k);
    }
    draw_border(sel, C(31, 0, 0));
    draw_detail();
    draw_input();
}

static void insert_pup(void) {
    char b[8];
    const unsigned n = utf8_put(GJ716[sel].pup, b);
    if (((input_len + n) < sizeof input)) {
        memcpy((input + input_len), b, n);
        input_len += n;
        input[input_len] = 0;
    }
}

static void delete_pup(void) {
    if ((!input_len))
        return;
    unsigned i = (input_len - 1u);
    while (((i > 0u) && (((unsigned char)input[i] & 0xC0u) == 0x80u)))
        i--;
    input_len = i;
    input[input_len] = 0;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    sgx = api;
    if ((api->size < (offsetof(sgx_api_t, gfx_font_file) +
                      sizeof(api->gfx_font_file)))) {
        api->term_write("needs SGX ABI 5.24\n", 20);
        return 1;
    }
    const char *e = api->set_mode(2);
    if (e) {
        api->term_write(e, (unsigned)strlen(e));
        return 1;
    }
    white = C(31, 31, 31);
    if ((sgx->gfx_font_file(FB, "ipa_mj", 28, SGX_FW_NORMAL, 0, 0))) {
        sgx->gfx_reset(FB);
        sgx->gfx_fill_rect(FB, 0, 0, 640, 480, white);
        rom(12, 40, 14, SGX_FW_NORMAL,
            "Install IPAmj Mincho (ipamjm.ttf) and set", C(31, 0, 0));
        rom(12, 60, 14, SGX_FW_NORMAL,
            "ipa_mj in S:/SystemSettings/Fonts.cfg.", C(31, 0, 0));
        sgx->key(true);
        api->set_mode(1);
        return 1;
    }
    sgx->gfx_reset(FB);
    sgx->gfx_aa(FB, false);
    sgx->gfx_fill_rect(FB, 0, 0, 640, 480, white);
    draw_page();
    for (;;) {
        const int k = sgx->key(true);
        if ((k < 0))
            continue;
        // UART から来たキーには SGX_KEY_UART が付く（USB のキーには付かない）
        const int key = (k & 0x7FFFu);
        const unsigned old = sel;
        if ((key == SGX_KEY_ESC))
            break;
        if ((key == SGX_KEY_LEFT)) {
            if (((sel % COLS) != 0u))
                sel--;
        } else if ((key == SGX_KEY_RIGHT)) {
            if ((((sel % COLS) != (COLS - 1u)) && ((sel + 1u) < GJ716_COUNT)))
                sel++;
        } else if ((key == SGX_KEY_UP)) {
            if ((sel >= COLS))
                sel -= COLS;
        } else if ((key == SGX_KEY_DOWN)) {
            if (((sel + COLS) < GJ716_COUNT))
                sel += COLS;
        } else if ((key == SGX_KEY_PGUP)) {
            sel = ((sel >= PER_PAGE) ? (sel - PER_PAGE) : 0u);
        } else if ((key == SGX_KEY_PGDN)) {
            sel = (((sel + PER_PAGE) < GJ716_COUNT) ? (sel + PER_PAGE)
                                                    : (GJ716_COUNT - 1u));
        } else if ((key == SGX_KEY_HOME)) {
            sel = 0;
        } else if ((key == SGX_KEY_END)) {
            sel = (GJ716_COUNT - 1u);
        } else if ((key == SGX_KEY_ENTER)) {
            insert_pup();
            draw_input();
        } else if ((key == SGX_KEY_BS)) {
            delete_pup();
            draw_input();
        }
        if ((sel != old)) {
            const unsigned np = (sel / PER_PAGE);
            if ((np != page)) {
                page = np;
                draw_page();
            } else {
                draw_border(old, white);
                draw_border(sel, C(31, 0, 0));
                draw_detail();
            }
        }
    }
    api->set_mode(1);
    return 0;
}
