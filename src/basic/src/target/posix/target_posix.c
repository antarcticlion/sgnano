/*
 * target_posix.c - POSIX console, file and process backend
 */
#include "sgbasic/target.h"

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sched.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <netinet/in.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct SgFile {
    FILE *fp;
};

typedef struct {
    DIR *dir;
    struct dirent *ent;
} PosixDir;

static void posix_write(void *ctx, const char *s, size_t len) {
    FILE *out = ((ctx ? (FILE *)ctx : stdout));
    fwrite(s, 1, len, out);
}

static void posix_putc(void *ctx, int c) {
    FILE *out = ((ctx ? (FILE *)ctx : stdout));
    fputc(c, out);
}

static void posix_flush(void *ctx) {
    FILE *out = ((ctx ? (FILE *)ctx : stdout));
    fflush(out);
}

static int posix_getline(void *ctx, char **line, size_t *cap) {
    FILE *in = stdin;
    (void)ctx;
    posix_flush(NULL);
    errno = 0;
    ssize_t n = getline(line, cap, in);
    if ((n < 0))
        return -1;
    while (
        ((n > 0) && (((*line)[(n - 1)] == '\n') || ((*line)[(n - 1)] == '\r'))))
        (*line)[(--n)] = 0;
    return (int)n;
}

static int posix_pollkey(void *ctx) {
    FILE *in = stdin;
    (void)ctx;
    int fd = fileno(in);
    fflush(stdout);
    if ((!isatty(fd))) {
        fd_set set;
        struct timeval tv = {0, 0};
        FD_ZERO((&set));
        FD_SET(fd, (&set));
        if ((select((fd + 1), (&set), NULL, NULL, (&tv)) <= 0))
            return -1;
        int c = fgetc(in);
        return (((c == EOF) ? -1 : (unsigned char)c));
    }

    struct termios oldt, newt;
    if ((tcgetattr(fd, (&oldt)) != 0))
        return -1;
    newt = oldt;
    newt.c_lflag &= (~(tcflag_t)(ICANON | ECHO));
    newt.c_cc[VMIN] = 0;
    newt.c_cc[VTIME] = 0;
    if ((tcsetattr(fd, TCSANOW, (&newt)) != 0))
        return -1;
    unsigned char ch;
    ssize_t n = read(fd, (&ch), 1);
    tcsetattr(fd, TCSANOW, (&oldt));
    return (((n == 1) ? ch : -1));
}

static int posix_getkey(void *ctx) {
    FILE *in = stdin;
    (void)ctx;
    int fd = fileno(in);
    fflush(stdout);
    if ((!isatty(fd))) {
        int c = fgetc(in);
        return (((c == EOF) ? -1 : (unsigned char)c));
    }
    struct termios oldt, newt;
    bool changed = false;
    if ((tcgetattr(fd, (&oldt)) == 0)) {
        newt = oldt;
        newt.c_lflag &= (~(tcflag_t)(ICANON | ECHO));
        newt.c_cc[VMIN] = 1;
        newt.c_cc[VTIME] = 0;
        if ((tcsetattr(fd, TCSANOW, (&newt)) == 0))
            changed = true;
    }
    unsigned char ch;
    ssize_t n;
    do {
        n = read(fd, (&ch), 1);
    } while (((n < 0) && (errno == EINTR)));
    if (changed)
        tcsetattr(fd, TCSANOW, (&oldt));
    return (((n == 1) ? ch : -1));
}

static void posix_yield(void *ctx) {
    (void)ctx;
    sched_yield();
}

static bool posix_is_tty(void *ctx) {
    (void)ctx;
    return ((isatty(fileno(stdin)) != 0));
}

static SgFile *posix_file_open(void *ctx, const char *path, const char *mode) {
    (void)ctx;
    FILE *fp = fopen(path, mode);
    if ((!fp))
        return NULL;
    SgFile *f = calloc(1, sizeof(*f));
    if ((!f)) {
        fclose(fp);
        return NULL;
    }
    f->fp = fp;
    return f;
}

static int posix_file_close(void *ctx, SgFile *f) {
    (void)ctx;
    if ((!f))
        return -1;
    int rc = fclose(f->fp);
    free(f);
    return rc;
}

static int posix_file_getc(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? fgetc(f->fp) : EOF));
}

static int posix_file_putc(void *ctx, SgFile *f, int c) {
    (void)ctx;
    return ((f ? fputc(c, f->fp) : EOF));
}

static size_t posix_file_read(void *ctx, SgFile *f, void *buf, size_t n) {
    (void)ctx;
    return ((f ? fread(buf, 1, n, f->fp) : 0));
}

static size_t posix_file_write(void *ctx, SgFile *f, const void *buf,
                               size_t n) {
    (void)ctx;
    return ((f ? fwrite(buf, 1, n, f->fp) : 0));
}

static int posix_file_seek(void *ctx, SgFile *f, long off, int whence) {
    (void)ctx;
    return ((f ? fseek(f->fp, off, whence) : -1));
}

static long posix_file_tell(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? ftell(f->fp) : -1));
}

static long posix_file_size(void *ctx, SgFile *f) {
    (void)ctx;
    if ((!f))
        return -1;
    long pos = ftell(f->fp);
    if ((fseek(f->fp, 0, SEEK_END) != 0))
        return -1;
    long size = ftell(f->fp);
    fseek(f->fp, pos, SEEK_SET);
    return size;
}

static int posix_file_flush(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? fflush(f->fp) : -1));
}

static int posix_file_eof(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? feof(f->fp) : 1));
}

static int posix_remove_file(void *ctx, const char *path) {
    (void)ctx;
    return unlink(path);
}

static int posix_rename_file(void *ctx, const char *from, const char *to) {
    (void)ctx;
    return rename(from, to);
}

static int posix_make_dir(void *ctx, const char *path) {
    (void)ctx;
    return mkdir(path, 0777);
}

static int posix_remove_dir(void *ctx, const char *path) {
    (void)ctx;
    return rmdir(path);
}

static int posix_change_dir(void *ctx, const char *path) {
    (void)ctx;
    return chdir(path);
}

static int posix_run_shell(void *ctx, const char *cmd) {
    (void)ctx;
    return system(cmd);
}

static void posix_exit_process(void *ctx, int status) {
    (void)ctx;
    exit(status);
}

static const char *posix_getenv(void *ctx, const char *name) {
    (void)ctx;
    return getenv(name);
}

static int posix_setenv(void *ctx, const char *name, const char *value) {
    (void)ctx;
    return setenv(name, value, 1);
}

static int posix_unsetenv(void *ctx, const char *name) {
    (void)ctx;
    return unsetenv(name);
}

static void *posix_dir_open(void *ctx, const char *path) {
    (void)ctx;
    DIR *d = opendir(path);
    if ((!d))
        return NULL;
    PosixDir *pd = calloc(1, sizeof(*pd));
    if ((!pd)) {
        closedir(d);
        return NULL;
    }
    pd->dir = d;
    return pd;
}

static const char *posix_dir_next(void *ctx, void *dir) {
    (void)ctx;
    PosixDir *pd = dir;
    if ((!pd))
        return NULL;
    for (;;) {
        pd->ent = readdir(pd->dir);
        if ((!pd->ent))
            return NULL;
        if ((pd->ent->d_name[0] != '.'))
            return pd->ent->d_name;
    }
}

static void posix_dir_close(void *ctx, void *dir) {
    (void)ctx;
    PosixDir *pd = dir;
    if ((!pd))
        return;
    closedir(pd->dir);
    free(pd);
}

static void posix_local_time(void *ctx, int *year, int *month, int *day,
                             int *hour, int *minute, int *second) {
    (void)ctx;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r((&now), (&tm));
    if (year)
        *year = ((tm.tm_year + 1900));
    if (month)
        *month = ((tm.tm_mon + 1));
    if (day)
        *day = tm.tm_mday;
    if (hour)
        *hour = tm.tm_hour;
    if (minute)
        *minute = tm.tm_min;
    if (second)
        *second = tm.tm_sec;
}

static double posix_monotonic(void *ctx) {
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, (&ts));
    return (((double)ts.tv_sec + ((double)ts.tv_nsec / 1e9)));
}

static double posix_wall_time(void *ctx) {
    (void)ctx;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, (&ts));
    return (((double)ts.tv_sec + ((double)ts.tv_nsec / 1e9)));
}

static int posix_mode = 1;
static int posix_disp_pg = 0, posix_write_pg = 0;
static bool posix_fb_on = true, posix_text_on = true;
static unsigned posix_frames;
static uint16_t posix_fb[640 * 480];
static uint8_t posix_bm[320 * 200];
static uint16_t posix_pal[256];
static uint32_t posix_tattr;

static int posix_mode_base(void) {
    return ((posix_mode & 0xFF));
}

static int posix_screen_width(void *ctx) {
    (void)ctx;
    switch (posix_mode_base()) {
    case 7:
        return 320;
    case 5:
    case 6:
        return 320;
    default:
        return 640;
    }
}

static int posix_screen_height(void *ctx) {
    (void)ctx;
    switch (posix_mode_base()) {
    case 7:
        return 200;
    case 5:
    case 6:
        return 240;
    default:
        return 480;
    }
}

static int posix_screen_bits(void *ctx) {
    (void)ctx;
    switch (posix_mode_base()) {
    case 7:
        return 8;
    case 3:
        return 8;
    case 4:
        return 4;
    default:
        return 16;
    }
}

static int posix_set_screen_mode(void *ctx, int mode) {
    (void)ctx;
    if (((mode & 0xFF) > 7))
        return -1;
    posix_mode = mode;
    return 0;
}

static int posix_screen_mode(void *ctx) {
    (void)ctx;
    return ((posix_mode & 0xFF));
}

static int posix_pset(void *ctx, int x, int y, int color) {
    (void)ctx;
    if ((posix_mode_base() == 7)) {
        if (((((x < 0) || (x >= 320)) || (y < 0)) || (y >= 200)))
            return -1;
        posix_bm[((y * 320) + x)] = (uint8_t)color;
        return 0;
    }
    if (((((x < 0) || (x >= 640)) || (y < 0)) || (y >= 480)))
        return -1;
    posix_fb[((y * 640) + x)] = (uint16_t)color;
    return 0;
}

static int posix_pget(void *ctx, int x, int y) {
    (void)ctx;
    if ((posix_mode_base() == 7)) {
        if (((((x < 0) || (x >= 320)) || (y < 0)) || (y >= 200)))
            return -1;
        return posix_bm[((y * 320) + x)];
    }
    if (((((x < 0) || (x >= 640)) || (y < 0)) || (y >= 480)))
        return -1;
    return posix_fb[((y * 640) + x)];
}

static void posix_clear_color(void *ctx, int color) {
    (void)ctx;
    if ((posix_mode_base() == 7))
        memset(posix_bm, (color & 0xFF), sizeof(posix_bm));
    else {
        for (size_t i = 0; (i < (sizeof(posix_fb) / sizeof(posix_fb[0])));
             (i++))
            posix_fb[i] = (uint16_t)color;
    }
}

static void posix_clear_screen(void *ctx) {
    posix_clear_color(ctx, 0);
    fputs("\033[2J\033[H", stdout);
    fflush(stdout);
}

static int posix_draw_line(void *ctx, int x0, int y0, int x1, int y1,
                           int color) {
    int dx = (((x1 > x0) ? (x1 - x0) : (x0 - x1)));
    int sx = (((x0 < x1) ? 1 : -1));
    int dy = (((y1 > y0) ? (y0 - y1) : (y1 - y0)));
    int sy = (((y0 < y1) ? 1 : -1));
    int err = ((dx + dy));
    for (;;) {
        posix_pset(ctx, x0, y0, color);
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
    return 0;
}

static int posix_draw_rect(void *ctx, int x, int y, int w, int h, int color) {
    if (((w <= 0) || (h <= 0)))
        return 0;
    for (int i = 0; (i < w); (i++)) {
        posix_pset(ctx, (x + i), y, color);
        posix_pset(ctx, (x + i), ((y + h) - 1), color);
    }
    for (int j = 0; (j < h); (j++)) {
        posix_pset(ctx, x, (y + j), color);
        posix_pset(ctx, ((x + w) - 1), (y + j), color);
    }
    return 0;
}

static int posix_draw_fill_rect(void *ctx, int x, int y, int w, int h,
                                int color) {
    for (int j = 0; (j < h); (j++))
        for (int i = 0; (i < w); (i++))
            posix_pset(ctx, (x + i), (y + j), color);
    return 0;
}

static int posix_draw_triangle(void *ctx, int x0, int y0, int x1, int y1,
                               int x2, int y2, int color) {
    posix_draw_line(ctx, x0, y0, x1, y1, color);
    posix_draw_line(ctx, x1, y1, x2, y2, color);
    posix_draw_line(ctx, x2, y2, x0, y0, color);
    return 0;
}

static int posix_draw_fill_triangle(void *ctx, int x0, int y0, int x1, int y1,
                                    int x2, int y2, int color) {
    int minx = (((x0 < x1) ? ((x0 < x2) ? x0 : x2) : ((x1 < x2) ? x1 : x2)));
    int maxx = (((x0 > x1) ? ((x0 > x2) ? x0 : x2) : ((x1 > x2) ? x1 : x2)));
    int miny = (((y0 < y1) ? ((y0 < y2) ? y0 : y2) : ((y1 < y2) ? y1 : y2)));
    int maxy = (((y0 > y1) ? ((y0 > y2) ? y0 : y2) : ((y1 > y2) ? y1 : y2)));
    for (int y = miny; (y <= maxy); (y++)) {
        for (int x = minx; (x <= maxx); (x++)) {
            long c1 =
                ((((long)(x1 - x0) * (y - y0)) - ((long)(y1 - y0) * (x - x0))));
            long c2 =
                ((((long)(x2 - x1) * (y - y1)) - ((long)(y2 - y1) * (x - x1))));
            long c3 =
                ((((long)(x0 - x2) * (y - y2)) - ((long)(y0 - y2) * (x - x2))));
            if (((((c1 >= 0) && (c2 >= 0)) && (c3 >= 0)) ||
                 (((c1 <= 0) && (c2 <= 0)) && (c3 <= 0))))
                posix_pset(ctx, x, y, color);
        }
    }
    return 0;
}

static int posix_palette_get(void *ctx, int index) {
    (void)ctx;
    if (((index < 0) || (index > 255)))
        return -1;
    return posix_pal[index];
}

static void posix_palette_set(void *ctx, int index, unsigned color) {
    (void)ctx;
    if (((index >= 0) && (index <= 255)))
        posix_pal[index] = (uint16_t)color;
}

static void posix_text_clear(void *ctx, unsigned attr) {
    (void)ctx;
    (void)attr;
}

static unsigned posix_text_put(void *ctx, unsigned col, unsigned row,
                               const char *utf8, unsigned attr) {
    (void)ctx;
    (void)col;
    (void)row;
    (void)utf8;
    (void)attr;
    return 0;
}

static bool posix_text_get(void *ctx, unsigned col, unsigned row,
                           unsigned *codepoint, unsigned *attr) {
    (void)ctx;
    (void)col;
    (void)row;
    (void)codepoint;
    (void)attr;
    return false;
}

static void posix_text_locate(void *ctx, unsigned x, unsigned y) {
    (void)ctx;
    (void)x;
    (void)y;
}

static void posix_text_cursor(void *ctx, unsigned *x, unsigned *y) {
    (void)ctx;
    if (x)
        *x = 0;
    if (y)
        *y = 0;
}

static int posix_text_rows(void *ctx) {
    (void)ctx;
    return (((posix_mode_base() == 7) ? 25 : 30));
}

static int posix_fb_pages(void *ctx) {
    (void)ctx;
    return (((posix_mode_base() == 7) ? 1 : 4));
}

static int posix_display_page(void *ctx) {
    (void)ctx;
    return posix_disp_pg;
}

static void posix_set_display_page(void *ctx, int page) {
    (void)ctx;
    posix_disp_pg = page;
}

static int posix_write_page(void *ctx) {
    (void)ctx;
    return posix_write_pg;
}

static void posix_set_write_page(void *ctx, int page) {
    (void)ctx;
    posix_write_pg = page;
}

static bool posix_fb_visible(void *ctx) {
    (void)ctx;
    return posix_fb_on;
}

static void posix_set_fb_visible(void *ctx, bool on) {
    (void)ctx;
    posix_fb_on = on;
}

static bool posix_text_visible(void *ctx) {
    (void)ctx;
    return posix_text_on;
}

static void posix_set_text_visible(void *ctx, bool on) {
    (void)ctx;
    posix_text_on = on;
}

static void posix_wait_frames(void *ctx, unsigned n) {
    (void)ctx;
    posix_frames += n;
}

static unsigned posix_frame_count(void *ctx) {
    (void)ctx;
    return posix_frames;
}

static unsigned posix_milliseconds(void *ctx) {
    return (unsigned)(posix_monotonic(ctx) * 1000.0);
}

static bool posix_keyboard_connected(void *ctx) {
    (void)ctx;
    return false;
}

static bool posix_key_down(void *ctx, int key) {
    (void)ctx;
    (void)key;
    return false;
}

static bool posix_pad_info(void *ctx, int index, SgPadInfo *out) {
    (void)ctx;
    (void)index;
    if (out)
        memset(out, 0, sizeof(*out));
    return false;
}

static void posix_mouse_info(void *ctx, SgMouseInfo *out) {
    (void)ctx;
    if (out)
        memset(out, 0, sizeof(*out));
}

static void posix_tablet_info(void *ctx, SgTabletInfo *out) {
    (void)ctx;
    if (out)
        memset(out, 0, sizeof(*out));
}

static unsigned posix_rgb(void *ctx, unsigned r, unsigned g, unsigned b) {
    (void)ctx;
    return (((((r >> 3) << 10) | ((g >> 3) << 5)) | (b >> 3)));
}

static int posix_set_color(void *ctx, int fg, int bg) {
    (void)ctx;
    posix_tattr &= (~0x1FFu);
    posix_tattr |= (uint32_t)(fg & 15);
    if ((bg >= 0))
        posix_tattr |= (((uint32_t)(bg & 15) << 4));
    return 0;
}

static int posix_set_text_attr(void *ctx, unsigned attr) {
    (void)ctx;
    posix_tattr = attr;
    return 0;
}

static unsigned posix_text_attr(void *ctx) {
    (void)ctx;
    return posix_tattr;
}

static int posix_text_width(void *ctx) {
    (void)ctx;
    return 0;
}

static bool posix_snd_open_state;
static int posix_snd_modes[4];
static bool posix_seq_on, posix_seq_paused_state;
static uint32_t posix_seq_len = 1000, posix_seq_pos;
static bool posix_sfx_on[8];
static bool posix_pcm_on[8];

static int posix_snd_ports(void *ctx) {
    (void)ctx;
    return 4;
}

static bool posix_snd_open(void *ctx) {
    (void)ctx;
    posix_snd_open_state = true;
    return true;
}

static bool posix_snd_note_on(void *ctx, int ch, int note, int velocity) {
    (void)ctx;
    (void)ch;
    (void)note;
    (void)velocity;
    return posix_snd_open_state;
}

static bool posix_snd_note_off(void *ctx, int ch) {
    (void)ctx;
    (void)ch;
    return true;
}

static bool posix_snd_ok(void *ctx, int ch, int value) {
    (void)ctx;
    (void)ch;
    (void)value;
    return true;
}

static bool posix_snd_ok1(void *ctx, int value) {
    (void)ctx;
    (void)value;
    return true;
}

static bool posix_snd_adsr(void *ctx, int ch, int a, int d, int s, int r) {
    (void)ctx;
    (void)ch;
    (void)a;
    (void)d;
    (void)s;
    (void)r;
    return true;
}

static bool posix_snd_bend(void *ctx, int ch, int bend, int range) {
    (void)ctx;
    (void)ch;
    (void)bend;
    (void)range;
    return true;
}

static bool posix_snd_freq(void *ctx, int ch, double hz) {
    (void)ctx;
    (void)ch;
    (void)hz;
    return true;
}

static bool posix_snd_true(void *ctx) {
    (void)ctx;
    return true;
}

static int posix_snd_mode(void *ctx, int ch) {
    (void)ctx;
    return ((((ch >= 0) && (ch < 4)) ? posix_snd_modes[ch] : 0));
}

static bool posix_snd_set_mode(void *ctx, int ch, int mode) {
    (void)ctx;
    if (((ch < 0) || (ch >= 4)))
        return false;
    posix_snd_modes[ch] = mode;
    return true;
}

static int posix_snd_zero(void *ctx, int ch) {
    (void)ctx;
    (void)ch;
    return 0;
}

static bool posix_seq_play(void *ctx, const void *data, uint32_t len, bool loop,
                           const char **why) {
    (void)ctx;
    (void)data;
    (void)loop;
    if (why)
        *why = NULL;
    posix_seq_on = true;
    posix_seq_paused_state = false;
    posix_seq_pos = 0;
    posix_seq_len = ((len ? (uint32_t)((len / 2) + 100) : 1000));
    return true;
}

static void posix_seq_stop(void *ctx) {
    (void)ctx;
    posix_seq_on = false;
    posix_seq_paused_state = false;
}

static bool posix_seq_pause(void *ctx, bool pause) {
    (void)ctx;
    posix_seq_paused_state = pause;
    return true;
}

static bool posix_seq_playing(void *ctx) {
    (void)ctx;
    return posix_seq_on;
}

static bool posix_seq_paused(void *ctx) {
    (void)ctx;
    return posix_seq_paused_state;
}

static uint32_t posix_seq_position(void *ctx) {
    (void)ctx;
    return posix_seq_pos;
}

static uint32_t posix_seq_length(void *ctx) {
    (void)ctx;
    return posix_seq_len;
}

static void posix_seq_tempo(void *ctx, unsigned percent) {
    (void)ctx;
    (void)percent;
}

static bool posix_seq_sfx(void *ctx, const void *data, uint32_t len, int ch,
                          const char **why) {
    (void)ctx;
    (void)data;
    (void)len;
    if (why)
        *why = NULL;
    if (((ch < 0) || (ch >= 8)))
        return false;
    posix_sfx_on[ch] = true;
    return true;
}

static void posix_seq_sfx_stop(void *ctx, int ch) {
    (void)ctx;
    if (((ch >= 0) && (ch < 8)))
        posix_sfx_on[ch] = false;
}

static bool posix_seq_sfx_playing(void *ctx, int ch) {
    (void)ctx;
    return ((((ch >= 0) && (ch < 8)) && posix_sfx_on[ch]));
}

static void posix_seq_reserve(void *ctx, int ch, bool on) {
    (void)ctx;
    (void)ch;
    (void)on;
}

static bool posix_pcm_open(void *ctx, unsigned rate, unsigned channels) {
    (void)ctx;
    (void)rate;
    (void)channels;
    return true;
}

static void posix_pcm_close(void *ctx) {
    (void)ctx;
    for (int i = 0; (i < 8); (i++))
        posix_pcm_on[i] = false;
}

static bool posix_pcm_play(void *ctx, int ch, const void *samples,
                           uint32_t count, int format, unsigned rate, int vol_l,
                           int vol_r) {
    (void)ctx;
    (void)samples;
    (void)count;
    (void)format;
    (void)rate;
    (void)vol_l;
    (void)vol_r;
    if (((ch < 0) || (ch >= 8)))
        return false;
    posix_pcm_on[ch] = true;
    return true;
}

static void posix_pcm_set_volume(void *ctx, int ch, int vol_l, int vol_r) {
    (void)ctx;
    (void)ch;
    (void)vol_l;
    (void)vol_r;
}

static void posix_pcm_stop(void *ctx, int ch) {
    (void)ctx;
    if (((ch >= 0) && (ch < 8)))
        posix_pcm_on[ch] = false;
}

static bool posix_pcm_playing(void *ctx, int ch) {
    (void)ctx;
    return ((((ch >= 0) && (ch < 8)) && posix_pcm_on[ch]));
}

typedef struct {
    int fd;
    char err[128];
} PosixSock;

static char posix_net_last_error[160];

static void posix_net_error(const char *msg) {
    snprintf(posix_net_last_error, sizeof(posix_net_last_error), "%s",
             (msg ? msg : ""));
}

static int posix_wait_fd(int fd, short events, uint32_t timeout_ms) {
    struct pollfd p;
    p.fd = fd;
    p.events = events;
    p.revents = 0;
    int ms = (((timeout_ms == 0xFFFFFFFFu) ? -1 : (int)timeout_ms));
    int r;
    do {
        r = poll((&p), 1, ms);
    } while (((r < 0) && (errno == EINTR)));
    return r;
}

static void *posix_sock_open(void *ctx, const char *host, uint16_t port,
                             uint32_t timeout_ms) {
    (void)ctx;
    struct addrinfo hints, *res = NULL;
    memset((&hints), 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char service[16];
    snprintf(service, sizeof(service), "%u", (unsigned)port);
    int gr = getaddrinfo(((host && (*host)) ? host : "127.0.0.1"), service,
                         (&hints), (&res));
    if ((gr != 0)) {
        posix_net_error(gai_strerror(gr));
        return NULL;
    }
    int fd = -1;
    int last = 0;
    for (struct addrinfo *a = res; a; (a = a->ai_next)) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if ((fd < 0)) {
            last = errno;
            continue;
        }
        if ((timeout_ms != 0xFFFFFFFFu)) {
            struct timeval tv;
            tv.tv_sec = ((timeout_ms / 1000u));
            tv.tv_usec = (((timeout_ms % 1000u) * 1000u));
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (&tv), sizeof(tv));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (&tv), sizeof(tv));
        }
        if ((connect(fd, a->ai_addr, a->ai_addrlen) == 0))
            break;
        last = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if ((fd < 0)) {
        posix_net_error(strerror((last ? last : ECONNREFUSED)));
        return NULL;
    }
    PosixSock *s = calloc(1, sizeof(*s));
    if ((!s)) {
        close(fd);
        posix_net_error("out of memory");
        return NULL;
    }
    s->fd = fd;
    posix_net_error("");
    return s;
}

static void *posix_sock_open_tls(void *ctx, const char *host, uint16_t port,
                                 bool verify, const char *ca_pem,
                                 uint32_t timeout_ms) {
    (void)ctx;
    (void)host;
    (void)port;
    (void)verify;
    (void)ca_pem;
    (void)timeout_ms;
    posix_net_error("TLS is not supported on POSIX target");
    return NULL;
}

static int posix_sock_start_tls(void *ctx, void *sock, const char *host,
                                bool verify, const char *ca_pem,
                                uint32_t timeout_ms) {
    (void)ctx;
    (void)host;
    (void)verify;
    (void)ca_pem;
    (void)timeout_ms;
    PosixSock *s = sock;
    if (s) {
        if ((s->fd >= 0))
            close(s->fd);
        free(s);
    }
    posix_net_error("TLS is not supported on POSIX target");
    return -1;
}

static int posix_sock_write(void *ctx, void *sock, const void *buf,
                            uint32_t len, uint32_t timeout_ms) {
    (void)ctx;
    PosixSock *s = sock;
    if (((!s) || (s->fd < 0))) {
        posix_net_error("socket is closed");
        return -1;
    }
    int w = posix_wait_fd(s->fd, POLLOUT, timeout_ms);
    if ((w == 0)) {
        snprintf(s->err, sizeof(s->err), "write timeout");
        return -1;
    }
    if ((w < 0)) {
        snprintf(s->err, sizeof(s->err), "%s", strerror(errno));
        return -1;
    }
    ssize_t n;
#ifdef MSG_NOSIGNAL
    n = send(s->fd, buf, len, MSG_NOSIGNAL);
#else
    n = send(s->fd, buf, len, 0);
#endif
    if ((n < 0)) {
        snprintf(s->err, sizeof(s->err), "%s", strerror(errno));
        return -1;
    }
    s->err[0] = 0;
    return (int)n;
}

static int posix_sock_read(void *ctx, void *sock, void *buf, uint32_t len,
                           uint32_t timeout_ms) {
    (void)ctx;
    PosixSock *s = sock;
    if (((!s) || (s->fd < 0))) {
        posix_net_error("socket is closed");
        return -2;
    }
    int r = posix_wait_fd(s->fd, POLLIN, timeout_ms);
    if ((r == 0)) {
        snprintf(s->err, sizeof(s->err), "read timeout");
        return -1;
    }
    if ((r < 0)) {
        snprintf(s->err, sizeof(s->err), "%s", strerror(errno));
        return -2;
    }
    ssize_t n = recv(s->fd, buf, len, 0);
    if ((n < 0)) {
        if (((errno == EAGAIN) || (errno == EWOULDBLOCK))) {
            snprintf(s->err, sizeof(s->err), "read timeout");
            return -1;
        }
        snprintf(s->err, sizeof(s->err), "%s", strerror(errno));
        return -2;
    }
    s->err[0] = 0;
    return (int)n;
}

static void posix_sock_close(void *ctx, void *sock) {
    (void)ctx;
    PosixSock *s = sock;
    if ((!s))
        return;
    if ((s->fd >= 0))
        close(s->fd);
    free(s);
}

static bool posix_sock_closed(void *ctx, void *sock) {
    (void)ctx;
    PosixSock *s = sock;
    return (((!s) || (s->fd < 0)));
}

static const char *posix_sock_error(void *ctx, void *sock) {
    (void)ctx;
    PosixSock *s = sock;
    if ((s && s->err[0]))
        return s->err;
    return posix_net_last_error;
}

static unsigned posix_sock_available(void *ctx, void *sock) {
    (void)ctx;
    PosixSock *s = sock;
    if (((!s) || (s->fd < 0)))
        return 0;
    int n = 0;
    if (((ioctl(s->fd, FIONREAD, (&n)) != 0) || (n < 0)))
        return 0;
    return (unsigned)n;
}

static bool posix_sock_peer(void *ctx, void *sock, char *ip, uint32_t n,
                            uint16_t *port) {
    (void)ctx;
    PosixSock *s = sock;
    if (((!s) || (s->fd < 0)))
        return false;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    if ((getpeername(s->fd, (struct sockaddr *)(&ss), (&sl)) != 0))
        return false;
    char hostbuf[64];
    if ((ss.ss_family == AF_INET)) {
        struct sockaddr_in *in = (struct sockaddr_in *)(&ss);
        if ((!inet_ntop(AF_INET, (&in->sin_addr), hostbuf, sizeof(hostbuf))))
            return false;
        if (port)
            *port = ntohs(in->sin_port);
    } else if ((ss.ss_family == AF_INET6)) {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)(&ss);
        if ((!inet_ntop(AF_INET6, (&in6->sin6_addr), hostbuf, sizeof(hostbuf))))
            return false;
        if (port)
            *port = ntohs(in6->sin6_port);
    } else {
        return false;
    }
    if ((ip && n))
        snprintf(ip, n, "%s", hostbuf);
    return true;
}

static SgTarget posix_target = {.ctx = NULL,
                                .write = posix_write,
                                .putc = posix_putc,
                                .flush = posix_flush,
                                .getline = posix_getline,
                                .pollkey = posix_pollkey,
                                .getkey = posix_getkey,
                                .is_tty = posix_is_tty,
                                .yield = posix_yield,
                                .file_open = posix_file_open,
                                .file_close = posix_file_close,
                                .file_getc = posix_file_getc,
                                .file_putc = posix_file_putc,
                                .file_read = posix_file_read,
                                .file_write = posix_file_write,
                                .file_seek = posix_file_seek,
                                .file_tell = posix_file_tell,
                                .file_size = posix_file_size,
                                .file_flush = posix_file_flush,
                                .file_eof = posix_file_eof,
                                .remove_file = posix_remove_file,
                                .rename_file = posix_rename_file,
                                .make_dir = posix_make_dir,
                                .remove_dir = posix_remove_dir,
                                .change_dir = posix_change_dir,
                                .run_shell = posix_run_shell,
                                .exit_process = posix_exit_process,
                                .getenv = posix_getenv,
                                .setenv = posix_setenv,
                                .unsetenv = posix_unsetenv,
                                .dir_open = posix_dir_open,
                                .dir_next = posix_dir_next,
                                .dir_close = posix_dir_close,
                                .local_time = posix_local_time,
                                .monotonic = posix_monotonic,
                                .wall_time = posix_wall_time,
                                .set_screen_mode = posix_set_screen_mode,
                                .screen_mode = posix_screen_mode,
                                .pset = posix_pset,
                                .pget = posix_pget,
                                .clear_screen = posix_clear_screen,
                                .rgb = posix_rgb,
                                .set_color = posix_set_color,
                                .set_text_attr = posix_set_text_attr,
                                .text_attr = posix_text_attr,
                                .text_width = posix_text_width,
                                .screen_width = posix_screen_width,
                                .screen_height = posix_screen_height,
                                .screen_bits = posix_screen_bits,
                                .fb_pages = posix_fb_pages,
                                .display_page = posix_display_page,
                                .set_display_page = posix_set_display_page,
                                .write_page = posix_write_page,
                                .set_write_page = posix_set_write_page,
                                .fb_visible = posix_fb_visible,
                                .set_fb_visible = posix_set_fb_visible,
                                .text_visible = posix_text_visible,
                                .set_text_visible = posix_set_text_visible,
                                .wait_frames = posix_wait_frames,
                                .frame_count = posix_frame_count,
                                .milliseconds = posix_milliseconds,
                                .clear_color = posix_clear_color,
                                .draw_line = posix_draw_line,
                                .draw_rect = posix_draw_rect,
                                .draw_fill_rect = posix_draw_fill_rect,
                                .draw_triangle = posix_draw_triangle,
                                .draw_fill_triangle = posix_draw_fill_triangle,
                                .palette_get = posix_palette_get,
                                .palette_set = posix_palette_set,
                                .text_rows = posix_text_rows,
                                .text_clear = posix_text_clear,
                                .text_put = posix_text_put,
                                .text_get = posix_text_get,
                                .text_locate = posix_text_locate,
                                .text_cursor = posix_text_cursor,
                                .keyboard_connected = posix_keyboard_connected,
                                .key_down = posix_key_down,
                                .pad_info = posix_pad_info,
                                .mouse_info = posix_mouse_info,
                                .tablet_info = posix_tablet_info,
                                .snd_ports = posix_snd_ports,
                                .snd_open = posix_snd_open,
                                .snd_note_on = posix_snd_note_on,
                                .snd_note_off = posix_snd_note_off,
                                .snd_volume = posix_snd_ok,
                                .snd_expression = posix_snd_ok,
                                .snd_adsr = posix_snd_adsr,
                                .snd_wave = posix_snd_ok,
                                .snd_bend = posix_snd_bend,
                                .snd_freq = posix_snd_freq,
                                .snd_all_off = posix_snd_true,
                                .snd_master = posix_snd_ok1,
                                .snd_mode = posix_snd_mode,
                                .snd_set_mode = posix_snd_set_mode,
                                .snd_level = posix_snd_zero,
                                .snd_phase = posix_snd_zero,
                                .seq_play = posix_seq_play,
                                .seq_stop = posix_seq_stop,
                                .seq_pause = posix_seq_pause,
                                .seq_playing = posix_seq_playing,
                                .seq_paused = posix_seq_paused,
                                .seq_position = posix_seq_position,
                                .seq_length = posix_seq_length,
                                .seq_tempo = posix_seq_tempo,
                                .seq_sfx = posix_seq_sfx,
                                .seq_sfx_stop = posix_seq_sfx_stop,
                                .seq_sfx_playing = posix_seq_sfx_playing,
                                .seq_reserve = posix_seq_reserve,
                                .pcm_open = posix_pcm_open,
                                .pcm_close = posix_pcm_close,
                                .pcm_play = posix_pcm_play,
                                .pcm_set_volume = posix_pcm_set_volume,
                                .pcm_stop = posix_pcm_stop,
                                .pcm_playing = posix_pcm_playing,
                                .sock_open = posix_sock_open,
                                .sock_open_tls = posix_sock_open_tls,
                                .sock_start_tls = posix_sock_start_tls,
                                .sock_write = posix_sock_write,
                                .sock_read = posix_sock_read,
                                .sock_close = posix_sock_close,
                                .sock_closed = posix_sock_closed,
                                .sock_error = posix_sock_error,
                                .sock_available = posix_sock_available,
                                .sock_peer = posix_sock_peer,
                                .name = "posix"};

SgTarget *sg_target_posix(void) {
    return (&posix_target);
}
