// TrueType の見本（2026-12-02、ユーザー指示）。samples/ruby/ttfdemo.rb・
// samples/python/ttfdemo.py・samples/basic/ttfdemo.bas と同じ絵。
// 画面モード 2（RGB555）で 3 枚:
//   1 インストールしたフォント（それぞれの字で名前と見本）
//   2 大きさ・太字・斜体・下線・異体字セレクタ（IVS）
//   3 アンチエイリアスの見本（40px の斎藤・渡辺の異体字）
// ラベルも同じ TTF で描く（ROM に替えると TTF を手放し、大きいフォントを読み直すため）。
#include "sgx_api.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define FB SGX_GFX_FB
// 左・上（SGX_TA_LEFT と SGX_TA_TOP はどちらも 0。並べると重複式になる）
#define TA_LT 0

static uint32_t C(unsigned r, unsigned g, unsigned b) {
    return sgx->gfx_rgb(FB, r, g, b);
}
static void clear(bool aa) {
    sgx->gfx_reset(FB);
    sgx->gfx_aa(FB, aa); // 1・2 枚目は AA 無し、3・4 枚目だけ AA
    sgx->gfx_fill_rect(FB, 0, 0, 640, 480, C(31, 31, 31));
}
static void rom_text(int x, int y, unsigned h, unsigned weight,
                     const char *s, uint32_t color) {
    sgx->gfx_font(FB, SGX_FONT_ROM, (int32_t)h, weight, 0, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_text_color(FB, color, TA_LT, 0);
    sgx->gfx_text_out(FB, x, y, s, (uint32_t)strlen(s));
}
static void ttf_text(const char *file, int x, int y, int h, unsigned weight,
                     unsigned flags, const char *s, uint32_t color) {
    sgx->gfx_font_file(FB, file, h, weight, flags, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_text_color(FB, color, TA_LT, 0);
    sgx->gfx_text_out(FB, x, y, s, (uint32_t)strlen(s));
}
static void status(const char *s) {
    // フォントの読み込み待ちを下に出す（止まって見えないように。2026-12-02）
    sgx->gfx_fill_rect(FB, 8, 408, 308, 430, C(31, 31, 31));
    if (s)
        rom_text(12, 412, 14, SGX_FW_NORMAL, s, C(12, 12, 12));
}

static void title(const char *s) {
    rom_text(16, 8, 24, SGX_FW_BOLD, s, C(0, 0, 0));
    const char *h = "any key: next   ESC: quit";
    sgx->gfx_font(FB, SGX_FONT_ROM, 14, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_text_color(FB, C(8, 8, 8), (SGX_TA_RIGHT | SGX_TA_TOP), 0);
    sgx->gfx_text_out(FB, 624, 436, h, (uint32_t)strlen(h));
}
static int wait_next(void) {
    for (;;) {
        const int k = sgx->key(true);
        if ((k >= 0))
            return ((((k & 0xFF) == 0x1B) ? -1 : 0));
    }
}

typedef struct {
    const char *file, *label, *sample;
} item_t;

static const item_t ITEMS[] = {
    {"ipag.ttf", "IPA Gothic", "日本語 あア漢 Ag"},
    {"ipam.ttf", "IPA Mincho", "日本語 あア漢 Ag"},
    {"ipagp.ttf", "IPA Gothic P", "日本語 あア漢 Ag"},
    {"ipamp.ttf", "IPA Mincho P", "日本語 あア漢 Ag"},
    {"ipaexg.ttf", "IPAex Gothic", "日本語 あア漢 Ag"},
    {"ipaexm.ttf", "IPAex Mincho", "日本語 あア漢 Ag"},
    {"ipamjm.ttf", "IPAmj Mincho", "侮 高 齋 あ"},
    {"NotoSansJP-Regular.ttf", "Noto Sans JP", "日本語 あア漢 Ag"},
    {"NotoSansJP-Bold.ttf", "Noto Sans JP Bold", "日本語 あア漢 Ag"},
    {"NotoSansMono-Regular.ttf", "Noto Sans Mono", "Ag 123 []{}"},
};

static void page_fonts(void) {
    clear(false);
    title("1. installed fonts (TrueType)");
    for (unsigned i = 0; (i < (sizeof ITEMS / sizeof ITEMS[0])); i++) {
        const item_t *it = (&ITEMS[i]);
        const int y = (44 + (int)(i * 37u));
        char load[64];
        snprintf(load, sizeof load, "loading %s ...", it->file);
        status(load);
        if ((!sgx->gfx_font_file(FB, it->file, 14, SGX_FW_NORMAL, 0, 0))) {
            sgx->gfx_text_color(FB, C(8, 8, 8),
                                TA_LT, 0);
            sgx->gfx_text_out(FB, 12, (y + 6), it->label,
                              (uint32_t)strlen(it->label));
            sgx->gfx_font_file(FB, it->file, 24, SGX_FW_NORMAL, 0, 0);
            sgx->gfx_text_color(FB, C(0, 0, 0),
                                TA_LT, 0);
            sgx->gfx_text_out(FB, 176, y, it->sample,
                              (uint32_t)strlen(it->sample));
        } else {
            rom_text(12, (y + 6), 14, SGX_FW_NORMAL, it->label, C(8, 8, 8));
            rom_text(176, (y + 4), 14, SGX_FW_NORMAL, "(not installed)",
                     C(18, 0, 0));
        }
    }
    status(NULL);
}

static const char *pick_ja_font(void) {
    static const char *const list[] = {"ipamjm.ttf", "NotoSansJP-Regular.ttf",
                                       "ipag.ttf", "ipaexg.ttf"};
    for (unsigned i = 0; (i < (sizeof list / sizeof list[0])); i++) {
        if ((!sgx->gfx_font_file(FB, list[i], 16, SGX_FW_NORMAL, 0, 0)))
            return list[i];
    }
    return NULL;
}

static void page_sizes(void) {
    clear(false);
    title("2. sizes, styles and IVS");
    const char *font = pick_ja_font();
    if ((!font)) {
        rom_text(20, 60, 20, SGX_FW_NORMAL,
                 "No TrueType font is installed.", C(31, 20, 20));
        rom_text(20, 90, 20, SGX_FW_NORMAL,
                 "Install one from the filer menu.", C(31, 20, 20));
        return;
    }
    static const int SIZES[] = {16, 24, 32, 48};
    int y = 44;
    for (unsigned i = 0; (i < (sizeof SIZES / sizeof SIZES[0])); i++) {
        const int h = SIZES[i];
        char b[24];
        snprintf(b, sizeof b, "%d px", h);
        ttf_text(font, 560, (y + (h / 3)), 14, SGX_FW_NORMAL, 0, b,
                 C(12, 12, 12));
        ttf_text(font, 16, y, h, SGX_FW_NORMAL, 0, "日本語 Ag 123",
                 C(0, 0, 0));
        y += (h + 10);
    }
    y = 250;
    ttf_text(font, 12, y, 14, SGX_FW_NORMAL, 0, "bold", C(8, 8, 8));
    ttf_text(font, 90, y, 28, SGX_FW_BOLD, 0, "日本語 Ag", C(12, 8, 0));
    y += 34;
    ttf_text(font, 12, y, 14, SGX_FW_NORMAL, 0, "italic", C(8, 8, 8));
    ttf_text(font, 90, y, 28, SGX_FW_NORMAL, SGX_FF_ITALIC, "日本語 Ag",
             C(0, 10, 12));
    y += 34;
    ttf_text(font, 12, y, 14, SGX_FW_NORMAL, 0, "underline", C(8, 8, 8));
    ttf_text(font, 120, y, 28, SGX_FW_NORMAL, SGX_FF_UNDERLINE, "日本語 Ag",
             C(0, 0, 0));
    ttf_text(font, 12, 356, 14, SGX_FW_NORMAL, 0,
             "IVS: 侮 (U+4FAE)  /  侮 + U+FE00", C(8, 8, 8));
    if ((!sgx->gfx_font_file(FB, "ipamjm.ttf", 56, SGX_FW_NORMAL, 0, 0))) {
        sgx->gfx_text_color(FB, C(12, 8, 0), TA_LT, 0);
        sgx->gfx_text_out(FB, 40, 378, "侮", (uint32_t)strlen("侮"));
        sgx->gfx_text_out(FB, 220, 378, "侮︀",
                          (uint32_t)strlen("侮︀"));
    }
}

typedef struct {
    const char *label;
    const char *text[6];
    const char *sel[6];
    unsigned n;
} ivs_row_t;

static const ivs_row_t IVS_ROWS[] = {
    {"斎 U+658E", {"斎", "斎󠄂"}, {"base", "E0102"}, 2},
    {"藤 U+85E4", {"藤", "藤󠄃", "藤󠄄", "藤󠄅", "藤󠄆"}, {"base", "E0103", "E0104", "E0105", "E0106"}, 5},
    {"渡 U+6E21", {"渡"}, {"base"}, 1},
    {"辺 U+8FBA", {"辺", "辺󠄂"}, {"base", "E0102"}, 2},
    {"齋 U+9F4B", {"齋", "齋󠄃", "齋󠄄", "齋󠄅", "齋󠄆"}, {"base", "E0103", "E0104", "E0105", "E0106"}, 5},
    {"邊 U+908A", {"邊", "邊󠄉", "邊󠄊", "邊󠄋", "邊󠄌", "邊󠄍"}, {"base", "E0109", "E010A", "E010B", "E010C", "E010D"}, 6},
};

static void page_ivs(void) {
    clear(true);
    title("3. anti-aliasing and IVS (40 px)");
    if ((sgx->gfx_font_file(FB, "ipamjm.ttf", 40, SGX_FW_NORMAL, 0, 0))) {
        rom_text(20, 60, 20, SGX_FW_NORMAL,
                 "Install IPAmj Mincho (ipamjm.ttf).", C(31, 20, 20));
        return;
    }
    for (unsigned i = 0; (i < (sizeof IVS_ROWS / sizeof IVS_ROWS[0])); i++) {
        const ivs_row_t *r = (&IVS_ROWS[i]);
        const int y = (44 + (int)(i * 60u));
        ttf_text("ipamjm.ttf", 12, (y + 8), 14, SGX_FW_NORMAL, 0, r->label,
                 C(8, 8, 8));
        for (unsigned k = 0; (k < r->n); k++) {
            const int x = (140 + (int)(k * 82u));
            ttf_text("ipamjm.ttf", (x + 4), (y + 44), 14, SGX_FW_NORMAL, 0,
                     r->sel[k], C(12, 12, 12));
            ttf_text("ipamjm.ttf", x, y, 40, SGX_FW_NORMAL, 0, r->text[k],
                     C(0, 0, 0));
        }
    }
}

static void page_gj(void) {
    clear(true);
    title("4. GJ Mincho (additional chars)");
    if ((sgx->gfx_font_file(FB, "ipamjm.ttf", 14, SGX_FW_NORMAL, 0, 0))) {
        rom_text(20, 60, 20, SGX_FW_NORMAL,
                 "Install IPAmj Mincho (ipamjm.ttf).", C(18, 0, 0));
        return;
    }
    ttf_text("ipamjm.ttf", 12, 68, 14, SGX_FW_NORMAL, 0, "IPAmj base",
             C(8, 8, 8));
    ttf_text("ipamjm.ttf", 180, 60, 40, SGX_FW_NORMAL, 0, "日高齋侮",
             C(0, 0, 0));
    ttf_text("ipamjm.ttf", 12, 168, 14, SGX_FW_NORMAL, 0, "GJ (PUP)",
             C(8, 8, 8));
    ttf_text("ipamjm.ttf", 180, 160, 40, SGX_FW_NORMAL, 0, "􀀀􀀁􀀂􀀃",
             C(0, 0, 0));
    ttf_text("ipamjm.ttf", 12, 270, 14, SGX_FW_NORMAL, 0,
             "Fonts.cfg: fallback=A:/Fonts/acgjm.ttf", C(8, 8, 8));
    ttf_text("ipamjm.ttf", 12, 318, 14, SGX_FW_NORMAL, 0,
             "base (IPAmj) -> GJ (PUP), verified 716", C(8, 8, 8));
    static const struct {
        const char *base, *pup, *gj;
        int x;
    } P[] = {{"中", "\xF4\x80\x80\x87", "GJ000008", 20},
             {"丈", "\xF4\x80\x9E\xBE", "GJ009176", 220},
             {"人", "\xF4\x80\xB8\xA6", "GJ009178", 420}};
    for (unsigned i = 0; (i < (sizeof P / sizeof P[0])); i++) {
        ttf_text("ipamjm.ttf", P[i].x, 340, 32, SGX_FW_NORMAL, 0, P[i].base,
                 C(0, 0, 0));
        ttf_text("ipamjm.ttf", P[i].x, 390, 14, SGX_FW_NORMAL, 0, P[i].gj,
                 C(8, 8, 8));
        ttf_text("ipamjm.ttf", (P[i].x + 80), 340, 32, SGX_FW_NORMAL, 0,
                 P[i].pup, C(0, 0, 0));
    }
}

static void page_styles(void) {
    clear(true);
    title("5. alpha, outline and shadow");
    sgx->gfx_fill_rect(FB, 0, 36, 320, 250, C(0, 24, 0));
    sgx->gfx_fill_rect(FB, 320, 36, 640, 250, C(24, 0, 0));
    static const unsigned char BODY[] = {255, 128, 255, 128};
    static const unsigned char AA[] = {255, 255, 64, 64};
    static const char *const LABEL[] = {"100%", "50%", "edge 25%", "50%/25%"};
    for (unsigned i = 0; (i < 4u); i++) {
        const int y = (44 + (int)(i * 50u));
        sgx->gfx_text_alpha(FB, 255, 255);
        ttf_text("ipamjm.ttf", 8, (y + 12), 14, SGX_FW_NORMAL, 0, LABEL[i],
                 C(31, 31, 31));
        sgx->gfx_font_file(FB, "ipamjm.ttf", 40, SGX_FW_NORMAL, 0, 0);
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
        sgx->gfx_text_alpha(FB, BODY[i], AA[i]);
        sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
        sgx->gfx_text_out(FB, 70, y, "日本語", (uint32_t)strlen("日本語"));
        sgx->gfx_text_out(FB, 390, y, "日本語", (uint32_t)strlen("日本語"));
    }
    sgx->gfx_text_alpha(FB, 255, 255);
    sgx->gfx_font_file(FB, "ipamjm.ttf", 48, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_text_outline(FB, C(31, 0, 0), 2);
    sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
    sgx->gfx_text_out(FB, 40, 270, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_outline(FB, C(0, 0, 31), 4);
    sgx->gfx_text_out(FB, 240, 270, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_outline(FB, C(0, 0, 0), 2);
    sgx->gfx_text_color(FB, C(31, 31, 0), TA_LT, 0);
    sgx->gfx_text_out(FB, 440, 270, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_outline(FB, 0, 0);
    sgx->gfx_font_file(FB, "ipamjm.ttf", 40, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
    sgx->gfx_text_shadow(FB, C(0, 0, 0), 4, 4, 128);
    sgx->gfx_text_out(FB, 40, 330, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_shadow(FB, C(31, 0, 0), -3, 3, 255);
    sgx->gfx_text_out(FB, 240, 330, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_shadow(FB, C(0, 0, 31), 5, 5, 200);
    sgx->gfx_text_out(FB, 440, 330, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_shadow(FB, 0, 0, 0, 0);
}

static void page_texture(void) {
    clear(true);
    title("6. texture");
    const int im = sgx->gfx_image_load("tex.png", 0, NULL);
    if ((im < 0)) {
        rom_text(20, 60, 20, SGX_FW_NORMAL, "Put tex.png in S:/testapp.",
                 C(31, 20, 20));
        return;
    }
    static const struct {
        int scale, angle, y;
        const char *label;
    } R[] = {{100, 0, 40, "scale 100%  angle 0"},
             {140, 30, 170, "scale 140%  angle 30"},
             {70, 0, 300, "scale 70%  angle 0"}};
    for (unsigned i = 0; (i < (sizeof R / sizeof R[0])); i++) {
        ttf_text("ipamjm.ttf", 360, (R[i].y + 20), 14, SGX_FW_NORMAL, 0,
                 R[i].label, C(8, 8, 8));
        sgx->gfx_font_file(FB, "ipamjm.ttf", 72, SGX_FW_NORMAL, 0, 0);
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
        sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
        sgx->gfx_text_texture(FB, im, R[i].scale, R[i].angle);
        sgx->gfx_text_out(FB, 40, R[i].y, "日本語",
                          (uint32_t)strlen("日本語"));
    }
    const int ai = sgx->gfx_image_load("tex_alpha.png", 0, NULL);
    if (ai >= 0) {
        ttf_text("ipamjm.ttf", 360, 410, 14, SGX_FW_NORMAL, 0,
                 "PNG alpha 100%", C(8, 8, 8));
        sgx->gfx_font_file(FB, "ipamjm.ttf", 40, SGX_FW_NORMAL, 0, 0);
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
        sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
        sgx->gfx_text_texture(FB, ai, 100, 0);
        sgx->gfx_text_out(FB, 40, 390, "日本語",
                          (uint32_t)strlen("日本語"));
        sgx->gfx_text_texture(FB, -1, 100, 0);
        sgx->gfx_image_free(ai);
    }
    sgx->gfx_text_texture(FB, -1, 100, 0);
    sgx->gfx_image_free(im);
}

static void page_combined(void) {
    clear(true);
    title("7. combined");
    const int im = sgx->gfx_image_load("tex.png", 0, NULL);
    if ((im < 0)) {
        rom_text(20, 60, 20, SGX_FW_NORMAL, "Put tex.png in S:/testapp.",
                 C(31, 20, 20));
        return;
    }
    sgx->gfx_font_file(FB, "ipamjm.ttf", 72, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
    sgx->gfx_text_alpha(FB, 200, 255);
    sgx->gfx_text_outline(FB, C(31, 0, 0), 3);
    sgx->gfx_text_shadow(FB, C(0, 0, 0), 5, 5, 128);
    sgx->gfx_text_texture(FB, im, 100, 0);
    sgx->gfx_text_out(FB, 40, 50, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_texture(FB, -1, 100, 0);
    sgx->gfx_text_alpha(FB, 255, 255);
    sgx->gfx_text_outline(FB, 0, 0);
    sgx->gfx_text_shadow(FB, 0, 0, 0, 0);
    ttf_text("ipamjm.ttf", 380, 70, 14, SGX_FW_NORMAL, 0,
             "texture + alpha 200 + outline + shadow", C(8, 8, 8));
    sgx->gfx_font_file(FB, "ipamjm.ttf", 72, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
    sgx->gfx_text_alpha(FB, 140, 64);
    sgx->gfx_text_outline(FB, C(0, 0, 31), 2);
    sgx->gfx_text_shadow(FB, C(31, 0, 0), -4, 4, 255);
    sgx->gfx_text_texture(FB, im, 140, 30);
    sgx->gfx_text_out(FB, 40, 170, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_texture(FB, -1, 100, 0);
    sgx->gfx_text_alpha(FB, 255, 255);
    sgx->gfx_text_outline(FB, 0, 0);
    sgx->gfx_text_shadow(FB, 0, 0, 0, 0);
    ttf_text("ipamjm.ttf", 380, 190, 14, SGX_FW_NORMAL, 0,
             "texture 140%/30 deg + alpha 140", C(8, 8, 8));
    sgx->gfx_font_file(FB, "ipamjm.ttf", 72, SGX_FW_NORMAL, 0, 0);
    sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
    sgx->gfx_text_texture(FB, -1, 100, 0);
    sgx->gfx_text_alpha(FB, 255, 255);
    sgx->gfx_text_outline(FB, C(31, 31, 0), 2);
    sgx->gfx_text_shadow(FB, C(0, 0, 31), 6, 6, 255);
    sgx->gfx_text_out(FB, 40, 290, "日本語", (uint32_t)strlen("日本語"));
    sgx->gfx_text_alpha(FB, 255, 255);
    sgx->gfx_text_outline(FB, 0, 0);
    sgx->gfx_text_shadow(FB, 0, 0, 0, 0);
    ttf_text("ipamjm.ttf", 380, 310, 14, SGX_FW_NORMAL, 0,
             "solid + outline + shadow", C(8, 8, 8));
    sgx->gfx_text_outline(FB, 0, 0);
    sgx->gfx_text_shadow(FB, 0, 0, 0, 0);
    sgx->gfx_image_free(im);
}

static void page_rotate(void) {
    clear(true);
    title("8. rotation");
    const int im = sgx->gfx_image_load("tex.png", 0, NULL);
    static const struct {
        unsigned angle;
        const char *label;
    } R[] = {{0, "0 deg (0)"}, {20, "30 deg (20)"},
             {40, "60 deg (40)"}, {60, "90 deg (60)"}};
    for (unsigned i = 0; (i < (sizeof R / sizeof R[0])); i++) {
        const int y = (32 + (int)(i * 88u));
        const bool tex = ((i == 1u) && (im >= 0));
        const char *label = (tex ? "30 deg + texture" : R[i].label);
        sgx->gfx_font_file(FB, "ipamjm.ttf", 32, SGX_FW_NORMAL, 0, 0);
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
        sgx->gfx_text_color(FB, C(0, 0, 0), TA_LT, 0);
        sgx->gfx_text_outline(FB, C(31, 0, 0), 1);
        sgx->gfx_text_shadow(FB, C(0, 0, 0), 3, 3, 128);
        if (tex)
            sgx->gfx_text_texture(FB, im, 100, 0);
        sgx->gfx_text_rotate(FB, R[i].angle);
        sgx->gfx_text_out(FB, 40, y, "日本語", (uint32_t)strlen("日本語"));
        if (tex)
            sgx->gfx_text_texture(FB, -1, 100, 0);
        sgx->gfx_text_outline(FB, 0, 0);
        sgx->gfx_text_shadow(FB, 0, 0, 0, 0);
        sgx->gfx_text_rotate(FB, 0);
        ttf_text("ipamjm.ttf", 300, (y + 10), 14, SGX_FW_NORMAL, 0,
                 label, C(8, 8, 8));
    }
    sgx->gfx_text_outline(FB, 0, 0);
    sgx->gfx_text_shadow(FB, 0, 0, 0, 0);
    sgx->gfx_text_rotate(FB, 0);
    if (im >= 0)
        sgx->gfx_image_free(im);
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
    const char *e = api->set_mode(4);
    if (e) {
        api->term_write(e, (unsigned)strlen(e));
        return 1;
    }
    page_fonts();
    if ((wait_next() == 0)) {
        page_sizes();
        if ((wait_next() == 0)) {
            (void)api->set_mode(2);
            page_ivs();
            if ((wait_next() == 0)) {
                page_gj();
                if ((wait_next() == 0)) {
                    page_styles();
                    if ((wait_next() == 0)) {
                        page_texture();
                        if ((wait_next() == 0)) {
                            page_combined();
                            if ((wait_next() == 0)) {
                                page_rotate();
                                (void)wait_next();
                            }
                        }
                    }
                }
            }
        }
    }
    api->set_mode(1);
    return 0;
}
