// ホスト試験用の Machine の下回り（src/ruby/rbmach.h）: FB はメモリの配列、画面モードなどは変数。
// 終わりに環境変数 RBM_PPM があれば FB をその名前の PPM に書き出す（rbm_host_dump、main.c から）
#include "rbmach.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

static uint16_t fbs[4][RBM_W * RBM_H];
static int disp, wr;
static int mode = 1;
static bool fb_vis, text_vis = true;
static unsigned frames;

int         rbm_mode(void) { return mode; }
static void fbpal_default(void);
static void fbpal_default16(void);
static void bm8_host_open(void);
// 端末の行数（モード 7 は 25 行）。mruby の試し（rbterm.c を組む）だけにあり、mruby/c の試しでは何もしない
__attribute__((weak)) void rbterm_set_rows(unsigned n) { (void)n; }
const char *rbm_set_mode(int m) {
    if (m == 7) bm8_host_open();
    rbterm_set_rows(m == 7 ? 25u : 28u);
    if (m == 3 && mode != 3) fbpal_default();
    if (m == 4 && mode != 4) fbpal_default16();
    mode = m; fb_vis = (m >= 2 && m <= 4); text_vis = m != 6; return NULL;
}
bool        rbm_fb_visible(void) { return fb_vis; }
void        rbm_set_fb_visible(bool on) { fb_vis = on; }
bool        rbm_text_visible(void) { return text_vis; }
void        rbm_set_text_visible(bool on) { text_vis = on; }
void        rbm_wait_frames(unsigned n) { frames += n; }
static unsigned calls;
uint16_t   *rbm_fb(void) { calls++; return fbs[wr]; }
void        rbm_fb_clear(uint32_t color) {                 // 実機と同じ: 表示を隠して 32 ビットで埋める（2026-10-29）
    const bool was = fb_vis;
    if (was) fb_vis = false;
    uint32_t *q = (uint32_t *)(void *)fbs[wr];
    const uint32_t c = color & 0xFFFFu, pat = c | (c << 16);
    for (unsigned i = 0; i < RBM_W * RBM_H / 2u; i++) q[i] = pat;
    if (was) fb_vis = true;
}
uint16_t   *rbm_page_fb(int p) { return fbs[p & 3]; }
void        rbm_poll(void) {}
int         rbm_pages(void) { return 4; }
const char *rbm_fb_release(void) { return NULL; }
const char *rbm_fb_acquire(unsigned pages) { (void)pages; return NULL; }
int         rbm_disp_page(void) { return disp; }
void        rbm_set_disp_page(int p) { disp = p; frames++; }
int         rbm_write_page(void) { return wr; }
void        rbm_set_write_page(int p) { wr = p; }
// ホスト試験の時刻: フレーム待ちの数と描く呼び出しの数から（実機のおおよその速さ。決まった値になるように）
uint32_t    rbm_ms(void) { return frames * 17u + calls / 3u; }
// いまの日時: 環境変数 RBM_UTC（1970 年からの秒）があればそれ、無ければホストの時計（CRuby と比べる試験のため）
uint64_t    rbm_utc_us(void) {
    const char *e = getenv("RBM_UTC");
    if (e) return (uint64_t)strtoull(e, NULL, 0) * 1000000u;
    struct timeval tv; gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000u + (uint64_t)tv.tv_usec;
}
bool        rbm_clock_set(void) { return true; }
// キー: 環境変数 RBM_KEYS の文字（"\\xNN" で 16 進のコード）を届いた順に返す。尽きたら -1（待つときも -1。試験が止まらないように）。
// 押されている（key_down?）は RBM_DOWN の文字（同じ書き方）
static int key_parse(const char *s, unsigned *i) {
    if (s[*i] == '\\' && s[*i + 1] == 'x' && s[*i + 2] && s[*i + 3]) { char h[3] = { s[*i + 2], s[*i + 3], 0 }; *i += 4; return (int)strtol(h, NULL, 16); }
    return (uint8_t)s[(*i)++];
}
static unsigned key_pos;
int  rbm_key(bool wait) { (void)wait; const char *s = getenv("RBM_KEYS"); if (!s || !s[key_pos]) return -1; return key_parse(s, &key_pos); }
void rbm_key_clear(void) { const char *s = getenv("RBM_KEYS"); key_pos = s ? (unsigned)strlen(s) : 0u; }
bool rbm_key_down(int key) {
    const char *s = getenv("RBM_DOWN");
    for (unsigned i = 0; s && s[i]; ) { int k = key_parse(s, &i); if (k == key || (key >= 'A' && key <= 'Z' && k == key + 32)) return true; }
    return false;
}
bool rbm_keyboard(void) { return getenv("RBM_DOWN") != NULL; }
uint32_t    rbm_seed(void) { return 12345u; }
// 実機の新しい基板と同じ並び（bit0-4 = R、bit5-9 = G、bit10-14 = B）
uint16_t    rbm_rgb(unsigned r, unsigned g, unsigned b) { return (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)); }

// ---- 画面モード 3（2026-10-17）: CLUT8 のパレットとローレゾ面（表と影はただの配列。ホストではローレゾを絵にしない）----
static uint16_t fbpal[256];
static uint8_t  lr_pat[128 * 1024];
static uint16_t lr_map[2][64 * 64];
static uint16_t lr_pal[64][128];
static rbm_lr_obj_t  lr_oam[RBM_LR_OBJS];
static rbm_lr_ctrl_t lr_ctl;
static unsigned lr_commits;
int         rbm_fb_bits(void) { return mode == 3 ? 8 : mode == 4 ? 4 : 16; }
int         rbm_fb_bytes(void) { return rbm_fb_bits() == 16 ? 2 : 1; }
void        rbm_fb_palette(int i, uint16_t c) { fbpal[i & 255] = c; }
// ビットマップ面（モード 7、2026-10-23）: 実機と同じ既定のパレット（0〜15 は PC-98 の 16 色を近い値で）
static uint8_t  bm8[RBM_BM_W * RBM_BM_H];
static uint16_t bm8pal[256];
static bool     bm8_opened;
static uint16_t n5(unsigned r, unsigned g, unsigned b) { return (uint16_t)(r | g << 5 | b << 10); }
static void bm8_host_open(void) {
    if (bm8_opened) return;
    bm8_opened = true;
    memset(bm8, 0, sizeof bm8);
    static const uint8_t pc98[16][3] = { {0,0,0},{0,0,21},{21,0,0},{21,0,21},{0,21,0},{0,21,21},{21,21,0},{21,21,21},
                                         {10,10,10},{0,0,31},{31,0,0},{31,0,31},{0,31,0},{0,31,31},{31,31,0},{31,31,31} };
    for (unsigned i = 0; i < 16u; i++) bm8pal[i] = n5(pc98[i][0], pc98[i][1], pc98[i][2]);
    static const uint8_t lv[6] = { 0, 6, 12, 18, 25, 31 };
    for (unsigned i = 0; i < 216u; i++) bm8pal[16u + i] = n5(lv[i / 36u], lv[(i / 6u) % 6u], lv[i % 6u]);
    for (unsigned i = 0; i < 24u; i++) { const unsigned v = (i * 31u + 11u) / 23u; bm8pal[232u + i] = n5(v, v, v); }
}
uint8_t    *rbm_bm8(void) { return bm8_opened ? bm8 : NULL; }
void        rbm_bm8_palette(int i, uint16_t c) { bm8pal[i & 255] = c; }
uint16_t    rbm_bm8_palette_get(int i) { return bm8pal[i & 255]; }
uint16_t    rbm_fb_palette_get(int i) { return fbpal[i & 255]; }
const uint16_t *rbm_fb_palette_table(void) { return fbpal; }
bool        rbm_lr_open(void) { return mode >= 3 && mode <= 6; }
uint8_t    *rbm_lr_pattern(uint32_t *bytes) { *bytes = sizeof lr_pat; return lr_pat; }
uint16_t   *rbm_lr_map(int plane) { return lr_map[plane & 1]; }
int         rbm_lr_map_palettes(void) { return rbm_lr_palettes() < 16 ? rbm_lr_palettes() : 16; }
uint16_t   *rbm_lr_palette(int pal) { return lr_pal[pal & 63]; }
int         rbm_lr_planes(void) { return 2; }
int         rbm_lr_palettes(void) { return 64; }
rbm_lr_obj_t  *rbm_lr_oam(void) { return lr_oam; }
void rbm_lr_obj_set_transform(int i, unsigned rot, int scale) {
    if (i < 0 || i >= (int)RBM_LR_OBJS) return;
    lr_oam[i].attr2 = ((lr_oam[i].attr2 & 0x3Fu) |
                       ((rot & 0xFFu) << 6) |
                       ((((uint32_t)(uint16_t)scale) << 14) & 0x3FFFC000u));
}
void rbm_lr_obj_get_transform(int i, unsigned *rot, int *scale) {
    if (i < 0 || i >= (int)RBM_LR_OBJS) {
        if (rot) *rot = 0;
        if (scale) *scale = 0;
        return;
    }
    if (rot) *rot = (lr_oam[i].attr2 >> 6) & 0xFFu;
    if (scale) *scale = (int16_t)((lr_oam[i].attr2 >> 14) & 0xFFFFu);
}
rbm_lr_ctrl_t *rbm_lr_ctrl(void) { return &lr_ctl; }
void        rbm_lr_commit(void) { lr_commits++; }
// BG 0〜3（2026-11-29）: BG0・BG1 は lr_ctl、BG2・BG3 は別の影（ファームの rbrun.c と同じ振る舞い）
static struct { bool bg[2]; uint16_t sx[2], sy[2]; } lr_ext = { { true, true }, { 0, 0 }, { 0, 0 } };
bool rbm_lr_bg_get(int plane, bool *on, int *sx, int *sy) {
    if (plane < 0 || plane > 3) return false;
    const int q = plane & 1;
    if (on) *on = plane < 2 ? lr_ctl.bg[q] : lr_ext.bg[q];
    if (sx) *sx = plane < 2 ? lr_ctl.sx[q] : lr_ext.sx[q];
    if (sy) *sy = plane < 2 ? lr_ctl.sy[q] : lr_ext.sy[q];
    return true;
}
bool rbm_lr_bg_set(int plane, bool on, int sx, int sy) {
    if (plane < 0 || plane > 3) return false;
    const int q = plane & 1;
    if (plane < 2) { lr_ctl.bg[q] = on; lr_ctl.sx[q] = (uint16_t)(sx & 511); lr_ctl.sy[q] = (uint16_t)(sy & 511); }
    else { lr_ext.bg[q] = on; lr_ext.sx[q] = (uint16_t)(sx & 511); lr_ext.sy[q] = (uint16_t)(sy & 511); }
    return true;
}
// M7（2026-11-29、画面モード 8・9）: ホスト試験用の最小スタブ
static int lr_m7_over_val = 0;
static int lr_m7_plane_val = 0;
void rbm_lr_m7_set_affine(int32_t a, int32_t b, int32_t c, int32_t d, int32_t tx, int32_t ty) { (void)a; (void)b; (void)c; (void)d; (void)tx; (void)ty; }
void rbm_lr_m7_set_matrix(int32_t a, int32_t b, int32_t c, int32_t d, int32_t cx, int32_t cy, int32_t shx, int32_t svy) { (void)a; (void)b; (void)c; (void)d; (void)cx; (void)cy; (void)shx; (void)svy; }
void rbm_lr_m7_set_line(int L, int32_t u0, int32_t v0, int32_t du, int32_t dv) { (void)L; (void)u0; (void)v0; (void)du; (void)dv; }
void rbm_lr_m7_clear_lines(void) {}
void rbm_lr_m7_begin(void) {}
void rbm_lr_m7_commit(void) {}
void rbm_lr_m7_set_over(int mode) { lr_m7_over_val = mode ? 1 : 0; }
int  rbm_lr_m7_get_over(void) { return lr_m7_over_val; }
void rbm_lr_m7_set_plane(int plane) { lr_m7_plane_val = (plane >= 0 && plane < 4) ? plane : 0; }
int  rbm_lr_m7_get_plane(void) { return lr_m7_plane_val; }
bool rbm_lr_m7_active(void) { const int m = rbm_mode(); return m == 8 || m == 9; }
void        rbm_lr_raster_clear(void) {}
void        rbm_lr_raster_backdrop(int y, uint16_t color) { (void)y; (void)color; }
void        rbm_lr_raster(int plane, int y, int clut, int sx, int sy) { (void)plane; (void)y; (void)clut; (void)sx; (void)sy; }
void        rbm_lr_raster_wave(int plane, const uint8_t *table, unsigned n, unsigned phase) { (void)plane; (void)table; (void)n; (void)phase; }
// 実機（rbrun.c）と同じ既定のパレット: 0〜215 = 6x6x6 の色の立方体（i = r*36 + g*6 + b）、216〜255 = 灰色 40 段
static void fbpal_default(void) {
    for (unsigned i = 0; i < 256u; i++) {
        unsigned r, g, b;
        if (i < 216u) { r = (i / 36u) * 51u; g = (i / 6u % 6u) * 51u; b = (i % 6u) * 51u; }
        else r = g = b = (i - 216u) * 255u / 39u;
        fbpal[i] = rbm_rgb(r, g, b);
    }
}

// CLUT4 の既定（実機と同じく PC-98 の 16 色: 下位 8 色は各成分 7/15、上位 8 色は 15/15）
static void fbpal_default16(void) {
    static const unsigned char pc98[16][3] = { {0,0,0},{0,0,7},{7,0,0},{7,0,7},{0,7,0},{0,7,7},{7,7,0},{7,7,7},
                                               {0,0,0},{0,0,15},{15,0,0},{15,0,15},{0,15,0},{0,15,15},{15,15,0},{15,15,15} };
    for (unsigned i = 0; i < 16u; i++) fbpal[i] = rbm_rgb(pc98[i][0] * 17u, pc98[i][1] * 17u, pc98[i][2] * 17u);
}

// 機械の状態（2026-10-17）: ホストでは決まった値（つながった機器は無し）
void rbm_video_info(rbm_video_info_t *o) {
    *o = (rbm_video_info_t){ "640x480@60 (31kHz)", "host", mode == 3 ? "CLUT8 " : mode == 4 ? "CLUT4 " : mode == 2 ? "RGB555" : "NONE  ",
                             31469u, 5994u, frames, 0, 0, 0, 0, 0, { 70u, 68u } };
}
void rbm_sys_info(rbm_sys_info_t *o) { *o = (rbm_sys_info_t){ (uint32_t)(rbm_ms() / 1000u), 12000u, 11000u, 0, 0, 0, 0, 0, false, false, 0, 0, 0 }; }
void rbm_mouse(rbm_mouse_t *o) { *o = (rbm_mouse_t){ false, 0, 0, 0, 0 }; }
void rbm_tablet(rbm_tablet_t *o) { *o = (rbm_tablet_t){ 0 }; }   // ホストにはタブレットが無い（2026-10-23）
// ABI 5.17〜5.19（core_stat / core_id / tasks）。ホストには Core 0 もタスク表も無いので 0 を返す（2026-11-25）
void rbm_core_stat(rbm_core_stat_t *o) { memset(o, 0, sizeof *o); }
void rbm_core_stat_sub(uint32_t *sub_pct_x10, uint32_t *sub_us) { if (sub_pct_x10) *sub_pct_x10 = 0; if (sub_us) *sub_us = 0; }
void rbm_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) { if (wait_pct_x10) *wait_pct_x10 = 0; if (wait_us) *wait_us = 0; } // 2026-12-04、ABI 5.34
uint32_t rbm_core_id(void) { return 0; }
unsigned rbm_task_info(rbm_task_info_t *out, unsigned max) { (void)out; (void)max; return 0; }
// パッド（2026-10-18）: 環境変数 RBM_PAD_SEQ="hat,buttons,x,y,z,rz;..." があれば、パッド 0 をフレームごとに 1 つずつ進めて返す（最後のものを続ける）
bool rbm_pad(int i, rbm_pad_t *o) {
    const char *s = getenv("RBM_PAD_SEQ");
    if (i != 0 || !s) return false;
    unsigned k = frames;
    const char *p = s;
    for (unsigned n = 0; n < k; n++) { const char *q = strchr(p, ';'); if (!q) break; p = q + 1; }
    int hat, b, x, y, z, rz;
    if (sscanf(p, "%d,%d,%d,%d,%d,%d", &hat, &b, &x, &y, &z, &rz) != 6) return false;
    memset(o, 0, sizeof *o);
    o->connected = true; o->vid = 0x046D; o->pid = 0xC216; o->hat = (uint8_t)hat; o->buttons = (uint32_t)b; o->buttons_n = 12;
    o->axes_mask = 0x27; o->axis[0] = (int16_t)x; o->axis[1] = (int16_t)y; o->axis[2] = (int16_t)z; o->axis[5] = (int16_t)rz;
    return true;
}
bool rbm_pad_ex(int i, rbm_pad_ex_t *o) {
    if (!o || !rbm_pad(i, &o->base)) return false;
    o->buttons_raw = o->base.buttons;
    o->layout = 1;                      // USBPAD_LAYOUT_F310（ホストの試験は F310 の並び）
    return true;
}
bool rbm_pad_rumble(int i, int weak, int strong) { (void)i; (void)weak; (void)strong; return false; }

bool rbm_msc(int i, rbm_msc_t *o) { (void)i; (void)o; return false; }

void rbm_host_dump(void) {
    const char *path = getenv("RBM_PPM");
    if (!path) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    if (mode == 7) {                                       // モード 7 はビットマップを 320x200 で
        fprintf(f, "P6\n%d %d\n255\n", RBM_BM_W, RBM_BM_H);
        for (int i = 0; i < RBM_BM_W * RBM_BM_H; i++) {
            const uint16_t c = bm8pal[bm8[i]];
            const unsigned char px[3] = { (unsigned char)((c & 31u) * 255u / 31u), (unsigned char)(((c >> 5) & 31u) * 255u / 31u),
                                          (unsigned char)(((c >> 10) & 31u) * 255u / 31u) };
            fwrite(px, 1, 3, f);
        }
        fclose(f);
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", RBM_W, RBM_H);
    for (int i = 0; i < RBM_W * RBM_H; i++) {
        const uint8_t *b8 = (const uint8_t *)fbs[disp];   // 表示ページを書き出す（CLUT8・CLUT4 はパレットで色に）
        const uint16_t c = mode == 3 ? fbpal[b8[i]] : mode == 4 ? fbpal[(i & 1) ? (b8[i >> 1] & 15u) : (b8[i >> 1] >> 4)] : fbs[disp][i];
        const unsigned char px[3] = { (unsigned char)((c & 31u) * 255u / 31u), (unsigned char)(((c >> 5) & 31u) * 255u / 31u),
                                      (unsigned char)(((c >> 10) & 31u) * 255u / 31u) };
        fwrite(px, 1, 3, f);
    }
    fclose(f);
}

bool screen_lowres_allow_small;   // ファームの video/screen.c の代わり（2026-11-13、Machine.lowres_small=）
uint8_t screen_lowres_planes;    // 同じく（2026-11-29、Machine.lowres_planes=）
