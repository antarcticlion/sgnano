/*
 * target.h - platform abstraction for SG BASIC
 *
 * Everything that touches a host operating system (console, files, process,
 * clock and environment) goes through this table.  The VM and compiler link
 * only against this interface, so a new platform is just another
 * implementation of SgTarget.
 */
#ifndef SGBASIC_TARGET_H
#define SGBASIC_TARGET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct SgFile SgFile;

/* HID snapshots.  The generic VM only sees these plain structures; each
 * target fills them from its own input backend. */
typedef struct {
    bool connected;
    unsigned vid, pid;
    int hat; /* 0..7 = up/clockwise, 8 = neutral */
    int buttons_n;
    unsigned buttons;
    unsigned axes_mask;
    int axis[6]; /* -127..127 */
} SgPadInfo;

typedef struct {
    bool connected;
    unsigned buttons; /* bit0 left, bit1 right, bit2 middle */
    int x, y, wheel;  /* cumulative */
} SgMouseInfo;

typedef struct {
    bool connected, ready, proximity, tip, button1, button2;
    unsigned tool; /* 0 none, 1 pen, 2 eraser, 3 mouse */
    unsigned pad;
    unsigned x, y, pressure;
    unsigned x_max, y_max, pressure_max;
    int wheel;
    const char *name;
} SgTabletInfo;

/* Machine members a target adds on its own (machine_ext, sgnano 2026-11-01):
 * arguments as numbers or strings, a number or a string back. */
typedef struct {
    int argc;
    double num[16];
    const char *str[16]; /* NULL when the argument is not a string */
    int len[16];
} SgExtArgs;
typedef struct {
    bool is_str;
    double num;
    int len;
    char str[256];
} SgExtOut;

typedef struct SgTarget {
    void *ctx;

    /* console */
    void (*write)(void *ctx, const char *s, size_t len);
    void (*putc)(void *ctx, int c);
    void (*flush)(void *ctx);
    int (*getline)(void *ctx, char **line, size_t *cap); /* -1 EOF, -2 break */
    int (*pollkey)(void *ctx);                           /* -1 none */
    int (*getkey)(void *ctx);                            /* -1 EOF */
    bool (*is_tty)(void *ctx);
    void (*yield)(void *ctx);

    /* host files */
    SgFile *(*file_open)(void *ctx, const char *path, const char *mode);
    int (*file_close)(void *ctx, SgFile *f);
    int (*file_getc)(void *ctx, SgFile *f);
    int (*file_putc)(void *ctx, SgFile *f, int c);
    size_t (*file_read)(void *ctx, SgFile *f, void *buf, size_t n);
    size_t (*file_write)(void *ctx, SgFile *f, const void *buf, size_t n);
    int (*file_seek)(void *ctx, SgFile *f, long off, int whence);
    long (*file_tell)(void *ctx, SgFile *f);
    long (*file_size)(void *ctx, SgFile *f);
    int (*file_flush)(void *ctx, SgFile *f);
    int (*file_eof)(void *ctx, SgFile *f);

    /* host environment */
    int (*remove_file)(void *ctx, const char *path);
    int (*rename_file)(void *ctx, const char *from, const char *to);
    int (*make_dir)(void *ctx, const char *path);
    int (*remove_dir)(void *ctx, const char *path);
    int (*change_dir)(void *ctx, const char *path);
    int (*run_shell)(void *ctx, const char *cmd);
    void (*exit_process)(void *ctx, int status);
    const char *(*getenv)(void *ctx, const char *name);
    int (*setenv)(void *ctx, const char *name, const char *value);
    int (*unsetenv)(void *ctx, const char *name);

    /* directory listing, optional */
    void *(*dir_open)(void *ctx, const char *path);
    const char *(*dir_next)(void *ctx, void *dir);
    void (*dir_close)(void *ctx, void *dir);

    /* clock */
    void (*local_time)(void *ctx, int *year, int *month, int *day, int *hour,
                       int *minute, int *second);
    double (*monotonic)(void *ctx);
    double (*wall_time)(void *ctx);

    /* BASIC SCREEN modes.  Targets may implement 0..7. */
    int (*set_screen_mode)(void *ctx, int mode);
    int (*screen_mode)(void *ctx);
    int (*pset)(void *ctx, int x, int y, int color);
    int (*pget)(void *ctx, int x, int y);
    void (*clear_screen)(void *ctx);
    unsigned (*rgb)(void *ctx, unsigned r, unsigned g, unsigned b);
    int (*set_color)(void *ctx, int fg, int bg); /* bg < 0: keep */
    int (*set_text_attr)(void *ctx, unsigned attr);
    unsigned (*text_attr)(void *ctx);
    int (*text_width)(void *ctx);

    /* Machine / extended screen API.  All hooks are optional; the VM falls
     * back to safe defaults when a target leaves them NULL. */
    int (*screen_width)(void *ctx);
    int (*screen_height)(void *ctx);
    int (*screen_bits)(void *ctx);
    int (*fb_pages)(void *ctx);
    int (*display_page)(void *ctx);
    void (*set_display_page)(void *ctx, int page);
    int (*write_page)(void *ctx);
    void (*set_write_page)(void *ctx, int page);
    bool (*fb_visible)(void *ctx);
    void (*set_fb_visible)(void *ctx, bool on);
    bool (*text_visible)(void *ctx);
    void (*set_text_visible)(void *ctx, bool on);
    void (*wait_frames)(void *ctx, unsigned n);
    unsigned (*frame_count)(void *ctx);
    unsigned (*milliseconds)(void *ctx);
    void (*clear_color)(void *ctx, int color);
    int (*draw_line)(void *ctx, int x0, int y0, int x1, int y1, int color);
    int (*draw_rect)(void *ctx, int x, int y, int w, int h, int color);
    int (*draw_fill_rect)(void *ctx, int x, int y, int w, int h, int color);
    int (*draw_triangle)(void *ctx, int x0, int y0, int x1, int y1, int x2,
                         int y2, int color);
    int (*draw_fill_triangle)(void *ctx, int x0, int y0, int x1, int y1, int x2,
                              int y2, int color);
    int (*palette_get)(void *ctx, int index);
    void (*palette_set)(void *ctx, int index, unsigned color);

    /* Low-resolution tile surface (sgnano modes 3-6). */
    bool (*lowres_ready)(void *ctx);
    int (*lowres_planes)(void *ctx);
    int (*lowres_palettes)(void *ctx);
    int (*lowres_tiles)(void *ctx);
    int (*lowres_pattern_get)(void *ctx, int tile, int x, int y);
    void (*lowres_pattern_set)(void *ctx, int tile, int x, int y, int color);
    unsigned (*lowres_map_get)(void *ctx, int plane, int x, int y);
    void (*lowres_map_set)(void *ctx, int plane, int x, int y, unsigned cell);
    int (*lowres_palette_get)(void *ctx, int pal, int index);
    void (*lowres_palette_set)(void *ctx, int pal, int index, unsigned color);
    void (*lowres_scroll)(void *ctx, int plane, int sx, int sy);
    void (*lowres_show)(void *ctx, int plane, bool on);
    void (*lowres_obj_show)(void *ctx, bool on);
    void (*lowres_commit)(void *ctx);
    /* M7（画面モード 8・9、2026-11-29。ABI 5.22）。24.8 固定小数点（1.0 = 256） */
    bool (*lowres_m7_active)(void *ctx);
    void (*lowres_m7_set_affine)(void *ctx, int a, int b, int c, int d, int tx,
                                 int ty);
    void (*lowres_m7_set_matrix)(void *ctx, int a, int b, int c, int d, int cx,
                                 int cy, int shx, int svy);
    void (*lowres_m7_set_line)(void *ctx, int L, int u0, int v0, int du,
                               int dv);
    void (*lowres_m7_clear)(void *ctx);
    void (*lowres_m7_begin)(void *ctx);
    void (*lowres_m7_commit)(void *ctx);
    void (*lowres_m7_set_over)(void *ctx, int mode);
    int (*lowres_m7_get_over)(void *ctx);
    void (*lowres_m7_set_plane)(void *ctx, int plane);
    int (*lowres_m7_get_plane)(void *ctx);

    int (*text_rows)(void *ctx);
    void (*text_clear)(void *ctx, unsigned attr);
    unsigned (*text_put)(void *ctx, unsigned col, unsigned row,
                         const char *utf8, unsigned attr);
    bool (*text_get)(void *ctx, unsigned col, unsigned row, unsigned *codepoint,
                     unsigned *attr);
    void (*text_locate)(void *ctx, unsigned x, unsigned y);
    void (*text_cursor)(void *ctx, unsigned *x, unsigned *y);

    /* HID */
    bool (*keyboard_connected)(void *ctx);
    bool (*key_down)(void *ctx, int key);
    bool (*pad_info)(void *ctx, int index, SgPadInfo *out);
    void (*mouse_info)(void *ctx, SgMouseInfo *out);
    void (*tablet_info)(void *ctx, SgTabletInfo *out);

    /* Sound (sgnano SGX ABI).  All hooks are optional. */
    int (*snd_ports)(void *ctx);
    bool (*snd_open)(void *ctx);
    bool (*snd_note_on)(void *ctx, int ch, int note, int velocity);
    bool (*snd_note_off)(void *ctx, int ch);
    bool (*snd_volume)(void *ctx, int ch, int value);
    bool (*snd_expression)(void *ctx, int ch, int value);
    bool (*snd_adsr)(void *ctx, int ch, int a, int d, int s, int r);
    bool (*snd_wave)(void *ctx, int ch, int wave);
    bool (*snd_bend)(void *ctx, int ch, int bend, int range);
    bool (*snd_freq)(void *ctx, int ch, double hz);
    bool (*snd_all_off)(void *ctx);
    bool (*snd_master)(void *ctx, int value);
    int (*snd_mode)(void *ctx, int ch);
    bool (*snd_set_mode)(void *ctx, int ch, int mode);
    int (*snd_level)(void *ctx, int ch);
    int (*snd_phase)(void *ctx, int ch);

    bool (*seq_play)(void *ctx, const void *data, uint32_t len, bool loop,
                     const char **why);
    void (*seq_stop)(void *ctx);
    bool (*seq_pause)(void *ctx, bool pause);
    bool (*seq_playing)(void *ctx);
    bool (*seq_paused)(void *ctx);
    uint32_t (*seq_position)(void *ctx);
    uint32_t (*seq_length)(void *ctx);
    void (*seq_tempo)(void *ctx, unsigned percent);
    bool (*seq_sfx)(void *ctx, const void *data, uint32_t len, int ch,
                    const char **why);
    void (*seq_sfx_stop)(void *ctx, int ch);
    bool (*seq_sfx_playing)(void *ctx, int ch);
    void (*seq_reserve)(void *ctx, int ch, bool on);

    bool (*pcm_open)(void *ctx, unsigned rate, unsigned channels);
    void (*pcm_close)(void *ctx);
    bool (*pcm_play)(void *ctx, int ch, const void *samples, uint32_t count,
                     int format, unsigned rate, int vol_l, int vol_r);
    void (*pcm_set_volume)(void *ctx, int ch, int vol_l, int vol_r);
    void (*pcm_stop)(void *ctx, int ch);
    bool (*pcm_playing)(void *ctx, int ch);

    /* TCP / TLS sockets (sgnano SGX ABI).  Handles are opaque to the VM. */
    void *(*sock_open)(void *ctx, const char *host, uint16_t port,
                       uint32_t timeout_ms);
    void *(*sock_open_tls)(void *ctx, const char *host, uint16_t port,
                           bool verify, const char *ca_pem,
                           uint32_t timeout_ms);
    int (*sock_start_tls)(void *ctx, void *sock, const char *host, bool verify,
                          const char *ca_pem, uint32_t timeout_ms);
    int (*sock_write)(void *ctx, void *sock, const void *buf, uint32_t len,
                      uint32_t timeout_ms);
    int (*sock_read)(void *ctx, void *sock, void *buf, uint32_t len,
                     uint32_t timeout_ms);
    void (*sock_close)(void *ctx, void *sock);
    bool (*sock_closed)(void *ctx, void *sock);
    const char *(*sock_error)(void *ctx, void *sock);
    unsigned (*sock_available)(void *ctx, void *sock);
    bool (*sock_peer)(void *ctx, void *sock, char *ip, uint32_t n,
                      uint16_t *port);

    /* Machine.<name>(...) that machine.c does not know: true = handled.
     * Names are upper case. */
    bool (*machine_ext)(void *ctx, const char *name, const SgExtArgs *a,
                        SgExtOut *o);

    const char *name;

    /* error messages (?SN ERROR ...). Optional: NULL = write them with write (stdout).
       sgnano sends them to stderr so that the shell can separate them (2026-11-06). */
    void (*write_err)(void *ctx, const char *s, size_t len);
} SgTarget;

SgTarget *sg_target_posix(void);
SgTarget *sg_target_minimal(void);
#ifdef SG_TARGET_SGNANO
SgTarget *sgx_target_sgnano(void);
#endif

#endif
