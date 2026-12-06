// Raster operation list demo (SGX, 2026-10-28).
// Two uint8_t sine tables (512 and 384 entries, 128 = no move). Each frame the start position advances by 1
// (mod 512 / 384) and the values are copied to every display line: BG0 uses the 512 table, BG1 the 384 table.
// BG0 is a coarse mesh, BG1 a fine mesh. Objects and keys follow apps/testapp (mode 3): four disc sizes,
// pad/A, v speed, o/O object count, b BG planes, S scroll, r raster list. 3/4/5/6 switch the mode; q/ESC ends.
#include "sgx_api.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
#define PI 3.14159265358979

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}

static const int DISC_TILE[4] = {340, 336, 320, 256}; // 8, 16, 32, 64
static const int DISC_SIZE[4] = {8, 16, 32, 64};
static int sintab[64];
static uint8_t tab0[512], tab1[384]; // 128 = no move
static int obj_count = 24, obj_demo = 1,
           odiv = 4;   // same keys as the mode 4-6 test apps
static float pox, poy; // pad offset (float, so 1/4 speed does not step)
static double oph;     // fractional object phase
static uint32_t olast; // ms of the previous frame
static const int BARS[8][3] = {{31, 31, 31}, {31, 31, 0}, {0, 31, 31},
                               {0, 31, 0},   {31, 0, 31}, {31, 0, 0},
                               {0, 0, 31},   {0, 0, 0}};

static int c8(int v) {
    return (((v * 255) / 31));
}

// The framebuffer pattern of testapp mode 3: 8 bars in the upper half, CLUT8 ramps / CLUT4 colours below.
static void draw_fb_pattern(void) {
    const int bits = sgx->fb_bits();
    for (int i = 0; (i < 8); (i++))
        sgx->fb_palette(i, sgx->rgb((unsigned)c8(BARS[i][0]),
                                    (unsigned)c8(BARS[i][1]),
                                    (unsigned)c8(BARS[i][2])));
    int border;
    if ((bits == 8)) {
        for (int v = 0; (v < 32); (v++)) {
            sgx->fb_palette((8 + v), sgx->rgb((unsigned)c8(v), 0, 0));
            sgx->fb_palette((40 + v), sgx->rgb(0, (unsigned)c8(v), 0));
            sgx->fb_palette((72 + v), sgx->rgb(0, 0, (unsigned)c8(v)));
            sgx->fb_palette(
                (104 + v),
                sgx->rgb((unsigned)c8(v), (unsigned)c8(v), (unsigned)c8(v)));
        }
        sgx->fb_palette(136, sgx->rgb(255, 255, 255));
        border = 136;
    } else {
        for (int i = 0; (i < 8); (i++)) {
            const int v = c8(((i * 31) / 7));
            sgx->fb_palette((8 + i),
                            sgx->rgb((unsigned)v, (unsigned)v, (unsigned)v));
        }
        border = 0;
    }
    for (int i = 0; (i < 8); (i++))
        sgx->fb_fill_rect((i * 80), 0, 80, 240, i);
    if ((bits == 4)) {
        for (int i = 0; (i < 16); (i++))
            sgx->fb_fill_rect((i * 40), 240, 40, 240, i);
    } else {
        for (int band = 0; (band < 4); (band++))
            for (int v = 0; (v < 32); (v++))
                sgx->fb_fill_rect((v * 20), (240 + (band * 60)), 20, 60,
                                  ((8 + (band * 32)) + v));
    }
    sgx->fb_rect(0, 0, 640, 480, border);
}

static void ramp(int pal, int r, int g, int b) {
    uint16_t *p = sgx->lr_palette(pal);
    for (int c = 0; (c < SGX_LR_COLORS); (c++))
        p[c] = sgx->rgb((unsigned)((((r * 255) / 31) * c) / 127),
                        (unsigned)((((g * 255) / 31) * c) / 127),
                        (unsigned)((((b * 255) / 31) * c) / 127));
}

static void disc(int tile, int size) {
    uint32_t bytes = 0;
    uint8_t *pat = sgx->lr_pattern((&bytes));
    if (((!pat) ||
         ((((uint32_t)tile * 64u) + (uint32_t)(size * size)) > bytes)))
        return;
    const int c = ((size / 2)), rr = ((c * c));
    uint8_t *d = ((pat + ((uint32_t)tile * 64u)));
    for (int i = 0; (i < (size * size)); (i++)) {
        const int x = (((i % size) - c)), y = (((i / size) - c)),
                  dd = (((x * x) + (y * y)));
        d[i] = (uint8_t)((dd >= rr) ? SGX_LR_TRANSPARENT
                                    : (127 - ((dd * 127) / rr)));
    }
}

static void setup_lowres(void) {
    uint32_t bytes = 0;
    uint8_t *pat = sgx->lr_pattern((&bytes));
    if (((!pat) || (bytes < (341u * 64u))))
        return;
    memset(pat, SGX_LR_TRANSPARENT,
           (341u * 64u)); // the gaps of both meshes stay transparent
    // BG0: one mesh cell is 4x4 map tiles = 32x32 pixels (tile 3..18, a 2-pixel border).
    for (unsigned i = 0; (i < (32u * 32u)); (i++)) {
        const unsigned x = ((i % 32u)), y = ((i / 32u));
        pat[((3u * 64u) + i)] =
            (uint8_t)(((((x < 2u) || (x >= 30u)) || (y < 2u)) || (y >= 30u))
                          ? 1u
                          : SGX_LR_TRANSPARENT);
    }
    // BG1: one mesh cell is one 8x8 tile (tile 2, a 1-pixel grid).
    for (unsigned i = 0; (i < 64u); (i++))
        pat[((2u * 64u) + i)] = (uint8_t)((((i % 8u) == 0u) || ((i / 8u) == 0u))
                                              ? 2u
                                              : SGX_LR_TRANSPARENT);
    for (int k = 0; (k < 4); (k++))
        disc(DISC_TILE[k], DISC_SIZE[k]);
    uint16_t *m0 = sgx->lr_map(0),
             *m1 = sgx->lr_map(1); // 1 ます 16 ビット（ABI 3.0）
    for (unsigned i = 0; (i < (SGX_LR_MAP_W * SGX_LR_MAP_H)); (i++)) {
        m0[i] = 0u;
        m1[i] = 2u;
    }
    for (unsigned ty = 0; (ty < SGX_LR_MAP_H); (ty += 4u))
        for (unsigned tx = 0; (tx < SGX_LR_MAP_W); (tx += 4u))
            m0[((ty * SGX_LR_MAP_W) + tx)] = 3u;
    for (int p = 0; (p < 8); (p++)) {
        uint16_t *pal = sgx->lr_palette((8 + p));
        pal[1] = sgx->rgb(255, (unsigned)(40 + (p * 12)), 0);
        pal[2] =
            sgx->rgb(0, (unsigned)(120 + (p * 8)), (unsigned)(255 - (p * 12)));
        pal[3] = sgx->rgb(240, 240, 240);
    }
    // objects: the five ramps of mode3.rb (white, green, orange, blue, red)
    ramp(1, 31, 31, 31);
    ramp(2, 8, 31, 12);
    ramp(3, 31, 22, 6);
    ramp(4, 10, 18, 31);
    ramp(5, 31, 10, 10);
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = ((c->bg[1] = true));
    c->obj = true;
    c->sx[0] = ((c->sy[0] = ((c->sx[1] = ((c->sy[1] = 0))))));
    sgx->lr_commit();
}

// Same object layer as the mode 4-6 test apps: 24 discs (8/16/32/64), o/O/v keys.
static void setup_objects(bool heavy) {
    const int n = ((heavy ? 128 : obj_count));
    sgx_lr_obj_t *o = sgx->lr_oam();
    for (int i = 0; (i < SGX_LR_OBJS); (i++)) {
        if ((i >= n)) {
            o[i].attr &= (uint16_t)(~SGX_LR_OBJ_SHOW);
            continue;
        }
        const int k = ((heavy ? 3 : (i % 4)));
        const int w = DISC_SIZE[k];
        o[i].x = 0;
        o[i].y = 0;
        o[i].pattern = (uint16_t)DISC_TILE[k];
        o[i].attr =
            (uint16_t)(((((w - 1) & 0xFF) | ((k & 3) << 8)) | ((i % 3) << 10)) |
                       SGX_LR_OBJ_SHOW);
        o[i].attr2 = (uint32_t)(1 + (i % 5));
        if (heavy) {
            o[i].x = (int16_t)(96 + ((i % 8) * 4));
            o[i].y = (int16_t)(72 + (((i / 8) % 8) * 4));
        }
    }
    sgx->lr_ctrl()->obj = true;
    sgx->lr_commit();
    obj_demo = ((heavy ? 2 : 1));
}

static void setup_raster_static(void) {
    sgx->raster_clear();
    for (int y = 0; (y < 480); (y++)) {
        const double a = sin((((2.0 * PI) * y) / 240.0));
        sgx->raster_backdrop(y, sgx->rgb((unsigned)(64.0 + (48.0 * a)), 24,
                                         (unsigned)(128.0 - (64.0 * a))));
        sgx->raster_lowres(y, 0, (8 + ((y / 12) % 8)), 0,
                           0); // the x offset comes from tab0 / tab1
        sgx->raster_lowres(y, 1, (8 + ((y / 6) % 8)), 0, 0);
    }
}

static void help(int mode) {
    if ((mode == 6))
        return;
    sgx->text_clear((SGX_T_BG_TRANS | SGX_T_FG(15)));
    sgx->text_puts(
        1, 1,
        "RASTER 3-6: mode  r: list  b: BG  o/O: objects  v: speed  S: scroll  q: quit",
        (SGX_T_BG_TRANS | SGX_T_FG(15)));
}

static void start_mode(int mode, bool raster_on, int bg_mask) {
    const char *why = sgx->set_mode(mode);
    if (why) {
        say(why);
        say("\n");
        return;
    }
    sgx->set_text_visible((mode != 6));
    if (((mode == 3) || (mode == 4)))
        draw_fb_pattern();
    setup_lowres();
    obj_count = 24;
    obj_demo = 1;
    pox = ((poy = 0.0f));
    oph = 0.0;
    olast = sgx->ms();
    setup_objects(false);
    if (raster_on)
        setup_raster_static();
    else
        sgx->raster_clear();
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = (((bg_mask & 1) != 0));
    c->bg[1] = (((bg_mask & 2) != 0));
    c->obj = true;
    sgx->lr_commit();
    help(mode);
    char b[80];
    snprintf(b, sizeof b, "raster: mode %d (raster %s)\n", mode,
             (raster_on ? "on" : "off"));
    say(b);
}

static float clampf(float v, float lo, float hi) {
    return (((v < lo) ? lo : ((v > hi) ? hi : v)));
}

// Analog stick with the same 0.15 dead zone as the mode 4-6 test apps. The pad offset
// stays fractional; moving_objects() truncates it once per frame.
static float axis_f(int i, int a) {
    sgx_pad_t v;
    if (((!sgx->pad(i, (&v))) || (!(v.axes_mask & (1u << a)))))
        return 0.0f;
    float x = ((v.axis[a] / 127.0f));
    if ((x > 1.0f))
        x = 1.0f;
    if ((x < -1.0f))
        x = -1.0f;
    const float m = (((x < 0) ? (-x) : x));
    if ((m <= 0.15f))
        return 0.0f;
    const float r = (((m - 0.15f) / 0.85f));
    return (((x < 0) ? (-r) : r));
}
static void pad_stick(int i, bool right, float *x, float *y) {
    int ax = 0, ay = 1;
    if (right) {
        sgx_pad_t v;
        const bool zrz = (((sgx->pad(i, (&v)) && (v.axes_mask & 4u)) &&
                           (v.axes_mask & 32u)));
        ax = ((zrz ? 2 : 3));
        ay = ((zrz ? 5 : 4));
    }
    *x = axis_f(i, ax);
    *y = axis_f(i, ay);
}
static void pad_objects(void) {
    float lx, ly;
    pad_stick(0, false, (&lx), (&ly));
    int dx = 0, dy = 0;
    sgx_pad_t v;
    if (sgx->pad(0, (&v))) {
        static const uint8_t hat_dir[8] = {1, ((1 | 8)), 8, ((2 | 8)),
                                           2, ((2 | 4)), 4, ((1 | 4))};
        unsigned d = (((v.hat < 8u) ? hat_dir[v.hat] : 0u));
        if (((v.axes_mask & 1u) && (v.axis[0] <= -64)))
            d |= 4u;
        else if (((v.axes_mask & 1u) && (v.axis[0] >= 64)))
            d |= 8u;
        if (((v.axes_mask & 2u) && (v.axis[1] <= -64)))
            d |= 1u;
        else if (((v.axes_mask & 2u) && (v.axis[1] >= 64)))
            d |= 2u;
        dx = (((d & 8u) ? 1 : ((d & 4u) ? -1 : 0)));
        dy = (((d & 2u) ? 1 : ((d & 1u) ? -1 : 0)));
        if ((v.buttons & 2u)) {
            pox = 0;
            poy = 0;
        } // A: center
    }
    const float vx =
        ((((lx != 0.0f) ? (lx * 4.0f) : (float)(dx * 3)) / (float)odiv));
    const float vy =
        ((((ly != 0.0f) ? (ly * 4.0f) : (float)(dy * 3)) / (float)odiv));
    pox = clampf((pox + vx), -150, 150);
    poy = clampf((poy + vy), -110, 110);
}
static void move_objects(double ph) {
    const int ox = (int)pox, oy = (int)poy;
    sgx_lr_obj_t *o = sgx->lr_oam();
    for (int i = 0; ((i < obj_count) && (i < SGX_LR_OBJS)); (i++)) {
        const int w = DISC_SIZE[(i % 4)];
        // Interpolate the fractional phase between SINT entries (same as the mode 4-6 apps),
        // so 1/4 speed moves every frame instead of jumping once per 4 frames.
        const double a = ((((ph * (1.0 + (i & 3))) / 2.0) + (i * 5.0)));
        const double b = ((((ph * (1.0 + ((i >> 2) & 3))) / 3.0) + (i * 11.0)));
        const int ai = (int)a, bi = (int)b;
        const double af = ((a - (double)ai)), bf = ((b - (double)bi));
        const double sa =
            (((double)sintab[(ai & 63)] +
              ((double)(sintab[((ai + 1) & 63)] - sintab[(ai & 63)]) * af)));
        const double sb =
            (((double)sintab[(bi & 63)] +
              ((double)(sintab[((bi + 1) & 63)] - sintab[(bi & 63)]) * bf)));
        o[i].x =
            (int16_t)(((160 - (w / 2)) + ox) + (int)((sa * 140.0) / 127.0));
        o[i].y =
            (int16_t)(((120 - (w / 2)) + oy) + (int)((sb * 100.0) / 127.0));
    }
    sgx->lr_commit();
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    for (int i = 0; (i < 64); (i++))
        sintab[i] = (int)(127.0 * sin((((2.0 * PI) * i) / 64.0)));
    for (int i = 0; (i < 512); (i++))
        tab0[i] = (uint8_t)(128.0 + (96.0 * sin((((2.0 * PI) * i) / 512.0))));
    for (int i = 0; (i < 384); (i++))
        tab1[i] =
            (uint8_t)(128.0 + (96.0 * sin(((((2.0 * PI) * i) / 384.0) + 0.8))));
    int mode = 5, bg_mask = 3;
    bool raster_on = true, scroll_on = true;
    int ph0 = 0, ph1 = 0, sy0 = 0, sy1 = 0, sx1 = 0;
    start_mode(mode, raster_on, bg_mask);
    api->key_clear();
    olast = api->ms();
    for (;;) {
        const int raw = api->key(false);
        const int k = (((raw >= 0) ? (raw & 0xFFFF) : -1));
        if (((k == 'q') || (k == 27)))
            break;
        if (((k >= '3') && (k <= '6'))) {
            mode = ((k - '0'));
            start_mode(mode, raster_on, bg_mask);
        } else if ((k == 'r')) {
            raster_on = (!raster_on);
            raster_on ? setup_raster_static() : api->raster_clear();
            help(mode);
        } else if ((k == 'b')) {
            bg_mask = (((bg_mask + 1) & 3));
            sgx_lr_ctrl_t *c = api->lr_ctrl();
            c->bg[0] = (((bg_mask & 1) != 0));
            c->bg[1] = (((bg_mask & 2) != 0));
            api->lr_commit();
        } else if ((k == 'o')) {
            sgx_lr_ctrl_t *c = api->lr_ctrl();
            if ((obj_demo != 1)) {
                obj_count = 24;
                setup_objects(false);
            } else if ((obj_count >= 128)) {
                obj_demo = 0;
                c->obj = false;
                api->lr_commit();
            } else {
                obj_count = ((((obj_count * 2) > 128) ? 128 : (obj_count * 2)));
                setup_objects(false);
            }
        } else if ((k == 'O')) {
            sgx_lr_ctrl_t *c = api->lr_ctrl();
            if ((obj_demo == 2)) {
                obj_demo = 0;
                c->obj = false;
                api->lr_commit();
            } else
                setup_objects(true);
        } else if ((k == 'v')) {
            odiv = (((odiv == 1) ? 4 : (odiv / 2)));
        } else if ((k == 'S')) {
            scroll_on = (!scroll_on);
        }
        if (scroll_on) {
            if (raster_on) {
                api->raster_wave(0, tab0, 512, ph0);
                api->raster_wave(1, tab1, 384, ph1);
                ph0 = (((ph0 + 1) % 512));
                ph1 = (((ph1 + 1) % 384));
            }
            // BG0 scrolls up; BG1 scrolls down and right by one dot
            sgx_lr_ctrl_t *c = api->lr_ctrl();
            c->sx[0] = 0;
            c->sx[1] = (uint16_t)sx1;
            c->sy[0] = (uint16_t)sy0;
            c->sy[1] = (uint16_t)sy1;
            sy0 = (((sy0 + 2) & 511));
            sy1 = (((sy1 - 2) & 511));
            sx1 = (((sx1 - 1) & 511));
            api->lr_commit();
        }
        const uint32_t now = api->ms();
        oph += (((((double)(now - olast) * 60.0) / 1000.0) / (double)odiv));
        olast = now;
        if (((obj_count > 0) && (obj_demo == 1))) {
            pad_objects();
            move_objects(oph);
        }
        api->wait_frames(1);
    }
    api->raster_clear(); // lowres per-line backdrop / CLUT / scroll back to defaults
    api->set_mode(2); // the framebuffer is left untouched
    say("bye\n");
    return 0;
}
