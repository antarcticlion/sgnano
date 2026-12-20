// sgcore の言語共通ヘッドレス非対応スタブ（2026-12-20）。
// MicroPython・mruby の組み込みモジュールが参照する画面・音・MIDI・GFX・ADC・
// ユーザーGPIO/PIO（Step 5 で実体へ差し替え予定）・ネットの口を安全な既定値で返す。
#include "sgcore.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "archive/arc.h"
#include "audio/adcin.h"
#include "audio/music/music.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "gfx/gfx.h"
#include "gfx/gfx_sys.h"
#include "gpio/userio.h"
#include "midi/midi.h"
#include "python/sgnano_py.h"
#include "ruby/rbmach.h"
#include "sgx_api.h"
#include "video/screen.h"

uint8_t screen_lowres_planes = 0;
bool screen_lowres_allow_small = false;

// ---- MicroPython ヘッドレス非対応口 ----
int sgnano_py_set_mode(int m) {
    (void)m;
    return -1;
}
bool sgnano_py_fb_visible(void) {
    return false;
}
void sgnano_py_set_fb_visible(bool on) {
    (void)on;
}
bool sgnano_py_text_visible(void) {
    return false;
}
void sgnano_py_set_text_visible(bool on) {
    (void)on;
}
void sgnano_py_set_disp_page(int p) {
    (void)p;
}
void sgnano_py_set_write_page(int p) {
    (void)p;
}
void sgnano_py_vsync(unsigned n) {
    if (!n)
        return;
    sgnano_py_delay_us(n * 16667u);
}
void sgnano_py_text_clear(uint32_t attr) {
    (void)attr;
}
unsigned sgnano_py_text_put(unsigned x, unsigned y, const char *s, unsigned n,
                            uint32_t attr) {
    (void)x, (void)y, (void)s, (void)attr;
    return n;
}
void sgnano_py_text_puts(const char *s) {
    if (s)
        sgnano_py_term_write(s, strlen(s));
}
uint32_t sgnano_py_text_attr(void) {
    return 0x0Fu;
}
void sgnano_py_text_set_attr(uint32_t attr) {
    (void)attr;
}
unsigned sgnano_py_text_rows(void) {
    return 28u;
}
unsigned sgnano_py_text_cols(void) {
    return 80u;
}
bool sgnano_py_text_get(unsigned x, unsigned y, uint32_t *code, uint32_t *attr) {
    (void)x, (void)y;
    if (code)
        *code = ' ';
    if (attr)
        *attr = 0x0Fu;
    return false;
}
bool sgnano_py_text_attr_at(unsigned x, unsigned y, uint32_t attr) {
    (void)x, (void)y, (void)attr;
    return false;
}
void sgnano_py_video_info(rbm_video_info_t *o) {
    if (!o)
        return;
    memset(o, 0, sizeof *o);
    o->timing = "headless";
    o->mode_name = "headless";
    o->fb_name = "none";
}
void sgnano_py_mouse(rbm_mouse_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
void sgnano_py_tablet(rbm_tablet_t *o) {
    if (o)
        memset(o, 0, sizeof *o);
}
bool sgnano_py_pad(int i, rbm_pad_t *o) {
    (void)i;
    if (o)
        memset(o, 0, sizeof *o);
    return false;
}
bool sgnano_py_storage(int i, rbm_msc_t *o) {
    (void)i;
    if (o)
        memset(o, 0, sizeof *o);
    return false;
}
bool sgnano_py_snd_play(const void *data, uint32_t len, bool loop,
                        const char **why) {
    (void)data, (void)len, (void)loop;
    if (why)
        *why = "no sound in sgcore";
    return false;
}
void sgnano_py_snd_stop(void) {
}
bool sgnano_py_snd_pause(bool pause) {
    (void)pause;
    return false;
}
bool sgnano_py_snd_playing(void) {
    return false;
}
bool sgnano_py_snd_paused(void) {
    return false;
}
uint32_t sgnano_py_snd_length(void) {
    return 0;
}
sgnano_py_socket_t *sgnano_py_sock_open(const char *host, uint16_t port,
                                        bool tls, bool verify,
                                        const char *ca_pem,
                                        uint32_t timeout_ms) {
    (void)host, (void)port, (void)tls, (void)verify, (void)ca_pem;
    (void)timeout_ms;
    return NULL;
}
int sgnano_py_sock_write(sgnano_py_socket_t *s, const void *buf, uint32_t len,
                         uint32_t timeout_ms) {
    (void)s, (void)buf, (void)len, (void)timeout_ms;
    return -1;
}
int sgnano_py_sock_read(sgnano_py_socket_t *s, void *buf, uint32_t len,
                        uint32_t timeout_ms) {
    (void)s, (void)buf, (void)len, (void)timeout_ms;
    return -1;
}
void sgnano_py_sock_close(sgnano_py_socket_t *s) {
    (void)s;
}
bool sgnano_py_sock_closed(sgnano_py_socket_t *s) {
    (void)s;
    return true;
}
const char *sgnano_py_sock_error(sgnano_py_socket_t *s) {
    (void)s;
    return "no network in sgcore";
}
unsigned sgnano_py_sock_available(sgnano_py_socket_t *s) {
    (void)s;
    return 0;
}
bool sgnano_py_sock_peer(sgnano_py_socket_t *s, char *ip, uint32_t n,
                         uint16_t *port) {
    (void)s;
    if (ip && n)
        ip[0] = 0;
    if (port)
        *port = 0;
    return false;
}

// ---- rbm_* ヘッドレス非対応口 ----
int rbm_mode(void) {
    return 0;
}
const char *rbm_set_mode(int m) {
    (void)m;
    return "no display in sgcore";
}
bool rbm_fb_visible(void) {
    return false;
}
void rbm_set_fb_visible(bool on) {
    (void)on;
}
bool rbm_text_visible(void) {
    return false;
}
void rbm_set_text_visible(bool on) {
    (void)on;
}
void rbm_wait_frames(unsigned n) {
    sgnano_py_vsync(n);
}
uint16_t *rbm_fb(void) {
    return NULL;
}
void rbm_fb_clear(uint32_t color) {
    (void)color;
}
void rbm_poll(void) {
}
uint16_t *rbm_page_fb(int p) {
    (void)p;
    return NULL;
}
int rbm_pages(void) {
    return 0;
}
const char *rbm_fb_release(void) {
    return "no display in sgcore";
}
const char *rbm_fb_acquire(unsigned pages) {
    (void)pages;
    return "no display in sgcore";
}
const char *rbm_fb_acquire_ex(unsigned pages, uint32_t page_bytes) {
    (void)pages, (void)page_bytes;
    return "no display in sgcore";
}
int rbm_disp_page(void) {
    return 0;
}
void rbm_set_disp_page(int p) {
    (void)p;
}
int rbm_write_page(void) {
    return 0;
}
void rbm_set_write_page(int p) {
    (void)p;
}
uint16_t rbm_rgb(unsigned r, unsigned g, unsigned b) {
    return (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}
bool rbm_keyboard(void) {
    return false;
}
int rbm_fb_bytes(void) {
    return 2;
}
int rbm_fb_bits(void) {
    return 16;
}
void rbm_fb_palette(int i, uint16_t native) {
    (void)i, (void)native;
}
uint16_t rbm_fb_palette_get(int i) {
    (void)i;
    return 0;
}
bool rbm_lr_open(void) {
    return false;
}
uint8_t *rbm_lr_pattern(uint32_t *bytes) {
    if (bytes)
        *bytes = 0;
    return NULL;
}
uint16_t *rbm_lr_map(int plane) {
    (void)plane;
    return NULL;
}
int rbm_lr_map_palettes(void) {
    return 0;
}
uint16_t *rbm_lr_palette(int pal) {
    (void)pal;
    return NULL;
}
int rbm_lr_planes(void) {
    return 0;
}
int rbm_lr_palettes(void) {
    return 0;
}
rbm_lr_obj_t *rbm_lr_oam(void) {
    return NULL;
}
rbm_lr_ctrl_t *rbm_lr_ctrl(void) {
    return NULL;
}
void rbm_lr_commit(void) {
}
void rbm_lr_obj_set_transform(int i, unsigned rot, int scale) {
    (void)i, (void)rot, (void)scale;
}
void rbm_lr_obj_get_transform(int i, unsigned *rot, int *scale) {
    (void)i;
    if (rot)
        *rot = 0;
    if (scale)
        *scale = 0;
}
bool rbm_lr_bg_get(int plane, bool *on, int *sx, int *sy) {
    (void)plane;
    if (on)
        *on = false;
    if (sx)
        *sx = 0;
    if (sy)
        *sy = 0;
    return false;
}
bool rbm_lr_bg_set(int plane, bool on, int sx, int sy) {
    (void)plane, (void)on, (void)sx, (void)sy;
    return false;
}
void rbm_lr_m7_set_affine(int32_t a, int32_t b, int32_t c, int32_t d,
                          int32_t tx, int32_t ty) {
    (void)a, (void)b, (void)c, (void)d, (void)tx, (void)ty;
}
void rbm_lr_m7_set_matrix(int32_t a, int32_t b, int32_t c, int32_t d,
                          int32_t cx, int32_t cy, int32_t shx, int32_t svy) {
    (void)a, (void)b, (void)c, (void)d, (void)cx, (void)cy, (void)shx, (void)svy;
}
void rbm_lr_m7_set_line(int L, int32_t u0, int32_t v0, int32_t du, int32_t dv) {
    (void)L, (void)u0, (void)v0, (void)du, (void)dv;
}
void rbm_lr_m7_clear_lines(void) {
}
void rbm_lr_m7_begin(void) {
}
void rbm_lr_m7_commit(void) {
}
void rbm_lr_m7_set_over(int mode) {
    (void)mode;
}
int rbm_lr_m7_get_over(void) {
    return 0;
}
void rbm_lr_m7_set_plane(int plane) {
    (void)plane;
}
int rbm_lr_m7_get_plane(void) {
    return 0;
}
bool rbm_lr_m7_active(void) {
    return false;
}
void rbm_lr_raster_clear(void) {
}
void rbm_lr_raster_backdrop(int y, uint16_t color) {
    (void)y, (void)color;
}
void rbm_lr_raster(int plane, int y, int clut, int sx, int sy) {
    (void)plane, (void)y, (void)clut, (void)sx, (void)sy;
}
void rbm_lr_raster_wave(int plane, const uint8_t *table, unsigned n,
                        unsigned phase) {
    (void)plane, (void)table, (void)n, (void)phase;
}
uint8_t *rbm_bm8(void) {
    return NULL;
}
void rbm_bm8_palette(int i, uint16_t native) {
    (void)i, (void)native;
}
uint16_t rbm_bm8_palette_get(int i) {
    (void)i;
    return 0;
}

// ---- ADC / MIDI / Music / Sound ----
const char *adcin_start(void) {
    return "no ADC stream in sgcore";
}
const char *adcin_start_pins(unsigned pin_l, unsigned pin_r) {
    (void)pin_l, (void)pin_r;
    return "no ADC stream in sgcore";
}
void adcin_stop(void) {
}
bool adcin_active(void) {
    return false;
}
void adcin_stats(adcin_stats_t *out) {
    if (out)
        memset(out, 0, sizeof *out);
}
int adcin_read(unsigned pin) {
    (void)pin;
    return -1;
}
bool adcin_pin_ok(unsigned pin) {
    (void)pin;
    return false;
}
unsigned adcin_pin_list(uint8_t *out, unsigned max) {
    (void)out, (void)max;
    return 0;
}
bool adcin_temperature_mc(int32_t *out) {
    if (out)
        *out = 0;
    return false;
}

bool midi_available(void) {
    return false;
}
unsigned midi_read(uint8_t *buf, unsigned max) {
    (void)buf, (void)max;
    return 0;
}
unsigned midi_write(const uint8_t *buf, unsigned len) {
    (void)buf, (void)len;
    return 0;
}
unsigned midi_available_bytes(void) {
    return 0;
}
bool midi_usb_available(void) {
    return false;
}
void midi_set_route(unsigned in_mask, unsigned out_mask) {
    (void)in_mask, (void)out_mask;
}
unsigned midi_input_route(void) {
    return 0;
}
unsigned midi_output_route(void) {
    return 0;
}

int music_play(const char *abs_path, unsigned flags) {
    (void)abs_path, (void)flags;
    return -1;
}
void music_stop(void) {
}
void music_pause(bool pause) {
    (void)pause;
}
void music_volume(unsigned vol) {
    (void)vol;
}
int music_seek(uint32_t ms) {
    (void)ms;
    return -1;
}
void music_info(music_info_t *out) {
    if (out)
        memset(out, 0, sizeof *out);
}

void snd_open(void) {
}
void snd_close(void) {
}
bool snd_is_open(void) {
    return false;
}
unsigned snd_port_count(void) {
    return 0;
}
bool snd_master(unsigned vol) {
    (void)vol;
    return false;
}
bool snd_all_off(void) {
    return false;
}
bool snd_set_mode(unsigned ch, unsigned mode) {
    (void)ch, (void)mode;
    return false;
}
unsigned snd_mode(unsigned ch) {
    (void)ch;
    return SND_MODE_WT;
}
bool snd_wave(unsigned ch, unsigned wave) {
    (void)ch, (void)wave;
    return false;
}
bool snd_adsr(unsigned ch, unsigned a, unsigned d, unsigned s, unsigned r) {
    (void)ch, (void)a, (void)d, (void)s, (void)r;
    return false;
}
bool snd_volume(unsigned ch, unsigned vol) {
    (void)ch, (void)vol;
    return false;
}
bool snd_expression(unsigned ch, unsigned expr) {
    (void)ch, (void)expr;
    return false;
}
bool snd_pan(unsigned ch, unsigned pan) {
    (void)ch, (void)pan;
    return false;
}
bool snd_bend(unsigned ch, int bend, unsigned range) {
    (void)ch, (void)bend, (void)range;
    return false;
}
bool snd_note_on(unsigned ch, unsigned note, unsigned velocity) {
    (void)ch, (void)note, (void)velocity;
    return false;
}
bool snd_note_off(unsigned ch) {
    (void)ch;
    return false;
}
bool snd_freq(unsigned ch, float hz) {
    (void)ch, (void)hz;
    return false;
}
bool snd_pcm(unsigned ch, const int8_t *data, unsigned n) {
    (void)ch, (void)data, (void)n;
    return false;
}
unsigned snd_level(unsigned ch) {
    (void)ch;
    return 0;
}
unsigned snd_phase(unsigned ch) {
    (void)ch;
    return 0;
}
seq_patch_t seq_patch_of(unsigned prog) {
    (void)prog;
    seq_patch_t p;
    memset((&p), 0, sizeof p);
    return p;
}
bool sndseq_sfx(const uint8_t *data, uint32_t len, unsigned voice,
                const char **why) {
    (void)data, (void)len, (void)voice;
    if (why)
        *why = "no sound in sgcore";
    return false;
}
void sndseq_sfx_stop(unsigned voice) {
    (void)voice;
}
bool sndseq_sfx_playing(unsigned voice) {
    (void)voice;
    return false;
}
uint32_t sndseq_position_ms(void) {
    return 0;
}
void sndseq_tempo(unsigned percent) {
    (void)percent;
}
void sndseq_reserve(unsigned voice, bool on) {
    (void)voice, (void)on;
}

// ---- GFX (headless stub) ----
uint32_t gfx_rgb(const gfx_surface_t *s, unsigned r, unsigned g, unsigned b) {
    (void)s;
    return ((r & 0x1Fu) << 10) | ((g & 0x1Fu) << 5) | (b & 0x1Fu);
}
gfx_dc_t *gfx_sys_dc(int target) {
    (void)target;
    return NULL;
}
void gfx_sys_reset(int target) {
    (void)target;
}
const gfx_surface_t *gfx_sys_surface(int target) {
    (void)target;
    return NULL;
}
void gfx_sys_font(int target, unsigned face, int32_t height, unsigned weight,
                  unsigned flags, unsigned escapement) {
    (void)target, (void)face, (void)height, (void)weight, (void)flags;
    (void)escapement;
}
int gfx_sys_font_file(int target, const char *abs, const char *name,
                      int32_t height, unsigned weight, unsigned flags,
                      unsigned escapement, const char **why) {
    (void)target, (void)abs, (void)name, (void)height, (void)weight;
    (void)flags, (void)escapement;
    if (why)
        *why = "no gfx in sgcore";
    return -1;
}
int gfx_sys_image_load(const char *abs, unsigned as, const char **why) {
    (void)abs, (void)as;
    if (why)
        *why = "no gfx in sgcore";
    return -1;
}
int gfx_sys_image_new(int32_t w, int32_t h, unsigned fmt) {
    (void)w, (void)h, (void)fmt;
    return -1;
}
void gfx_sys_image_free(int target) {
    (void)target;
}
gfx_image_t *gfx_sys_image(int target) {
    (void)target;
    return NULL;
}
bool gfx_sys_image_size(int target, int32_t *w, int32_t *h, unsigned *fmt) {
    (void)target;
    if (w)
        *w = 0;
    if (h)
        *h = 0;
    if (fmt)
        *fmt = 0;
    return false;
}
int gfx_sys_image_save(int src, const char *abs, int kind, int quality,
                       int32_t x, int32_t y, int32_t w, int32_t h,
                       const char **why) {
    (void)src, (void)abs, (void)kind, (void)quality, (void)x, (void)y;
    (void)w, (void)h;
    if (why)
        *why = "no gfx in sgcore";
    return -1;
}
int gfx_sys_image_xform(int src, unsigned op, int32_t a, int32_t b, int32_t c,
                        int32_t d) {
    (void)src, (void)op, (void)a, (void)b, (void)c, (void)d;
    return -1;
}
int gfx_sys_image_exif(const char *abs, gfx_exif_t *out) {
    (void)abs;
    if (out)
        memset(out, 0, sizeof *out);
    return -1;
}
void gfx_set_pen(gfx_dc_t *dc, uint32_t color, unsigned width, unsigned style) {
    (void)dc, (void)color, (void)width, (void)style;
}
void gfx_set_pen_ext(gfx_dc_t *dc, unsigned cap, unsigned join) {
    (void)dc, (void)cap, (void)join;
}
void gfx_set_brush(gfx_dc_t *dc, uint32_t color, unsigned style) {
    (void)dc, (void)color, (void)style;
}
void gfx_set_bk(gfx_dc_t *dc, unsigned mode, uint32_t color) {
    (void)dc, (void)mode, (void)color;
}
void gfx_set_rop2(gfx_dc_t *dc, unsigned rop2) {
    (void)dc, (void)rop2;
}
void gfx_set_clip(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    (void)dc, (void)l, (void)t, (void)r, (void)b;
}
void gfx_set_aa(gfx_dc_t *dc, bool on) {
    (void)dc, (void)on;
}
void gfx_set_fill_rule(gfx_dc_t *dc, unsigned rule) {
    (void)dc, (void)rule;
}
void gfx_set_matrix(gfx_dc_t *dc, int32_t a, int32_t b, int32_t c, int32_t d,
                    int32_t e, int32_t f) {
    (void)dc, (void)a, (void)b, (void)c, (void)d, (void)e, (void)f;
}
void gfx_concat_matrix(gfx_dc_t *dc, int32_t a, int32_t b, int32_t c, int32_t d,
                       int32_t e, int32_t f) {
    (void)dc, (void)a, (void)b, (void)c, (void)d, (void)e, (void)f;
}
void gfx_get_matrix(const gfx_dc_t *dc, int32_t out[6]) {
    (void)dc;
    if (out) {
        out[0] = 65536;
        out[1] = 0;
        out[2] = 0;
        out[3] = 65536;
        out[4] = 0;
        out[5] = 0;
    }
}
void gfx_pset(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t c) {
    (void)dc, (void)x, (void)y, (void)c;
}
int32_t gfx_pget(const gfx_dc_t *dc, int32_t x, int32_t y) {
    (void)dc, (void)x, (void)y;
    return -1;
}
void gfx_move_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    (void)dc, (void)x, (void)y;
}
void gfx_line_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    (void)dc, (void)x, (void)y;
}
void gfx_polyline(gfx_dc_t *dc, const gfx_point_t *p, unsigned n) {
    (void)dc, (void)p, (void)n;
}
void gfx_polyline_to(gfx_dc_t *dc, const gfx_point_t *p, unsigned n) {
    (void)dc, (void)p, (void)n;
}
void gfx_rectangle(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    (void)dc, (void)l, (void)t, (void)r, (void)b;
}
void gfx_fill_rect(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                   uint32_t color) {
    (void)dc, (void)l, (void)t, (void)r, (void)b, (void)color;
}
void gfx_round_rect(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                    int32_t ew, int32_t eh) {
    (void)dc, (void)l, (void)t, (void)r, (void)b, (void)ew, (void)eh;
}
void gfx_ellipse(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b) {
    (void)dc, (void)l, (void)t, (void)r, (void)b;
}
void gfx_arc(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
             int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    (void)dc, (void)l, (void)t, (void)r, (void)b, (void)xs, (void)ys;
    (void)xe, (void)ye;
}
void gfx_arc_to(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
                int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    (void)dc, (void)l, (void)t, (void)r, (void)b, (void)xs, (void)ys;
    (void)xe, (void)ye;
}
void gfx_angle_arc(gfx_dc_t *dc, int32_t x, int32_t y, uint32_t r,
                   int32_t start16, int32_t sweep16) {
    (void)dc, (void)x, (void)y, (void)r, (void)start16, (void)sweep16;
}
void gfx_pie(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
             int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    (void)dc, (void)l, (void)t, (void)r, (void)b, (void)xs, (void)ys;
    (void)xe, (void)ye;
}
void gfx_chord(gfx_dc_t *dc, int32_t l, int32_t t, int32_t r, int32_t b,
               int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    (void)dc, (void)l, (void)t, (void)r, (void)b, (void)xs, (void)ys;
    (void)xe, (void)ye;
}
void gfx_polygon(gfx_dc_t *dc, const gfx_point_t *p, unsigned n) {
    (void)dc, (void)p, (void)n;
}
void gfx_poly_polygon(gfx_dc_t *dc, const gfx_point_t *p,
                      const uint32_t *counts, unsigned ncontours) {
    (void)dc, (void)p, (void)counts, (void)ncontours;
}
void gfx_poly_bezier(gfx_dc_t *dc, const gfx_point_t *p, unsigned n) {
    (void)dc, (void)p, (void)n;
}
void gfx_poly_bezier_to(gfx_dc_t *dc, const gfx_point_t *p, unsigned n) {
    (void)dc, (void)p, (void)n;
}
void gfx_path_begin(gfx_dc_t *dc) {
    (void)dc;
}
void gfx_path_move_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    (void)dc, (void)x, (void)y;
}
void gfx_path_line_to(gfx_dc_t *dc, int32_t x, int32_t y) {
    (void)dc, (void)x, (void)y;
}
void gfx_path_quad_to(gfx_dc_t *dc, int32_t cx, int32_t cy, int32_t x,
                      int32_t y) {
    (void)dc, (void)cx, (void)cy, (void)x, (void)y;
}
void gfx_path_cubic_to(gfx_dc_t *dc, int32_t c1x, int32_t c1y, int32_t c2x,
                       int32_t c2y, int32_t x, int32_t y) {
    (void)dc, (void)c1x, (void)c1y, (void)c2x, (void)c2y, (void)x, (void)y;
}
void gfx_path_arc(gfx_dc_t *dc, int32_t cx, int32_t cy, int32_t r,
                  int32_t a0_16, int32_t a1_16) {
    (void)dc, (void)cx, (void)cy, (void)r, (void)a0_16, (void)a1_16;
}
void gfx_path_close(gfx_dc_t *dc) {
    (void)dc;
}
void gfx_path_end(gfx_dc_t *dc) {
    (void)dc;
}
void gfx_path_stroke(gfx_dc_t *dc) {
    (void)dc;
}
void gfx_path_fill(gfx_dc_t *dc) {
    (void)dc;
}
void gfx_path_fill_stroke(gfx_dc_t *dc) {
    (void)dc;
}
void gfx_set_text(gfx_dc_t *dc, uint32_t color, unsigned align,
                  int32_t char_extra) {
    (void)dc, (void)color, (void)align, (void)char_extra;
}
void gfx_set_text_alpha(gfx_dc_t *dc, unsigned body, unsigned aa) {
    (void)dc, (void)body, (void)aa;
}
void gfx_set_text_rotate(gfx_dc_t *dc, unsigned angle8) {
    (void)dc, (void)angle8;
}
void gfx_set_text_shadow(gfx_dc_t *dc, uint32_t color, int32_t dx, int32_t dy,
                         unsigned strength) {
    (void)dc, (void)color, (void)dx, (void)dy, (void)strength;
}
void gfx_set_text_outline(gfx_dc_t *dc, uint32_t color, unsigned width) {
    (void)dc, (void)color, (void)width;
}
void gfx_set_text_texture(gfx_dc_t *dc, const gfx_image_t *im,
                          unsigned scale_pct, int32_t angle_deg) {
    (void)dc, (void)im, (void)scale_pct, (void)angle_deg;
}
void gfx_text_out(gfx_dc_t *dc, int32_t x, int32_t y, const char *utf8,
                  uint32_t len) {
    (void)dc, (void)x, (void)y, (void)utf8, (void)len;
}
void gfx_ext_text_out(gfx_dc_t *dc, int32_t x, int32_t y, unsigned opt,
                      const int32_t *rect, const char *utf8, uint32_t len,
                      const int32_t *dx) {
    (void)dc, (void)x, (void)y, (void)opt, (void)rect, (void)utf8, (void)len;
    (void)dx;
}
int32_t gfx_draw_text(gfx_dc_t *dc, const char *utf8, uint32_t len,
                      int32_t rect[4], unsigned flags) {
    (void)dc, (void)utf8, (void)len, (void)rect, (void)flags;
    return 0;
}
void gfx_text_extent(const gfx_dc_t *dc, const char *utf8, uint32_t len,
                     int32_t *w, int32_t *h) {
    (void)dc, (void)utf8, (void)len;
    if (w)
        *w = 0;
    if (h)
        *h = 0;
}
void gfx_bitblt(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t w, int32_t h,
                const gfx_surface_t *src, int32_t sx, int32_t sy, unsigned rop,
                int32_t key) {
    (void)dst, (void)dx, (void)dy, (void)w, (void)h, (void)src, (void)sx;
    (void)sy, (void)rop, (void)key;
}
void gfx_stretch_blt(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t dw,
                     int32_t dh, const gfx_surface_t *src, int32_t sx,
                     int32_t sy, int32_t sw, int32_t sh, unsigned rop,
                     int32_t key) {
    (void)dst, (void)dx, (void)dy, (void)dw, (void)dh, (void)src, (void)sx;
    (void)sy, (void)sw, (void)sh, (void)rop, (void)key;
}
void gfx_draw_dib(gfx_dc_t *dst, int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                  const void *bits, unsigned fmt, int32_t w, int32_t h,
                  int32_t stride, const uint32_t *palette, unsigned npal,
                  int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                  unsigned rop) {
    (void)dst, (void)dx, (void)dy, (void)dw, (void)dh, (void)bits, (void)fmt;
    (void)w, (void)h, (void)stride, (void)palette, (void)npal, (void)sx;
    (void)sy, (void)sw, (void)sh, (void)rop;
}
