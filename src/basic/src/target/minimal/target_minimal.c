/*
 * target_minimal.c - portable ISO C backend
 *
 * This target demonstrates the platform split: it provides console and file
 * I/O, environment and time, but no directory listing or shell.  Programs
 * that use those optional services receive the normal BASIC FILE ERROR.
 */
#include "sgbasic/target.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct SgFile {
    FILE *fp;
};

static void min_write(void *ctx, const char *s, size_t len) {
    (void)ctx;
    fwrite(s, 1, len, stdout);
}

static void min_putc(void *ctx, int c) {
    (void)ctx;
    fputc(c, stdout);
}

static void min_flush(void *ctx) {
    (void)ctx;
    fflush(stdout);
}

static int min_getline(void *ctx, char **line, size_t *cap) {
    (void)ctx;
    fflush(stdout);
    ssize_t n = getline(line, cap, stdin);
    if ((n < 0))
        return -1;
    while (
        ((n > 0) && (((*line)[(n - 1)] == '\n') || ((*line)[(n - 1)] == '\r'))))
        (*line)[(--n)] = 0;
    return (int)n;
}

static int min_getkey(void *ctx) {
    (void)ctx;
    int c = fgetc(stdin);
    return (((c == EOF) ? -1 : (unsigned char)c));
}

static int min_pollkey(void *ctx) {
    (void)ctx;
    /* A portable implementation cannot peek without consuming; report none. */
    return -1;
}

static void min_yield(void *ctx) {
    (void)ctx;
}

static bool min_is_tty(void *ctx) {
    (void)ctx;
    return false;
}

static SgFile *min_file_open(void *ctx, const char *path, const char *mode) {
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

static int min_file_close(void *ctx, SgFile *f) {
    (void)ctx;
    if ((!f))
        return -1;
    int rc = fclose(f->fp);
    free(f);
    return rc;
}

static int min_file_getc(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? fgetc(f->fp) : EOF));
}

static int min_file_putc(void *ctx, SgFile *f, int c) {
    (void)ctx;
    return ((f ? fputc(c, f->fp) : EOF));
}

static size_t min_file_read(void *ctx, SgFile *f, void *buf, size_t n) {
    (void)ctx;
    return ((f ? fread(buf, 1, n, f->fp) : 0));
}

static size_t min_file_write(void *ctx, SgFile *f, const void *buf, size_t n) {
    (void)ctx;
    return ((f ? fwrite(buf, 1, n, f->fp) : 0));
}

static int min_file_seek(void *ctx, SgFile *f, long off, int whence) {
    (void)ctx;
    return ((f ? fseek(f->fp, off, whence) : -1));
}

static long min_file_tell(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? ftell(f->fp) : -1));
}

static long min_file_size(void *ctx, SgFile *f) {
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

static int min_file_flush(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? fflush(f->fp) : -1));
}

static int min_file_eof(void *ctx, SgFile *f) {
    (void)ctx;
    return ((f ? feof(f->fp) : 1));
}

static int min_remove_file(void *ctx, const char *path) {
    (void)ctx;
    return remove(path);
}

static int min_rename_file(void *ctx, const char *from, const char *to) {
    (void)ctx;
    return rename(from, to);
}

static int min_op_fail(void *ctx, const char *path) {
    (void)ctx;
    (void)path;
    return -1;
}

static int min_run_shell(void *ctx, const char *cmd) {
    (void)ctx;
    (void)cmd;
    return -1;
}

static void min_exit_process(void *ctx, int status) {
    (void)ctx;
    exit(status);
}

static const char *min_getenv(void *ctx, const char *name) {
    (void)ctx;
    return getenv(name);
}

static int min_setenv(void *ctx, const char *name, const char *value) {
    (void)ctx;
    (void)name;
    (void)value;
    return -1;
}

static int min_unsetenv(void *ctx, const char *name) {
    (void)ctx;
    (void)name;
    return -1;
}

static void *min_dir_open(void *ctx, const char *path) {
    (void)ctx;
    (void)path;
    return NULL;
}

static const char *min_dir_next(void *ctx, void *dir) {
    (void)ctx;
    (void)dir;
    return NULL;
}

static void min_dir_close(void *ctx, void *dir) {
    (void)ctx;
    (void)dir;
}

static void min_local_time(void *ctx, int *year, int *month, int *day,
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

static double min_monotonic(void *ctx) {
    (void)ctx;
    return (((double)clock() / (double)CLOCKS_PER_SEC));
}

static double min_wall_time(void *ctx) {
    (void)ctx;
    return (double)time(NULL);
}

static int min_mode = 1;

static int min_set_screen_mode(void *ctx, int mode) {
    (void)ctx;
    if (((mode & 0xFF) > 7))
        return -1;
    min_mode = mode;
    return 0;
}

static int min_screen_mode(void *ctx) {
    (void)ctx;
    return ((min_mode & 0xFF));
}

static int min_screen_width(void *ctx) {
    (void)ctx;
    switch ((min_mode & 0xFF)) {
    case 7:
    case 5:
    case 6:
        return 320;
    default:
        return 640;
    }
}

static int min_screen_height(void *ctx) {
    (void)ctx;
    switch ((min_mode & 0xFF)) {
    case 7:
        return 200;
    case 5:
    case 6:
        return 240;
    default:
        return 480;
    }
}

static int min_screen_bits(void *ctx) {
    (void)ctx;
    switch ((min_mode & 0xFF)) {
    case 7:
    case 3:
        return 8;
    case 4:
        return 4;
    default:
        return 16;
    }
}

static int min_text_rows(void *ctx) {
    (void)ctx;
    return ((((min_mode & 0xFF) == 7) ? 25 : 30));
}

static int min_pset(void *ctx, int x, int y, int color) {
    (void)ctx;
    (void)x;
    (void)y;
    (void)color;
    return -1;
}

static int min_pget(void *ctx, int x, int y) {
    (void)ctx;
    (void)x;
    (void)y;
    return -1;
}

static void min_clear_screen(void *ctx) {
    (void)ctx;
}

static unsigned min_rgb(void *ctx, unsigned r, unsigned g, unsigned b) {
    (void)ctx;
    return (((((r >> 3) << 10) | ((g >> 3) << 5)) | (b >> 3)));
}

static int min_set_color(void *ctx, int fg, int bg) {
    (void)ctx;
    (void)fg;
    (void)bg;
    return -1;
}

static int min_set_text_attr(void *ctx, unsigned attr) {
    (void)ctx;
    (void)attr;
    return -1;
}

static unsigned min_text_attr(void *ctx) {
    (void)ctx;
    return 0;
}

static int min_text_width(void *ctx) {
    (void)ctx;
    return 0;
}

static SgTarget minimal_target = {.write = min_write,
                                  .putc = min_putc,
                                  .flush = min_flush,
                                  .getline = min_getline,
                                  .pollkey = min_pollkey,
                                  .getkey = min_getkey,
                                  .is_tty = min_is_tty,
                                  .yield = min_yield,
                                  .file_open = min_file_open,
                                  .file_close = min_file_close,
                                  .file_getc = min_file_getc,
                                  .file_putc = min_file_putc,
                                  .file_read = min_file_read,
                                  .file_write = min_file_write,
                                  .file_seek = min_file_seek,
                                  .file_tell = min_file_tell,
                                  .file_size = min_file_size,
                                  .file_flush = min_file_flush,
                                  .file_eof = min_file_eof,
                                  .remove_file = min_remove_file,
                                  .rename_file = min_rename_file,
                                  .make_dir = min_op_fail,
                                  .remove_dir = min_op_fail,
                                  .change_dir = min_op_fail,
                                  .run_shell = min_run_shell,
                                  .exit_process = min_exit_process,
                                  .getenv = min_getenv,
                                  .setenv = min_setenv,
                                  .unsetenv = min_unsetenv,
                                  .dir_open = min_dir_open,
                                  .dir_next = min_dir_next,
                                  .dir_close = min_dir_close,
                                  .local_time = min_local_time,
                                  .monotonic = min_monotonic,
                                  .wall_time = min_wall_time,
                                  .set_screen_mode = min_set_screen_mode,
                                  .screen_mode = min_screen_mode,
                                  .pset = min_pset,
                                  .pget = min_pget,
                                  .clear_screen = min_clear_screen,
                                  .rgb = min_rgb,
                                  .set_color = min_set_color,
                                  .set_text_attr = min_set_text_attr,
                                  .text_attr = min_text_attr,
                                  .text_width = min_text_width,
                                  .screen_width = min_screen_width,
                                  .screen_height = min_screen_height,
                                  .screen_bits = min_screen_bits,
                                  .text_rows = min_text_rows,
                                  .name = "minimal"};

SgTarget *sg_target_minimal(void) {
    return (&minimal_target);
}
