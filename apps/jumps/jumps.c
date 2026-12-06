// JUMPS (SGX port of jumps.rb)
// Side-scrolling jump action, screen mode 5 (text + lowres), 3 stages x 16 screens.
// Keys: Left/Right move, Space/Up jump (or pad 0: dir + A/Up).
#include "sgx_api.h"
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define JUMPS_DEBUG 0

// 0 = 内蔵 SMF シーケンサ（port 0）、1 = VGM ストリーム（port 0）+ 効果音（port 1）
#ifndef JUMPS_BGM_VGM
#define JUMPS_BGM_VGM 0
#endif
#if JUMPS_BGM_VGM
#define SE_CH 1
#else
#define SE_CH 0
#endif

#define SCREEN_W 320
#define SCREEN_H 240
#define TILE 8
#define MAP_W 64
#define MAP_H 64
#define CHARSZ 32
#define GRAVITY 0.55f
#define MOVE_V 2.2f
#define MAX_FALL 7.0f
#define JUMP_STEPS 34
#define JUMP_H 61.5f
#define BOUNCE_STEPS 21
#define BOUNCE_H 30.1f
#define STAGES 3
#define SCREENS_PER_STAGE 16
#define STAGE_PX (SCREENS_PER_STAGE * SCREEN_W)
#define COLS (STAGE_PX / TILE)
#define ROWS MAP_H
#define WINDOW_PX (MAP_W * TILE)
#define MAP_MASK (MAP_W - 1)
#define GROUND_ROW 56
#define SCROLL_Y ((GROUND_ROW - 24) * TILE)
#define MAP_ROW0 (SCROLL_Y / TILE)
#define MAP_ROW1 ((SCROLL_Y + SCREEN_H - 1) / TILE)

#define COIN_PTS 200
#define STOMP_PTS 400
#define GOAL_PTS 10000
#define COMBO_MAX 8
#define POPUP_MS 1000

#define BG_PARALLAX 0.25f
#define BG_ROWS 30
#define BG_GROUND_Y (26 * TILE)

#define MAX_OBJ 256
#define MAX_POPUP 8

enum {
    C_SKY = 1,
    C_GROUND,
    C_BRICK,
    C_COIN,
    C_ENEMY,
    C_PLAYER,
    C_GOAL,
    C_MTN_FAR,
    C_MTN_NEAR,
    C_CLOUD,
    C_CLOUD_SH,
    C_PIT,
    C_GROUND_DK,
    C_GROUND_LT
};
#define C_TRANS SGX_LR_TRANSPARENT

enum { ST_PLAY, ST_DEAD, ST_CLEAR, ST_ALLCLEAR, ST_GAMEOVER };

typedef struct {
    uint8_t type;
    int16_t x, y;
    bool alive;
} Obj;
typedef struct {
    int16_t x, y;
    uint8_t digits[6];
    uint8_t n;
    uint32_t expire;
} Popup;
typedef struct {
    uint16_t t[4][4];
    int tw, th;
} Sprite;

static uint8_t cols[COLS][ROWS];
static uint8_t surface_row[COLS];
static Obj objects[MAX_OBJ];
static int nobjects;
static Popup popups[MAX_POPUP];
static int npopups;

static uint8_t *pat;
static uint32_t pat_bytes;
static int bg_next_tile;
static int obj_shown = 1;

static int stage;
static int score;
static int lives;
static int combo;
static int state;
static float px, py, vx, vy, cam_x;
static bool on_ground;
static bool jumping;
static const float *jump_table;
static int jump_i, jump_n;
static uint32_t last_ms;
static float acc;
static uint32_t se_off_at;
static int hud_stage = -1, hud_score = -1, hud_lives = -1, hud_pos = -1;
#if JUMPS_DEBUG
static int dbg_frame;
#endif

static float jump_dy[JUMP_STEPS], bounce_dy[BOUNCE_STEPS];

static uint32_t pad_buttons, pad_prev_buttons;
static bool pad_a_pressed;
static int pad_dx, pad_dy;
static int uart_left, uart_right, uart_up, uart_space;
#if JUMPS_DEBUG
static bool autoplay;
static bool bot_jump(void);
static void load_stage(int st);
static void reset_player(void);
#endif

static const int STAGE3_SAFE_COLS[] = {0, 88, 176, 250, 330, 414, 488, 568};
#define STAGE3_SAFE_N                                                          \
    ((int)(sizeof STAGE3_SAFE_COLS / sizeof STAGE3_SAFE_COLS[0]))
#define STAGE3_SAFE_HALF 16

static const int BG_COLORS[STAGES][6][3] = {
    {{96, 168, 236},
     {130, 160, 198},
     {84, 124, 112},
     {248, 250, 255},
     {198, 216, 240},
     {24, 22, 32}},
    {{72, 136, 220},
     {116, 152, 208},
     {76, 108, 160},
     {248, 250, 255},
     {206, 220, 244},
     {20, 20, 38}},
    {{204, 118, 86},
     {158, 92, 92},
     {104, 58, 68},
     {250, 220, 180},
     {218, 164, 130},
     {30, 16, 22}},
};

// The sky is a raster backdrop gradient (one colour per display line).
// Three stops: top, middle, horizon.  BG1's sky is transparent so this
// shows through; the mountains and clouds stay opaque.
static const int SKY_GRADIENT[STAGES][3][3] = {
    {{40, 96, 200}, {96, 168, 236}, {184, 222, 248}},
    {{28, 74, 170}, {72, 136, 220}, {156, 204, 244}},
    {{32, 14, 48}, {150, 60, 78}, {246, 168, 104}},
};
#define SKY_GRADIENT_MID 0.55f
#define SKY_GRADIENT_LINES ((GROUND_ROW * TILE - SCROLL_Y) * 2)
#define DISPLAY_LINES (SCREEN_H * 2)

static void say(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        sgx->log(b, (unsigned)n);
}

static void set_pattern(int tile, const uint8_t *d, unsigned n) {
    if (((!pat) || ((((uint32_t)tile * 64u) + n) > pat_bytes)))
        return;
    memcpy((pat + ((uint32_t)tile * 64u)), d, n);
}

static void map_set(int plane, int tx, int ty, int tile, int pal, bool hf,
                    bool vf) {
    uint16_t v = (uint16_t)((uint32_t)(tile & (int)SGX_LR_ME_TILE) |
                            ((uint32_t)(pal & 15)
                             << SGX_LR_ME_PAL_SHIFT)); // 16 ビット（ABI 3.0）
    if (hf)
        v |= SGX_LR_ME_HFLIP;
    if (vf)
        v |= SGX_LR_ME_VFLIP;
    sgx->lr_map(plane)[((ty * SGX_LR_MAP_W) + tx)] = v;
}

static void pal_set(int pal, int idx, int r, int g, int b) {
    uint16_t *p = sgx->lr_palette(pal);
    if (p)
        p[idx] = sgx->rgb((unsigned)r, (unsigned)g, (unsigned)b);
}

static void solid_tile(int color, uint8_t *out) {
    memset(out, color, 64);
}

static void ground_tile(uint8_t *out) {
    for (int y = 0; (y < 8); (y++)) {
        for (int x = 0; (x < 8); (x++)) {
            int c;
            if ((y == 0))
                c = C_GROUND_LT;
            else if ((y == 7))
                c = C_GROUND_DK;
            else if ((x == 0))
                c = C_GROUND_DK;
            else if ((((x == 3) && (y == 2)) || ((x == 6) && (y == 4))))
                c = C_GROUND_DK;
            else if ((((x == 2) && (y == 5)) || ((x == 5) && (y == 3))))
                c = C_GROUND_LT;
            else
                c = C_GROUND;
            out[((y * 8) + x)] = (uint8_t)c;
        }
    }
}

static const char *const DIGITS[10][7] = {
    {"###", "#.#", "#.#", "#.#", "###", 0, 0},
    {"..#", ".##", "..#", "..#", "..#", "..#", "..#"},
    {"###", "..#", "..#", "###", "#..", "#..", "###"},
    {"###", "..#", "..#", "###", "..#", "..#", "###"},
    {"#.#", "#.#", "#.#", "###", "..#", "..#", "..#"},
    {"###", "#..", "#..", "###", "..#", "..#", "###"},
    {"###", "#..", "#..", "###", "#.#", "#.#", "###"},
    {"###", "..#", "..#", "..#", "..#", "..#", "..#"},
    {"###", "#.#", "#.#", "###", "#.#", "#.#", "###"},
    {"###", "#.#", "#.#", "###", "..#", "..#", "###"},
};
static const int DIGIT_H[10] = {5, 7, 7, 7, 7, 7, 7, 7, 7, 7};

static void build_patterns(void) {
    uint8_t t[64];
    solid_tile(C_TRANS, t);
    set_pattern(0, t, 64);
    ground_tile(t);
    set_pattern(1, t, 64);
    solid_tile(C_BRICK, t);
    set_pattern(2, t, 64);
    solid_tile(C_COIN, t);
    set_pattern(3, t, 64);
    solid_tile(C_ENEMY, t);
    set_pattern(4, t, 64);
    solid_tile(C_GOAL, t);
    set_pattern(5, t, 64);
    solid_tile(C_SKY, t);
    set_pattern(6, t, 64);
    solid_tile(C_PIT, t);
    set_pattern(7, t, 64);

    uint8_t pl[CHARSZ * CHARSZ];
    for (int y = 0; (y < CHARSZ); (y++)) {
        for (int x = 0; (x < CHARSZ); (x++)) {
            bool inside = (((((x >= 4) && (x < 28)) && (y >= 4)) && (y < 28)));
            uint8_t c = C_TRANS;
            if (inside) {
                bool eye =
                    ((((y >= 10) && (y < 14)) &&
                      (((x >= 10) && (x < 14)) || ((x >= 18) && (x < 22)))));
                c = ((eye ? 0 : C_PLAYER));
            }
            pl[((y * CHARSZ) + x)] = c;
        }
    }
    set_pattern(16, pl, sizeof pl);

    for (int d = 0; (d < 10); (d++)) {
        uint8_t b[64];
        const int h = DIGIT_H[d], top = ((7 - h));
        for (int y = 0; (y < 8); (y++)) {
            for (int x = 0; (x < 8); (x++)) {
                bool on = (((((y >= top) && (y < 7)) && (x < 3)) &&
                            (DIGITS[d][(y - top)][x] == '#')));
                b[((y * 8) + x)] = ((on ? C_COIN : C_TRANS));
            }
        }
        set_pattern((32 + d), b, 64);
    }
}

static void setup_palettes(void) {
    for (int p = 0; (p < 2); (p++)) {
        pal_set(p, C_SKY, 90, 160, 230);
        pal_set(p, C_GROUND, 90, 70, 40);
        pal_set(p, C_BRICK, 180, 110, 60);
        pal_set(p, C_COIN, 250, 220, 40);
        pal_set(p, C_ENEMY, 200, 40, 40);
        pal_set(p, C_PLAYER, 240, 240, 250);
        pal_set(p, C_GOAL, 40, 220, 120);
        pal_set(p, C_MTN_FAR, 130, 160, 198);
        pal_set(p, C_MTN_NEAR, 84, 124, 112);
        pal_set(p, C_CLOUD, 248, 250, 255);
        pal_set(p, C_CLOUD_SH, 198, 216, 240);
        pal_set(p, C_PIT, 24, 22, 32);
        pal_set(p, C_GROUND_DK, 64, 48, 28);
        pal_set(p, C_GROUND_LT, 120, 98, 60);
    }
}

static void apply_bg_palette(int st) {
    if (((st < 0) || (st >= STAGES)))
        st = 0;
    pal_set(0, C_SKY, BG_COLORS[st][0][0], BG_COLORS[st][0][1],
            BG_COLORS[st][0][2]);
    pal_set(0, C_MTN_FAR, BG_COLORS[st][1][0], BG_COLORS[st][1][1],
            BG_COLORS[st][1][2]);
    pal_set(0, C_MTN_NEAR, BG_COLORS[st][2][0], BG_COLORS[st][2][1],
            BG_COLORS[st][2][2]);
    pal_set(0, C_CLOUD, BG_COLORS[st][3][0], BG_COLORS[st][3][1],
            BG_COLORS[st][3][2]);
    pal_set(0, C_CLOUD_SH, BG_COLORS[st][4][0], BG_COLORS[st][4][1],
            BG_COLORS[st][4][2]);
    pal_set(0, C_PIT, BG_COLORS[st][5][0], BG_COLORS[st][5][1],
            BG_COLORS[st][5][2]);
}

// A vertical sky gradient on the raster operation list.  The lowres plane
// is doubled to 640x480, so one logical row is two display lines.  The
// horizon is at the top of the ground; below it the colour is hidden by
// the terrain but keep the horizon colour for the full frame.
static void apply_sky_gradient(int st) {
    if (((st < 0) || (st >= STAGES)))
        st = 0;
    for (int y = 0; (y < DISPLAY_LINES); (y++)) {
        float t = (((y < SKY_GRADIENT_LINES)
                        ? ((float)y / (float)(SKY_GRADIENT_LINES - 1))
                        : 1.0f));
        int i0 = 0, i1 = 1;
        float u;
        if ((t <= SKY_GRADIENT_MID)) {
            u = ((t / SKY_GRADIENT_MID));
        } else {
            i0 = 1;
            i1 = 2;
            u = (((t - SKY_GRADIENT_MID) / (1.0f - SKY_GRADIENT_MID)));
        }
        u = (((u * u) * (3.0f - (2.0f * u))));
        const int r =
            (int)((SKY_GRADIENT[st][i0][0] +
                   ((SKY_GRADIENT[st][i1][0] - SKY_GRADIENT[st][i0][0]) * u)) +
                  0.5f);
        const int g =
            (int)((SKY_GRADIENT[st][i0][1] +
                   ((SKY_GRADIENT[st][i1][1] - SKY_GRADIENT[st][i0][1]) * u)) +
                  0.5f);
        const int b =
            (int)((SKY_GRADIENT[st][i0][2] +
                   ((SKY_GRADIENT[st][i1][2] - SKY_GRADIENT[st][i0][2]) * u)) +
                  0.5f);
        sgx->raster_backdrop(y,
                             sgx->rgb((unsigned)r, (unsigned)g, (unsigned)b));
    }
}

// ---------------------------------------------------------------- background
static void bg_sprite(const char *const *rows, int h, int w, Sprite *s) {
    s->tw = (((w + 7) / 8));
    s->th = (((h + 7) / 8));
    for (int ty = 0; (ty < s->th); (ty++)) {
        for (int tx = 0; (tx < s->tw); (tx++)) {
            uint8_t b[64];
            bool sky_only = true;
            for (int y = 0; (y < 8); (y++)) {
                for (int x = 0; (x < 8); (x++)) {
                    int yy = (((ty * 8) + y)), xx = (((tx * 8) + x));
                    char ch = ((((yy < h) && (xx < w)) ? rows[yy][xx] : '.'));
                    uint8_t c = C_TRANS;
                    if ((ch == '#')) {
                        c = C_CLOUD;
                        sky_only = false;
                    } else if ((ch == '+')) {
                        c = C_CLOUD_SH;
                        sky_only = false;
                    }
                    b[((y * 8) + x)] = c;
                }
            }
            if (sky_only) {
                s->t[ty][tx] = 0;
            } else {
                s->t[ty][tx] = (uint16_t)bg_next_tile;
                set_pattern(bg_next_tile, b, 64);
                bg_next_tile++;
            }
        }
    }
}

static void bg_stamp(const Sprite *s, int tx, int row, bool flip) {
    for (int sy = 0; (sy < s->th); (sy++)) {
        for (int sx = 0; (sx < s->tw); (sx++)) {
            uint16_t tile = s->t[sy][sx];
            if ((!tile))
                continue;
            int x = ((flip ? (((tx + s->tw) - 1) - sx) : (tx + sx)));
            map_set(1, x, (row + sy), tile, 0, flip, false);
        }
    }
}

static void build_background(void) {
    static int far_h[512], near_h[512];
    const int sky_tile = 0, far_tile = 49, near_tile = 50;
    uint8_t t[64];
    solid_tile(C_MTN_FAR, t);
    set_pattern(far_tile, t, 64);
    solid_tile(C_MTN_NEAR, t);
    set_pattern(near_tile, t, 64);

    // BG1's sky is transparent so the per-line raster backdrop gradient
    // shows through.  Tile 0 is the transparent pattern built above.
    for (int r = 0; (r < 64); (r++))
        for (int c = 0; (c < 64); (c++))
            map_set(1, c, r, sky_tile, 0, false, false);

    for (int x = 0; (x < 512); (x++)) {
        const double a = ((((2.0 * 3.14159265358979) * x) / 512.0));
        far_h[x] = (int)((46.0 + (18.0 * sin(((a * 2.0) + 0.7)))) +
                         (7.0 * sin(((a * 5.0) + 2.1))));
        near_h[x] = (int)((62.0 + (22.0 * sin(((a * 3.0) + 2.4)))) +
                          (9.0 * sin(((a * 7.0) + 0.4))));
    }

    for (int tx = 0; (tx < 64); (tx++)) {
        int top_y = BG_GROUND_Y;
        for (int dx = 0; (dx < 8); (dx++)) {
            const int x = (((tx * 8) + dx));
            int a = ((BG_GROUND_Y - far_h[x]));
            int b = ((BG_GROUND_Y - near_h[x]));
            if ((a < top_y))
                top_y = a;
            if ((b < top_y))
                top_y = b;
        }
        int row = ((top_y / 8));
        if ((row < 0))
            row = 0;
        for (; (row <= (BG_GROUND_Y / 8)); (row++)) {
            uint8_t buf[64];
            bool all_sky = true, all_far = true, all_near = true;
            for (int dy = 0; (dy < 8); (dy++)) {
                for (int dx = 0; (dx < 8); (dx++)) {
                    const int x = (((tx * 8) + dx)), y = (((row * 8) + dy));
                    uint8_t c;
                    if ((y >= (BG_GROUND_Y - near_h[x]))) {
                        c = C_MTN_NEAR;
                        all_sky = false;
                        all_far = false;
                    } else if ((y >= (BG_GROUND_Y - far_h[x]))) {
                        c = C_MTN_FAR;
                        all_sky = false;
                        all_near = false;
                    } else {
                        c = C_TRANS;
                        all_far = false;
                        all_near = false;
                    }
                    buf[((dy * 8) + dx)] = c;
                }
            }
            if (all_sky) {
                // already the transparent tile
            } else if (all_near) {
                map_set(1, tx, row, near_tile, 0, false, false);
            } else if (all_far) {
                map_set(1, tx, row, far_tile, 0, false, false);
            } else {
                const int nt = (bg_next_tile++);
                set_pattern(nt, buf, 64);
                map_set(1, tx, row, nt, 0, false, false);
            }
        }
    }

    static const char *const BIG[] = {
        "........................", "..........####..........",
        "........########........", "......############......",
        ".....##############.....", "....################....",
        "...##################...", "..####################..",
        "..####################..", "...##################...",
        "....################....", ".....##############.....",
        "......++++++++++++......", "........................",
        "........................", "........................",
    };
    static const char *const SMALL[] = {
        "................", "....########....", "..############..",
        ".##############.", "################", ".++++++++++++++.",
        "................", "................",
    };
    Sprite big, small;
    bg_sprite(BIG, 16, 24, (&big));
    bg_sprite(SMALL, 8, 16, (&small));
    bg_stamp((&big), 2, 2, false);
    bg_stamp((&small), 10, 6, true);
    bg_stamp((&big), 19, 3, true);
    bg_stamp((&small), 29, 7, false);
    bg_stamp((&big), 37, 1, false);
    bg_stamp((&small), 47, 5, true);
    bg_stamp((&big), 54, 4, true);
}

// ---------------------------------------------------------------- stage data
static void add_obj(int type, int x, int y) {
    if ((nobjects >= MAX_OBJ))
        return;
    objects[nobjects].type = (uint8_t)type;
    objects[nobjects].x = (int16_t)x;
    objects[nobjects].y = (int16_t)y;
    objects[nobjects].alive = true;
    nobjects++;
}

static void stage_ground(int c0, int c1, int top) {
    for (int cx = c0; (cx < c1); (cx++)) {
        if (((cx < 0) || (cx >= COLS)))
            continue;
        for (int cy = top; (cy < ROWS); (cy++))
            if ((cy >= 0))
                cols[cx][cy] = 1;
    }
}

static void stage_bricks(int c0, int c1, int top, int thick) {
    for (int cx = c0; (cx < c1); (cx++)) {
        if (((cx < 0) || (cx >= COLS)))
            continue;
        int last = ((top + thick));
        for (int cy = top; ((cy < last) && (cy < ROWS)); (cy++))
            if ((cy >= 0))
                cols[cx][cy] = 2;
    }
}

static void stage_pit(int c0, int c1) {
    for (int cx = c0; (cx < c1); (cx++))
        if (((cx >= 0) && (cx < COLS)))
            memset(cols[cx], 0, ROWS);
}

static void stage_coins(int c0, int c1, int row, int step) {
    for (int cx = c0; (cx < c1); (cx += step)) {
        if (((((cx >= 0) && (cx < COLS)) && (row >= 0)) && (row < ROWS)))
            add_obj(3, (cx * TILE), (row * TILE));
    }
}

static void stage_enemies(int c0, int c1, int row, int step) {
    for (int cx = c0; (cx < c1); (cx += step)) {
        if (((((cx >= 0) && (cx < COLS)) && (row >= 0)) && (row < ROWS)))
            add_obj(4, (cx * TILE), (row * TILE));
    }
}

static int stage_top_row(int cx) {
    if (((cx < 0) || (cx >= COLS)))
        return ROWS;
    for (int my = 0; (my < ROWS); (my++))
        if (cols[cx][my])
            return my;
    return ROWS;
}

static void stage_enemies_auto(int c0, int c1, int step) {
    for (int cx = c0; (cx < c1); (cx += step)) {
        int top = stage_top_row(cx);
        if (((top > 0) && (top < ROWS)))
            add_obj(4, (cx * TILE), ((top - 1) * TILE));
    }
}

static void stage_coins_auto(int c0, int c1, int step, int above) {
    for (int cx = c0; (cx < c1); (cx += step)) {
        int top = stage_top_row(cx);
        int row = ((top - above));
        if (((top < ROWS) && (row >= 0)))
            add_obj(3, (cx * TILE), (row * TILE));
    }
}

static void stage_clear_enemy_pockets(void) {
    int w = 0;
    for (int i = 0; (i < nobjects); (i++)) {
        bool keep = true;
        if ((objects[i].type == 4)) {
            int cx = ((objects[i].x / TILE));
            for (int k = 0; (k < STAGE3_SAFE_N); (k++)) {
                int d = ((cx - STAGE3_SAFE_COLS[k]));
                if ((d < 0))
                    d = (-d);
                if ((d <= STAGE3_SAFE_HALF)) {
                    keep = false;
                    break;
                }
            }
        }
        if (keep)
            objects[(w++)] = objects[i];
    }
    nobjects = w;
}

static void build_stage(int st) {
    memset(cols, 0, sizeof cols);
    nobjects = 0;
    stage_ground(0, COLS, GROUND_ROW);
    if ((st == 0)) {
        stage_coins(10, 18, 55, 2);
        stage_pit(52, 56);
        stage_coins(52, 56, 52, 1);
        stage_coins(64, 68, 55, 2);
        stage_enemies(68, 69, 55, 1);

        stage_ground(88, 104, 55);
        stage_coins(90, 102, 54, 3);

        stage_ground(112, 120, 54);
        stage_ground(120, 128, 52);
        stage_ground(128, 136, 50);
        stage_ground(136, 144, 52);
        stage_ground(144, 152, 54);
        stage_coins(122, 134, 49, 4);
        stage_enemies(156, 157, 55, 1);

        stage_pit(168, 172);
        stage_bricks(176, 182, 52, 1);
        stage_coins(176, 182, 50, 2);
        stage_enemies(188, 189, 55, 1);

        stage_bricks(208, 216, 52, 1);
        stage_coins(208, 216, 50, 2);
        stage_enemies(228, 229, 55, 1);

        stage_pit(252, 256);
        stage_pit(264, 268);
        stage_coins(252, 268, 52, 3);
        stage_enemies(272, 273, 55, 1);

        stage_ground(292, 300, 54);
        stage_ground(300, 308, 52);
        stage_ground(308, 316, 50);
        stage_coins(296, 312, 48, 4);
        stage_enemies(304, 305, 51, 1);

        stage_pit(328, 336);
        stage_bricks(330, 334, 53, 1);
        stage_coins(328, 336, 51, 2);
        stage_enemies(348, 349, 55, 1);

        stage_enemies(360, 361, 55, 1);
        stage_enemies(368, 369, 55, 1);
        stage_coins(360, 370, 54, 2);

        stage_ground(380, 396, 52);
        stage_coins(382, 394, 50, 4);
        stage_enemies_auto(386, 387, 1);

        stage_pit(412, 418);
        stage_coins(412, 418, 52, 1);
        stage_enemies(428, 429, 55, 1);

        stage_pit(448, 472);
        stage_bricks(446, 454, 52, 1);
        stage_bricks(458, 466, 52, 1);
        stage_bricks(470, 478, 52, 1);
        stage_coins(448, 472, 50, 2);
        stage_enemies(458, 459, 51, 1);
        stage_enemies(470, 471, 51, 1);

        stage_pit(488, 492);
        stage_pit(500, 504);
        stage_pit(512, 516);
        stage_coins(488, 516, 52, 4);
        stage_enemies(508, 509, 55, 1);

        stage_ground(520, 528, 54);
        stage_ground(528, 536, 52);
        stage_ground(536, 544, 50);
        stage_ground(544, 552, 52);
        stage_coins(528, 544, 48, 4);
        stage_enemies(538, 539, 49, 1);

        stage_pit(572, 578);
        stage_bricks(574, 577, 53, 1);
        stage_coins(572, 578, 51, 2);
        stage_enemies(590, 591, 55, 1);

        stage_coins(600, 620, 55, 4);
        add_obj(5, ((COLS - 4) * TILE), (54 * TILE));
    } else if ((st == 1)) {
        stage_pit(16, 21);
        stage_pit(26, 31);
        stage_pit(36, 41);
        stage_pit(46, 51);
        stage_pit(56, 61);
        stage_pit(66, 71);
        stage_pit(76, 81);
        stage_pit(86, 91);
        stage_ground(21, 26, 54);
        stage_ground(31, 36, 56);
        stage_ground(41, 46, 54);
        stage_ground(51, 56, 52);
        stage_ground(61, 66, 54);
        stage_ground(71, 76, 56);
        stage_ground(81, 86, 54);
        stage_ground(91, 100, 56);
        stage_coins_auto(21, 100, 3, 2);
        stage_enemies(97, 98, 55, 1);

        stage_pit(112, 117);
        stage_pit(129, 135);
        stage_pit(147, 153);
        stage_pit(165, 171);
        stage_pit(183, 189);
        stage_ground(117, 129, 54);
        stage_ground(135, 147, 52);
        stage_ground(153, 165, 50);
        stage_ground(171, 183, 52);
        stage_ground(189, 200, 54);
        stage_coins_auto(117, 200, 4, 2);

        stage_pit(220, 260);
        stage_bricks(224, 232, 52, 2);
        stage_bricks(236, 244, 50, 2);
        stage_bricks(248, 256, 53, 2);
        stage_coins(224, 256, 48, 4);
        stage_coins_auto(260, 300, 5, 2);
        stage_enemies(280, 281, 55, 1);

        stage_pit(310, 400);
        stage_ground(314, 319, 54);
        stage_ground(324, 329, 56);
        stage_ground(334, 339, 52);
        stage_ground(344, 349, 54);
        stage_ground(354, 359, 56);
        stage_ground(364, 369, 52);
        stage_ground(374, 379, 54);
        stage_ground(384, 389, 56);
        stage_ground(394, 399, 53);
        {
            static const int pil[] = {314, 324, 334, 344, 354,
                                      364, 374, 384, 394};
            for (int k = 0; (k < (int)(sizeof pil / sizeof pil[0])); (k++)) {
                int top = stage_top_row(pil[k]);
                stage_coins(pil[k], (pil[k] + 1), (top - 2), 1);
            }
        }

        stage_pit(416, 422);
        stage_pit(430, 436);
        stage_pit(444, 450);
        stage_pit(458, 464);
        stage_pit(472, 478);
        stage_pit(486, 492);
        stage_ground(422, 430, 54);
        stage_ground(436, 444, 52);
        stage_ground(450, 458, 50);
        stage_ground(464, 472, 52);
        stage_ground(478, 486, 54);
        stage_coins_auto(422, 492, 3, 2);
        stage_enemies(502, 503, 55, 1);

        stage_pit(510, 600);
        stage_bricks(512, 518, 53, 2);
        stage_bricks(522, 528, 55, 2);
        stage_bricks(532, 538, 52, 2);
        stage_bricks(542, 548, 54, 2);
        stage_bricks(552, 558, 51, 2);
        stage_bricks(562, 568, 53, 2);
        stage_bricks(572, 578, 55, 2);
        stage_bricks(582, 588, 52, 2);
        stage_bricks(592, 598, 54, 2);
        stage_coins(512, 598, 49, 6);

        stage_coins(602, 624, 55, 4);
        stage_enemies(612, 613, 55, 1);
        add_obj(5, ((COLS - 4) * TILE), (54 * TILE));
    } else {
        stage_pit(100, 104);
        stage_pit(160, 166);
        stage_pit(220, 224);
        stage_pit(280, 286);
        stage_pit(340, 344);
        stage_pit(400, 406);
        stage_pit(460, 464);
        stage_pit(520, 526);
        stage_pit(580, 584);

        stage_ground(40, 56, 54);
        stage_ground(120, 136, 54);
        stage_ground(180, 196, 52);
        stage_ground(240, 256, 54);
        stage_ground(300, 316, 52);
        stage_ground(360, 376, 54);
        stage_ground(420, 436, 52);
        stage_ground(480, 496, 54);
        stage_ground(540, 556, 52);
        stage_ground(600, 616, 54);

        stage_bricks(70, 78, 52, 1);
        stage_bricks(90, 98, 50, 1);
        stage_bricks(145, 153, 52, 1);
        stage_bricks(205, 213, 50, 1);
        stage_bricks(265, 273, 52, 1);
        stage_bricks(325, 333, 50, 1);
        stage_bricks(385, 393, 52, 1);
        stage_bricks(445, 453, 50, 1);
        stage_bricks(505, 513, 52, 1);
        stage_bricks(565, 573, 50, 1);

        stage_coins_auto(0, 640, 8, 2);
        stage_enemies_auto(20, 620, 11);
        stage_enemies_auto(243, 279, 6);
        stage_enemies_auto(423, 459, 6);
        stage_enemies_auto(563, 599, 7);
        stage_clear_enemy_pockets();

        stage_coins(620, 632, 55, 3);
        add_obj(5, ((COLS - 4) * TILE), (54 * TILE));
    }
}

static void compute_surface_rows(void) {
    for (int cx = 0; (cx < COLS); (cx++)) {
        int found = ROWS;
        for (int r = (ROWS - 1); (r >= 0); (r--)) {
            if (((cols[cx][r] != 0) &&
                 ((r == 0) || (cols[cx][(r - 1)] == 0)))) {
                found = r;
                break;
            }
        }
        surface_row[cx] = (uint8_t)found;
    }
}

static bool respawn_body_clear(int x, int y) {
    int cx = ((x / TILE)), cy = ((y / TILE));
    for (int dy = 0; (dy < 4); (dy++))
        for (int dx = 0; (dx < 4); (dx++))
            if ((cols[(cx + dx)][(cy + dy)] != 0))
                return false;
    return true;
}

static int respawn_y_at(int x) {
    int cx = ((x / TILE));
    int r = surface_row[cx];
    if (((r >= ROWS) || (r < 4)))
        return -1;
    if ((((surface_row[(cx + 1)] != r) || (surface_row[(cx + 2)] != r)) ||
         (surface_row[(cx + 3)] != r)))
        return -1;
    int y = (((r * TILE) - CHARSZ));
    return ((respawn_body_clear(x, y) ? y : -1));
}

static int enemy_gap_x(const int *enemies, int n, int x) {
    int gap = 9999;
    for (int i = 0; (i < n); (i++)) {
        int ex = enemies[i];
        int g;
        if (((ex + 8) <= x))
            g = ((x - (ex + 8)));
        else if ((ex >= (x + CHARSZ)))
            g = ((ex - (x + CHARSZ)));
        else
            g = 0;
        if ((g < gap))
            gap = g;
    }
    return gap;
}

static void find_respawn(int death_x, int *rx, int *ry) {
    const int max_x = ((STAGE_PX - CHARSZ));
    int target = ((death_x - SCREEN_W));
    if ((target < 0))
        target = 0;
    if ((target > max_x))
        target = max_x;
    target = (((target / TILE) * TILE));

    int enemies[MAX_OBJ];
    int ne = 0;
    for (int i = 0; (i < nobjects); (i++))
        if (((objects[i].type == 4) && objects[i].alive))
            enemies[(ne++)] = objects[i].x;

    static const int need[] = {((CHARSZ * 3)), ((CHARSZ * 2)), CHARSZ, 0};
    for (int k = 0; (k < 4); (k++)) {
        for (int off = 0; (off <= STAGE_PX); (off += TILE)) {
            const int signs[2] = {-1, 1};
            for (int si = 0; (si < ((off == 0) ? 1 : 2)); (si++)) {
                int x = ((target + (signs[si] * off)));
                if (((x < 0) || (x > max_x)))
                    continue;
                int y = respawn_y_at(x);
                if ((y < 0))
                    continue;
                if ((enemy_gap_x(enemies, ne, x) < need[k]))
                    continue;
                *rx = x;
                *ry = y;
                return;
            }
        }
    }
    *rx = 32;
    *ry = (((GROUND_ROW * TILE) - CHARSZ));
}

// ---------------------------------------------------------------- lowres map / draw
static void fill_map_column(int wc) {
    const int mx = ((wc & MAP_MASK));
    for (int my = MAP_ROW0; (my <= MAP_ROW1); (my++)) {
        int t = ((((wc >= 0) && (wc < COLS)) ? cols[wc][my] : 0));
        int tile = (((t == 0) ? ((my >= GROUND_ROW) ? 7 : 0)
                              : ((t == 1) ? 1 : ((t == 2) ? 2 : 0))));
        map_set(0, mx, my, tile, 0, false, false);
    }
}

static void update_map_window(void) {
    const int left = (((int)cam_x / TILE));
    const int right = (((int)((cam_x + SCREEN_W) - 1) / TILE));
    for (int wc = left; (wc <= right); (wc++))
        fill_map_column(wc);
}

static void obj_set(int i, int x, int y, int tile, int w, int h, int pal,
                    int pri) {
    sgx_lr_obj_t *o = (&sgx->lr_oam()[i]);
    o->x = (int16_t)x;
    o->y = (int16_t)y;
    o->pattern = (uint16_t)tile;
    int wc = (((w == 8) ? 0 : ((w == 16) ? 1 : ((w == 32) ? 2 : 3))));
    o->attr =
        (uint16_t)((((h - 1) | (wc << 8)) | (pri << 10)) | SGX_LR_OBJ_SHOW);
    o->attr2 = (uint32_t)(pal & 63);
}

static void obj_hide(int i) {
    sgx->lr_oam()[i].attr &= (uint16_t)(~SGX_LR_OBJ_SHOW);
}

static void add_popup(int wx, int wy, int value) {
    if ((npopups >= MAX_POPUP)) {
        for (int i = 1; (i < MAX_POPUP); (i++))
            popups[(i - 1)] = popups[i];
        npopups = ((MAX_POPUP - 1));
    }
    Popup *p = (&popups[(npopups++)]);
    p->x = (int16_t)wx;
    p->y = (int16_t)wy;
    p->n = 0;
    char b[12];
    int len = snprintf(b, sizeof b, "%d", value);
    if ((len > 6))
        len = 6;
    for (int i = 0; (i < len); (i++))
        p->digits[i] = (uint8_t)(b[i] - '0');
    p->n = (uint8_t)len;
    p->expire = ((sgx->ms() + POPUP_MS));
}

static int draw_popups(int n) {
    const uint32_t now = sgx->ms();
    int i = 0;
    while ((i < npopups)) {
        const Popup *p = (&popups[i]);
        int remain = (int)(p->expire - now);
        if ((remain <= 0)) {
            for (int k = (i + 1); (k < npopups); (k++))
                popups[(k - 1)] = popups[k];
            npopups--;
            continue;
        }
        int age = ((POPUP_MS - remain));
        int sx = (((p->x - (int)cam_x) - ((p->n * 4) / 2)));
        int sy = (((p->y - SCROLL_Y) - (age / 90)));
        if (((((sx > -32) && (sx < (SCREEN_W + 16))) && (sy > -16)) &&
             (sy < (SCREEN_H + 16)))) {
            for (int k = 0; ((k < p->n) && (n < 64)); (k++)) {
                obj_set(n, (sx + (k * 4)), sy, (32 + p->digits[k]), 8, 8, 1, 2);
                n++;
            }
        }
        i++;
    }
    return n;
}

static void draw_scene(void) {
    update_map_window();
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->sx[0] = (uint16_t)((int)cam_x & 511);
    c->sy[0] = (uint16_t)SCROLL_Y;
    c->sx[1] = (uint16_t)((int)(cam_x * BG_PARALLAX) & 511);
    c->sy[1] = 0;
    c->bg[0] = ((c->bg[1] = true));
    c->obj = true;

    int n = 1;
    for (int i = 0; (i < nobjects); (i++)) {
        const Obj *o = (&objects[i]);
        if ((!o->alive))
            continue;
        int sx = ((o->x - (int)cam_x));
        if (((sx < -CHARSZ) || (sx > SCREEN_W)))
            continue;
        int sy = ((o->y - SCROLL_Y));
        if (((sy < -CHARSZ) || (sy > SCREEN_H)))
            continue;
        obj_set(n, sx, sy, o->type, 8, 8, 1, 2);
        n++;
        if ((n >= 40))
            break;
    }
    n = draw_popups(n);
    for (int i = n; (i < obj_shown); (i++))
        obj_hide(i);
    obj_shown = n;

    obj_set(0, (int)(px - cam_x), (int)(py - SCROLL_Y), 16, CHARSZ, CHARSZ, 1,
            2);
    sgx->lr_commit();
}

// ---------------------------------------------------------------- sound
static void se_poll(void) {
    if ((se_off_at && (sgx->ms() >= se_off_at))) {
        sgx->snd_note_off(SE_CH);
        sgx->snd_set_mode(
            SE_CH,
            SGX_SND_WT); // a noise effect must not leave the port in NOISE_MODE
        sgx->seq_reserve(SE_CH, false); // give the port back to the BGM
        se_off_at = 0;
    }
}

static void se_start(int hz, int ms, int wave, bool noise) {
    sgx->seq_reserve(
        SE_CH, true); // borrow the effect port only while the effect sounds
    if (noise) {
        sgx->snd_set_mode(SE_CH, SGX_SND_NOISE);
    } else {
        sgx->snd_set_mode(SE_CH, SGX_SND_WT);
        sgx->snd_wave(SE_CH, (unsigned)wave);
    }
    sgx->snd_note_on(SE_CH, 69, 110);
    sgx->snd_freq_mhz(SE_CH, ((uint32_t)hz * 1000u));
    se_off_at = ((sgx->ms() + (uint32_t)ms));
}

static void se_jump(void) {
    se_start(520, 60, SGX_WAVE_SQUARE, false);
}
static void se_coin(void) {
    se_start(1040, 90, SGX_WAVE_PULSE25, false);
}
static void se_stomp(void) {
    se_start(180, 70, SGX_WAVE_TRIANGLE, true);
}
static void se_hurt(void) {
    se_start(140, 180, SGX_WAVE_SAW, false);
}
static void se_goal(void) {
    se_start(1320, 260, SGX_WAVE_SQUARE, false);
}

static bool find_music(char *path, unsigned n) {
#if JUMPS_BGM_VGM
    static const char *const names[] = {"WTF4CH.vgz",
                                        "WTF4CH.VGZ",
                                        "S:/testapp/WTF4CH.vgz",
                                        "S:/testapp/WTF4CH.VGZ",
                                        "A:/testapp/WTF4CH.vgz",
                                        "A:/testapp/WTF4CH.VGZ"};
#else
    static const char *const names[] = {
        "WTF4CH.mid",    "WTF4CH.MID",    "WTF4CH.smf",    "WTF4CH.SMF",
        "A:/WTF4CH.mid", "A:/WTF4CH.MID", "A:/WTF4CH.smf", "A:/WTF4CH.SMF"};
#endif
    for (int i = 0; (i < (int)(sizeof names / sizeof names[0])); (i++)) {
        sgx_stat_t st;
        if (((sgx->stat(names[i], (&st)) == SGX_OK) && (!st.is_dir))) {
            snprintf(path, n, "%s", names[i]);
            return true;
        }
    }
    return false;
}

static void music_start(void) {
    char path[160];
#if JUMPS_BGM_VGM
    if ((!find_music(path, sizeof path))) {
        say("music: WTF4CH.vgz is not in %s -- no music\n", sgx->program_dir());
        return;
    }
    sgx_music_info_t info;
    memset((&info), 0, sizeof info);
    const int e = sgx->music_play(path, SGX_MUSIC_LOOP);
    sgx->music_info((&info));
    if ((e == SGX_OK)) {
        say("music: %s (VGM, %lu ms, looped, %u voices)\n", path,
            (unsigned long)info.len_ms, (unsigned)info.voices);
    } else {
        say("music: %s: %s\n", path,
            (info.error[0] ? info.error : "could not play"));
    }
#else
    if ((!find_music(path, sizeof path))) {
        say("music: WTF4CH.mid is not in %s -- no music\n", sgx->program_dir());
        return;
    }
    sgx_stat_t st;
    if (((sgx->stat(path, (&st)) != SGX_OK) || st.is_dir))
        return;
    void *buf = sgx->psram_alloc((st.size ? st.size : 1u), 4);
    uint32_t got = 0;
    const char *why = NULL;
    if (((!buf) || (sgx->read_file(path, buf, st.size, (&got)) != SGX_OK))) {
        say("music: could not read %s\n", path);
        if (buf)
            sgx->psram_free(buf);
        return;
    }
    if (sgx->seq_play(buf, got, true, (&why))) {
        say("music: %s (%lu ms, repeated)\n", path,
            (unsigned long)sgx->seq_length_ms());
    } else {
        say("music: %s\n", (why ? why : "could not play"));
    }
    sgx->psram_free(buf);
#endif
}

// ---------------------------------------------------------------- input
static void pad_snap(void) {
    sgx_pad_t p;
    memset((&p), 0, sizeof p);
    if (sgx->pad(0, (&p))) {
        pad_buttons = p.buttons;
        static const int8_t hx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
        static const int8_t hy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
        pad_dx = (((p.hat < 8) ? hx[p.hat] : 0));
        pad_dy = (((p.hat < 8) ? hy[p.hat] : 0));
        if (((p.axes_mask & 1u) && (p.axis[0] <= -64)))
            pad_dx = -1;
        else if (((p.axes_mask & 1u) && (p.axis[0] >= 64)))
            pad_dx = 1;
        if (((p.axes_mask & 2u) && (p.axis[1] <= -64)))
            pad_dy = -1;
        else if (((p.axes_mask & 2u) && (p.axis[1] >= 64)))
            pad_dy = 1;
    } else {
        pad_buttons = 0;
        pad_dx = ((pad_dy = 0));
    }
    pad_a_pressed = (((pad_buttons & 2u) && (!(pad_prev_buttons & 2u))));
    pad_prev_buttons = pad_buttons;
}

static void poll_uart_keys(void) {
    int k;
    while (((k = sgx->key(false)) >= 0)) {
        if ((!(k & SGX_KEY_UART)))
            continue;
        int b = ((k & 0xFFFF));
#if JUMPS_DEBUG
        if ((b == 'a')) {
            autoplay = (!autoplay);
            say("debug: autoplay=%d\n", autoplay);
            continue;
        }
        if (((b >= '1') && (b <= '3'))) {
            load_stage((b - '1'));
            reset_player();
            state = ST_PLAY;
            say("debug: stage=%d\n", (stage + 1));
            continue;
        }
        if ((b == 'g')) {
            if (((stage < 0) || (stage >= STAGES)))
                stage = 0;
            load_stage(stage);
            reset_player();
            px = (float)(STAGE_PX - 400);
            py = (float)((GROUND_ROW * TILE) - CHARSZ);
            on_ground = true;
            state = ST_PLAY;
            say("debug: near goal stage=%d\n", (stage + 1));
            continue;
        }
#endif
        if ((b == SGX_KEY_LEFT))
            uart_left = 10;
        else if ((b == SGX_KEY_RIGHT))
            uart_right = 10;
        else if ((b == SGX_KEY_UP))
            uart_up = 10;
        else if ((b == ' '))
            uart_space = 10;
    }
}

static int read_dir(void) {
#if JUMPS_DEBUG
    if (autoplay)
        return 1;
#endif
    int dx = 0;
    if ((pad_dx < 0))
        dx = -1;
    if ((pad_dx > 0))
        dx = 1;
    if ((uart_left > 0))
        dx = -1;
    if ((uart_right > 0))
        dx = 1;
    if (sgx->key_down(SGX_KEY_LEFT))
        dx = -1;
    if (sgx->key_down(SGX_KEY_RIGHT))
        dx = 1;
    return dx;
}

static bool input_jump(void) {
#if JUMPS_DEBUG
    if (autoplay)
        return bot_jump();
#endif
    if (((uart_up > 0) || (uart_space > 0)))
        return true;
    if ((pad_a_pressed || (pad_dy < 0)))
        return true;
    return ((sgx->key_down(' ') || sgx->key_down(SGX_KEY_UP)));
}

// ---------------------------------------------------------------- physics
static bool solid_at(int wx, int wy) {
    int cx = ((wx / TILE)), cy = ((wy / TILE));
    if (((((cx < 0) || (cx >= COLS)) || (cy < 0)) || (cy >= ROWS)))
        return false;
    return (((cols[cx][cy] == 1) || (cols[cx][cy] == 2)));
}

#if JUMPS_DEBUG
static bool bot_jump(void) {
    for (int i = 0; (i < nobjects); (i++)) {
        const Obj *o = (&objects[i]);
        if (((!o->alive) || (o->type != 4)))
            continue;
        int dx = ((o->x - (int)px));
        if (((((dx > 20) && (dx < 82)) && (o->y > ((int)py - 40))) &&
             (o->y < (((int)py + CHARSZ) + 8))))
            return true;
    }
    int fx = ((((int)px + CHARSZ) + 2));
    if (((solid_at(fx, ((int)py + 4)) || solid_at(fx, ((int)py + 16))) ||
         solid_at(fx, (((int)py + CHARSZ) - 4))))
        return true;
    int x = ((((int)px + CHARSZ) + 4));
    for (int dy = 0; (dy <= 32); (dy += 8))
        if (solid_at(x, (((int)py + CHARSZ) + dy)))
            return false;
    return true;
}
#endif

static float move_x(float x, float y, float v) {
    float nx = ((x + v));
    if ((v > 0)) {
        float rx = (((nx + CHARSZ) - 1));
        if ((solid_at((int)rx, ((int)y + 4)) ||
             solid_at((int)rx, (((int)y + CHARSZ) - 4))))
            nx = (float)((((int)rx / TILE) * TILE) - CHARSZ);
    } else if ((v < 0)) {
        if ((solid_at((int)nx, ((int)y + 4)) ||
             solid_at((int)nx, (((int)y + CHARSZ) - 4))))
            nx = (float)((((int)nx / TILE) + 1) * TILE);
    }
    return nx;
}

static bool move_y(float *py_out, float *vy_out, float y, float vy) {
    float ny = ((y + vy));
    if ((vy >= 0)) {
        float feet = ((ny + CHARSZ));
        if ((solid_at(((int)px + 4), (int)feet) ||
             solid_at((((int)px + CHARSZ) - 4), (int)feet))) {
            int cy = (((int)feet / TILE));
            ny = (float)((cy * TILE) - CHARSZ);
            *py_out = ny;
            *vy_out = 0.0f;
            return true;
        }
    } else {
        if ((solid_at(((int)px + 4), (int)ny) ||
             solid_at((((int)px + CHARSZ) - 4), (int)ny))) {
            int cy = (((int)ny / TILE));
            *py_out = (float)((cy + 1) * TILE);
            *vy_out = 0.0f;
            return false;
        }
    }
    *py_out = ny;
    *vy_out = vy;
    return false;
}

static void step_physics(void) {
    int dx = read_dir();
    float vx_now = (((dx == 0) ? 0.0f : ((dx < 0) ? -MOVE_V : MOVE_V)));

    bool jump = input_jump();
    if ((jump && on_ground)) {
        jump_table = jump_dy;
        jump_i = 0;
        jump_n = JUMP_STEPS;
        on_ground = false;
        jumping = true;
        se_jump();
    }

    if (jumping) {
        if ((jump_i < jump_n))
            vy = jump_table[(jump_i++)];
        else {
            jumping = false;
            vy = MAX_FALL;
        }
    } else {
        vy += GRAVITY;
        if ((vy > MAX_FALL))
            vy = MAX_FALL;
    }

    const float vy_before = vy;
    px = move_x(px, py, vx_now);
    if ((px < 0))
        px = 0;
    if ((px > (STAGE_PX - CHARSZ)))
        px = ((STAGE_PX - CHARSZ));

    float new_py, new_vy;
    bool landed = move_y((&new_py), (&new_vy), py, vy);
    py = new_py;
    vy = new_vy;
    on_ground = landed;
    if ((jumping && (on_ground || (vy == 0.0f))))
        jumping = false;
    if ((on_ground && (combo > 0)))
        combo = 0;

    if ((py > ((ROWS * TILE) + 64))) {
        combo = 0;
        npopups = 0;
        lives--;
        se_hurt();
        state = (((lives <= 0) ? ST_GAMEOVER : ST_DEAD));
#if JUMPS_DEBUG
        say("death: pit lives=%d\n", lives);
#endif
        return;
    }

    for (int i = 0; (i < nobjects); (i++)) {
        Obj *o = (&objects[i]);
        if ((!o->alive))
            continue;
        if (((((px < (o->x + 8)) && ((px + CHARSZ) > o->x)) &&
              (py < (o->y + 8))) &&
             ((py + CHARSZ) > o->y))) {
            if ((o->type == 3)) {
                o->alive = false;
                int pts = ((COIN_PTS << combo));
                score += pts;
                add_popup((o->x + 4), (o->y - 10), pts);
                se_coin();
#if JUMPS_DEBUG
                say("coin: +%d score=%d combo=%d\n", pts, score, combo);
#endif
            } else if ((o->type == 4)) {
                if (((vy_before > 0.0f) &&
                     (((py + CHARSZ) - vy_before) <= (o->y + 4)))) {
                    o->alive = false;
                    if ((combo < COMBO_MAX))
                        combo++;
                    int pts = ((STOMP_PTS << (combo - 1)));
                    score += pts;
                    py = ((o->y - CHARSZ));
                    add_popup(((int)px + (CHARSZ / 2)), ((int)py - 12), pts);
                    jump_table = bounce_dy;
                    jump_i = 0;
                    jump_n = BOUNCE_STEPS;
                    on_ground = false;
                    jumping = true;
                    vy = bounce_dy[0];
                    se_stomp();
#if JUMPS_DEBUG
                    say("stomp: +%d combo=%d score=%d\n", pts, combo, score);
#endif
                    break;
                } else {
                    combo = 0;
                    lives--;
                    se_hurt();
                    state = (((lives <= 0) ? ST_GAMEOVER : ST_DEAD));
#if JUMPS_DEBUG
                    say("death: side lives=%d\n", lives);
#endif
                    return;
                }
            } else if ((o->type == 5)) {
                combo = 0;
                score += GOAL_PTS;
                se_goal();
                state = ST_CLEAR;
#if JUMPS_DEBUG
                say("goal: score=%d stage=%d\n", score, (stage + 1));
#endif
                return;
            }
        }
    }
}

// ---------------------------------------------------------------- HUD / stage
static void pad_to(char *s, int len, int width) {
    while ((len < width))
        s[(len++)] = ' ';
    s[len] = 0;
}

static void update_hud(void) {
    // 1 tile (8x8) = 1 m, the same as the BASIC version.  POS is the world
    // column, so it also tells how far the player has moved into the stage.
    const int pos_m = (((int)px / TILE));
    const int goal_m = ((COLS - 4));
    if (((((stage == hud_stage) && (score == hud_score)) &&
          (lives == hud_lives)) &&
         (pos_m == hud_pos)))
        return;
    char hud[81];
    int n = snprintf(hud, sizeof hud, " STAGE %d/%d", (stage + 1), STAGES);
    if ((n < 0))
        n = 0;
    pad_to(hud, n, 18);
    n = (int)strlen(hud);
    n += snprintf((hud + n), (sizeof hud - (size_t)n), "SCORE %d", score);
    pad_to(hud, n, 48);
    n = (int)strlen(hud);
    n += snprintf((hud + n), (sizeof hud - (size_t)n), "LIVES %d", lives);
    pad_to(hud, n, 58);
    n = (int)strlen(hud);
    n += snprintf((hud + n), (sizeof hud - (size_t)n), "POS %dm", pos_m);
    pad_to(hud, n, 69);
    n = (int)strlen(hud);
    snprintf((hud + n), (sizeof hud - (size_t)n), "GOAL %dm", goal_m);
    pad_to(hud, (int)strlen(hud), 80);
    const uint32_t hat =
        ((((SGX_T_FG(15) | SGX_T_BG(1)) | SGX_T_BOLD) | SGX_T_UNDER));
    sgx->text_puts(0, 0, hud, hat);
#if JUMPS_DEBUG
    if ((hud_stage == -1)) {
        uint32_t cp = 0, at = 0;
        if (sgx->text_get(0, 0, (&cp), (&at)))
            say("hud: first='%c' attr=%08lx expect=%08lx\n", (char)cp,
                (unsigned long)at, (unsigned long)hat);
    }
#endif
    hud_stage = stage;
    hud_score = score;
    hud_lives = lives;
    hud_pos = pos_m;
}

static void load_stage(int st) {
    stage = st;
    build_stage(st);
    compute_surface_rows();
    apply_bg_palette(st);
    apply_sky_gradient(st);
    cam_x = 0.0f;
    update_map_window();
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->sx[0] = 0;
    c->sy[0] = SCROLL_Y;
    c->sx[1] = 0;
    c->sy[1] = 0;
    c->bg[0] = ((c->bg[1] = true));
    c->obj = true;
    for (int i = 1; (i < SGX_LR_OBJS); (i++))
        obj_hide(i);
    sgx->lr_commit();
    npopups = 0;
    combo = 0;
    obj_shown = 1;
}

static void reset_player(void) {
    px = 32.0f;
    py = (((GROUND_ROW * TILE) - CHARSZ));
    vx = ((vy = 0.0f));
    on_ground = false;
    jumping = false;
    jump_i = ((jump_n = 0));
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    // ローレゾ面は 16KB のパターンで足りる（背景のタイルは入るだけ）。SGX_MODE_LR_SMALL を足すと VGM の合成の区画を借りずに開くので、
    // jumps_vgm の BGM（VGM）を同時に鳴らせる（2026-11-13: 足さないとローレゾ面が 32KB で区画を借り、VGM が鳴らなかった）
    const char *why = api->set_mode((SGX_MODE_TEXT_LR | SGX_MODE_LR_SMALL));
    if (why) {
        say("jumps: %s\n", why);
        return 1;
    }
    api->set_text_visible(true);
    api->text_clear(SGX_T_BG_TRANS);
    api->key_clear();

    pat = api->lr_pattern((&pat_bytes));
    if (((!pat) || (pat_bytes < (256u * 64u)))) {
        say("jumps: lowres pattern memory is too small (%lu bytes)\n",
            (unsigned long)pat_bytes);
        return 1;
    }

    for (int k = 0; (k < JUMP_STEPS); (k++)) {
        double a = (((((-4.0 * JUMP_H) * k) * (JUMP_STEPS - k)) /
                     (JUMP_STEPS * JUMP_STEPS)));
        double b = (((((-4.0 * JUMP_H) * (k + 1)) * (JUMP_STEPS - (k + 1))) /
                     (JUMP_STEPS * JUMP_STEPS)));
        jump_dy[k] = (float)(b - a);
    }
    for (int k = 0; (k < BOUNCE_STEPS); (k++)) {
        double a = (((((-4.0 * BOUNCE_H) * k) * (BOUNCE_STEPS - k)) /
                     (BOUNCE_STEPS * BOUNCE_STEPS)));
        double b =
            (((((-4.0 * BOUNCE_H) * (k + 1)) * (BOUNCE_STEPS - (k + 1))) /
              (BOUNCE_STEPS * BOUNCE_STEPS)));
        bounce_dy[k] = (float)(b - a);
    }

    api->snd_open();
    api->snd_wave(SE_CH, SGX_WAVE_SQUARE);
    api->snd_adsr(SE_CH, 0, 40, 60, 40);
    api->snd_volume(SE_CH, 100);
    api->snd_master(100);

    setup_palettes();
    build_patterns();
    bg_next_tile = 64;
    build_background();
    say("jumps: pattern %lu bytes, background up to tile %d\n",
        (unsigned long)pat_bytes, (bg_next_tile - 1));

    score = 0;
    lives = 3;
    combo = 0;
    state = ST_PLAY;
    load_stage(0);
    reset_player();
    music_start();
    last_ms = 0;
    acc = 0.0f;

    while ((!api->stop_requested())) {
        api->wait_frames(1);
        pad_snap();
        poll_uart_keys();
        se_poll();
#if JUMPS_DEBUG
        if ((((++dbg_frame) % 60) == 0))
            say("dbg: f=%d px=%d py=%d cam=%d score=%d lives=%d stage=%d state=%d obj=%d shown=%d\n",
                dbg_frame, (int)px, (int)py, (int)cam_x, score, lives,
                (stage + 1), state, nobjects, obj_shown);
#endif

        if ((state == ST_PLAY)) {
            uint32_t now = api->ms();
            if (last_ms)
                acc += (float)(now - last_ms);
            else
                acc = 16.6667f;
            last_ms = now;
            if ((acc > 33.3334f))
                acc = 33.3334f;
            int steps = 0;
            while (((acc >= 16.0f) && (steps < 2))) {
                acc -= 16.6667f;
                steps++;
                step_physics();
                if ((state != ST_PLAY))
                    break;
            }
            if ((state == ST_PLAY)) {
                float target = ((px - (SCREEN_W / 2)));
                if ((target < 0))
                    target = 0;
                if ((target > (STAGE_PX - SCREEN_W)))
                    target = ((STAGE_PX - SCREEN_W));
                cam_x = target;
                draw_scene();
                update_hud();
            }
        } else if ((state == ST_DEAD)) {
            last_ms = 0;
            acc = 0.0f;
            combo = 0;
            npopups = 0;
            api->wait_frames(30);
            int rx, ry;
            find_respawn((int)px, (&rx), (&ry));
#if JUMPS_DEBUG
            say("respawn: x=%d y=%d\n", rx, ry);
#endif
            px = (float)rx;
            py = (float)ry;
            vx = ((vy = 0.0f));
            on_ground = true;
            jumping = false;
            jump_i = ((jump_n = 0));
            state = ST_PLAY;
        } else if ((state == ST_CLEAR)) {
            last_ms = 0;
            acc = 0.0f;
            update_hud();
            api->text_puts(0, 12, "  STAGE CLEAR!  ",
                           ((SGX_T_FG(14) | SGX_T_BG(0)) | SGX_T_BOLD));
            api->wait_frames(90);
            api->text_clear(SGX_T_BG_TRANS);
            if ((stage >= (STAGES - 1))) {
                state = ST_ALLCLEAR;
            } else {
                load_stage((stage + 1));
                reset_player();
                state = ST_PLAY;
            }
        } else if ((state == ST_ALLCLEAR)) {
            last_ms = 0;
            acc = 0.0f;
            update_hud();
            api->text_puts(0, 12, "  ALL STAGES CLEAR!  ",
                           ((SGX_T_FG(14) | SGX_T_BG(0)) | SGX_T_BOLD));
            api->wait_frames(120);
            api->text_clear(SGX_T_BG_TRANS);
            load_stage(0);
            reset_player();
            state = ST_PLAY;
        } else if ((state == ST_GAMEOVER)) {
            last_ms = 0;
            acc = 0.0f;
            update_hud();
            char b[40];
            snprintf(b, sizeof b, "  GAME OVER  SCORE %d  ", score);
            api->text_puts(0, 12, b,
                           ((SGX_T_FG(15) | SGX_T_BG(2)) | SGX_T_BOLD));
            api->wait_frames(120);
            break;
        }
        if (uart_left)
            uart_left--;
        if (uart_right)
            uart_right--;
        if (uart_up)
            uart_up--;
        if (uart_space)
            uart_space--;
    }

#if JUMPS_BGM_VGM
    api->music_stop();
#else
    api->seq_stop();
#endif
    api->snd_all_off();
    return 0;
}
