// NEON CIRCUIT - POLYGON EDITION の SGX 版（2026-11-15、ユーザー指示）。samples/ruby/neon_c/neon_c.rb と同じ絵を C で。
// 同じフォルダの NEON_CIRCUIT_POLY_8.DAT（無ければ NEON_CIRCUIT_POLY.DAT）を読み、画面モード 3（CLUT8）で再生する。
// パックは PC の生成器（samples/ruby/neon_c/generate_neon_circuit_polygon.py）が、1 フレームを「奥から手前の順の
// 平らな三角形」と「ネオンの線」に直したもの。
//
// 描き方は Ruby 版と同じ:
// - 一度だけ描くもの（カード・HUD の枠・速度計の目盛り・夕日）は FB のプリミティブ描画（SGX ABI 5.3 の gfx_*:
//   太いペン・角丸・楕円・切り抜き・ROM フォントの文字）で予備のページ 2・3（アトラス）に描き、毎フレーム fb_blit で写す。
// - 毎フレームは安い命令だけ: fb_fill_triangle・1 画素の fb_line（2 本並べて太く見せる）・幅 1 の弧・gfx_text_out・fb_blit。
//   実機の値段: 2 画素のペンの線は 1 画素の線の約 13 倍、幅 5 の弧は幅 1 の約 14 倍、透明色つきの 516x190 の転送は 42ms。
// q / ESC で終わる。進み具合は UART のログ（printf）へ。
#include "sgx_api.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define FB SGX_GFX_FB

// ---- CLUT8 の色の番号（0..191 はパックの色、192.. は UI の固定色、255 はアトラスの透明色）----
enum {
    UI_BASE = 192,
    C_BLACK = 192,
    C_DARK,
    C_BLUE,
    C_CYAN,
    C_WHITE,
    C_HOTPINK,
    C_PURPLE,
    C_LIME,
    C_AMBER,
    C_GROUND,
    SKY0 = 202,
    SUN0 = 208,
    G_CYAN = 212,
    G_PINK,
    G_BLUE,
    G_PURPLE,
    G_LIME,
    C_PANEL,
    C_KEY = 255,
};
static void set_fixed_palette(void) {
    static const uint8_t t[][4] = {
        {C_BLACK, 0, 0, 0},       {C_DARK, 2, 3, 14},
        {C_BLUE, 20, 35, 255},    {C_CYAN, 0, 235, 255},
        {C_WHITE, 255, 255, 255}, {C_HOTPINK, 255, 45, 190},
        {C_PURPLE, 145, 55, 255}, {C_LIME, 100, 255, 90},
        {C_AMBER, 255, 185, 25},  {C_GROUND, 6, 0, 14},
        {202, 20, 4, 60},         {203, 38, 7, 68},
        {204, 56, 10, 76},        {205, 74, 13, 84},
        {206, 92, 16, 92},        {207, 110, 19, 100},
        {208, 255, 210, 60},      {209, 255, 160, 50},
        {210, 255, 105, 90},      {211, 255, 60, 150},
        {G_CYAN, 0, 70, 100},     {G_PINK, 100, 15, 75},
        {G_BLUE, 10, 16, 110},    {G_PURPLE, 55, 20, 105},
        {G_LIME, 30, 90, 30},     {C_PANEL, 4, 6, 26},
        {C_KEY, 248, 0, 248},
    };
    for (unsigned i = 0; (i < (sizeof t / sizeof t[0])); (i++))
        sgx->fb_palette(t[i][0], sgx->rgb(t[i][1], t[i][2], t[i][3]));
}

enum { ATLAS_A = 2, ATLAS_B = 3 };
// アトラスのページ A の小物（カードの下、y 384..479。カードの右の列は 120 幅しかない）
enum {
    SUN_X = 0,
    SUN_Y = 384,
    PANEL_X = 132,
    PANEL_Y0 = 384,
    PANEL_Y1 = 412,
    FACE_X = 290,
    FACE_Y = 384
};
enum { GAUGE_X = 70, GAUGE_Y = 446, GAUGE_R = 44 };

// ---- アトラスを描く（一度だけ）----
static void text(int x, int y, const char *s, unsigned color, unsigned align) {
    sgx->gfx_text_color(FB, color, align, 0);
    sgx->gfx_text_out(FB, x, y, s, (uint32_t)strlen(s));
}
// 中心 cx・上 y の文字: 光（ずらし 2〜3）・黒の縁（ずらし 1）・本体
static void neon_text(const char *s, int cx, int y, int height, unsigned color,
                      int glow, bool outline) {
    static const int8_t gd[8][2] = {{-3, 0},  {3, 0},  {0, -3}, {0, 3},
                                    {-2, -2}, {2, -2}, {-2, 2}, {2, 2}};
    static const int8_t od[8][2] = {{-1, 0},  {1, 0},  {0, -1}, {0, 1},
                                    {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    const unsigned a = ((SGX_TA_CENTER | SGX_TA_TOP));
    sgx->gfx_font(FB, SGX_FONT_ROM, height, SGX_FW_BOLD, 0, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    if ((glow >= 0))
        for (int i = 0; (i < 8); (i++))
            text((cx + gd[i][0]), (y + gd[i][1]), s, (unsigned)glow, a);
    if (outline)
        for (int i = 0; (i < 8); (i++))
            text((cx + od[i][0]), (y + od[i][1]), s, C_BLACK, a);
    text(cx, y, s, color, a);
}
// 角丸のネオンの枠: 太く暗いペン・中くらい・細く明るい線（中は塗らない）
static void neon_frame(int l, int t, int r, int b, int round, unsigned color,
                       unsigned glow) {
    sgx->gfx_brush(FB, 0, SGX_BS_NULL);
    sgx->gfx_pen(FB, glow, 7, SGX_PS_SOLID);
    sgx->gfx_round_rect(FB, l, t, r, b, round, round);
    sgx->gfx_pen(FB, color, 3, SGX_PS_SOLID);
    sgx->gfx_round_rect(FB, l, t, r, b, round, round);
    sgx->gfx_pen(FB, C_WHITE, 1, SGX_PS_SOLID);
    sgx->gfx_round_rect(FB, (l + 1), (t + 1), (r - 1), (b - 1), round, round);
}
static void neon_ellipse(int cx, int cy, int rx, int ry, unsigned color,
                         unsigned glow) {
    sgx->gfx_brush(FB, 0, SGX_BS_NULL);
    sgx->gfx_pen(FB, glow, 5, SGX_PS_SOLID);
    sgx->gfx_ellipse(FB, (cx - rx), (cy - ry), (cx + rx), (cy + ry));
    sgx->gfx_pen(FB, color, 1, SGX_PS_SOLID);
    sgx->gfx_ellipse(FB, (cx - rx), (cy - ry), (cx + rx), (cy + ry));
}
// カード: 黒い四角の板（透明色なしで写せるように）・2 つの輪・2 つの角丸の枠
static void draw_card(int ox, int oy, int w, int h, unsigned outer,
                      unsigned outer_glow, unsigned inner, unsigned inner_glow,
                      bool rings) {
    sgx->fb_fill_rect(ox, oy, w, h, C_BLACK);
    if (rings) {
        neon_ellipse((ox + (w / 2)), ((oy + (h / 2)) - 2), 224, 70, C_BLUE,
                     G_BLUE);
        neon_ellipse((ox + (w / 2)), ((oy + (h / 2)) - 2), 184, 52, C_PURPLE,
                     G_PURPLE);
    }
    neon_frame((ox + 4), (oy + 4), ((ox + w) - 4), ((oy + h) - 4), 26, outer,
               outer_glow);
    neon_frame((ox + 16), (oy + 16), ((ox + w) - 16), ((oy + h) - 16), 16,
               inner, inner_glow);
}
// 夕日（128x64）: 色の帯ごとに切り抜きを替えて円を塗り、地平線に近いほど広い切れ目を透明色で抜く
static void draw_sun(int ox, int oy) {
    sgx->gfx_pen(FB, 0, 1, SGX_PS_NULL);
    for (int b = 0; (b < 4); (b++)) {
        sgx->gfx_clip(FB, ox, (oy + (b * 16)), (ox + 128),
                      ((oy + (b * 16)) + 16));
        sgx->gfx_brush(FB, (uint32_t)(SUN0 + b), SGX_BS_SOLID);
        sgx->gfx_ellipse(FB, (ox + 4), (oy + 3), (ox + 124), (oy + 123));
    }
    sgx->gfx_clip(FB, 0, 0, 0, 0);
    for (int dy = 0; (dy < 28); (dy++))
        if (((dy % 7) < (4 - (dy / 7))))
            sgx->fb_fill_rect(ox, ((oy + 63) - dy), 128, 1, C_KEY);
}
// HUD の枠（150x25）と空のバーの溝。太いペンが 150x25 の中に収まるように内側へ
static void draw_panel(int ox, int oy, unsigned color, unsigned glow) {
    sgx->gfx_pen(FB, 0, 1, SGX_PS_NULL);
    sgx->gfx_brush(FB, C_PANEL, SGX_BS_SOLID);
    sgx->gfx_round_rect(FB, (ox + 1), (oy + 1), (ox + 149), (oy + 24), 10, 10);
    sgx->gfx_brush(FB, 0, SGX_BS_NULL);
    sgx->gfx_pen(FB, glow, 3, SGX_PS_SOLID);
    sgx->gfx_round_rect(FB, (ox + 2), (oy + 2), (ox + 148), (oy + 23), 10, 10);
    sgx->gfx_pen(FB, color, 1, SGX_PS_SOLID);
    sgx->gfx_round_rect(FB, (ox + 2), (oy + 2), (ox + 148), (oy + 23), 10, 10);
    sgx->fb_fill_rect((ox + 6), (oy + 5), 138, 5, C_DARK);
    sgx->fb_fill_rect((ox + 6), (oy + 15), 138, 4, C_DARK);
}
// 速度計の盤（104x60）: 暗い半円の帯と目盛り
static void draw_gauge_face(int ox, int oy) {
    const int cx = ((ox + 52)), cy = ((oy + 52));
    sgx->gfx_brush(FB, 0, SGX_BS_NULL);
    sgx->gfx_pen(FB, G_BLUE, 9, SGX_PS_SOLID);
    sgx->gfx_pen_ext(FB, SGX_CAP_FLAT, SGX_JOIN_ROUND);
    sgx->gfx_move_to(FB, (cx - GAUGE_R), cy);
    sgx->gfx_angle_arc(FB, cx, cy, GAUGE_R, (180 * 16), (-180 * 16));
    sgx->gfx_pen(FB, C_BLUE, 1, SGX_PS_SOLID);
    for (int i = 0; (i <= 10); (i++)) {
        const double a = ((M_PI * (1.0 - (i / 10.0))));
        const int r0 = ((((i % 5) == 0) ? (GAUGE_R - 10) : (GAUGE_R - 6)));
        sgx->gfx_move_to(FB, (cx + (int)lround((r0 * cos(a)))),
                         (cy - (int)lround((r0 * sin(a)))));
        sgx->gfx_line_to(FB, (cx + (int)lround(((GAUGE_R - 2) * cos(a)))),
                         (cy - (int)lround(((GAUGE_R - 2) * sin(a)))));
    }
    sgx->gfx_pen_ext(FB, SGX_CAP_ROUND, SGX_JOIN_ROUND);
}

static const char *const LABELS[4] = {"CITY CANYON", "OVERTAKE", "HIGH SPEED",
                                      "FINAL RUN"};

static void build_atlas(void) {
    sgx->set_write_page(ATLAS_A);
    sgx->fb_clear(C_KEY);
    sgx->gfx_reset(FB);
    draw_card(0, 0, 516, 190, C_CYAN, G_CYAN, C_BLUE, G_BLUE,
              true); // タイトル（516x190）at (0, 0)
    neon_text("NEON CIRCUIT", 258, 40, 48, C_WHITE, G_PINK, true);
    neon_text("POLYGON RACE", 258, 104, 32, C_CYAN, G_CYAN, true);
    draw_card(0, 192, 520, 188, C_CYAN, G_CYAN, C_HOTPINK, G_PINK,
              true); // ゴール（520x188）at (0, 192)
    neon_text("RACE COMPLETE", 260, 222, 48, C_WHITE, G_PINK, true);
    neon_text("CHECKERED FLAG", 260, 282, 32, C_CYAN, G_CYAN, true);
    neon_text("NEON CIRCUIT", 260, 328, 16, C_LIME, -1, false);
    draw_sun(SUN_X, SUN_Y);
    draw_panel(PANEL_X, PANEL_Y0, C_CYAN, G_CYAN);
    draw_panel(PANEL_X, PANEL_Y1, C_BLUE, G_BLUE);
    draw_gauge_face(FACE_X, FACE_Y);

    sgx->set_write_page(ATLAS_B);
    sgx->fb_clear(C_KEY);
    draw_card(0, 0, 396, 160, C_HOTPINK, G_PINK, C_CYAN, G_CYAN,
              false); // GRID READY（396x160）at (0, 0)
    neon_text("GRID READY", 198, 22, 48, C_WHITE, G_PURPLE, true);
    neon_text("MEGACITY HIGHWAY GRAND PRIX", 200, 170, 16, C_LIME, -1,
              true); // 副題 (0, 168) 400x22
    sgx->gfx_reset(FB);
}

// ---- パック（NCP1）----
typedef struct {
    sgx_file_t *f;
    unsigned frames, fps, npal;
    uint32_t *offs; // frames + 1 個（最後はファイルの大きさ）
} pack_t;
static int16_t
    frame_buf[4096]; // 1 フレーム（三角形 170 個・線 72 本で約 3.1KB）

static const char *open_pack(pack_t *p, const char *path) {
    int e = 0;
    p->f = sgx->ra_open(path, (&e));
    if ((!p->f))
        return "cannot open the pack";
    uint8_t h[10];
    if (sgx->ra_read(p->f, 0, h, 10))
        return "short header";
    if (memcmp(h, "NCP1", 4))
        return "not an NCP1 pack";
    p->frames = (unsigned)(h[4] | (h[5] << 8));
    p->fps = h[6];
    p->npal = (unsigned)(h[8] | (h[9] << 8));
    if ((p->npal > UI_BASE))
        return "the pack has too many colours";
    if (((!p->frames) || (!p->fps)))
        return "empty pack";
    uint8_t pal[UI_BASE * 3];
    if (sgx->ra_read(p->f, 10, pal, (p->npal * 3u)))
        return "short palette";
    for (unsigned i = 0; (i < p->npal); (i++))
        sgx->fb_palette((int)i, sgx->rgb(pal[(i * 3)], pal[((i * 3) + 1)],
                                         pal[((i * 3) + 2)]));
    p->offs = malloc(((p->frames + 1u) * 4u));
    if ((!p->offs))
        return "out of memory";
    if (sgx->ra_read(p->f, (10u + (p->npal * 3u)), p->offs, (p->frames * 4u)))
        return "short frame table";
    p->offs[p->frames] = sgx->ra_size(p->f);
    return NULL;
}
static const int16_t *read_frame(const pack_t *p, unsigned i) {
    const uint32_t n = ((p->offs[(i + 1)] - p->offs[i]));
    if (((n > sizeof frame_buf) || (n < 8u)))
        return NULL;
    if (sgx->ra_read(p->f, p->offs[i], frame_buf, n))
        return NULL;
    return frame_buf;
}

// ---- 毎フレーム ----
static void draw_background(int hy, int sun_x) {
    if ((hy <= 0)) {
        sgx->fb_fill_rect(0, 0, 640, 480, C_GROUND);
        return;
    }
    const int top = (((hy > 480) ? 480 : hy));
    for (int b = 0; (b < 6); (b++)) {
        const int y0 = (((top * b) / 6)), y1 = (((top * (b + 1)) / 6));
        sgx->fb_fill_rect(0, y0, 640, (y1 - y0), (uint32_t)(SKY0 + b));
    }
    if ((hy < 544))
        sgx->fb_blit(ATLAS_A, SUN_X, SUN_Y, 128, 64, (sun_x - 64), (hy - 64),
                     C_KEY);
    if ((hy < 480))
        sgx->fb_fill_rect(0, hy, 640, (480 - hy), C_GROUND);
}
static void draw_frame(const int16_t *a) {
    const int nt = a[0], nl = a[1];
    draw_background(a[2], a[3]);
    const int16_t *q = ((a + 4));
    for (int k = 0; (k < nt); (k++), (q += 7))
        sgx->fb_fill_triangle(q[0], q[1], q[2], q[3], q[4], q[5],
                              (uint32_t)q[6]);
    for (int k = 0; (k < nl);
         (k++), (q += 5)) { // ネオンの線は 1 画素の線を 2 本並べて太く
        const int x0 = q[0], y0 = q[1], x1 = q[2], y1 = q[3];
        const uint32_t c = (uint32_t)q[4];
        sgx->fb_line(x0, y0, x1, y1, c);
        if ((abs((x1 - x0)) > abs((y1 - y0))))
            sgx->fb_line(x0, (y0 + 1), x1, (y1 + 1), c);
        else
            sgx->fb_line((x0 + 1), y0, (x1 + 1), y1, c);
    }
}
static double race_time(double elapsed) {
    const double r = ((elapsed - 4.2));
    return (((r < 0) ? 0.0 : r));
}

static void draw_hud(double elapsed, unsigned frame) {
    const int pulse = (int)((frame * 7u) % 104u);
    sgx->fb_blit(ATLAS_A, PANEL_X, PANEL_Y0, 150, 25, 12, 10, C_KEY);
    sgx->fb_fill_rect(18, 15, pulse, 5, C_LIME);
    sgx->fb_fill_rect(18, 25, (int)((frame * 3u) % 138u), 4, C_HOTPINK);
    sgx->fb_blit(ATLAS_A, PANEL_X, PANEL_Y1, 150, 25, 478, 10, C_KEY);
    sgx->fb_fill_rect(484, 15, (138 - pulse), 5, C_CYAN);
    sgx->fb_fill_rect(484, 25, (int)((frame * 11u) % 138u), 4, C_PURPLE);
    // 時計と区間の名前（ROM フォントの文字を毎フレーム）
    const double race = race_time(elapsed);
    const int tenths = (int)(race * 10);
    char clock[24];
    snprintf(clock, sizeof clock, "LAP %02d:%02d.%d", (tenths / 600),
             ((tenths / 10) % 60), (tenths % 10));
    const int li =
        (((race >= 36.0) ? 3 : ((race >= 20.0) ? 2 : ((race >= 7.0) ? 1 : 0))));
    sgx->gfx_font(FB, SGX_FONT_ROM, 16, SGX_FW_BOLD, 0, 0);
    sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
    // SGX_TA_LEFT and SGX_TA_TOP are both 0; naming both axes is intentional.
    // cppcheck-suppress duplicateExpression
    text(16, 40, clock, C_WHITE, (SGX_TA_LEFT | SGX_TA_TOP));
    text(624, 40, LABELS[li], C_CYAN, (SGX_TA_RIGHT | SGX_TA_TOP));
    // 速度計: 盤（アトラス）・針の弧（幅 1 を 3 本）・数
    sgx->fb_blit(ATLAS_A, FACE_X, FACE_Y, 104, 60, (GAUGE_X - 52),
                 (GAUGE_Y - 52), C_KEY);
    const int speed =
        (((race <= 0) ? 0
                      : (int)((race < 6) ? (race * 45)
                                         : (270 + (25 * sin((race * 0.9)))))));
    const int sweep = (((speed * 180) / 320));
    if ((sweep > 0)) {
        sgx->gfx_pen(FB, ((speed > 280) ? C_HOTPINK : C_LIME), 1, SGX_PS_SOLID);
        for (int r = (GAUGE_R - 2); (r <= (GAUGE_R + 2)); (r += 2)) {
            sgx->gfx_move_to(FB, (GAUGE_X - r), GAUGE_Y);
            sgx->gfx_angle_arc(FB, GAUGE_X, GAUGE_Y, (uint32_t)r, (180 * 16),
                               ((-sweep) * 16));
        }
    }
    char num[8];
    snprintf(num, sizeof num, "%d", speed);
    text(GAUGE_X, (GAUGE_Y + 2), num, C_WHITE, (SGX_TA_CENTER | SGX_TA_BOTTOM));
    sgx->gfx_font(FB, SGX_FONT_8X8, 8, SGX_FW_NORMAL, 0, 0);
    text(GAUGE_X, (GAUGE_Y + 6), "KM/H", C_CYAN, (SGX_TA_CENTER | SGX_TA_TOP));
    // 角の括弧
    sgx->fb_line(616, 405, 628, 405, C_BLUE);
    sgx->fb_line(628, 405, 628, 420, C_BLUE);
    sgx->fb_line(612, 470, 628, 470, C_BLUE);
    sgx->fb_line(628, 455, 628, 470, C_BLUE);
}

static void draw_cards(double elapsed) {
    if ((elapsed < 2.8)) {
        sgx->fb_blit(ATLAS_A, 0, 0, 516, 190, 62, 126, -1);
        sgx->fb_blit(ATLAS_B, 0, 168, 400, 22, 120, 350, C_KEY);
    } else if ((elapsed < 4.2)) {
        sgx->fb_blit(ATLAS_B, 0, 0, 396, 160, 122, 150, -1);
        int n = (((int)(4.2 - elapsed) + 1));
        if ((n < 1))
            n = 1;
        if ((n > 3))
            n = 3;
        const char s[2] = {(char)('0' + n), 0};
        sgx->gfx_font(FB, SGX_FONT_ROM, 64, SGX_FW_BOLD, 0, 0);
        sgx->gfx_bk(FB, SGX_BK_TRANSPARENT, 0);
        static const int8_t d[4][2] = {{-3, 0}, {3, 0}, {0, -3}, {0, 3}};
        for (int i = 0; (i < 4); (i++))
            text((320 + d[i][0]), (234 + d[i][1]), s, G_LIME,
                 (SGX_TA_CENTER | SGX_TA_TOP));
        text(320, 234, s, C_LIME, (SGX_TA_CENTER | SGX_TA_TOP));
    } else if ((elapsed >= 45.5)) {
        sgx->fb_blit(ATLAS_A, 0, 192, 520, 188, 60, 132, -1);
    }
}

static int front = 0, back = 1;
static void present(void) {
    sgx->set_disp_page(back);
    const int t = front;
    front = back;
    back = t;
    sgx->set_write_page(back);
}

static bool quit_key(void) {
    for (int k; ((k = sgx->key(false)) >= 0);) {
        const int c = ((k & 0xFF));
        if ((((c == 'q') || (c == 'Q')) || (c == 0x1B)))
            return true;
    }
    return false;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    if ((sgx->size < (offsetof(sgx_api_t, gfx_text_extent) +
                      sizeof sgx->gfx_text_extent))) {
        printf("neon_c needs firmware with SGX ABI 5.3\n");
        return 1;
    }
    // パックはプログラムと同じフォルダ。8 fps が無ければ 4 fps
    char dir[256], path[300];
    snprintf(dir, sizeof dir, "%s", sgx->program_path());
    char *sl = strrchr(dir, '/');
    if (sl)
        sl[1] = 0;
    else
        dir[0] = 0;
    snprintf(path, sizeof path, "%sNEON_CIRCUIT_POLY_8.DAT", dir);
    sgx_stat_t st;
    if (sgx->stat(path, (&st)))
        snprintf(path, sizeof path, "%sNEON_CIRCUIT_POLY.DAT", dir);

    const char *why = sgx->set_mode(3);
    if (why) {
        printf("neon_c: mode 3: %s\n", why);
        return 1;
    }
    sgx->set_text_visible(false);
    if ((sgx->fb_pages() < 4)) {
        printf("neon_c: needs 4 framebuffer pages\n");
        return 1;
    }
    set_fixed_palette();
    for (int p = 0; (p < 2); (p++)) {
        sgx->set_write_page(p);
        sgx->fb_clear(C_BLACK);
    }
    sgx->set_disp_page(0);
    sgx->set_write_page(1);
    sgx->gfx_reset(FB);
    draw_card(74, 150, 492, 180, C_CYAN, G_CYAN, C_BLUE, G_BLUE,
              false); // 読み込み中のカード
    neon_text("NEON CIRCUIT", 320, 190, 48, C_WHITE, G_PINK, true);
    neon_text("BUILDING SPRITES", 320, 254, 16, C_CYAN, -1, true);
    present();
    uint32_t t = sgx->ms();
    build_atlas();
    sgx->set_write_page(back);
    printf("NEON [ATLAS] built in %lu ms\n", (unsigned long)(sgx->ms() - t));

    pack_t pk = {0};
    const char *err = open_pack((&pk), path);
    if (err) {
        sgx->set_text_visible(true);
        char m[360];
        snprintf(m, sizeof m, "NEON CIRCUIT ERROR: %s (%s)\n", err, path);
        printf("%s", m);
        sgx->term_write(m, (unsigned)strlen(m));
        if (pk.f)
            sgx->ra_close(pk.f);
        free(pk.offs);
        return 1;
    }
    printf("NEON [PACK] %s frames=%u fps=%u palette=%u\n", path, pk.frames,
           pk.fps, pk.npal);

    const int16_t *fr = read_frame((&pk), 0);
    if (fr)
        draw_frame(fr);
    draw_hud(0.0, 0);
    draw_cards(0.0);
    present();
    const uint32_t start = sgx->ms();
    unsigned last = 0, shown = 1, skipped = 0, checkpoint = 0;
    uint32_t render_ms = 0, worst_ms = 0, sum_ms = 0, ms_read = 0, ms_scene = 0,
             ms_hud = 0;
    for (;;) {
        if (quit_key())
            break;
        const uint32_t el = ((sgx->ms() - start));
        if ((el >= 50000u))
            break;
        unsigned target = (unsigned)(((uint64_t)el * pk.fps) / 1000u);
        if ((target >= pk.frames))
            target = ((pk.frames - 1u));
        if ((target > last)) {
            skipped += (((target - last) - 1u));
            const double elapsed = (((double)target / pk.fps));
            t = sgx->ms();
            fr = read_frame((&pk), target);
            const uint32_t t1 = sgx->ms();
            if (fr)
                draw_frame(fr);
            const uint32_t t2 = sgx->ms();
            draw_hud(elapsed, target);
            draw_cards(elapsed);
            present();
            render_ms = ((sgx->ms() - t));
            sum_ms += render_ms;
            ms_read += ((t1 - t));
            ms_scene += ((t2 - t1));
            ms_hud += ((sgx->ms() - t2));
            if ((render_ms > worst_ms))
                worst_ms = render_ms;
            last = target;
            shown++;
        } else {
            sgx->wait_frames(1);
        }
        const unsigned c = (((sgx->ms() - start) / 5000u));
        if ((c > checkpoint)) {
            checkpoint = c;
            printf(
                "NEON [PROGRESS] elapsed=%lums shown=%u skipped=%u frame=%u render_ms=%lu worst_ms=%lu\n",
                (unsigned long)(sgx->ms() - start), shown, skipped, last,
                (unsigned long)render_ms, (unsigned long)worst_ms);
        }
    }
    const unsigned n = (((shown > 1) ? (shown - 1) : 1));
    printf("NEON [DONE] shown=%u skipped=%u worst_ms=%lu avg_ms=%lu\n", shown,
           skipped, (unsigned long)worst_ms, (unsigned long)(sum_ms / n));
    printf("NEON [SPLIT] read=%lu scene=%lu hud+cards+flip=%lu ms a frame\n",
           (unsigned long)(ms_read / n), (unsigned long)(ms_scene / n),
           (unsigned long)(ms_hud / n));
    sgx_video_info_t vi;
    sgx->video_info((&vi));
    printf("VIDEO underrun=%lu fifo_stall=%lu recover=%lu\n",
           (unsigned long)vi.underrun, (unsigned long)vi.fifo_stall,
           (unsigned long)vi.recover);
    sgx->ra_close(pk.f);
    free(pk.offs);
    return 0;
}
