/* Host harness for the SGCALC UI.  It provides a tiny mock of the SGX ABI so
 * the real app.c/screen.c/graph.c/files.c can be run under ASan and inspected
 * as 80x30 text dumps.  This is a development test, not part of the SGX image.
 */
#include "app.h"
#include "sgx_api.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

uint32_t sgx_heap_bytes = (((2u * 1024u) * 1024u));
int sgx_main(const sgx_api_t *api, int argc, char **argv);

static uint32_t cells[30][80];
static uint32_t attrs[30][80];
static uint8_t fb[640 * 480];
static int snap_no;
static int key_pos;
static int stop_flag;

static void put_utf8(FILE *f, uint32_t cp) {
    if ((cp < 0x80u))
        fputc((int)cp, f);
    else if ((cp < 0x800u)) {
        fputc((int)(0xc0u | (cp >> 6)), f);
        fputc((int)(0x80u | (cp & 0x3fu)), f);
    } else if ((cp < 0x10000u)) {
        fputc((int)(0xe0u | (cp >> 12)), f);
        fputc((int)(0x80u | ((cp >> 6) & 0x3fu)), f);
        fputc((int)(0x80u | (cp & 0x3fu)), f);
    } else {
        fputc((int)(0xf0u | (cp >> 18)), f);
        fputc((int)(0x80u | ((cp >> 12) & 0x3fu)), f);
        fputc((int)(0x80u | ((cp >> 6) & 0x3fu)), f);
        fputc((int)(0x80u | (cp & 0x3fu)), f);
    }
}

static void dump_screen(void) {
    char path[128];
    const int n = (snap_no++);
    snprintf(path, sizeof path, "build/ui/%02d.txt", n);
    FILE *f = fopen(path, "w");
    if ((!f))
        return;
    for (int y = 0; (y < 30); (y++)) {
        for (int x = 0; (x < 80); (x++))
            put_utf8(f, (cells[y][x] ? cells[y][x] : ' '));
        fputc('\n', f);
    }
    fclose(f);
    snprintf(path, sizeof path, "build/ui/%02d.attr", n);
    f = fopen(path, "w");
    if ((!f))
        return;
    for (int y = 0; (y < 30); (y++)) {
        for (int x = 0; (x < 80); (x++))
            fprintf(f, "%08x ", attrs[y][x]);
        fputc('\n', f);
    }
    fclose(f);
}

static void m_exit(int code) {
    (void)code;
    stop_flag = 1;
}
static bool m_stop(void) {
    return stop_flag;
}
static void m_sleep(uint32_t us) {
    (void)us;
}
static void m_yield(void) {
}
static uint32_t m_ms(void) {
    static uint32_t t;
    return ((t += 16));
}
static uint64_t m_us(void) {
    return (((uint64_t)m_ms() * 1000u));
}
static uint64_t m_utc(void) {
    return 0;
}
static bool m_clock(void) {
    return false;
}
static uint32_t m_rand(void) {
    return 1;
}
static void m_log(const char *s, unsigned n) {
    fwrite(s, 1, n, stderr);
}
static int m_vsnprintf(char *b, size_t n, const char *fmt, va_list ap) {
    return vsnprintf(b, n, fmt, ap);
}
static void m_term_write(const char *s, unsigned n) {
    fwrite(s, 1, n, stderr);
}
static unsigned m_term_getline(char *b, unsigned n) {
    (void)b;
    (void)n;
    return 0;
}
static const char *m_progdir(void) {
    return ".";
}
static const char *m_progpath(void) {
    return "sgcalc.sgx";
}
static void *m_psram(uint32_t n, uint32_t a) {
    (void)a;
    return malloc(n);
}
static void m_psram_free(void *p) {
    free(p);
}
static uint32_t m_psram_largest(void) {
    return (((8u * 1024u) * 1024u));
}
static void *m_sram(uint32_t n, uint32_t a) {
    (void)a;
    return malloc(n);
}
static void m_sram_free(void *p) {
    free(p);
}
static uint32_t m_sram_largest(void) {
    return ((1024u * 1024u));
}
static unsigned m_fb_borrow(void **p, unsigned m, uint32_t *b) {
    (void)p;
    (void)m;
    (void)b;
    return 0;
}
static void m_fb_return(void) {
}
static int m_mode(void) {
    return 3;
}
static const char *m_set_mode(int m) {
    (void)m;
    return NULL;
}
static bool m_fb_visible(void) {
    return true;
}
static void m_set_fb_visible(bool on) {
    (void)on;
}
static bool m_text_visible(void) {
    return true;
}
static void m_set_text_visible(bool on) {
    (void)on;
}
static void m_wait_frames(unsigned n) {
    (void)n;
}
static uint32_t m_frame_count(void) {
    return (((uint32_t)m_ms() / 16u));
}
static void m_video_info(sgx_video_info_t *o) {
    memset(o, 0, sizeof *o);
    o->timing = "host";
    o->mode_name = "3";
    o->fb_name = "CLUT8";
}
static uint16_t m_rgb(unsigned r, unsigned g, unsigned b) {
    return (uint16_t)((((r >> 3) << 10) | ((g >> 3) << 5)) | (b >> 3));
}
static int m_fb_pages(void) {
    return 1;
}
static int m_disp_page(void) {
    return 0;
}
static void m_set_disp_page(int p) {
    (void)p;
}
static int m_write_page(void) {
    return 0;
}
static void m_set_write_page(int p) {
    (void)p;
}
static void *m_fb_page(int p) {
    (void)p;
    return fb;
}
static int m_fb_bits(void) {
    return 8;
}
static void m_fb_palette(int i, uint16_t c) {
    (void)i;
    (void)c;
}
static uint16_t m_fb_palette_get(int i) {
    (void)i;
    return 0;
}
static void m_fb_clear(uint32_t c) {
    memset(fb, (int)c, sizeof fb);
}
static void m_fb_pset(int x, int y, uint32_t c) {
    if (((((x >= 0) && (x < 640)) && (y >= 0)) && (y < 480)))
        fb[((y * 640) + x)] = (uint8_t)c;
}
static int32_t m_fb_pget(int x, int y) {
    return ((((((x >= 0) && (x < 640)) && (y >= 0)) && (y < 480))
                 ? fb[((y * 640) + x)]
                 : -1));
}
static void m_fb_line(int x0, int y0, int x1, int y1, uint32_t c) {
    int dx = abs((x1 - x0)), sx = (((x0 < x1) ? 1 : -1));
    int dy = (-abs((y1 - y0))), sy = (((y0 < y1) ? 1 : -1)), err = ((dx + dy));
    for (;;) {
        m_fb_pset(x0, y0, c);
        if (((x0 == x1) && (y0 == y1)))
            break;
        int e2 = ((2 * err));
        if ((e2 >= dy)) {
            err += dy;
            x0 += sx;
        }
        if ((e2 <= dx)) {
            err += dx;
            y0 += sy;
        }
    }
}
static void m_fb_rect(int x, int y, int w, int h, uint32_t c) {
    m_fb_line(x, y, ((x + w) - 1), y, c);
    m_fb_line(x, ((y + h) - 1), ((x + w) - 1), ((y + h) - 1), c);
    m_fb_line(x, y, x, ((y + h) - 1), c);
    m_fb_line(((x + w) - 1), y, ((x + w) - 1), ((y + h) - 1), c);
}
static void m_fb_fill_rect(int x, int y, int w, int h, uint32_t c) {
    for (int yy = y; (yy < (y + h)); (yy++))
        for (int xx = x; (xx < (x + w)); (xx++))
            m_fb_pset(xx, yy, c);
}
static void m_fb_triangle(int x0, int y0, int x1, int y1, int x2, int y2,
                          uint32_t c) {
    m_fb_line(x0, y0, x1, y1, c);
    m_fb_line(x1, y1, x2, y2, c);
    m_fb_line(x2, y2, x0, y0, c);
}
static void m_fb_fill_triangle(int x0, int y0, int x1, int y1, int x2, int y2,
                               uint32_t c) {
    int minx = (((x0 < x1) ? ((x0 < x2) ? x0 : x2) : ((x1 < x2) ? x1 : x2)));
    int maxx = (((x0 > x1) ? ((x0 > x2) ? x0 : x2) : ((x1 > x2) ? x1 : x2)));
    int miny = (((y0 < y1) ? ((y0 < y2) ? y0 : y2) : ((y1 < y2) ? y1 : y2)));
    int maxy = (((y0 > y1) ? ((y0 > y2) ? y0 : y2) : ((y1 > y2) ? y1 : y2)));
    for (int y = miny; (y <= maxy); (y++))
        for (int x = minx; (x <= maxx); (x++))
            m_fb_pset(x, y, c);
}
static void m_fb_blit(int sp, int sx, int sy, int w, int h, int dx, int dy,
                      int32_t key) {
    (void)sp;
    (void)sx;
    (void)sy;
    (void)w;
    (void)h;
    (void)dx;
    (void)dy;
    (void)key;
}
static void m_fb_get_block(int x, int y, int w, int h, void *out) {
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)out;
}
static void m_fb_put_block(int x, int y, int w, int h, const void *in,
                           int32_t key) {
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)in;
    (void)key;
}
static bool m_lr_ready(void) {
    return false;
}
static uint8_t *m_lr_pattern(uint32_t *n) {
    if (n)
        *n = 0;
    return NULL;
}
static uint16_t *m_lr_map(int p) {
    (void)p;
    return NULL;
}
static uint16_t *m_lr_palette(int p) {
    (void)p;
    return NULL;
}
static int m_lr_planes(void) {
    return 0;
}
static int m_lr_palettes(void) {
    return 0;
}
static sgx_lr_obj_t *m_lr_oam(void) {
    return NULL;
}
static sgx_lr_ctrl_t *m_lr_ctrl(void) {
    return NULL;
}
static void m_lr_commit(void) {
}
static uint8_t *m_bm_vram(void) {
    return fb;
}
static void m_bm_palette(int i, uint16_t c) {
    (void)i;
    (void)c;
}
static uint16_t m_bm_palette_get(int i) {
    (void)i;
    return 0;
}
static uint8_t *m_bm_back(void) {
    return NULL;
}
static void m_bm_present(void) {
}
static unsigned m_text_cols(void) {
    return 80;
}
static unsigned m_text_rows(void) {
    return 30;
}
static void m_text_clear(uint32_t attr) {
    for (int y = 0; (y < 30); (y++))
        for (int x = 0; (x < 80); (x++)) {
            cells[y][x] = ' ';
            attrs[y][x] = attr;
        }
}
static unsigned m_text_put(unsigned x, unsigned y, uint32_t cp, uint32_t attr) {
    if (((x < 80) && (y < 30))) {
        cells[y][x] = ((cp ? cp : ' '));
        attrs[y][x] = attr;
    }
    return 1;
}
static unsigned m_text_puts(unsigned x, unsigned y, const char *s,
                            uint32_t attr) {
    (void)s;
    (void)attr;
    return x;
}
static bool m_text_get(unsigned x, unsigned y, uint32_t *cp, uint32_t *attr) {
    if (((x >= 80) || (y >= 30)))
        return false;
    *cp = cells[y][x];
    *attr = attrs[y][x];
    return true;
}
static uint16_t m_text_palette_get(unsigned i) {
    (void)i;
    return 0;
}
static uint32_t m_term_attr(void) {
    return 0;
}
static void m_term_set_attr(uint32_t a) {
    (void)a;
}
static void m_term_locate(unsigned x, unsigned y) {
    (void)x;
    (void)y;
}
static void m_term_cursor(unsigned *x, unsigned *y) {
    if (x)
        *x = 0;
    if (y)
        *y = 0;
}
static void m_term_clear(uint32_t a) {
    m_text_clear(a);
}
static bool m_font_glyph(uint32_t cp, uint16_t rows[16], bool *half) {
    for (int i = 0; (i < 16); (i++))
        rows[i] = 0;
    if (half)
        *half = ((cp < 0x1100u));
    return ((cp >= 0x20u));
}

static int script_open[] = {0x11, -1};

static int script_graph[] = {SGX_KEY_F(10), SGX_KEY_ENTER,
                             ' ', /* line */
                             SGX_KEY_F(10), SGX_KEY_DOWN,
                             SGX_KEY_ENTER, ' ', /* bar */
                             SGX_KEY_F(10), SGX_KEY_DOWN,
                             SGX_KEY_DOWN,  SGX_KEY_ENTER,
                             ' ', /* mixed */
                             SGX_KEY_F(10), SGX_KEY_DOWN,
                             SGX_KEY_DOWN,  SGX_KEY_DOWN,
                             SGX_KEY_ENTER, ' ', /* pie */
                             SGX_KEY_F(10), SGX_KEY_DOWN,
                             SGX_KEY_DOWN,  SGX_KEY_DOWN,
                             SGX_KEY_DOWN,  SGX_KEY_ENTER,
                             'A',           '1',
                             ':',           'B',
                             '3',           SGX_KEY_ENTER,
                             0x11,          -1};

static int script_format[] = {SGX_KEY_F(7), /* auto fit */
                              '/',
                              '2',
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_ENTER,
                              SGX_KEY_UP,
                              SGX_KEY_LEFT,
                              SGX_KEY_ENTER, /* text colour 10 */
                              '/',
                              '2',
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_DOWN,
                              SGX_KEY_ENTER,
                              SGX_KEY_RIGHT,
                              SGX_KEY_ENTER, /* background 1 */
                              SGX_KEY_DOWN,  /* show A1 colours */
                              0x11,
                              'n', /* quit without saving */
                              -1};

static int script[] = {'1',
                       SGX_KEY_ENTER,
                       '2',
                       SGX_KEY_ENTER,
                       SGX_KEY_UP,
                       SGX_KEY_UP,
                       SGX_KEY_RIGHT,
                       '=',
                       'S',
                       'U',
                       'M',
                       '(',
                       'A',
                       '1',
                       ':',
                       'A',
                       '2',
                       ')',
                       SGX_KEY_ENTER,
                       SGX_KEY_F(10),
                       SGX_KEY_DOWN,
                       SGX_KEY_ENTER,
                       ' ',
                       SGX_KEY_F(1),
                       ' ',
                       0x13,
                       SGX_KEY_ENTER,
                       0x11,
                       -1};

static int *active_script = script;
static int host_mods;

#define HOST_MODS 0x40000000

static int script_mods[] = {((HOST_MODS | 1)),
                            SGX_KEY_RIGHT, /* Shift labels */
                            ((HOST_MODS | 2)),
                            SGX_KEY_RIGHT, /* Ctrl labels */
                            ((HOST_MODS | 4)),
                            SGX_KEY_RIGHT, /* Alt labels */
                            ((HOST_MODS | 0)),
                            0x11,
                            'n', /* quit without saving */
                            -1};

static int m_key(bool wait) {
    (void)wait;
    for (;;) {
        dump_screen();
        int k = active_script[key_pos];
        if ((k < 0)) {
            stop_flag = 1;
            return -1;
        }
        key_pos++;
        if (((unsigned)k & HOST_MODS)) {
            host_mods = ((k & 7));
            continue;
        }
        return k;
    }
}
static void m_key_clear(void) {
}
/* IME (SGX ABI 5.9): the host has none */
static int m_ime_key(int key, char *commit, unsigned n) {
    (void)key;
    if (n)
        commit[0] = 0;
    return 0;
}
static bool m_ime_false(void) {
    return false;
}
static unsigned m_ime_draw(unsigned c, unsigned r, unsigned m, uint32_t a) {
    (void)c;
    (void)r;
    (void)m;
    (void)a;
    return 0;
}
static const char *m_ime_state(void) {
    return "A";
}
static void m_ime_cancel(void) {
}
static bool m_key_down(int k) {
    if ((k == SGX_KEY_SHIFT))
        return (((host_mods & 1) != 0));
    if ((k == SGX_KEY_CTRL))
        return (((host_mods & 2) != 0));
    if ((k == SGX_KEY_ALT))
        return (((host_mods & 4) != 0));
    return false;
}
static bool m_keyboard(void) {
    return true;
}
static void m_mouse(sgx_mouse_t *o) {
    memset(o, 0, sizeof *o);
}
static void m_tablet(sgx_tablet_t *o) {
    memset(o, 0, sizeof *o);
}
static bool m_pad(int i, sgx_pad_t *o) {
    (void)i;
    memset(o, 0, sizeof *o);
    return false;
}

static const char *m_strerror(int e) {
    switch (e) {
    case SGX_OK:
        return "ok";
    case SGX_ENOENT:
        return "not found";
    case SGX_EACCES:
        return "access denied";
    case SGX_ENOSPC:
        return "disk full";
    case SGX_ENOTDIR:
        return "not a folder";
    case SGX_EIO:
        return "I/O error";
    default:
        return "error";
    }
}
static int m_stat(const char *path, sgx_stat_t *st) {
    struct stat s;
    if (stat(path, (&s)))
        return SGX_ENOENT;
    memset(st, 0, sizeof *st);
    st->is_dir = S_ISDIR(s.st_mode);
    st->size = (uint32_t)s.st_size;
    st->mtime = (uint32_t)s.st_mtime;
    return SGX_OK;
}
struct listctx {
    int err;
};
static int m_list(const char *dir, sgx_dirent_fn fn, void *user) {
    DIR *d = opendir(dir);
    if ((!d))
        return SGX_ENOENT;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (((!strcmp(e->d_name, ".")) || (!strcmp(e->d_name, ".."))))
            continue;
        char p[512];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat s;
        if (stat(p, (&s)))
            continue;
        sgx_dirent_t de;
        memset((&de), 0, sizeof de);
        de.name = e->d_name;
        de.name_len = (unsigned)strlen(e->d_name);
        de.is_dir = S_ISDIR(s.st_mode);
        de.size = (uint32_t)s.st_size;
        de.mtime = (uint32_t)s.st_mtime;
        fn((&de), user);
    }
    closedir(d);
    return SGX_OK;
}
static int m_read_file(const char *path, void *dst, uint32_t max,
                       uint32_t *got) {
    FILE *f = fopen(path, "rb");
    if ((!f))
        return SGX_ENOENT;
    size_t n = fread(dst, 1, max, f);
    fclose(f);
    *got = (uint32_t)n;
    return SGX_OK;
}
static int m_write_file(const char *path, const void *src, uint32_t len) {
    FILE *f = fopen(path, "wb");
    if ((!f))
        return SGX_EACCES;
    size_t n = fwrite(src, 1, len, f);
    fclose(f);
    return (((n == len) ? SGX_OK : SGX_EIO));
}
static int m_remove(const char *p) {
    return ((remove(p) ? SGX_EIO : SGX_OK));
}
static int m_mkdir(const char *p) {
    return ((mkdir(p, 0777) ? SGX_EIO : SGX_OK));
}
static int m_rename(const char *a, const char *b) {
    return ((rename(a, b) ? SGX_EIO : SGX_OK));
}
static int m_set_attr(const char *p, uint8_t a) {
    (void)p;
    (void)a;
    return SGX_OK;
}
static bool m_writable(const char *p) {
    (void)p;
    return true;
}
static unsigned m_drives(sgx_drive_t *out, unsigned max) {
    if (max) {
        out[0].letter = 'A';
        out[0].type = 1;
        out[0].ready = true;
    }
    return ((max ? 1u : 0u));
}
static bool m_storage(int i, sgx_storage_t *o) {
    (void)i;
    memset(o, 0, sizeof *o);
    return false;
}
static void m_sys_info(sgx_sys_info_t *o) {
    memset(o, 0, sizeof *o);
}
static unsigned m_snd_ports(void) {
    return 0;
}
static bool m_snd_open(void) {
    return false;
}
static bool m_snd_note_on(unsigned c, unsigned n, unsigned v) {
    (void)c;
    (void)n;
    (void)v;
    return false;
}
static bool m_snd_note_off(unsigned c) {
    (void)c;
    return false;
}
static bool m_snd_volume(unsigned c, unsigned v) {
    (void)c;
    (void)v;
    return false;
}
static bool m_snd_expression(unsigned c, unsigned v) {
    (void)c;
    (void)v;
    return false;
}
static bool m_snd_adsr(unsigned c, unsigned a, unsigned d, unsigned s,
                       unsigned r) {
    (void)c;
    (void)a;
    (void)d;
    (void)s;
    (void)r;
    return false;
}
static bool m_snd_wave(unsigned c, unsigned w) {
    (void)c;
    (void)w;
    return false;
}
static bool m_snd_bend(unsigned c, int b, unsigned r) {
    (void)c;
    (void)b;
    (void)r;
    return false;
}
static bool m_snd_freq(unsigned c, uint32_t f) {
    (void)c;
    (void)f;
    return false;
}
static bool m_snd_all_off(void) {
    return false;
}
static bool m_snd_master(unsigned v) {
    (void)v;
    return false;
}
static unsigned m_snd_mode(unsigned c) {
    (void)c;
    return 0;
}
static bool m_snd_set_mode(unsigned c, unsigned m) {
    (void)c;
    (void)m;
    return false;
}
static unsigned m_snd_level(unsigned c) {
    (void)c;
    return 0;
}
static unsigned m_snd_phase(unsigned c) {
    (void)c;
    return 0;
}

static sgx_api_t api;

int main(int argc, char **argv) {
    mkdir("build", 0777);
    mkdir("build/ui", 0777);
    const bool open_test = ((argc > 1));
    if (open_test) {
        if (((argc > 2) && (!strcmp(argv[2], "graph"))))
            active_script = script_graph;
        else if (((argc > 2) && (!strcmp(argv[2], "format"))))
            active_script = script_format;
        else if (((argc > 2) && (!strcmp(argv[2], "mods"))))
            active_script = script_mods;
        else
            active_script = script_open;
    } else
        unlink("BOOK1.ods");
    memset((&api), 0, sizeof api);
    api.abi_major = SGX_ABI_MAJOR;
    api.abi_minor = SGX_ABI_MINOR;
    api.size = sizeof api;
    api.exit = m_exit;
    api.stop_requested = m_stop;
    api.sleep_us = m_sleep;
    api.yield = m_yield;
    api.ms = m_ms;
    api.us = m_us;
    api.utc_us = m_utc;
    api.clock_set = m_clock;
    api.random_seed = m_rand;
    api.log = m_log;
    api.vsnprintf = m_vsnprintf;
    api.term_write = m_term_write;
    api.term_getline = m_term_getline;
    api.program_dir = m_progdir;
    api.program_path = m_progpath;
    api.psram_alloc = m_psram;
    api.psram_free = m_psram_free;
    api.psram_largest = m_psram_largest;
    api.sram_alloc = m_sram;
    api.sram_free = m_sram_free;
    api.sram_largest = m_sram_largest;
    api.fb_borrow = m_fb_borrow;
    api.fb_return = m_fb_return;
    api.mode = m_mode;
    api.set_mode = m_set_mode;
    api.fb_visible = m_fb_visible;
    api.set_fb_visible = m_set_fb_visible;
    api.text_visible = m_text_visible;
    api.set_text_visible = m_set_text_visible;
    api.wait_frames = m_wait_frames;
    api.frame_count = m_frame_count;
    api.video_info = m_video_info;
    api.rgb = m_rgb;
    api.fb_pages = m_fb_pages;
    api.disp_page = m_disp_page;
    api.set_disp_page = m_set_disp_page;
    api.write_page = m_write_page;
    api.set_write_page = m_set_write_page;
    api.fb_page = m_fb_page;
    api.fb_bits = m_fb_bits;
    api.fb_palette = m_fb_palette;
    api.fb_palette_get = m_fb_palette_get;
    api.fb_clear = m_fb_clear;
    api.fb_pset = m_fb_pset;
    api.fb_pget = m_fb_pget;
    api.fb_line = m_fb_line;
    api.fb_rect = m_fb_rect;
    api.fb_fill_rect = m_fb_fill_rect;
    api.fb_triangle = m_fb_triangle;
    api.fb_fill_triangle = m_fb_fill_triangle;
    api.fb_blit = m_fb_blit;
    api.fb_get_block = m_fb_get_block;
    api.fb_put_block = m_fb_put_block;
    api.lr_ready = m_lr_ready;
    api.lr_pattern = m_lr_pattern;
    api.lr_map = m_lr_map;
    api.lr_palette = m_lr_palette;
    api.lr_planes = m_lr_planes;
    api.lr_palettes = m_lr_palettes;
    api.lr_oam = m_lr_oam;
    api.lr_ctrl = m_lr_ctrl;
    api.lr_commit = m_lr_commit;
    api.bm_vram = m_bm_vram;
    api.bm_palette = m_bm_palette;
    api.bm_palette_get = m_bm_palette_get;
    api.bm_back = m_bm_back;
    api.bm_present = m_bm_present;
    api.text_cols = m_text_cols;
    api.text_rows = m_text_rows;
    api.text_clear = m_text_clear;
    api.text_put = m_text_put;
    api.text_puts = m_text_puts;
    api.text_get = m_text_get;
    api.text_palette_get = m_text_palette_get;
    api.term_attr = m_term_attr;
    api.term_set_attr = m_term_set_attr;
    api.term_locate = m_term_locate;
    api.term_cursor = m_term_cursor;
    api.term_clear = m_term_clear;
    api.font_glyph = m_font_glyph;
    api.key = m_key;
    api.key_clear = m_key_clear;
    api.key_down = m_key_down;
    api.keyboard = m_keyboard;
    api.ime_key = m_ime_key;
    api.ime_on = m_ime_false;
    api.ime_composing = m_ime_false;
    api.ime_draw = m_ime_draw;
    api.ime_state = m_ime_state;
    api.ime_cancel =
        m_ime_cancel; /* macro_run stays NULL: macros are not available */
    api.mouse = m_mouse;
    api.tablet = m_tablet;
    api.pad = m_pad;
    api.strerror = m_strerror;
    api.stat = m_stat;
    api.list = m_list;
    api.read_file = m_read_file;
    api.write_file = m_write_file;
    api.remove = m_remove;
    api.mkdir = m_mkdir;
    api.rename = m_rename;
    api.set_attr = m_set_attr;
    api.writable = m_writable;
    api.drives = m_drives;
    api.storage = m_storage;
    api.sys_info = m_sys_info;
    api.snd_ports = m_snd_ports;
    api.snd_open = m_snd_open;
    api.snd_note_on = m_snd_note_on;
    api.snd_note_off = m_snd_note_off;
    api.snd_volume = m_snd_volume;
    api.snd_expression = m_snd_expression;
    api.snd_adsr = m_snd_adsr;
    api.snd_wave = m_snd_wave;
    api.snd_bend = m_snd_bend;
    api.snd_freq_mhz = m_snd_freq;
    api.snd_all_off = m_snd_all_off;
    api.snd_master = m_snd_master;
    api.snd_mode = m_snd_mode;
    api.snd_set_mode = m_snd_set_mode;
    api.snd_level = m_snd_level;
    api.snd_phase = m_snd_phase;
    m_text_clear(0);

    const int r = sgx_main((&api), (open_test ? 2 : 0), argv);
    printf("sgx_main returned %d, snapshots %d\n", r, snap_no);
    struct stat st;
    if ((stat("BOOK1.ods", (&st)) == 0))
        printf("saved BOOK1.ods: %ld bytes\n", (long)st.st_size);
    else
        printf("BOOK1.ods was not saved\n");
    return 0;
}
