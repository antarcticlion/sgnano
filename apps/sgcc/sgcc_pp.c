// sgcc_pp.c — C99 プリプロセッサ (Phase 3: 関数マクロ/可変引数/#/##/#if/#elif/内蔵標準ヘッダ)
// 2026-12-14 (MIT License)
#include "sgcc.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "sgcc_iconv.inc" // 内蔵 <iconv.h>（scripts/gen_sgcc_iconv.py）

void sgcc_error(sgcc_diag_t *d, const char *file, int line, const char *fmt, ...) {
    if (!d || d->has_error) return;
    d->has_error = true;
    int off = 0;
    if (file && line > 0) {
        off = snprintf(d->msg, sizeof(d->msg), "%s:%d: error: ", file, line);
    } else if (file) {
        off = snprintf(d->msg, sizeof(d->msg), "%s: error: ", file);
    } else {
        off = snprintf(d->msg, sizeof(d->msg), "error: ");
    }
    if (off < 0) off = 0;
    if ((size_t)off >= sizeof(d->msg)) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->msg + off, sizeof(d->msg) - (size_t)off, fmt, ap);
    va_end(ap);
}

// ---- 組み込み仮想標準ヘッダ（実機/ホストで -I なしでも即座に使える）----
static const char *lookup_builtin_header(const char *name) {
    if (strcmp(name, "iconv.h") == 0) {
        return sgcc_builtin_iconv_h;
    }
    if (strcmp(name, "stdio.h") == 0) {
        return
            "#ifndef _SGCC_STDIO_H\n"
            "#define _SGCC_STDIO_H\n"
            "#include <stdarg.h>\n"
            "#include <stddef.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#include <errno.h>\n"
            "#ifndef NULL\n"
            "#define NULL ((void *)0)\n"
            "#endif\n"
            "#ifndef EOF\n"
            "#define EOF (-1)\n"
            "#endif\n"
            "#ifndef SEEK_SET\n"
            "#define SEEK_SET 0\n"
            "#define SEEK_CUR 1\n"
            "#define SEEK_END 2\n"
            "#endif\n"
            "#ifndef _IOFBF\n"
            "#define _IOFBF 0\n"
            "#define _IOLBF 1\n"
            "#define _IONBF 2\n"
            "#endif\n"
            "#ifndef BUFSIZ\n"
            "#define BUFSIZ 4096\n"
            "#endif\n"
            "#ifndef FOPEN_MAX\n"
            "#define FOPEN_MAX 16\n"
            "#endif\n"
            "#ifndef FILENAME_MAX\n"
            "#define FILENAME_MAX 256\n"
            "#endif\n"
            "#ifndef L_tmpnam\n"
            "#define L_tmpnam 32\n"
            "#endif\n"
            "#ifndef TMP_MAX\n"
            "#define TMP_MAX 25\n"
            "#endif\n"
            "typedef unsigned int size_t;\n"
            "#define _SGCC_F_READ  1\n"
            "#define _SGCC_F_WRITE 2\n"
            "#define _SGCC_F_APPEND 4\n"
            "#define _SGCC_UBUF 32\n"
            "typedef struct _SGCC_FILE {\n"
            "  char path[64];\n"
            "  char *buf;\n"
            "  int cap, len, pos, mode, dirty, eof, err, bufmode;\n"
            "  int tmpfile;\n"
            "  unsigned char unget_buf[_SGCC_UBUF];\n"
            "  int unget_n;\n"
            "} FILE;\n"
            "typedef long fpos_t;\n"
            "extern int __sgx_read_file(const char *path, void *dst, unsigned int max, unsigned int *got);\n"
            "extern int __sgx_write_file(const char *path, const void *src, unsigned int len);\n"
            "extern int remove(const char *path);\n"
            "extern int rename(const char *from, const char *to);\n"
            "extern int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);\n"
            "extern int puts(const char *s);\n"
            "extern int putchar(int c);\n"
            "static FILE _sgcc_stdin;\n"
            "static FILE _sgcc_stdout;\n"
            "static FILE _sgcc_stderr;\n"
            "#define stdin (&_sgcc_stdin)\n"
            "#define stdout (&_sgcc_stdout)\n"
            "#define stderr (&_sgcc_stderr)\n"
            "\n"
            "static int fflush(FILE *f);\n"
            "static int fputc(int c, FILE *f);\n"
            "static int fgetc(FILE *f);\n"
            "static int fclose(FILE *f);\n"
            "static size_t fread(void *ptr, size_t size, size_t nm, FILE *f);\n"
            "static size_t fwrite(const void *ptr, size_t size, size_t nm, FILE *f);\n"
            "static int fseek(FILE *f, long off, int whence);\n"
            "static long ftell(FILE *f);\n"
            "static int vfprintf(FILE *f, const char *fmt, va_list ap);\n"
            "static int vfscanf(FILE *f, const char *fmt, va_list ap);\n"
            "static int vsscanf(const char *s, const char *fmt, va_list ap);\n"
            "static int snprintf(char *buf, size_t n, const char *fmt, ...);\n"
            "static int sprintf(char *buf, const char *fmt, ...);\n"
            "static int printf(const char *fmt, ...);\n"
            "static int fprintf(FILE *f, const char *fmt, ...);\n"
            "static int vprintf(const char *fmt, va_list ap);\n"
            "static int vsprintf(char *buf, const char *fmt, va_list ap);\n"
            "static int sscanf(const char *s, const char *fmt, ...);\n"
            "static int fscanf(FILE *f, const char *fmt, ...);\n"
            "static int vscanf(const char *fmt, va_list ap);\n"
            "static int scanf(const char *fmt, ...);\n"
            "static void perror(const char *s);\n"
            "static void clearerr(FILE *f);\n"
            "static int feof(FILE *f);\n"
            "static int ferror(FILE *f);\n"
            "static int fgetpos(FILE *f, fpos_t *p);\n"
            "static int fsetpos(FILE *f, const fpos_t *p);\n"
            "static void rewind(FILE *f);\n"
            "static void setbuf(FILE *f, char *buf);\n"
            "static int setvbuf(FILE *f, char *buf, int mode, size_t size);\n"
            "static char *tmpnam(char *s);\n"
            "static FILE *tmpfile(void);\n"
            "static FILE *freopen(const char *path, const char *mode, FILE *f);\n"
            "static char *fgets(char *s, int n, FILE *f);\n"
            "static char *gets(char *s);\n"
            "static int fputs(const char *s, FILE *f);\n"
            "static int fgetc(FILE *f);\n"
            "static int getc(FILE *f);\n"
            "static int putc(int c, FILE *f);\n"
            "static int fputc(int c, FILE *f);\n"
            "static int getchar(void);\n"
            "static int ungetc(int c, FILE *f);\n"
            "static int putc(int c, FILE *f);\n"
            "static int ferror(FILE *f);\n"
            "\n"
            "static int _sgcc_is_console_out(FILE *f) {\n"
            "  return (f == &_sgcc_stdout || f == &_sgcc_stderr) && f->path[0] == 0;\n"
            "}\n"
            "static int _sgcc_is_console_in(FILE *f) {\n"
            "  return f == &_sgcc_stdin && f->path[0] == 0;\n"
            "}\n"
            "static void _sgcc_file_clear(FILE *f) {\n"
            "  if (!f) return;\n"
            "  if (f->buf) { free(f->buf); f->buf = NULL; }\n"
            "  f->path[0] = 0;\n"
            "  f->cap = f->len = f->pos = f->mode = 0;\n"
            "  f->dirty = f->eof = f->err = f->bufmode = 0;\n"
            "  f->tmpfile = 0;\n"
            "  f->unget_n = 0;\n"
            "}\n"
            "static int _sgcc_file_room(FILE *f, long need) {\n"
            "  if (need <= (long)f->cap) return 1;\n"
            "  long nc = (long)f->cap;\n"
            "  while (nc < need) nc = nc * 2;\n"
            "  if (sizeof(int) == 2 && nc > 32766L) nc = 32766L;\n"
            "  if (nc < need) return 0;\n"
            "  char *nb = (char *)realloc(f->buf, (size_t)nc);\n"
            "  if (!nb) return 0;\n"
            "  f->buf = nb;\n"
            "  f->cap = (int)nc;\n"
            "  return 1;\n"
            "}\n"
            "static int _sgcc_file_load(FILE *f) {\n"
            "  unsigned int got = 0;\n"
            "  for (;;) {\n"
            // 実機の read_file は置き場に入りきらないと誤り（EIO）を返し、got に入ったぶんを書く。
            // 「無い」（ENOENT = 1、ほかの形式は -1）だけを -1 にする: 読めないものを "a" で開いて消さない
            "    int r = __sgx_read_file(f->path, f->buf, (unsigned int)(f->cap - 1), &got);\n"
            "    if ((int)got < f->cap - 1) {\n"
            "      if (r != 0) return (r == 1 || r == -1) ? -1 : 1;\n"
            "      break;\n"
            "    }\n"
            "    if (!_sgcc_file_room(f, (long)f->cap + 1L)) return 1;\n"
            "  }\n"
            "  f->len = (int)got;\n"
            "  return 0;\n"
            "}\n"
            "static int _sgcc_file_open(FILE *f, const char *path, const char *mode) {\n"
            "  if (!f || !path || !mode) return 0;\n"
            "  int rd = 0, wr = 0, ap = 0, plus = 0;\n"
            "  if (mode[0] == 'r') rd = 1;\n"
            "  else if (mode[0] == 'w') wr = 1;\n"
            "  else if (mode[0] == 'a') ap = 1;\n"
            "  else return 0;\n"
            "  for (const char *m = mode + 1; *m; m++) {\n"
            "    if (*m == '+') plus = 1;\n"
            "    else if (*m == 'b' || *m == 't') { }\n"
            "    else return 0;\n"
            "  }\n"
            "  _sgcc_file_clear(f);\n"
            "  f->buf = (char *)malloc(4096);\n"
            "  if (!f->buf) return 0;\n"
            "  f->cap = 4096;\n"
            "  f->bufmode = _IOFBF;\n"
            "  size_t pl = strlen(path);\n"
            "  if (pl >= sizeof f->path) pl = sizeof f->path - 1;\n"
            "  memcpy(f->path, path, pl);\n"
            "  f->path[pl] = 0;\n"
            "  if (rd) {\n"
            "    if (_sgcc_file_load(f) != 0) {\n"
            "      _sgcc_file_clear(f);\n"
            "      return 0;\n"
            "    }\n"
            "    f->pos = 0;\n"
            "    f->mode = _SGCC_F_READ | (plus ? _SGCC_F_WRITE : 0);\n"
            "  } else if (wr) {\n"
            "    f->len = 0;\n"
            "    f->pos = 0;\n"
            "    f->dirty = 1;\n"
            "    f->mode = _SGCC_F_WRITE | (plus ? _SGCC_F_READ : 0);\n"
            "  } else {\n"
            "    int r = _sgcc_file_load(f);\n"
            "    if (r > 0) {\n"
            "      _sgcc_file_clear(f);\n"
            "      return 0;\n"
            "    }\n"
            "    if (r < 0) f->len = 0;\n"
            "    f->pos = f->len;\n"
            "    f->dirty = 1;\n"
            "    f->mode = _SGCC_F_WRITE | _SGCC_F_APPEND | (plus ? _SGCC_F_READ : 0);\n"
            "  }\n"
            "  return 1;\n"
            "}\n"
            "static FILE *fopen(const char *path, const char *mode) {\n"
            "  FILE *f = (FILE *)malloc(sizeof(FILE));\n"
            "  if (!f) return NULL;\n"
            "  memset(f, 0, sizeof(FILE));\n"
            "  if (!_sgcc_file_open(f, path, mode)) { free(f); return NULL; }\n"
            "  return f;\n"
            "}\n"
            "static int fflush(FILE *f) {\n"
            "  if (!f) return 0;\n"
            "  if (_sgcc_is_console_out(f)) return 0;\n"
            "  if (!f->buf || !(f->mode & _SGCC_F_WRITE)) return 0;\n"
            "  if (!f->dirty) return 0;\n"
            "  if (__sgx_write_file(f->path, f->buf, (unsigned int)f->len) != 0) {\n"
            "    f->err = 1;\n"
            "    return EOF;\n"
            "  }\n"
            "  f->dirty = 0;\n"
            "  return 0;\n"
            "}\n"
            "static int fclose(FILE *f) {\n"
            "  if (!f) return EOF;\n"
            "  int rc = 0;\n"
            "  if (f == &_sgcc_stdin || f == &_sgcc_stdout || f == &_sgcc_stderr) {\n"
            "    if (!_sgcc_is_console_out(f) && !_sgcc_is_console_in(f)) {\n"
            "      if (fflush(f) == EOF) rc = EOF;\n"
            "      _sgcc_file_clear(f);\n"
            "    }\n"
            "    return rc;\n"
            "  }\n"
            "  if (f->buf) {\n"
            "    if ((f->mode & _SGCC_F_WRITE) && fflush(f) == EOF) rc = EOF;\n"
            "    if (f->tmpfile) remove(f->path);\n"
            "    free(f->buf);\n"
            "    f->buf = NULL;\n"
            "  }\n"
            "  free(f);\n"
            "  return rc;\n"
            "}\n"
            "static FILE *freopen(const char *path, const char *mode, FILE *f) {\n"
            "  if (!f || !path || !mode) return NULL;\n"
            "  if (!_sgcc_file_open(f, path, mode)) return NULL;\n"
            "  return f;\n"
            "}\n"
            "static int fputc(int c, FILE *f) {\n"
            "  if (!f) return EOF;\n"
            "  if (_sgcc_is_console_in(f)) return EOF;\n"
            "  if (_sgcc_is_console_out(f)) {\n"
            "    putchar((unsigned char)c);\n"
            "    return (unsigned char)c;\n"
            "  }\n"
            "  if (!(f->mode & _SGCC_F_WRITE)) { f->err = 1; return EOF; }\n"
            "  if (f->mode & _SGCC_F_APPEND) f->pos = f->len;\n"
            "  if (f->pos < 0 || !_sgcc_file_room(f, (long)f->pos + 1L)) { f->err = 1; return EOF; }\n"
            "  f->buf[f->pos++] = (char)c;\n"
            "  if (f->pos > f->len) f->len = f->pos;\n"
            "  f->dirty = 1;\n"
            "  if (f->bufmode == _IONBF || (f->bufmode == _IOLBF && c == '\\n')) {\n"
            "    if (fflush(f) == EOF) return EOF;\n"
            "  }\n"
            "  return (unsigned char)c;\n"
            "}\n"
            "static int fgetc(FILE *f) {\n"
            "  if (!f) return EOF;\n"
            "  if (_sgcc_is_console_in(f)) {\n"
            "    if (f->unget_n > 0) return f->unget_buf[--f->unget_n];\n"
            "    return EOF;\n"
            "  }\n"
            "  if (f->unget_n > 0) { f->eof = 0; return f->unget_buf[--f->unget_n]; }\n"
            "  if (!(f->mode & _SGCC_F_READ)) { f->err = 1; return EOF; }\n"
            "  if (f->pos < 0) f->pos = 0;\n"
            "  if (f->pos >= f->len) { f->eof = 1; return EOF; }\n"
            "  return (unsigned char)f->buf[f->pos++];\n"
            "}\n"
            "static int ungetc(int c, FILE *f) {\n"
            "  if (!f || c == EOF) return EOF;\n"
            "  if (f->unget_n >= _SGCC_UBUF) return EOF;\n"
            "  f->unget_buf[f->unget_n++] = (unsigned char)c;\n"
            "  f->eof = 0;\n"
            "  return (unsigned char)c;\n"
            "}\n"
            "static int fgetc(FILE *f);\n"
            "static int getc(FILE *f) { return fgetc(f); }\n"
            "static int fputc(int c, FILE *f);\n"
            "static int putc(int c, FILE *f) { return fputc(c, f); }\n"
            "static int getchar(void) { return fgetc(stdin); }\n"
            "static char *fgets(char *s, int n, FILE *f) {\n"
            "  if (!s || n <= 0 || !f) return NULL;\n"
            "  int i = 0;\n"
            "  while (i < n - 1) {\n"
            "    int c = fgetc(f);\n"
            "    if (c == EOF) break;\n"
            "    s[i++] = (char)c;\n"
            "    if (c == '\\n') break;\n"
            "  }\n"
            "  if (i == 0) return NULL;\n"
            "  s[i] = 0;\n"
            "  return s;\n"
            "}\n"
            "static char *gets(char *s) {\n"
            "  if (!s) return NULL;\n"
            "  int i = 0, c = EOF;\n"
            "  while ((c = fgetc(stdin)) != EOF) {\n"
            "    if (c == '\\n') break;\n"
            "    s[i++] = (char)c;\n"
            "  }\n"
            "  if (c == EOF && i == 0) return NULL;\n"
            "  s[i] = 0;\n"
            "  return s;\n"
            "}\n"
            "static int fputs(const char *s, FILE *f) {\n"
            "  if (!s || !f) return EOF;\n"
            "  while (*s) {\n"
            "    if (fputc((unsigned char)*s++, f) == EOF) return EOF;\n"
            "  }\n"
            "  return 0;\n"
            "}\n"
            "static size_t fread(void *ptr, size_t size, size_t nm, FILE *f) {\n"
            "  if (!ptr || size == 0 || nm == 0 || !f) return 0;\n"
            "  unsigned char *d = (unsigned char *)ptr;\n"
            "  size_t i;\n"
            "  for (i = 0; i < nm; i++) {\n"
            "    size_t j;\n"
            "    for (j = 0; j < size; j++) {\n"
            "      int c = fgetc(f);\n"
            "      if (c == EOF) return i;\n"
            "      d[i * size + j] = (unsigned char)c;\n"
            "    }\n"
            "  }\n"
            "  return nm;\n"
            "}\n"
            "static size_t fwrite(const void *ptr, size_t size, size_t nm, FILE *f) {\n"
            "  if (!ptr || size == 0 || nm == 0 || !f) return 0;\n"
            "  const unsigned char *s = (const unsigned char *)ptr;\n"
            "  size_t i;\n"
            "  for (i = 0; i < nm; i++) {\n"
            "    size_t j;\n"
            "    for (j = 0; j < size; j++) {\n"
            "      if (fputc((int)s[i * size + j], f) == EOF) return i;\n"
            "    }\n"
            "  }\n"
            "  return nm;\n"
            "}\n"
            "static int fseek(FILE *f, long off, int whence) {\n"
            "  if (!f) return -1;\n"
            "  if (_sgcc_is_console_in(f) || _sgcc_is_console_out(f)) return -1;\n"
            "  long np;\n"
            "  if (whence == SEEK_SET) np = off;\n"
            "  else if (whence == SEEK_CUR) np = (long)f->pos + off;\n"
            "  else if (whence == SEEK_END) np = (long)f->len + off;\n"
            "  else return -1;\n"
            "  if (np < 0) return -1;\n"
            "  if (sizeof(int) == 2 && np > 32766L) return -1;\n"
            "  if (np > (long)f->len && (f->mode & _SGCC_F_WRITE) && !_sgcc_file_room(f, np)) return -1;\n"
            "  f->pos = (int)np;\n"
            "  f->eof = 0;\n"
            "  f->unget_n = 0;\n"
            "  if ((f->mode & _SGCC_F_WRITE) && np > (long)f->len) {\n"
            "    memset(f->buf + f->len, 0, (size_t)(np - (long)f->len));\n"
            "    f->len = (int)np;\n"
            "    f->dirty = 1;\n"
            "  }\n"
            "  return 0;\n"
            "}\n"
            "static long ftell(FILE *f) {\n"
            "  if (!f) return -1L;\n"
            "  return (long)f->pos;\n"
            "}\n"
            "static void rewind(FILE *f) {\n"
            "  if (!f) return;\n"
            "  (void)fseek(f, 0L, SEEK_SET);\n"
            "  f->err = 0;\n"
            "  f->eof = 0;\n"
            "}\n"
            "static int fgetpos(FILE *f, fpos_t *p) {\n"
            "  if (!f || !p) return -1;\n"
            "  long v = ftell(f);\n"
            "  if (v < 0) return -1;\n"
            "  *p = (fpos_t)v;\n"
            "  return 0;\n"
            "}\n"
            "static int fsetpos(FILE *f, const fpos_t *p) {\n"
            "  if (!f || !p) return -1;\n"
            "  return fseek(f, (long)*p, SEEK_SET);\n"
            "}\n"
            "static void clearerr(FILE *f) { if (f) { f->eof = 0; f->err = 0; } }\n"
            "static int feof(FILE *f) { return f ? f->eof : 0; }\n"
            "static int ferror(FILE *f) { return f ? f->err : 0; }\n"
            "static void perror(const char *s) {\n"
            "  if (s && *s) { fputs(s, stderr); fputs(\": \", stderr); }\n"
            "  fputs(strerror(errno), stderr);\n"
            "  fputc('\\n', stderr);\n"
            "}\n"
            "static void setbuf(FILE *f, char *buf) {\n"
            "  (void)buf;\n"
            "  if (!f) return;\n"
            "  f->bufmode = _IOFBF;\n"
            "}\n"
            "static int setvbuf(FILE *f, char *buf, int mode, size_t size) {\n"
            "  (void)buf; (void)size;\n"
            "  if (!f) return -1;\n"
            "  if (mode != _IOFBF && mode != _IOLBF && mode != _IONBF) return -1;\n"
            "  f->bufmode = mode;\n"
            "  return 0;\n"
            "}\n"
            "static char *tmpnam(char *s) {\n"
            "  static char buf[L_tmpnam];\n"
            "  static int seq = 0;\n"
            "  seq++;\n"
            "  snprintf(buf, sizeof buf, \"sgcc_tmp_%d\", seq);\n"
            "  if (s) { strcpy(s, buf); return s; }\n"
            "  return buf;\n"
            "}\n"
            "static FILE *tmpfile(void) {\n"
            "  char nm[L_tmpnam];\n"
            "  if (!tmpnam(nm)) return NULL;\n"
            "  FILE *f = fopen(nm, \"w+\");\n"
            "  if (f) f->tmpfile = 1;\n"
            "  return f;\n"
            "}\n"
            "static int vsprintf(char *buf, const char *fmt, va_list ap) {\n"
            "  return vsnprintf(buf, (size_t)65535, fmt, ap);\n"
            "}\n"
            "static int snprintf(char *buf, size_t n, const char *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vsnprintf(buf, n, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int sprintf(char *buf, const char *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vsnprintf(buf, (size_t)65535, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int vfprintf(FILE *f, const char *fmt, va_list ap) {\n"
            "  if (!f || !fmt) return -1;\n"
            "  char tmp[256];\n"
            "  char *buf = tmp;\n"
            "  int cap = (int)sizeof tmp;\n"
            "  va_list ap2;\n"
            "  va_copy(ap2, ap);\n"
            "  int n = vsnprintf(tmp, sizeof tmp, fmt, ap2);\n"
            "  va_end(ap2);\n"
            "  if (n < 0) return -1;\n"
            "  if (n >= (int)sizeof tmp) {\n"
            "    buf = (char *)malloc((size_t)n + 1);\n"
            "    if (!buf) return -1;\n"
            "    va_list ap3;\n"
            "    va_copy(ap3, ap);\n"
            "    vsnprintf(buf, (size_t)n + 1, fmt, ap3);\n"
            "    va_end(ap3);\n"
            "    cap = n + 1;\n"
            "  }\n"
            "  size_t w = fwrite(buf, 1, (size_t)n, f);\n"
            "  if (buf != tmp) free(buf);\n"
            "  (void)cap;\n"
            "  return (w == (size_t)n) ? n : -1;\n"
            "}\n"
            "static int vprintf(const char *fmt, va_list ap) {\n"
            "  return vfprintf(stdout, fmt, ap);\n"
            "}\n"
            "static int fprintf(FILE *f, const char *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfprintf(f, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int printf(const char *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfprintf(stdout, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "\n"
            "typedef struct {\n"
            "  FILE *f;\n"
            "  const char *s;\n"
            "  int pos;\n"
            "  int consumed;\n"
            "  int eof;\n"
            "} _sgcc_scan_t;\n"
            "\n"
            "static int _sgcc_scan_get(_sgcc_scan_t *in) {\n"
            "  int c;\n"
            "  if (in->f) {\n"
            "    c = fgetc(in->f);\n"
            "    if (c == EOF) { in->eof = 1; return EOF; }\n"
            "    in->consumed++;\n"
            "    return c;\n"
            "  }\n"
            "  if (in->s) {\n"
            "    unsigned char ch = (unsigned char)in->s[in->pos];\n"
            "    if (ch == 0) { in->eof = 1; return EOF; }\n"
            "    in->pos++;\n"
            "    in->consumed++;\n"
            "    return (int)ch;\n"
            "  }\n"
            "  return EOF;\n"
            "}\n"
            "static void _sgcc_scan_unget(_sgcc_scan_t *in, int c) {\n"
            "  if (c == EOF) return;\n"
            "  in->eof = 0;\n"
            "  in->consumed--;\n"
            "  if (in->f) ungetc(c, in->f);\n"
            "  else if (in->s && in->pos > 0) in->pos--;\n"
            "}\n"
            "static int _sgcc_scan_space(int c) {\n"
            "  return c == ' ' || c == '\\t' || c == '\\n' || c == '\\r' || c == '\\f' || c == '\\v';\n"
            "}\n"
            "static int _sgcc_scan_skipws(_sgcc_scan_t *in) {\n"
            "  int c;\n"
            "  for (;;) {\n"
            "    c = _sgcc_scan_get(in);\n"
            "    if (c == EOF) return EOF;\n"
            "    if (!_sgcc_scan_space(c)) { _sgcc_scan_unget(in, c); return 0; }\n"
            "  }\n"
            "}\n"
            "static int _sgcc_scan_hex(int c) {\n"
            "  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');\n"
            "}\n"
            "static int _sgcc_scan_utf8_read(_sgcc_scan_t *in) {\n"
            "  int b0 = _sgcc_scan_get(in);\n"
            "  if (b0 == EOF) return -1;\n"
            "  if (b0 < 0x80) return b0;\n"
            "  int need = 0, val = 0;\n"
            "  if ((b0 & 0xE0) == 0xC0) { need = 1; val = b0 & 0x1F; }\n"
            "  else if ((b0 & 0xF0) == 0xE0) { need = 2; val = b0 & 0x0F; }\n"
            "  else if ((b0 & 0xF8) == 0xF0) { need = 3; val = b0 & 0x07; }\n"
            "  else return -2;\n"
            "  int i;\n"
            "  for (i = 0; i < need; i++) {\n"
            "    int b = _sgcc_scan_get(in);\n"
            "    if (b == EOF) return -2;\n"
            "    if ((b & 0xC0) != 0x80) { _sgcc_scan_unget(in, b); return -2; }\n"
            "    val = (val << 6) | (b & 0x3F);\n"
            "  }\n"
            "  return val;\n"
            "}\n"
            "static int _sgcc_scan_assign_int(void *p, int lmod, long long v, unsigned long long uv, int uns) {\n"
            "  if (!p) return 0;\n"
            "  if (lmod == 1) { if (uns) *(unsigned char *)p = (unsigned char)uv; else *(signed char *)p = (signed char)v; }\n"
            "  else if (lmod == 2) { if (uns) *(unsigned short *)p = (unsigned short)uv; else *(short *)p = (short)v; }\n"
            "  else if (lmod == 3) { if (uns) *(unsigned long *)p = (unsigned long)uv; else *(long *)p = (long)v; }\n"
            "  else if (lmod == 4) { if (uns) *(unsigned long long *)p = uv; else *(long long *)p = v; }\n"
            "  else if (lmod == 5) { if (uns) *(unsigned long long *)p = uv; else *(long long *)p = v; }\n"
            "  else if (lmod == 6) { if (uns) *(size_t *)p = (size_t)uv; else *(ptrdiff_t *)p = (ptrdiff_t)v; }\n"
            "  else { if (uns) *(unsigned int *)p = (unsigned int)uv; else *(int *)p = (int)v; }\n"
            "  return 1;\n"
            "}\n"
            "static int _sgcc_scan_n_assign(void *p, int lmod, int n) {\n"
            "  if (!p) return 0;\n"
            "  if (lmod == 1) *(signed char *)p = (signed char)n;\n"
            "  else if (lmod == 2) *(short *)p = (short)n;\n"
            "  else if (lmod == 3) *(long *)p = (long)n;\n"
            "  else if (lmod == 4 || lmod == 5) *(long long *)p = (long long)n;\n"
            "  else if (lmod == 6) *(size_t *)p = (size_t)n;\n"
            "  else *(int *)p = n;\n"
            "  return 1;\n"
            "}\n"
            "static int _sgcc_vscan(_sgcc_scan_t *in, const char *fmt, va_list ap) {\n"
            "  int assigned = 0;\n"
            "  int input_fail = 0;\n"
            "  const char *f = fmt;\n"
            "  while (*f && !input_fail) {\n"
            "    if (_sgcc_scan_space((unsigned char)*f)) {\n"
            "      while (_sgcc_scan_space((unsigned char)*f)) f++;\n"
            "      if (_sgcc_scan_skipws(in) == EOF) { input_fail = 1; break; }\n"
            "      continue;\n"
            "    }\n"
            "    if (*f != '%') {\n"
            "      int c = _sgcc_scan_get(in);\n"
            "      if (c == EOF) { input_fail = 1; break; }\n"
            "      if (c != (unsigned char)*f) { _sgcc_scan_unget(in, c); break; }\n"
            "      f++;\n"
            "      continue;\n"
            "    }\n"
            "    f++;\n"
            "    if (*f == '%') {\n"
            "      int c = _sgcc_scan_get(in);\n"
            "      if (c == EOF) { input_fail = 1; break; }\n"
            "      if (c != '%') { _sgcc_scan_unget(in, c); break; }\n"
            "      f++;\n"
            "      continue;\n"
            "    }\n"
            "    int suppress = 0;\n"
            "    if (*f == '*') { suppress = 1; f++; }\n"
            "    int width = -1;\n"
            "    if (*f >= '0' && *f <= '9') {\n"
            "      width = 0;\n"
            "      while (*f >= '0' && *f <= '9') { width = width * 10 + (*f - '0'); if (width > 65535) width = 65535; f++; }\n"
            "    }\n"
            "    int lmod = 0;\n"
            "    if (*f == 'h') { f++; if (*f == 'h') { lmod = 1; f++; } else lmod = 2; }\n"
            "    else if (*f == 'l') { f++; if (*f == 'l') { lmod = 4; f++; } else lmod = 3; }\n"
            "    else if (*f == 'j') { lmod = 5; f++; }\n"
            "    else if (*f == 'z' || *f == 't') { lmod = 6; f++; }\n"
            "    else if (*f == 'L') { lmod = 7; f++; }\n"
            "    char conv = *f;\n"
            "    if (!conv) break;\n"
            "    f++;\n"
            "    if (conv == 'n') {\n"
            "      if (!suppress) {\n"
            "        void *p = va_arg(ap, void *);\n"
            "        _sgcc_scan_n_assign(p, lmod, in->consumed);\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv != 'c' && conv != '[' && _sgcc_scan_skipws(in) == EOF) {\n"
            "      input_fail = 1;\n"
            "      break;\n"
            "    }\n"
            "    if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X' || conv == 'p') {\n"
            "      int base = 10;\n"
            "      if (conv == 'd' || conv == 'u') base = 10;\n"
            "      else if (conv == 'o') base = 8;\n"
            "      else if (conv == 'x' || conv == 'X' || conv == 'p') base = 16;\n"
            "      else base = 0;\n"
            "      char tok[128];\n"
            "      int n = 0;\n"
            "      int lim = (width < 0) ? 127 : (width < 127 ? width : 127);\n"
            "      for (;;) {\n"
            "        if (n >= lim) break;\n"
            "        int c = _sgcc_scan_get(in);\n"
            "        if (c == EOF) break;\n"
            "        int ok = 0;\n"
            "        if (c >= '0' && c <= '9') ok = 1;\n"
            "        else if (n == 0 && (c == '+' || c == '-')) ok = 1;\n"
            "        else if (base == 16 || base == 0) {\n"
            "          if (_sgcc_scan_hex(c) || c == 'x' || c == 'X') ok = 1;\n"
            "        }\n"
            "        if (!ok) { _sgcc_scan_unget(in, c); break; }\n"
            "        tok[n++] = (char)c;\n"
            "      }\n"
            "      tok[n] = 0;\n"
            "      if (n == 0) {\n"
            "        if (in->eof) input_fail = 1;\n"
            "        break;\n"
            "      }\n"
            "      char *end = tok;\n"
            "      long long v = 0;\n"
            "      unsigned long long uv = 0;\n"
            "      int uns = (conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X' || conv == 'p');\n"
            "      if (conv == 'p') uv = strtoull(tok, &end, 16);\n"
            "      else if (uns) uv = strtoull(tok, &end, base);\n"
            "      else v = strtoll(tok, &end, base);\n"
            "      int used = (int)(end - tok);\n"
            "      int k;\n"
            "      for (k = n - 1; k >= used; k--) _sgcc_scan_unget(in, (unsigned char)tok[k]);\n"
            "      if (used == 0) break;\n"
            "      if (!suppress) {\n"
            "        if (conv == 'p') {\n"
            "          void *p = va_arg(ap, void *);\n"
            "          if (p) *(void **)p = (void *)(size_t)uv;\n"
            "        } else {\n"
            "          void *p = va_arg(ap, void *);\n"
            "          _sgcc_scan_assign_int(p, lmod, v, uv, uns);\n"
            "        }\n"
            "        assigned++;\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == 'f' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {\n"
            "      char tok[128];\n"
            "      int n = 0;\n"
            "      int lim = (width < 0) ? 127 : (width < 127 ? width : 127);\n"
            "      for (;;) {\n"
            "        if (n >= lim) break;\n"
            "        int c = _sgcc_scan_get(in);\n"
            "        if (c == EOF) break;\n"
            "        int ok = (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.' ||\n"
            "                 c == 'e' || c == 'E' || c == 'p' || c == 'P' ||\n"
            "                 c == 'x' || c == 'X' || _sgcc_scan_hex(c) ||\n"
            "                 c == 'i' || c == 'I' || c == 'n' || c == 'N' || c == 'a' || c == 'A';\n"
            "        if (!ok) { _sgcc_scan_unget(in, c); break; }\n"
            "        if (n == 0 && (c == 'i' || c == 'I' || c == 'n' || c == 'N' || c == 'a' || c == 'A')) {\n"
            "          /* nan/inf prefixes and hex digits both start with letters; allow */\n"
            "        }\n"
            "        tok[n++] = (char)c;\n"
            "      }\n"
            "      tok[n] = 0;\n"
            "      if (n == 0) {\n"
            "        if (in->eof) input_fail = 1;\n"
            "        break;\n"
            "      }\n"
            "      char *end = tok;\n"
            "      double v = strtod(tok, &end);\n"
            "      int used = (int)(end - tok);\n"
            "      int k;\n"
            "      for (k = n - 1; k >= used; k--) _sgcc_scan_unget(in, (unsigned char)tok[k]);\n"
            "      if (used == 0) break;\n"
            "      if (!suppress) {\n"
            "        void *p = va_arg(ap, void *);\n"
            "        if (p) {\n"
            "          if (lmod == 7) *(long double *)p = (long double)v;\n"
            "          else if (lmod == 3) *(double *)p = v;\n"
            "          else *(float *)p = (float)v;\n"
            "        }\n"
            "        assigned++;\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == 'c') {\n"
            "      int cnt = (width < 0) ? 1 : width;\n"
            "      if (lmod == 3) {\n"
            "        wchar_t *p = suppress ? NULL : (wchar_t *)va_arg(ap, void *);\n"
            "        int i;\n"
            "        for (i = 0; i < cnt; i++) {\n"
            "          int c = _sgcc_scan_utf8_read(in);\n"
            "          if (c < 0) {\n"
            "            if (i == 0) input_fail = 1;\n"
            "            break;\n"
            "          }\n"
            "          if (p) p[i] = (wchar_t)c;\n"
            "        }\n"
            "        if (input_fail) break;\n"
            "        if (!suppress) assigned++;\n"
            "      } else {\n"
            "        char *p = suppress ? NULL : (char *)va_arg(ap, void *);\n"
            "        int i;\n"
            "        for (i = 0; i < cnt; i++) {\n"
            "          int c = _sgcc_scan_get(in);\n"
            "          if (c == EOF) {\n"
            "            if (i == 0) input_fail = 1;\n"
            "            break;\n"
            "          }\n"
            "          if (p) p[i] = (char)c;\n"
            "        }\n"
            "        if (input_fail) break;\n"
            "        if (!suppress && cnt > 0) assigned++;\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == 's') {\n"
            "      if (lmod == 3) {\n"
            "        wchar_t *p = suppress ? NULL : (wchar_t *)va_arg(ap, void *);\n"
            "        int cnt = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          int c = _sgcc_scan_get(in);\n"
            "          if (c == EOF) break;\n"
            "          if (c < 0x80) {\n"
            "            if (_sgcc_scan_space(c)) { _sgcc_scan_unget(in, c); break; }\n"
            "            if (p) p[cnt] = (wchar_t)c;\n"
            "            cnt++;\n"
            "          } else {\n"
            "            _sgcc_scan_unget(in, c);\n"
            "            int u = _sgcc_scan_utf8_read(in);\n"
            "            if (u < 0) break;\n"
            "            if (p) p[cnt] = (wchar_t)u;\n"
            "            cnt++;\n"
            "          }\n"
            "        }\n"
            "        if (cnt == 0) { if (in->eof) input_fail = 1; break; }\n"
            "        if (!suppress) { p[cnt] = 0; assigned++; }\n"
            "      } else {\n"
            "        char *p = suppress ? NULL : (char *)va_arg(ap, void *);\n"
            "        int cnt = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          int c = _sgcc_scan_get(in);\n"
            "          if (c == EOF) break;\n"
            "          if (_sgcc_scan_space(c)) { _sgcc_scan_unget(in, c); break; }\n"
            "          if (p) p[cnt] = (char)c;\n"
            "          cnt++;\n"
            "        }\n"
            "        if (cnt == 0) { if (in->eof) input_fail = 1; break; }\n"
            "        if (!suppress) { p[cnt] = 0; assigned++; }\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == '[') {\n"
            "      unsigned char set[256];\n"
            "      memset(set, 0, sizeof set);\n"
            "      int inv = 0;\n"
            "      if (*f == '^') { inv = 1; f++; }\n"
            "      if (*f == ']') { set[(unsigned char)']'] = 1; f++; }\n"
            "      while (*f && *f != ']') {\n"
            "        if (f[1] == '-' && f[2] && f[2] != ']') {\n"
            "          unsigned char a = (unsigned char)f[0], b = (unsigned char)f[2];\n"
            "          int ci;\n"
            "          for (ci = a; ci <= b; ci++) set[ci] = 1;\n"
            "          f += 3;\n"
            "        } else {\n"
            "          set[(unsigned char)*f] = 1;\n"
            "          f++;\n"
            "        }\n"
            "      }\n"
            "      if (*f == ']') f++;\n"
            "      if (lmod == 3) {\n"
            "        wchar_t *p = suppress ? NULL : (wchar_t *)va_arg(ap, void *);\n"
            "        int cnt = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          int c = _sgcc_scan_get(in);\n"
            "          if (c == EOF) break;\n"
            "          if (c < 0x80) {\n"
            "            int in_set = set[(unsigned char)c] != 0;\n"
            "            if (inv) in_set = !in_set;\n"
            "            if (!in_set) { _sgcc_scan_unget(in, c); break; }\n"
            "            if (p) p[cnt] = (wchar_t)c;\n"
            "            cnt++;\n"
            "          } else {\n"
            "            _sgcc_scan_unget(in, c);\n"
            "            int u = _sgcc_scan_utf8_read(in);\n"
            "            if (u < 0) break;\n"
            "            if (p) p[cnt] = (wchar_t)u;\n"
            "            cnt++;\n"
            "          }\n"
            "        }\n"
            "        if (cnt == 0) { if (in->eof) input_fail = 1; break; }\n"
            "        if (!suppress) { p[cnt] = 0; assigned++; }\n"
            "      } else {\n"
            "        char *p = suppress ? NULL : (char *)va_arg(ap, void *);\n"
            "        int cnt = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          int c = _sgcc_scan_get(in);\n"
            "          if (c == EOF) break;\n"
            "          int in_set = set[(unsigned char)c] != 0;\n"
            "          if (inv) in_set = !in_set;\n"
            "          if (!in_set) { _sgcc_scan_unget(in, c); break; }\n"
            "          if (p) p[cnt] = (char)c;\n"
            "          cnt++;\n"
            "        }\n"
            "        if (cnt == 0) { if (in->eof) input_fail = 1; break; }\n"
            "        if (!suppress) { p[cnt] = 0; assigned++; }\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    break;\n"
            "  }\n"
            "  if (assigned > 0) return assigned;\n"
            "  if (input_fail) return EOF;\n"
            "  return 0;\n"
            "}\n"
            "static int vsscanf(const char *s, const char *fmt, va_list ap) {\n"
            "  _sgcc_scan_t in;\n"
            "  in.f = NULL;\n"
            "  in.s = s;\n"
            "  in.pos = 0;\n"
            "  in.consumed = 0;\n"
            "  in.eof = 0;\n"
            "  return _sgcc_vscan(&in, fmt, ap);\n"
            "}\n"
            "static int vfscanf(FILE *f, const char *fmt, va_list ap) {\n"
            "  _sgcc_scan_t in;\n"
            "  in.f = f;\n"
            "  in.s = NULL;\n"
            "  in.pos = 0;\n"
            "  in.consumed = 0;\n"
            "  in.eof = 0;\n"
            "  return _sgcc_vscan(&in, fmt, ap);\n"
            "}\n"
            "static int sscanf(const char *s, const char *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vsscanf(s, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int fscanf(FILE *f, const char *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfscanf(f, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int vscanf(const char *fmt, va_list ap) {\n"
            "  return vfscanf(stdin, fmt, ap);\n"
            "}\n"
            "static int scanf(const char *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfscanf(stdin, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "stdlib.h") == 0) {
        return
            "#ifndef _SGCC_STDLIB_H\n"
            "#define _SGCC_STDLIB_H\n"
            "#ifndef NULL\n"
            "#define NULL ((void *)0)\n"
            "#endif\n"
            "#include <errno.h>\n"
            "#define EXIT_SUCCESS 0\n"
            "#define EXIT_FAILURE 1\n"
            "#define RAND_MAX 32767\n"
            "#define MB_CUR_MAX 4\n"
            "typedef unsigned int size_t;\n"
            "#ifndef _SGCC_WCHAR_T_DEFINED\n"
            "#define _SGCC_WCHAR_T_DEFINED\n"
            "typedef int wchar_t;\n"
            "#endif\n"
            "typedef struct { int quot; int rem; } div_t;\n"
            "typedef struct { long quot; long rem; } ldiv_t;\n"
            "typedef struct { long long quot; long long rem; } lldiv_t;\n"
            "void *malloc(size_t n);\n"
            "void *calloc(size_t nm, size_t sz);\n"
            "void *realloc(void *p, size_t n);\n"
            "void free(void *p);\n"
            "void exit(int code);\n"
            "void abort(void);\n"
            "static void _Exit(int code) { exit(code); }\n"
            "void *memcpy(void *dst, const void *src, size_t n);\n"
            "static int _sgcc_atexit_n;\n"
            "static void (*_sgcc_atexit_fn[32])(void);\n"
            "static int atexit(void (*fn)(void)) {\n"
            "  if (!fn || _sgcc_atexit_n >= 32) return -1;\n"
            "  _sgcc_atexit_fn[_sgcc_atexit_n++] = fn;\n"
            "  return 0;\n"
            "}\n"
            "static void _sgcc_run_atexit(void) {\n"
            "  while (_sgcc_atexit_n > 0) {\n"
            "    void (*fn)(void) = _sgcc_atexit_fn[--_sgcc_atexit_n];\n"
            "    if (fn) fn();\n"
            "  }\n"
            "}\n"
            "static int abs(int x) { return x < 0 ? -x : x; }\n"
            "static long labs(long x) { return x < 0 ? -x : x; }\n"
            "static long long llabs(long long x) { return x < 0 ? -x : x; }\n"
            "static div_t div(int x, int y) {\n"
            "  div_t r;\n"
            "  r.quot = x / y;\n"
            "  r.rem = x % y;\n"
            "  return r;\n"
            "}\n"
            "static ldiv_t ldiv(long x, long y) {\n"
            "  ldiv_t r;\n"
            "  r.quot = x / y;\n"
            "  r.rem = x % y;\n"
            "  return r;\n"
            "}\n"
            "static lldiv_t lldiv(long long x, long long y) {\n"
            "  lldiv_t r;\n"
            "  r.quot = x / y;\n"
            "  r.rem = x % y;\n"
            "  return r;\n"
            "}\n"
            "static unsigned int _sgcc_rand_state = 1;\n"
            "static void srand(unsigned int s) { _sgcc_rand_state = s ? s : 1; }\n"
            "static int rand(void) {\n"
            "  _sgcc_rand_state = _sgcc_rand_state * 1103515245u + 12345u;\n"
            "  return (int)((_sgcc_rand_state >> 16) & 32767u);\n"
            "}\n"
            "static int _sgcc_digit_val(int c) {\n"
            "  if (c >= '0' && c <= '9') return c - '0';\n"
            "  if (c >= 'a' && c <= 'z') return c - 'a' + 10;\n"
            "  if (c >= 'A' && c <= 'Z') return c - 'A' + 10;\n"
            "  return -1;\n"
            "}\n"
            "static unsigned long long _sgcc_parse_ull(const char *s, char **endp,\n"
            "                                          int base, int *neg_out,\n"
            "                                          int *overflow) {\n"
            "  const char *p = s;\n"
            "  int neg = 0;\n"
            "  int any = 0;\n"
            "  int ov = 0;\n"
            "  unsigned long long v = 0;\n"
            "  if (base < 0 || base == 1 || base > 36) {\n"
            "    if (endp) *endp = (char *)s;\n"
            "    *neg_out = 0;\n"
            "    *overflow = 1;\n"
            "    errno = EINVAL;\n"
            "    return 0;\n"
            "  }\n"
            "  while (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r' ||\n"
            "         *p == '\\v' || *p == '\\f') p++;\n"
            "  if (*p == '-') { neg = 1; p++; } else if (*p == '+') p++;\n"
            "  if (base == 0) {\n"
            "    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {\n"
            "      base = 16;\n"
            "      p += 2;\n"
            "    } else if (p[0] == '0') {\n"
            "      base = 8;\n"
            "    } else {\n"
            "      base = 10;\n"
            "    }\n"
            "  } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {\n"
            "    p += 2;\n"
            "  }\n"
            "  for (;;) {\n"
            "    int d = _sgcc_digit_val((unsigned char)*p);\n"
            "    if (d < 0 || d >= base) break;\n"
            "    any = 1;\n"
            "    if (!ov) {\n"
            "      if (v > (18446744073709551615ULL - (unsigned long long)d) /\n"
            "              (unsigned long long)base) {\n"
            "        ov = 1;\n"
            "        v = 18446744073709551615ULL;\n"
            "      } else {\n"
            "        v = v * (unsigned long long)base + (unsigned long long)d;\n"
            "      }\n"
            "    }\n"
            "    p++;\n"
            "  }\n"
            "  if (!any) {\n"
            "    if (endp) *endp = (char *)s;\n"
            "    *neg_out = 0;\n"
            "    *overflow = 0;\n"
            "    return 0;\n"
            "  }\n"
            "  if (endp) *endp = (char *)p;\n"
            "  *neg_out = neg;\n"
            "  *overflow = ov;\n"
            "  return v;\n"
            "}\n"
            "static long long strtoll(const char *s, char **endp, int base) {\n"
            "  int neg = 0, ov = 0;\n"
            "  unsigned long long v = _sgcc_parse_ull(s, endp, base, &neg, &ov);\n"
            "  const unsigned long long lim = 9223372036854775807ULL;\n"
            "  if (neg) {\n"
            "    if (ov || v > lim + 1ULL) {\n"
            "      errno = ERANGE;\n"
            "      return (-9223372036854775807LL - 1LL);\n"
            "    }\n"
            "    if (v == lim + 1ULL) return (-9223372036854775807LL - 1LL);\n"
            "    return -(long long)v;\n"
            "  }\n"
            "  if (ov || v > lim) {\n"
            "    errno = ERANGE;\n"
            "    return 9223372036854775807LL;\n"
            "  }\n"
            "  return (long long)v;\n"
            "}\n"
            "static unsigned long long strtoull(const char *s, char **endp, int base) {\n"
            "  int neg = 0, ov = 0;\n"
            "  unsigned long long v = _sgcc_parse_ull(s, endp, base, &neg, &ov);\n"
            "  if (ov) errno = ERANGE;\n"
            "  if (neg) return (unsigned long long)-(long long)v;\n"
            "  return v;\n"
            "}\n"
            "static long strtol(const char *s, char **endp, int base) {\n"
            "  long long v = strtoll(s, endp, base);\n"
            "  if (v > 2147483647LL) { errno = ERANGE; return 2147483647L; }\n"
            "  if (v < (-2147483647LL - 1LL)) {\n"
            "    errno = ERANGE; return (-2147483647L - 1L);\n"
            "  }\n"
            "  return (long)v;\n"
            "}\n"
            "static unsigned long strtoul(const char *s, char **endp, int base) {\n"
            "  int neg = 0, ov = 0;\n"
            "  unsigned long long v = _sgcc_parse_ull(s, endp, base, &neg, &ov);\n"
            "  if (ov || v > 4294967295ULL) { errno = ERANGE; return 4294967295UL; }\n"
            "  if (neg) return (unsigned long)-(long)v;\n"
            "  return (unsigned long)v;\n"
            "}\n"
            "static int atoi(const char *s) { return (int)strtol(s, NULL, 10); }\n"
            "static long atol(const char *s) { return strtol(s, NULL, 10); }\n"
            "static long long atoll(const char *s) { return strtoll(s, NULL, 10); }\n"
            "static double _sgcc_parse_double(const char *s, char **endp) {\n"
            "  const char *p = s;\n"
            "  int neg = 0, any = 0, exp_neg = 0;\n"
            "  double v = 0.0, frac = 0.1;\n"
            "  long expv = 0;\n"
            "  while (*p == ' ' || *p == '\\t' || *p == '\\n' || *p == '\\r' ||\n"
            "         *p == '\\v' || *p == '\\f') p++;\n"
            "  if (*p == '-') { neg = 1; p++; } else if (*p == '+') p++;\n"
            "  if ((p[0] == 'i' || p[0] == 'I') &&\n"
            "      (p[1] == 'n' || p[1] == 'N') &&\n"
            "      (p[2] == 'f' || p[2] == 'F')) {\n"
            "    p += 3;\n"
            "    if ((p[0] == 'i' || p[0] == 'I') &&\n"
            "        (p[1] == 'n' || p[1] == 'N') &&\n"
            "        (p[2] == 'i' || p[2] == 'I') &&\n"
            "        (p[3] == 't' || p[3] == 'T') &&\n"
            "        (p[4] == 'y' || p[4] == 'Y')) p += 5;\n"
            "    if (endp) *endp = (char *)p;\n"
            "    return neg ? -1.0 / 0.0 : 1.0 / 0.0;\n"
            "  }\n"
            "  if ((p[0] == 'n' || p[0] == 'N') &&\n"
            "      (p[1] == 'a' || p[1] == 'A') &&\n"
            "      (p[2] == 'n' || p[2] == 'N')) {\n"
            "    p += 3;\n"
            "    if (p[0] == '(') {\n"
            "      const char *q = p + 1;\n"
            "      while ((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'z') ||\n"
            "             (*q >= 'A' && *q <= 'Z') || *q == '_') q++;\n"
            "      if (*q == ')') p = q + 1;\n"
            "    }\n"
            "    if (endp) *endp = (char *)p;\n"
            "    return 0.0 / 0.0;\n"
            "  }\n"
            "  while (*p >= '0' && *p <= '9') { v = v * 10.0 + (double)(*p - '0'); p++; any = 1; }\n"
            "  if (*p == '.') {\n"
            "    p++;\n"
            "    while (*p >= '0' && *p <= '9') { v += (double)(*p - '0') * frac; frac *= 0.1; p++; any = 1; }\n"
            "  }\n"
            "  if (any && (*p == 'e' || *p == 'E')) {\n"
            "    const char *q = p + 1;\n"
            "    if (*q == '-') { exp_neg = 1; q++; } else if (*q == '+') q++;\n"
            "    if (*q >= '0' && *q <= '9') {\n"
            "      p = q;\n"
            "      while (*p >= '0' && *p <= '9') {\n"
            "        if (expv < 10000) expv = expv * 10 + (*p - '0');\n"
            "        p++;\n"
            "      }\n"
            "      if (exp_neg) expv = -expv;\n"
            "    }\n"
            "  }\n"
            "  if (!any) { if (endp) *endp = (char *)s; return 0.0; }\n"
            "  if (endp) *endp = (char *)p;\n"
            "  while (expv > 0) { v *= 10.0; expv--; }\n"
            "  while (expv < 0) { v *= 0.1; expv++; }\n"
            "  return neg ? -v : v;\n"
            "}\n"
            "static double strtod(const char *s, char **endp) {\n"
            "  double v = _sgcc_parse_double(s, endp);\n"
            "  if (v == (1.0 / 0.0) || v == (-1.0 / 0.0)) errno = ERANGE;\n"
            "  return v;\n"
            "}\n"
            "static float strtof(const char *s, char **endp) { return (float)strtod(s, endp); }\n"
            "static long double strtold(const char *s, char **endp) { return (long double)strtod(s, endp); }\n"
            "static double atof(const char *s) { return strtod(s, NULL); }\n"
            "static void qsort(void *base, size_t nm, size_t sz, int (*cmp)(const void *, const void *)) {\n"
            "  unsigned char *a = (unsigned char *)base;\n"
            "  for (size_t gap = nm / 2; gap > 0; gap /= 2) {\n"
            "    for (size_t i = gap; i < nm; i++) {\n"
            "      for (size_t j = i; j >= gap; j -= gap) {\n"
            "        unsigned char *p = a + (j - gap) * sz;\n"
            "        unsigned char *q = a + j * sz;\n"
            "        if (cmp(p, q) <= 0) break;\n"
            "        for (size_t k = 0; k < sz; k++) { unsigned char t = p[k]; p[k] = q[k]; q[k] = t; }\n"
            "      }\n"
            "    }\n"
            "  }\n"
            "}\n"
            "static void *bsearch(const void *key, const void *base, size_t nm, size_t sz,\n"
            "                     int (*cmp)(const void *, const void *)) {\n"
            "  size_t lo = 0, hi = nm;\n"
            "  const unsigned char *a = (const unsigned char *)base;\n"
            "  while (lo < hi) {\n"
            "    size_t mid = lo + (hi - lo) / 2;\n"
            "    int c = cmp(key, a + mid * sz);\n"
            "    if (c == 0) return (void *)(a + mid * sz);\n"
            "    if (c < 0) hi = mid; else lo = mid + 1;\n"
            "  }\n"
            "  return NULL;\n"
            "}\n"
            "static char *getenv(const char *name) { (void)name; return NULL; }\n"
            "static int system(const char *cmd) { (void)cmd; return cmd ? -1 : 0; }\n"
            "static int _sgcc_utf8_len(unsigned char c) {\n"
            "  if (c < 0x80u) return 1;\n"
            "  if ((c & 0xE0u) == 0xC0u) return 2;\n"
            "  if ((c & 0xF0u) == 0xE0u) return 3;\n"
            "  if ((c & 0xF8u) == 0xF0u) return 4;\n"
            "  return 0;\n"
            "}\n"
            "static int mbtowc(wchar_t *pwc, const char *s, size_t n) {\n"
            "  const unsigned char *p = (const unsigned char *)s;\n"
            "  int len;\n"
            "  wchar_t wc;\n"
            "  if (!s) return 0;\n"
            "  if (n == 0) return -1;\n"
            "  len = _sgcc_utf8_len(p[0]);\n"
            "  if (len == 0 || (size_t)len > n) return -1;\n"
            "  if (len == 1) wc = (wchar_t)p[0];\n"
            "  else if (len == 2) wc = (wchar_t)(((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu));\n"
            "  else if (len == 3) wc = (wchar_t)(((p[0] & 0x0Fu) << 12) |\n"
            "                                    ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu));\n"
            "  else wc = (wchar_t)(((p[0] & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) |\n"
            "                       ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu));\n"
            "  if (pwc) *pwc = wc;\n"
            "  return len;\n"
            "}\n"
            "static int mblen(const char *s, size_t n) { return mbtowc(NULL, s, n); }\n"
            "static int wctomb(char *s, wchar_t wc) {\n"
            "  unsigned int u = (unsigned int)wc;\n"
            "  if (!s) return 0;\n"
            "  if (u < 0x80u) { s[0] = (char)u; return 1; }\n"
            "  if (u < 0x800u) { s[0] = (char)(0xC0u | (u >> 6)); s[1] = (char)(0x80u | (u & 0x3Fu)); return 2; }\n"
            "  if (u < 0x10000u) { s[0] = (char)(0xE0u | (u >> 12)); s[1] = (char)(0x80u | ((u >> 6) & 0x3Fu)); s[2] = (char)(0x80u | (u & 0x3Fu)); return 3; }\n"
            "  s[0] = (char)(0xF0u | ((u >> 18) & 0x07u)); s[1] = (char)(0x80u | ((u >> 12) & 0x3Fu)); s[2] = (char)(0x80u | ((u >> 6) & 0x3Fu)); s[3] = (char)(0x80u | (u & 0x3Fu));\n"
            "  return 4;\n"
            "}\n"
            "static size_t mbstowcs(wchar_t *dst, const char *src, size_t n) {\n"
            "  size_t k = 0;\n"
            "  while (*src) {\n"
            "    wchar_t wc;\n"
            "    int len = mbtowc(&wc, src, 4);\n"
            "    if (len < 0) return (size_t)-1;\n"
            "    if (dst) {\n"
            "      if (k >= n) break;\n"
            "      dst[k] = wc;\n"
            "    }\n"
            "    k++;\n"
            "    src += len;\n"
            "  }\n"
            "  if (dst && k < n) dst[k] = 0;\n"
            "  return k;\n"
            "}\n"
            "static size_t wcstombs(char *dst, const wchar_t *src, size_t n) {\n"
            "  size_t k = 0;\n"
            "  while (*src) {\n"
            "    char tmp[4];\n"
            "    int len = wctomb(tmp, *src++);\n"
            "    if (len < 0) return (size_t)-1;\n"
            "    if (dst) {\n"
            "      if (k + (size_t)len > n) break;\n"
            "      for (int i = 0; i < len; i++) dst[k + (size_t)i] = tmp[i];\n"
            "    }\n"
            "    k += (size_t)len;\n"
            "  }\n"
            "  if (dst && k < n) dst[k] = 0;\n"
            "  return k;\n"
            "}\n"
            "#define exit(code) (_sgcc_run_atexit(), exit(code))\n"
            "#endif\n";
    }
    if (strcmp(name, "string.h") == 0) {
        return
            "#ifndef _SGCC_STRING_H\n"
            "#define _SGCC_STRING_H\n"
            "#ifndef NULL\n#define NULL ((void *)0)\n#endif\n"
            "typedef unsigned int size_t;\n"
            "void *malloc(size_t n);\n"
            "size_t strlen(const char *s);\n"
            "int strcmp(const char *a, const char *b);\n"
            "char *strcpy(char *dst, const char *src);\n"
            "char *strncpy(char *dst, const char *src, size_t n);\n"
            "void *memcpy(void *dst, const void *src, size_t n);\n"
            "void *memset(void *dst, int c, size_t n);\n"
            "int memcmp(const void *a, const void *b, size_t n);\n"
            "static void *memmove(void *dst, const void *src, size_t n) {\n"
            "  unsigned char *d = (unsigned char *)dst;\n"
            "  const unsigned char *s = (const unsigned char *)src;\n"
            "  if (d < s) { for (size_t i = 0; i < n; i++) d[i] = s[i]; }\n"
            "  else if (d > s) { while (n-- > 0) d[n] = s[n]; }\n"
            "  return dst;\n"
            "}\n"
            "static void *memchr(const void *s, int c, size_t n) {\n"
            "  const unsigned char *p = (const unsigned char *)s;\n"
            "  for (size_t i = 0; i < n; i++) if (p[i] == (unsigned char)c) return (void *)(p + i);\n"
            "  return NULL;\n"
            "}\n"
            "static char *strcat(char *dst, const char *src) {\n"
            "  char *p = dst; while (*p) p++;\n"
            "  while ((*p++ = *src++) != 0) {}\n"
            "  return dst;\n"
            "}\n"
            "static char *strncat(char *dst, const char *src, size_t n) {\n"
            "  char *p = dst; while (*p) p++;\n"
            "  while (n-- > 0 && *src) *p++ = *src++;\n"
            "  *p = 0; return dst;\n"
            "}\n"
            "static int strncmp(const char *a, const char *b, size_t n) {\n"
            "  while (n-- > 0) {\n"
            "    unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;\n"
            "    if (ca != cb) return (int)ca - (int)cb;\n"
            "    if (ca == 0) break;\n"
            "  }\n"
            "  return 0;\n"
            "}\n"
            "static char *strchr(const char *s, int c) {\n"
            "  for (;;) {\n"
            "    if ((unsigned char)*s == (unsigned char)c) return (char *)s;\n"
            "    if (*s == 0) return NULL;\n"
            "    s++;\n"
            "  }\n"
            "}\n"
            "static char *strrchr(const char *s, int c) {\n"
            "  char *res = NULL;\n"
            "  for (;;) {\n"
            "    if ((unsigned char)*s == (unsigned char)c) res = (char *)s;\n"
            "    if (*s == 0) return res;\n"
            "    s++;\n"
            "  }\n"
            "}\n"
            "static char *strstr(const char *hay, const char *ndl) {\n"
            "  if (!*ndl) return (char *)hay;\n"
            "  size_t nl = strlen(ndl);\n"
            "  for (; *hay; hay++) if (strncmp(hay, ndl, nl) == 0) return (char *)hay;\n"
            "  return NULL;\n"
            "}\n"
            "static size_t strspn(const char *s, const char *acc) {\n"
            "  size_t n = 0; while (s[n] && strchr(acc, s[n])) n++; return n;\n"
            "}\n"
            "static size_t strcspn(const char *s, const char *rej) {\n"
            "  size_t n = 0; while (s[n] && !strchr(rej, s[n])) n++; return n;\n"
            "}\n"
            "static char *strpbrk(const char *s, const char *acc) {\n"
            "  while (*s) { if (strchr(acc, *s)) return (char *)s; s++; }\n"
            "  return NULL;\n"
            "}\n"
            "static char *strdup(const char *s) {\n"
            "  size_t l = strlen(s) + 1;\n"
            "  char *p = (char *)malloc(l);\n"
            "  if (p) memcpy(p, s, l);\n"
            "  return p;\n"
            "}\n"
            "static char *strerror(int err) {\n"
            "  (void)err;\n"
            "  return \"error\";\n"
            "}\n"
            "static int strcoll(const char *a, const char *b) { return strcmp(a, b); }\n"
            "static size_t strxfrm(char *dst, const char *src, size_t n) {\n"
            "  size_t l = strlen(src);\n"
            "  if (n > 0) {\n"
            "    size_t k = l < n - 1 ? l : n - 1;\n"
            "    memcpy(dst, src, k);\n"
            "    dst[k] = 0;\n"
            "  }\n"
            "  return l;\n"
            "}\n"
            "static char *strtok(char *s, const char *sep) {\n"
            "  static char *next_save;\n"
            "  char *p = s ? s : next_save;\n"
            "  if (!p) return NULL;\n"
            "  while (*p && strchr(sep, *p)) p++;\n"
            "  if (!*p) { next_save = NULL; return NULL; }\n"
            "  char *start = p;\n"
            "  while (*p && !strchr(sep, *p)) p++;\n"
            "  if (*p) { *p = 0; next_save = p + 1; } else next_save = NULL;\n"
            "  return start;\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "stdint.h") == 0) {
        return
            "#ifndef _SGCC_STDINT_H\n"
            "#define _SGCC_STDINT_H\n"
            "typedef signed char int8_t;\n"
            "typedef unsigned char uint8_t;\n"
            "typedef short int16_t;\n"
            "typedef unsigned short uint16_t;\n"
            "#if __SIZEOF_INT__ >= 4\n"
            "typedef int int32_t;\n"
            "typedef unsigned int uint32_t;\n"
            "#define INT32_MAX 2147483647\n"
            "#define INT32_MIN (-2147483647 - 1)\n"
            "#define UINT32_MAX 4294967295U\n"
            "#define INTPTR_MIN (-2147483647 - 1)\n"
            "#define INTPTR_MAX 2147483647\n"
            "#define UINTPTR_MAX 4294967295U\n"
            "#define PTRDIFF_MIN (-2147483647 - 1)\n"
            "#define PTRDIFF_MAX 2147483647\n"
            "#define SIG_ATOMIC_MIN (-2147483647 - 1)\n"
            "#define SIG_ATOMIC_MAX 2147483647\n"
            "#define SIZE_MAX 4294967295U\n"
            "#define WCHAR_MIN (-2147483647 - 1)\n"
            "#define WCHAR_MAX 2147483647\n"
            "#define WINT_MIN (-2147483647 - 1)\n"
            "#define WINT_MAX 2147483647\n"
            "#else\n"
            "typedef long int32_t;\n"
            "typedef unsigned long uint32_t;\n"
            "#define INT32_MAX 2147483647L\n"
            "#define INT32_MIN (-2147483647L - 1L)\n"
            "#define UINT32_MAX 4294967295UL\n"
            "#define INTPTR_MIN (-32767 - 1)\n"
            "#define INTPTR_MAX 32767\n"
            "#define UINTPTR_MAX 65535U\n"
            "#define PTRDIFF_MIN (-32767 - 1)\n"
            "#define PTRDIFF_MAX 32767\n"
            "#define SIG_ATOMIC_MIN (-32767 - 1)\n"
            "#define SIG_ATOMIC_MAX 32767\n"
            "#define SIZE_MAX 65535U\n"
            "#define WCHAR_MIN (-32767 - 1)\n"
            "#define WCHAR_MAX 32767\n"
            "#define WINT_MIN (-32767 - 1)\n"
            "#define WINT_MAX 32767\n"
            "#endif\n"
            "typedef long long int64_t;\n"
            "typedef unsigned long long uint64_t;\n"
            "typedef signed char int_least8_t;\n"
            "typedef unsigned char uint_least8_t;\n"
            "typedef short int_least16_t;\n"
            "typedef unsigned short uint_least16_t;\n"
            "typedef int32_t int_least32_t;\n"
            "typedef uint32_t uint_least32_t;\n"
            "typedef long long int_least64_t;\n"
            "typedef unsigned long long uint_least64_t;\n"
            "typedef signed char int_fast8_t;\n"
            "typedef unsigned char uint_fast8_t;\n"
            "typedef short int_fast16_t;\n"
            "typedef unsigned short uint_fast16_t;\n"
            "typedef int32_t int_fast32_t;\n"
            "typedef uint32_t uint_fast32_t;\n"
            "typedef long long int_fast64_t;\n"
            "typedef unsigned long long uint_fast64_t;\n"
            "typedef int intptr_t;\n"
            "typedef unsigned int uintptr_t;\n"
            "typedef long long intmax_t;\n"
            "typedef unsigned long long uintmax_t;\n"
            "#define INT8_MIN (-128)\n"
            "#define INT8_MAX 127\n"
            "#define UINT8_MAX 255\n"
            "#define INT16_MIN (-32767 - 1)\n"
            "#define INT16_MAX 32767\n"
            "#define UINT16_MAX 65535U\n"
            "#define INT64_MIN (-9223372036854775807LL - 1LL)\n"
            "#define INT64_MAX 9223372036854775807LL\n"
            "#define UINT64_MAX 18446744073709551615ULL\n"
            "#define INT_LEAST8_MIN INT8_MIN\n"
            "#define INT_LEAST8_MAX INT8_MAX\n"
            "#define UINT_LEAST8_MAX UINT8_MAX\n"
            "#define INT_LEAST16_MIN INT16_MIN\n"
            "#define INT_LEAST16_MAX INT16_MAX\n"
            "#define UINT_LEAST16_MAX UINT16_MAX\n"
            "#define INT_LEAST32_MIN INT32_MIN\n"
            "#define INT_LEAST32_MAX INT32_MAX\n"
            "#define UINT_LEAST32_MAX UINT32_MAX\n"
            "#define INT_LEAST64_MIN INT64_MIN\n"
            "#define INT_LEAST64_MAX INT64_MAX\n"
            "#define UINT_LEAST64_MAX UINT64_MAX\n"
            "#define INT_FAST8_MIN INT8_MIN\n"
            "#define INT_FAST8_MAX INT8_MAX\n"
            "#define UINT_FAST8_MAX UINT8_MAX\n"
            "#define INT_FAST16_MIN INT16_MIN\n"
            "#define INT_FAST16_MAX INT16_MAX\n"
            "#define UINT_FAST16_MAX UINT16_MAX\n"
            "#define INT_FAST32_MIN INT32_MIN\n"
            "#define INT_FAST32_MAX INT32_MAX\n"
            "#define UINT_FAST32_MAX UINT32_MAX\n"
            "#define INT_FAST64_MIN INT64_MIN\n"
            "#define INT_FAST64_MAX INT64_MAX\n"
            "#define UINT_FAST64_MAX UINT64_MAX\n"
            "#define INTMAX_MIN INT64_MIN\n"
            "#define INTMAX_MAX INT64_MAX\n"
            "#define UINTMAX_MAX UINT64_MAX\n"
            "#if __SIZEOF_INT__ >= 4\n"
            "#define INT32_C(c) c\n"
            "#define UINT32_C(c) c##U\n"
            "#else\n"
            "#define INT32_C(c) c##L\n"
            "#define UINT32_C(c) c##UL\n"
            "#endif\n"
            "#define INT8_C(c) c\n"
            "#define UINT8_C(c) c\n"
            "#define INT16_C(c) c\n"
            "#define UINT16_C(c) c\n"
            "#define INT64_C(c) c##LL\n"
            "#define UINT64_C(c) c##ULL\n"
            "#define INTMAX_C(c) c##LL\n"
            "#define UINTMAX_C(c) c##ULL\n"
            "#endif\n";
    }
    if (strcmp(name, "stdbool.h") == 0) {
        return
            "#ifndef _SGCC_STDBOOL_H\n"
            "#define _SGCC_STDBOOL_H\n"
            "#define bool _Bool\n"
            "#define true 1\n"
            "#define false 0\n"
            "#define __bool_true_false_are_defined 1\n"
            "#endif\n";
    }
    if (strcmp(name, "stddef.h") == 0) {
        return
            "#ifndef _SGCC_STDDEF_H\n"
            "#define _SGCC_STDDEF_H\n"
            "#ifndef NULL\n#define NULL ((void *)0)\n#endif\n"
            "typedef unsigned int size_t;\n"
            "typedef int ptrdiff_t;\n"
            "#ifndef _SGCC_WCHAR_T_DEFINED\n"
            "#define _SGCC_WCHAR_T_DEFINED\n"
            "typedef int wchar_t;\n"
            "#endif\n"
            "#define offsetof(type, member) ((size_t)__builtin_offsetof(type, member))\n"
            "#endif\n";
    }
    if (strcmp(name, "limits.h") == 0) {
        return
            "#ifndef _SGCC_LIMITS_H\n"
            "#define _SGCC_LIMITS_H\n"
            "#define CHAR_BIT 8\n"
            "#define SCHAR_MIN (-128)\n"
            "#define SCHAR_MAX 127\n"
            "#define UCHAR_MAX 255\n"
            "#define CHAR_MIN 0\n"
            "#define CHAR_MAX 255\n"
            "#define SHRT_MIN (-32768)\n"
            "#define SHRT_MAX 32767\n"
            "#define USHRT_MAX 65535\n"
            "#if __SIZEOF_INT__ >= 4\n"
            "#define INT_MIN (-2147483647 - 1)\n"
            "#define INT_MAX 2147483647\n"
            "#define UINT_MAX 4294967295U\n"
            "#else\n"
            "#define INT_MIN (-32767 - 1)\n"
            "#define INT_MAX 32767\n"
            "#define UINT_MAX 65535U\n"
            "#endif\n"
            "#define MB_LEN_MAX 4\n"
            "#define LONG_MIN (-2147483647L - 1L)\n"
            "#define LONG_MAX 2147483647L\n"
            "#define ULONG_MAX 4294967295UL\n"
            "#define LLONG_MIN (-9223372036854775807LL - 1LL)\n"
            "#define LLONG_MAX 9223372036854775807LL\n"
            "#define ULLONG_MAX 18446744073709551615ULL\n"
            "#endif\n";
    }
    if (strcmp(name, "ctype.h") == 0) {
        return
            "#ifndef _SGCC_CTYPE_H\n"
            "#define _SGCC_CTYPE_H\n"
            "static int isdigit(int c) { return c >= '0' && c <= '9'; }\n"
            "static int islower(int c) { return c >= 'a' && c <= 'z'; }\n"
            "static int isupper(int c) { return c >= 'A' && c <= 'Z'; }\n"
            "static int isalpha(int c) { return islower(c) || isupper(c); }\n"
            "static int isalnum(int c) { return isalpha(c) || isdigit(c); }\n"
            "static int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }\n"
            "static int isblank(int c) { return c == ' ' || c == '\\t'; }\n"
            "static int isspace(int c) { return c == ' ' || c == '\\t' || c == '\\n' || c == '\\r' || c == '\\v' || c == '\\f'; }\n"
            "static int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }\n"
            "static int isprint(int c) { return c >= 32 && c < 127; }\n"
            "static int isgraph(int c) { return c > 32 && c < 127; }\n"
            "static int ispunct(int c) { return isgraph(c) && !isalnum(c); }\n"
            "static int tolower(int c) { return isupper(c) ? c + 32 : c; }\n"
            "static int toupper(int c) { return islower(c) ? c - 32 : c; }\n"
            "#endif\n";
    }
    if (strcmp(name, "assert.h") == 0) {
        return
            "#ifndef _SGCC_ASSERT_DECL_H\n"
            "#define _SGCC_ASSERT_DECL_H\n"
            "int puts(const char *s);\n"
            "int putint(int v);\n"
            "void abort(void);\n"
            "static void __sgcc_assert_fail(const char *expr, const char *file, int line) {\n"
            "  puts(\"Assertion failed: \");\n"
            "  puts(expr);\n"
            "  puts(\" at \");\n"
            "  puts(file);\n"
            "  putint(line);\n"
            "  puts(\"\");\n"
            "  abort();\n"
            "}\n"
            "#endif\n"
            "#undef assert\n"
            "#ifdef NDEBUG\n"
            "#define assert(expr) ((void)0)\n"
            "#else\n"
            "#define assert(expr) ((expr) ? (void)0 : __sgcc_assert_fail(#expr, __FILE__, __LINE__))\n"
            "#endif\n";
    }
    if (strcmp(name, "stdarg.h") == 0) {
        return
            "#ifndef _SGCC_STDARG_H\n"
            "#define _SGCC_STDARG_H\n"
            "typedef char *va_list;\n"
            "char *__sgcc_va_start(void);\n"
            "#define va_start(ap, last) ((ap) = __sgcc_va_start())\n"
            "/* 可変長引数は AAPCS の並びで積む。構造体・複素数は呼ぶ側が番地を 1 語で渡す */\n"
            "#define va_arg(ap, type) __builtin_va_arg(ap, type)\n"
            "#define va_copy(dst, src) ((dst) = (src))\n"
            "#define va_end(ap) ((void)0)\n"
            "#endif\n";
    }
    if (strcmp(name, "math.h") == 0) {
        return
            "#ifndef _SGCC_MATH_H\n"
            "#define _SGCC_MATH_H\n"
            "#include <limits.h>\n"
            "#define HUGE_VALF 3.4028234e+38F\n"
            "#define HUGE_VAL 1.7976931348623157e+308\n"
            "#define HUGE_VALL HUGE_VAL\n"
            "#define INFINITY (1.0 / 0.0)\n"
            "#define NAN (0.0 / 0.0)\n"
            "#define M_E 2.7182818284590452354\n"
            "#define M_LOG2E 1.4426950408889634074\n"
            "#define M_LOG10E 0.43429448190325182765\n"
            "#define M_LN2 0.69314718055994530942\n"
            "#define M_LN10 2.30258509299404568402\n"
            "#define M_PI 3.14159265358979323846\n"
            "#define M_PI_2 1.57079632679489661923\n"
            "#define M_PI_4 0.78539816339744830962\n"
            "#define M_1_PI 0.31830988618379067154\n"
            "#define M_2_PI 0.63661977236758134308\n"
            "#define M_2_SQRTPI 1.12837916709551257390\n"
            "#define M_SQRT2 1.41421356237309504880\n"
            "#define M_SQRT1_2 0.70710678118654752440\n"
            "#define FP_NAN 0\n"
            "#define FP_INFINITE 1\n"
            "#define FP_ZERO 2\n"
            "#define FP_SUBNORMAL 3\n"
            "#define FP_NORMAL 4\n"
            "#define FP_ILOGB0 INT_MIN\n"
            "#define FP_ILOGBNAN INT_MIN\n"
            "#define MATH_ERRNO 1\n"
            "#define MATH_ERREXCEPT 2\n"
            "#define math_errhandling (MATH_ERRNO | MATH_ERREXCEPT)\n"
            "typedef float float_t;\n"
            "typedef double double_t;\n"
            "double fabs(double x);\n"
            "float fabsf(float x);\n"
            "double sqrt(double x);\n"
            "float sqrtf(float x);\n"
            "double floor(double x);\n"
            "double ceil(double x);\n"
            "double trunc(double x);\n"
            "double round(double x);\n"
            "double fmod(double x, double y);\n"
            "double remainder(double x, double y);\n"
            "double sin(double x);\n"
            "double cos(double x);\n"
            "double tan(double x);\n"
            "double asin(double x);\n"
            "double acos(double x);\n"
            "double atan(double x);\n"
            "double atan2(double y, double x);\n"
            "double sinh(double x);\n"
            "double cosh(double x);\n"
            "double tanh(double x);\n"
            "double asinh(double x);\n"
            "double acosh(double x);\n"
            "double atanh(double x);\n"
            "double exp(double x);\n"
            "double exp2(double x);\n"
            "double expm1(double x);\n"
            "double log(double x);\n"
            "double log2(double x);\n"
            "double log10(double x);\n"
            "double log1p(double x);\n"
            "double pow(double x, double y);\n"
            "double hypot(double x, double y);\n"
            "double cbrt(double x);\n"
            "double ldexp(double x, int exp);\n"
            "double copysign(double x, double y);\n"
            "double fma(double x, double y, double z);\n"
            "static int _sgcc_isnan(double x) { return x != x; }\n"
            "static int _sgcc_isinf(double x) { return x == (1.0 / 0.0) || x == (-1.0 / 0.0); }\n"
            "static int _sgcc_signbit(double x) { return x < 0.0 || (x == 0.0 && (1.0 / x) < 0.0); }\n"
            "static int _sgcc_fpclassify(double x) {\n"
            "  double a;\n"
            "  if (x != x) return FP_NAN;\n"
            "  if (x == (1.0 / 0.0) || x == (-1.0 / 0.0)) return FP_INFINITE;\n"
            "  if (x == 0.0) return FP_ZERO;\n"
            "  a = x < 0.0 ? -x : x;\n"
            "  if (a < 1.1754943508222875e-38) return FP_SUBNORMAL;\n"
            "  return FP_NORMAL;\n"
            "}\n"
            "static int _sgcc_isnormal(double x) { return _sgcc_fpclassify(x) == FP_NORMAL; }\n"
            "#define fpclassify(x) _sgcc_fpclassify((double)(x))\n"
            "#define isnan(x) _sgcc_isnan((double)(x))\n"
            "#define isinf(x) _sgcc_isinf((double)(x))\n"
            "#define isfinite(x) (!_sgcc_isnan((double)(x)) && !_sgcc_isinf((double)(x)))\n"
            "#define isnormal(x) _sgcc_isnormal((double)(x))\n"
            "#define signbit(x) _sgcc_signbit((double)(x))\n"
            "static int _sgcc_isgreater(double x, double y) { return x > y; }\n"
            "static int _sgcc_isgreaterequal(double x, double y) { return x >= y; }\n"
            "static int _sgcc_isless(double x, double y) { return x < y; }\n"
            "static int _sgcc_islessequal(double x, double y) { return x <= y; }\n"
            "static int _sgcc_islessgreater(double x, double y) { return x < y || x > y; }\n"
            "static int _sgcc_isunordered(double x, double y) { return x != x || y != y; }\n"
            "#define isgreater(x, y) _sgcc_isgreater((double)(x), (double)(y))\n"
            "#define isgreaterequal(x, y) _sgcc_isgreaterequal((double)(x), (double)(y))\n"
            "#define isless(x, y) _sgcc_isless((double)(x), (double)(y))\n"
            "#define islessequal(x, y) _sgcc_islessequal((double)(x), (double)(y))\n"
            "#define islessgreater(x, y) _sgcc_islessgreater((double)(x), (double)(y))\n"
            "#define isunordered(x, y) _sgcc_isunordered((double)(x), (double)(y))\n"
            "static double frexp(double x, int *exp) {\n"
            "  int e = 0, neg;\n"
            "  double a;\n"
            "  if (exp) *exp = 0;\n"
            "  if (x != x || x == (1.0 / 0.0) || x == (-1.0 / 0.0)) return x;\n"
            "  if (x == 0.0) return x;\n"
            "  neg = x < 0.0;\n"
            "  a = neg ? -x : x;\n"
            "  while (a >= 1.0) { a *= 0.5; e++; }\n"
            "  while (a < 0.5) { a *= 2.0; e--; }\n"
            "  if (exp) *exp = e;\n"
            "  return neg ? -a : a;\n"
            "}\n"
            "static int ilogb(double x) {\n"
            "  int e;\n"
            "  if (x != x) return FP_ILOGBNAN;\n"
            "  if (x == 0.0) return FP_ILOGB0;\n"
            "  if (x == (1.0 / 0.0) || x == (-1.0 / 0.0)) return INT_MAX;\n"
            "  (void)frexp(x, &e);\n"
            "  return e - 1;\n"
            "}\n"
            "static double logb(double x) {\n"
            "  if (x != x) return x;\n"
            "  if (x == 0.0) return -HUGE_VAL;\n"
            "  if (x == (1.0 / 0.0) || x == (-1.0 / 0.0)) return HUGE_VAL;\n"
            "  return (double)ilogb(x);\n"
            "}\n"
            "static double modf(double x, double *iptr) {\n"
            "  double ip;\n"
            "  if (x != x) { if (iptr) *iptr = x; return x; }\n"
            "  if (x == (1.0 / 0.0) || x == (-1.0 / 0.0)) {\n"
            "    if (iptr) *iptr = x;\n"
            "    return copysign(0.0, x);\n"
            "  }\n"
            "  ip = trunc(x);\n"
            "  if (iptr) *iptr = ip;\n"
            "  return x - ip;\n"
            "}\n"
            "static double scalbn(double x, int n) { return ldexp(x, n); }\n"
            "static double scalbln(double x, long n) {\n"
            "  if (n > 100000L) n = 100000L;\n"
            "  if (n < -100000L) n = -100000L;\n"
            "  return ldexp(x, (int)n);\n"
            "}\n"
            "static double erf(double x) {\n"
            "  double a, t, y;\n"
            "  int neg;\n"
            "  if (x != x) return x;\n"
            "  if (x == 0.0) return x;\n"
            "  if (x == (1.0 / 0.0)) return 1.0;\n"
            "  if (x == (-1.0 / 0.0)) return -1.0;\n"
            "  neg = x < 0.0;\n"
            "  a = neg ? -x : x;\n"
            "  t = 1.0 / (1.0 + 0.3275911 * a);\n"
            "  y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) +\n"
            "               1.421413741) * t - 0.284496736) * t + 0.254829592) *\n"
            "              t * exp(-a * a);\n"
            "  return neg ? -y : y;\n"
            "}\n"
            "static double erfc(double x) { return 1.0 - erf(x); }\n"
            "static double _sgcc_lgamma_pos(double x) {\n"
            "  static const double p[9] = {\n"
            "    0.99999999999980993, 676.5203681218851, -1259.1392167224028,\n"
            "    771.32342877765313, -176.61502916214059, 12.507343278686905,\n"
            "    -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7\n"
            "  };\n"
            "  double xm1 = x - 1.0, a = p[0], t;\n"
            "  int i;\n"
            "  for (i = 1; i < 9; i++) a += p[i] / (xm1 + (double)i);\n"
            "  t = xm1 + 7.5;\n"
            "  return 0.5 * log(2.0 * M_PI) + (xm1 + 0.5) * log(t) - t + log(a);\n"
            "}\n"
            "static double lgamma(double x) {\n"
            "  if (x != x) return x;\n"
            "  if (x <= 0.0) {\n"
            "    if (x == (double)(long)x) return HUGE_VAL;\n"
            "    return log(M_PI / fabs(sin(M_PI * x))) - lgamma(1.0 - x);\n"
            "  }\n"
            "  return _sgcc_lgamma_pos(x);\n"
            "}\n"
            "static double tgamma(double x) {\n"
            "  double r;\n"
            "  if (x != x) return x;\n"
            "  if (x == 0.0) return 1.0 / 0.0;\n"
            "  if (x < 0.0 && x == (double)(long)x) return 1.0 / 0.0;\n"
            "  r = exp(lgamma(x));\n"
            "  if (x < 0.0 && sin(M_PI * x) < 0.0) r = -r;\n"
            "  return r;\n"
            "}\n"
            "static double _sgcc_round_even(double x) {\n"
            "  double t, f, m;\n"
            "  if (x != x || x == (1.0 / 0.0) || x == (-1.0 / 0.0)) return x;\n"
            "  t = trunc(x);\n"
            "  f = x - t;\n"
            "  if (f > 0.5 || f < -0.5) t += (x > 0.0) ? 1.0 : -1.0;\n"
            "  else if (f == 0.5 || f == -0.5) {\n"
            "    m = fmod(t, 2.0);\n"
            "    if (m != 0.0) t += (x > 0.0) ? 1.0 : -1.0;\n"
            "  }\n"
            "  return t;\n"
            "}\n"
            "static double nearbyint(double x) { return _sgcc_round_even(x); }\n"
            "static double rint(double x) { return _sgcc_round_even(x); }\n"
            "static long lrint(double x) { return (long)_sgcc_round_even(x); }\n"
            "static long long llrint(double x) { return (long long)_sgcc_round_even(x); }\n"
            "static long lround(double x) { return (long)round(x); }\n"
            "static long long llround(double x) { return (long long)round(x); }\n"
            "static double remquo(double x, double y, int *quo) {\n"
            "  double n, r;\n"
            "  if (quo) *quo = 0;\n"
            "  if (y == 0.0 || x != x || y != y ||\n"
            "      x == (1.0 / 0.0) || x == (-1.0 / 0.0)) return NAN;\n"
            "  if (y == (1.0 / 0.0) || y == (-1.0 / 0.0)) return x;\n"
            "  n = round(x / y);\n"
            "  r = remainder(x, y);\n"
            "  if (quo) *quo = (int)((x - r) / y);\n"
            "  (void)n;\n"
            "  return r;\n"
            "}\n"
            "static double nan(const char *tagp) { (void)tagp; return NAN; }\n"
            "union _sgcc_dblbits { double d; unsigned long long u; };\n"
            "static double nextafter(double x, double y) {\n"
            "  union _sgcc_dblbits v;\n"
            "  if (x != x) return x;\n"
            "  if (y != y) return y;\n"
            "  if (x == y) return y;\n"
            "  if (x == 0.0) {\n"
            "    v.u = (y > 0.0 || (y == 0.0 && 1.0 / y > 0.0))\n"
            "              ? 1ULL : 0x8000000000000001ULL;\n"
            "    return v.d;\n"
            "  }\n"
            "  v.d = x;\n"
            "  if ((x > 0.0) == (y > x)) v.u += 1ULL;\n"
            "  else v.u -= 1ULL;\n"
            "  return v.d;\n"
            "}\n"
            "static double nexttoward(double x, long double y) {\n"
            "  return nextafter(x, (double)y);\n"
            "}\n"
            "static double fdim(double x, double y) {\n"
            "  if (x != x || y != y) return x + y;\n"
            "  return x > y ? x - y : 0.0;\n"
            "}\n"
            "static double fmax(double x, double y) {\n"
            "  if (x != x) return y;\n"
            "  if (y != y) return x;\n"
            "  return x > y ? x : y;\n"
            "}\n"
            "static double fmin(double x, double y) {\n"
            "  if (x != x) return y;\n"
            "  if (y != y) return x;\n"
            "  return x < y ? x : y;\n"
            "}\n"
            "#define floorf(x) ((float)floor((double)(x)))\n"
            "#define ceilf(x) ((float)ceil((double)(x)))\n"
            "#define truncf(x) ((float)trunc((double)(x)))\n"
            "#define roundf(x) ((float)round((double)(x)))\n"
            "#define fmodf(x, y) ((float)fmod((double)(x), (double)(y)))\n"
            "#define remainderf(x, y) ((float)remainder((double)(x), (double)(y)))\n"
            "#define sinf(x) ((float)sin((double)(x)))\n"
            "#define cosf(x) ((float)cos((double)(x)))\n"
            "#define tanf(x) ((float)tan((double)(x)))\n"
            "#define asinf(x) ((float)asin((double)(x)))\n"
            "#define acosf(x) ((float)acos((double)(x)))\n"
            "#define atanf(x) ((float)atan((double)(x)))\n"
            "#define atan2f(y, x) ((float)atan2((double)(y), (double)(x)))\n"
            "#define sinhf(x) ((float)sinh((double)(x)))\n"
            "#define coshf(x) ((float)cosh((double)(x)))\n"
            "#define tanhf(x) ((float)tanh((double)(x)))\n"
            "#define asinhf(x) ((float)asinh((double)(x)))\n"
            "#define acoshf(x) ((float)acosh((double)(x)))\n"
            "#define atanhf(x) ((float)atanh((double)(x)))\n"
            "#define expf(x) ((float)exp((double)(x)))\n"
            "#define exp2f(x) ((float)exp2((double)(x)))\n"
            "#define expm1f(x) ((float)expm1((double)(x)))\n"
            "#define logf(x) ((float)log((double)(x)))\n"
            "#define log2f(x) ((float)log2((double)(x)))\n"
            "#define log10f(x) ((float)log10((double)(x)))\n"
            "#define log1pf(x) ((float)log1p((double)(x)))\n"
            "#define powf(x, y) ((float)pow((double)(x), (double)(y)))\n"
            "#define hypotf(x, y) ((float)hypot((double)(x), (double)(y)))\n"
            "#define cbrtf(x) ((float)cbrt((double)(x)))\n"
            "#define ldexpf(x, e) ((float)ldexp((double)(x), (e)))\n"
            "#define copysignf(x, y) ((float)copysign((double)(x), (double)(y)))\n"
            "#define fmaf(x, y, z) ((float)fma((double)(x), (double)(y), (double)(z)))\n"
            "static float frexpf(float x, int *e) {\n"
            "  double m = frexp((double)x, e);\n"
            "  return (float)m;\n"
            "}\n"
            "static float modff(float x, float *ip) {\n"
            "  double d = 0.0;\n"
            "  double r = modf((double)x, &d);\n"
            "  if (ip) *ip = (float)d;\n"
            "  return (float)r;\n"
            "}\n"
            "static float remquof(float x, float y, int *q) {\n"
            "  return (float)remquo((double)x, (double)y, q);\n"
            "}\n"
            "static float nanf(const char *s) { return (float)nan(s); }\n"
            "#define ilogbf(x) ilogb((double)(x))\n"
            "#define logbf(x) ((float)logb((double)(x)))\n"
            "#define scalbnf(x, n) ((float)scalbn((double)(x), (n)))\n"
            "#define scalblnf(x, n) ((float)scalbln((double)(x), (n)))\n"
            "#define erff(x) ((float)erf((double)(x)))\n"
            "#define erfcf(x) ((float)erfc((double)(x)))\n"
            "#define lgammaf(x) ((float)lgamma((double)(x)))\n"
            "#define tgammaf(x) ((float)tgamma((double)(x)))\n"
            "#define nearbyintf(x) ((float)nearbyint((double)(x)))\n"
            "#define rintf(x) ((float)rint((double)(x)))\n"
            "#define lrintf(x) lrint((double)(x))\n"
            "#define llrintf(x) llrint((double)(x))\n"
            "#define lroundf(x) lround((double)(x))\n"
            "#define llroundf(x) llround((double)(x))\n"
            "#define nextafterf(x, y) ((float)nextafter((double)(x), (double)(y)))\n"
            "#define nexttowardf(x, y) ((float)nexttoward((double)(x), (long double)(y)))\n"
            "#define fdimf(x, y) ((float)fdim((double)(x), (double)(y)))\n"
            "#define fmaxf(x, y) ((float)fmax((double)(x), (double)(y)))\n"
            "#define fminf(x, y) ((float)fmin((double)(x), (double)(y)))\n"
            "#define sinl(x) sin((double)(x))\n"
            "#define cosl(x) cos((double)(x))\n"
            "#define tanl(x) tan((double)(x))\n"
            "#define asinl(x) asin((double)(x))\n"
            "#define acosl(x) acos((double)(x))\n"
            "#define atanl(x) atan((double)(x))\n"
            "#define atan2l(y, x) atan2((double)(y), (double)(x))\n"
            "#define sinhl(x) sinh((double)(x))\n"
            "#define coshl(x) cosh((double)(x))\n"
            "#define tanhl(x) tanh((double)(x))\n"
            "#define asinhl(x) asinh((double)(x))\n"
            "#define acoshl(x) acosh((double)(x))\n"
            "#define atanhl(x) atanh((double)(x))\n"
            "#define expl(x) exp((double)(x))\n"
            "#define exp2l(x) exp2((double)(x))\n"
            "#define expm1l(x) expm1((double)(x))\n"
            "#define logl(x) log((double)(x))\n"
            "#define log2l(x) log2((double)(x))\n"
            "#define log10l(x) log10((double)(x))\n"
            "#define log1pl(x) log1p((double)(x))\n"
            "#define powl(x, y) pow((double)(x), (double)(y))\n"
            "#define hypotl(x, y) hypot((double)(x), (double)(y))\n"
            "#define cbrtl(x) cbrt((double)(x))\n"
            "#define ldexpl(x, e) ldexp((double)(x), (e))\n"
            "#define copysignl(x, y) copysign((double)(x), (double)(y))\n"
            "#define fmal(x, y, z) fma((double)(x), (double)(y), (double)(z))\n"
            "#define floorl(x) floor((double)(x))\n"
            "#define ceill(x) ceil((double)(x))\n"
            "#define truncl(x) trunc((double)(x))\n"
            "#define roundl(x) round((double)(x))\n"
            "#define fmodl(x, y) fmod((double)(x), (double)(y))\n"
            "#define remainderl(x, y) remainder((double)(x), (double)(y))\n"
            "#define fabsl(x) fabs((double)(x))\n"
            "#define sqrtl(x) sqrt((double)(x))\n"
            "#define frexpl(x, e) frexp((double)(x), (e))\n"
            "#define ldexpl_(x, e) ldexp((double)(x), (e))\n"
            "static long double modfl(long double x, long double *ip) {\n"
            "  double d = 0.0;\n"
            "  double r = modf((double)x, &d);\n"
            "  if (ip) *ip = (long double)d;\n"
            "  return (long double)r;\n"
            "}\n"
            "#define remquol(x, y, q) remquo((double)(x), (double)(y), (q))\n"
            "#define nanl(s) ((long double)nan(s))\n"
            "#define ilogbl(x) ilogb((double)(x))\n"
            "#define logbl(x) ((long double)logb((double)(x)))\n"
            "#define scalbnl(x, n) scalbn((double)(x), (n))\n"
            "#define scalblnl(x, n) scalbln((double)(x), (n))\n"
            "#define erfl(x) ((long double)erf((double)(x)))\n"
            "#define erfcl(x) ((long double)erfc((double)(x)))\n"
            "#define lgammal(x) ((long double)lgamma((double)(x)))\n"
            "#define tgammal(x) ((long double)tgamma((double)(x)))\n"
            "#define nearbyintl(x) ((long double)nearbyint((double)(x)))\n"
            "#define rintl(x) ((long double)rint((double)(x)))\n"
            "#define lrintl(x) lrint((double)(x))\n"
            "#define llrintl(x) llrint((double)(x))\n"
            "#define lroundl(x) lround((double)(x))\n"
            "#define llroundl(x) llround((double)(x))\n"
            "#define nextafterl(x, y) ((long double)nextafter((double)(x), (double)(y)))\n"
            "#define nexttowardl(x, y) nexttoward((double)(x), (long double)(y))\n"
            "#define fdiml(x, y) ((long double)fdim((double)(x), (double)(y)))\n"
            "#define fmaxl(x, y) ((long double)fmax((double)(x), (double)(y)))\n"
            "#define fminl(x, y) ((long double)fmin((double)(x), (double)(y)))\n"
            "#endif\n";
    }
    if (strcmp(name, "gfx.h") == 0) {
        return
            "#ifndef _SGCC_GFX_H\n"
            "#define _SGCC_GFX_H\n"
            "// sgnano comrun のグラフィックブリッジ（x86/6502/Z80/68000 共通、2026-12-16）。\n"
            "// comrun 上でのみ動く。320x200x8 のビットマップへ描く。\n"
            "// m33-sgx では同じ関数を SGX API（モード 7）で直に実行する（2026-12-17）。\n"
            "#if defined(__arm__) && defined(__thumb2__)\n"
            "extern void *__sgx_api(void);\n"
            "static unsigned char *__sgx_gfx_bm;\n"
            "// SGX API の関数の位置（sdk/sgx/include/sgx_api.h の sgx_api_t、32 ビット、ABI 5.47）。\n"
            "// 表は末尾に足すだけなので、これらの位置は変わらない。\n"
            "static int gfx_open(void) {\n"
            "    char *api = (char *)__sgx_api();\n"
            "    const char *(*set_mode_fn)(int) = (const char *(*)(int))(*(void **)(api + 104));\n"
            "    unsigned char *(*bm_vram_fn)(void) = (unsigned char *(*)(void))(*(void **)(api + 256));\n"
            "    void (*bm_palette_fn)(int, unsigned short) = (void (*)(int, unsigned short))(*(void **)(api + 260));\n"
            "    unsigned short (*rgb_fn)(unsigned, unsigned, unsigned) = (unsigned short (*)(unsigned, unsigned, unsigned))(*(void **)(api + 136));\n"
            "    unsigned char *bm;\n"
            "    int i;\n"
            "    if (!set_mode_fn || !bm_vram_fn) return -1;\n"
            "    if (set_mode_fn(7 | 0x100) != 0) return -1;\n"
            "    bm = bm_vram_fn();\n"
            "    if (!bm) return -1;\n"
            "    __sgx_gfx_bm = bm;\n"
            "    for (i = 0; i < 64000; i++) bm[i] = 0;\n"
            "    if (bm_palette_fn && rgb_fn) {\n"
            "        for (i = 0; i < 256; i++) {\n"
            "            unsigned int r = ((i >> 5) & 7u) * 255u / 7u;\n"
            "            unsigned int g = ((i >> 2) & 7u) * 255u / 7u;\n"
            "            unsigned int b = (i & 3u) * 255u / 3u;\n"
            "            bm_palette_fn(i, rgb_fn(r, g, b));\n"
            "        }\n"
            "    }\n"
            "    return 0;\n"
            "}\n"
            "static void gfx_clear(int color) {\n"
            "    unsigned char *bm = __sgx_gfx_bm;\n"
            "    int i;\n"
            "    if (!bm) return;\n"
            "    for (i = 0; i < 64000; i++) bm[i] = (unsigned char)(color & 255);\n"
            "}\n"
            "static void gfx_pixel(int x, int y, int color) {\n"
            "    if (!__sgx_gfx_bm || x < 0 || y < 0 || x >= 320 || y >= 200) return;\n"
            "    __sgx_gfx_bm[y * 320 + x] = (unsigned char)(color & 255);\n"
            "}\n"
            "static void gfx_fill_rect(int x, int y, int w, int h, int color) {\n"
            "    int x0 = x < 0 ? 0 : x;\n"
            "    int y0 = y < 0 ? 0 : y;\n"
            "    int x1 = x + w;\n"
            "    int y1 = y + h;\n"
            "    int yy, xx;\n"
            "    unsigned char c = (unsigned char)(color & 255);\n"
            "    if (!__sgx_gfx_bm || w <= 0 || h <= 0) return;\n"
            "    if (x1 > 320) x1 = 320;\n"
            "    if (y1 > 200) y1 = 200;\n"
            "    if (x0 >= x1 || y0 >= y1) return;\n"
            "    for (yy = y0; yy < y1; yy++)\n"
            "        for (xx = x0; xx < x1; xx++)\n"
            "            __sgx_gfx_bm[yy * 320 + xx] = c;\n"
            "}\n"
            "static void gfx_line(int x0, int y0, int x1, int y1, int color) {\n"
            "    int dx, sx, dy, sy, err, e2;\n"
            "    if (!__sgx_gfx_bm) return;\n"
            "    if (x0 < -2048 || x0 > 2048 || x1 < -2048 || x1 > 2048 ||\n"
            "        y0 < -2048 || y0 > 2048 || y1 < -2048 || y1 > 2048) return;\n"
            "    dx = x1 >= x0 ? x1 - x0 : x0 - x1;\n"
            "    sx = x0 < x1 ? 1 : -1;\n"
            "    dy = y1 >= y0 ? y0 - y1 : y1 - y0;\n"
            "    sy = y0 < y1 ? 1 : -1;\n"
            "    err = dx + dy;\n"
            "    for (;;) {\n"
            "        gfx_pixel(x0, y0, color);\n"
            "        if (x0 == x1 && y0 == y1) break;\n"
            "        e2 = err * 2;\n"
            "        if (e2 >= dy) { err += dy; x0 += sx; }\n"
            "        if (e2 <= dx) { err += dx; y0 += sy; }\n"
            "    }\n"
            "}\n"
            "static void gfx_palette(int index, int r, int g, int b) {\n"
            "    char *api = (char *)__sgx_api();\n"
            "    void (*bm_palette_fn)(int, unsigned short) = (void (*)(int, unsigned short))(*(void **)(api + 260));\n"
            "    unsigned short (*rgb_fn)(unsigned, unsigned, unsigned) = (unsigned short (*)(unsigned, unsigned, unsigned))(*(void **)(api + 136));\n"
            "    if (bm_palette_fn && rgb_fn && index >= 0 && index < 256)\n"
            "        bm_palette_fn(index, rgb_fn((unsigned)(r & 255), (unsigned)(g & 255), (unsigned)(b & 255)));\n"
            "}\n"
            "static void gfx_present(void) {\n"
            "    char *api = (char *)__sgx_api();\n"
            "    void (*bm_flush_fn)(unsigned, unsigned, unsigned, unsigned) = (void (*)(unsigned, unsigned, unsigned, unsigned))(*(void **)(api + 984));\n"
            "    if (__sgx_gfx_bm && bm_flush_fn) bm_flush_fn(0u, 0u, 320u, 200u);\n"
            "}\n"
            "static unsigned long gfx_ms(void) {\n"
            "    char *api = (char *)__sgx_api();\n"
            "    unsigned int (*ms_fn)(void) = (unsigned int (*)(void))(*(void **)(api + 24));\n"
            "    return ms_fn ? (unsigned long)ms_fn() : 0UL;\n"
            "}\n"
            "static int gfx_key(void) {\n"
            "    char *api = (char *)__sgx_api();\n"
            "    int (*key_fn)(int) = (int (*)(int))(*(void **)(api + 328));\n"
            "    void (*yield_fn)(void) = (void (*)(void))(*(void **)(api + 20));\n"
            "    int k;\n"
            "    if (!key_fn) return -1;\n"
            "    for (;;) {\n"
            "        k = key_fn(1);\n"
            "        if (k < 0) {\n"
            "            if (yield_fn) yield_fn();\n"
            "            continue;\n"
            "        }\n"
            "        k &= ~0x10000;\n"
            "        if (k >= 0 && k <= 255) return k;\n"
            "    }\n"
            "}\n"
            "static unsigned long gfx_checksum(void) {\n"
            "    unsigned long h = 2166136261UL;\n"
            "    unsigned char *bm = __sgx_gfx_bm;\n"
            "    int i;\n"
            "    if (bm) {\n"
            "        for (i = 0; i < 64000; i++) {\n"
            "            h ^= (unsigned long)bm[i];\n"
            "            h *= 16777619UL;\n"
            "        }\n"
            "    }\n"
            "    return h;\n"
            "}\n"
            "#else\n"
            "int gfx_open(void);\n"
            "void gfx_clear(int color);\n"
            "void gfx_pixel(int x, int y, int color);\n"
            "void gfx_line(int x0, int y0, int x1, int y1, int color);\n"
            "void gfx_fill_rect(int x, int y, int w, int h, int color);\n"
            "void gfx_palette(int index, int r, int g, int b);\n"
            "void gfx_present(void);\n"
            "unsigned long gfx_ms(void);\n"
            "int gfx_key(void);\n"
            "unsigned long gfx_checksum(void);\n"
            "#endif\n"
            "#endif\n";
    }
    if (strcmp(name, "wchar.h") == 0) {
        return
            "#ifndef _SGCC_WCHAR_H\n"
            "#define _SGCC_WCHAR_H\n"
            "#include <stddef.h>\n"
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#include <stdint.h>\n"
            "#include <time.h>\n"
            "#include <errno.h>\n"
            "#ifndef NULL\n"
            "#define NULL ((void *)0)\n"
            "#endif\n"
            "#ifndef WEOF\n"
            "#define WEOF (-1)\n"
            "#endif\n"
            "#ifndef WCHAR_MIN\n"
            "#define WCHAR_MIN INT32_MIN\n"
            "#define WCHAR_MAX INT32_MAX\n"
            "#endif\n"
            "typedef unsigned int size_t;\n"
            "#ifndef _SGCC_WCHAR_T_DEFINED\n"
            "#define _SGCC_WCHAR_T_DEFINED\n"
            "typedef int wchar_t;\n"
            "#endif\n"
            "typedef int wint_t;\n"
            "typedef struct {\n"
            "  unsigned int need;\n"
            "  unsigned int have;\n"
            "  unsigned int acc;\n"
            "  unsigned char bytes[4];\n"
            "} mbstate_t;\n"
            "\n"
            "static int _sgcc_utf8_enc(unsigned int cp, char *out) {\n"
            "  if (cp < 0x80u) { out[0] = (char)cp; return 1; }\n"
            "  if (cp < 0x800u) {\n"
            "    out[0] = (char)(0xC0u | (cp >> 6));\n"
            "    out[1] = (char)(0x80u | (cp & 0x3Fu));\n"
            "    return 2;\n"
            "  }\n"
            "  if (cp < 0x10000u) {\n"
            "    if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;\n"
            "    out[0] = (char)(0xE0u | (cp >> 12));\n"
            "    out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));\n"
            "    out[2] = (char)(0x80u | (cp & 0x3Fu));\n"
            "    return 3;\n"
            "  }\n"
            "  if (cp <= 0x10FFFFu) {\n"
            "    out[0] = (char)(0xF0u | (cp >> 18));\n"
            "    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));\n"
            "    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));\n"
            "    out[3] = (char)(0x80u | (cp & 0x3Fu));\n"
            "    return 4;\n"
            "  }\n"
            "  return 0;\n"
            "}\n"
            "static unsigned int _sgcc_utf8_dec1(const unsigned char *s, int *len) {\n"
            "  unsigned int b0 = s[0];\n"
            "  if (b0 < 0x80u) { *len = 1; return b0; }\n"
            "  if ((b0 & 0xE0u) == 0xC0u && s[1]) {\n"
            "    *len = 2;\n"
            "    return ((b0 & 0x1Fu) << 6) | (s[1] & 0x3Fu);\n"
            "  }\n"
            "  if ((b0 & 0xF0u) == 0xE0u && s[1] && s[2]) {\n"
            "    *len = 3;\n"
            "    return ((b0 & 0x0Fu) << 12) | ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);\n"
            "  }\n"
            "  if ((b0 & 0xF8u) == 0xF0u && s[1] && s[2] && s[3]) {\n"
            "    *len = 4;\n"
            "    return ((b0 & 0x07u) << 18) | ((s[1] & 0x3Fu) << 12) |\n"
            "           ((s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);\n"
            "  }\n"
            "  *len = 1;\n"
            "  return 0xFFFDu;\n"
            "}\n"
            "\n"
            "static size_t wcslen(const wchar_t *s) {\n"
            "  size_t n = 0;\n"
            "  if (!s) return 0;\n"
            "  while (s[n]) n++;\n"
            "  return n;\n"
            "}\n"
            "static int wcscmp(const wchar_t *a, const wchar_t *b) {\n"
            "  while (*a && *a == *b) { a++; b++; }\n"
            "  return (int)(*a - *b);\n"
            "}\n"
            "static int wcsncmp(const wchar_t *a, const wchar_t *b, size_t n) {\n"
            "  while (n-- > 0) {\n"
            "    if (*a != *b) return (int)(*a - *b);\n"
            "    if (*a == 0) break;\n"
            "    a++; b++;\n"
            "  }\n"
            "  return 0;\n"
            "}\n"
            "static wchar_t *wcscpy(wchar_t *d, const wchar_t *s) {\n"
            "  wchar_t *r = d;\n"
            "  while ((*d++ = *s++) != 0) { }\n"
            "  return r;\n"
            "}\n"
            "static wchar_t *wcsncpy(wchar_t *d, const wchar_t *s, size_t n) {\n"
            "  wchar_t *r = d;\n"
            "  while (n > 0 && *s) { *d++ = *s++; n--; }\n"
            "  while (n-- > 0) *d++ = 0;\n"
            "  return r;\n"
            "}\n"
            "static wchar_t *wcscat(wchar_t *d, const wchar_t *s) {\n"
            "  wchar_t *p = d;\n"
            "  while (*p) p++;\n"
            "  while ((*p++ = *s++) != 0) { }\n"
            "  return d;\n"
            "}\n"
            "static wchar_t *wcsncat(wchar_t *d, const wchar_t *s, size_t n) {\n"
            "  wchar_t *p = d;\n"
            "  while (*p) p++;\n"
            "  while (n-- > 0 && *s) *p++ = *s++;\n"
            "  *p = 0;\n"
            "  return d;\n"
            "}\n"
            "static int wcscoll(const wchar_t *a, const wchar_t *b) { return wcscmp(a, b); }\n"
            "static size_t wcsxfrm(wchar_t *d, const wchar_t *s, size_t n) {\n"
            "  size_t len = wcslen(s);\n"
            "  if (d && n > 0) {\n"
            "    size_t i = 0;\n"
            "    while (i < len && i + 1 < n) { d[i] = s[i]; i++; }\n"
            "    d[i] = 0;\n"
            "  }\n"
            "  return len;\n"
            "}\n"
            "static wchar_t *wcschr(const wchar_t *s, wchar_t c) {\n"
            "  for (;;) {\n"
            "    if (*s == c) return (wchar_t *)s;\n"
            "    if (*s == 0) return NULL;\n"
            "    s++;\n"
            "  }\n"
            "}\n"
            "static wchar_t *wcsrchr(const wchar_t *s, wchar_t c) {\n"
            "  wchar_t *r = NULL;\n"
            "  for (;;) {\n"
            "    if (*s == c) r = (wchar_t *)s;\n"
            "    if (*s == 0) return r;\n"
            "    s++;\n"
            "  }\n"
            "}\n"
            "static size_t wcscspn(const wchar_t *s, const wchar_t *rej) {\n"
            "  size_t n = 0;\n"
            "  while (s[n]) {\n"
            "    const wchar_t *r = rej;\n"
            "    while (*r) { if (s[n] == *r) return n; r++; }\n"
            "    n++;\n"
            "  }\n"
            "  return n;\n"
            "}\n"
            "static wchar_t *wcspbrk(const wchar_t *s, const wchar_t *acc) {\n"
            "  for (; *s; s++) {\n"
            "    const wchar_t *a = acc;\n"
            "    while (*a) { if (*s == *a) return (wchar_t *)s; a++; }\n"
            "  }\n"
            "  return NULL;\n"
            "}\n"
            "static size_t wcsspn(const wchar_t *s, const wchar_t *acc) {\n"
            "  size_t n = 0;\n"
            "  while (s[n]) {\n"
            "    const wchar_t *a = acc;\n"
            "    int found = 0;\n"
            "    while (*a) { if (s[n] == *a) { found = 1; break; } a++; }\n"
            "    if (!found) break;\n"
            "    n++;\n"
            "  }\n"
            "  return n;\n"
            "}\n"
            "static wchar_t *wcsstr(const wchar_t *hay, const wchar_t *ndl) {\n"
            "  if (!*ndl) return (wchar_t *)hay;\n"
            "  for (; *hay; hay++) {\n"
            "    const wchar_t *h = hay, *n = ndl;\n"
            "    while (*h && *n && *h == *n) { h++; n++; }\n"
            "    if (!*n) return (wchar_t *)hay;\n"
            "  }\n"
            "  return NULL;\n"
            "}\n"
            "static wchar_t *wcstok(wchar_t *s, const wchar_t *delim, wchar_t **ptr) {\n"
            "  if (!s) s = ptr ? *ptr : NULL;\n"
            "  if (!s) return NULL;\n"
            "  while (*s) {\n"
            "    const wchar_t *d = delim;\n"
            "    int isd = 0;\n"
            "    while (*d) { if (*s == *d) { isd = 1; break; } d++; }\n"
            "    if (!isd) break;\n"
            "    s++;\n"
            "  }\n"
            "  if (*s == 0) {\n"
            "    if (ptr) *ptr = s;\n"
            "    return NULL;\n"
            "  }\n"
            "  wchar_t *tok = s;\n"
            "  while (*s) {\n"
            "    const wchar_t *d = delim;\n"
            "    int isd = 0;\n"
            "    while (*d) { if (*s == *d) { isd = 1; break; } d++; }\n"
            "    if (isd) {\n"
            "      *s = 0;\n"
            "      if (ptr) *ptr = s + 1;\n"
            "      return tok;\n"
            "    }\n"
            "    s++;\n"
            "  }\n"
            "  if (ptr) *ptr = s;\n"
            "  return tok;\n"
            "}\n"
            "static wchar_t *wmemchr(const wchar_t *s, wchar_t c, size_t n) {\n"
            "  size_t i;\n"
            "  for (i = 0; i < n; i++) if (s[i] == c) return (wchar_t *)(s + i);\n"
            "  return NULL;\n"
            "}\n"
            "static int wmemcmp(const wchar_t *a, const wchar_t *b, size_t n) {\n"
            "  size_t i;\n"
            "  for (i = 0; i < n; i++) if (a[i] != b[i]) return (int)(a[i] - b[i]);\n"
            "  return 0;\n"
            "}\n"
            "static wchar_t *wmemcpy(wchar_t *d, const wchar_t *s, size_t n) {\n"
            "  size_t i;\n"
            "  for (i = 0; i < n; i++) d[i] = s[i];\n"
            "  return d;\n"
            "}\n"
            "static wchar_t *wmemmove(wchar_t *d, const wchar_t *s, size_t n) {\n"
            "  if (d < s) { for (size_t i = 0; i < n; i++) d[i] = s[i]; }\n"
            "  else if (d > s) { while (n-- > 0) d[n] = s[n]; }\n"
            "  return d;\n"
            "}\n"
            "static wchar_t *wmemset(wchar_t *d, wchar_t c, size_t n) {\n"
            "  size_t i;\n"
            "  for (i = 0; i < n; i++) d[i] = c;\n"
            "  return d;\n"
            "}\n"
            "\n"
            "static int mbsinit(const mbstate_t *ps) {\n"
            "  if (!ps) return 1;\n"
            "  return ps->have == 0 && ps->need == 0 && ps->acc == 0;\n"
            "}\n"
            "static size_t mbrtowc(wchar_t *pwc, const char *s, size_t n, mbstate_t *ps) {\n"
            "  static mbstate_t defps;\n"
            "  mbstate_t *st = ps ? ps : &defps;\n"
            "  const char *p = s;\n"
            "  size_t avail = n;\n"
            "  if (!s) { p = \"\"; avail = 1; }\n"
            "  size_t used = 0;\n"
            "  if (st->have == 0) {\n"
            "    if (avail == 0) return (size_t)-2;\n"
            "    unsigned char b = (unsigned char)p[used++];\n"
            "    if (b == 0) {\n"
            "      if (pwc) *pwc = 0;\n"
            "      st->need = st->have = st->acc = 0;\n"
            "      return 0;\n"
            "    }\n"
            "    if (b < 0x80u) {\n"
            "      if (pwc) *pwc = (wchar_t)b;\n"
            "      st->need = st->have = st->acc = 0;\n"
            "      return used;\n"
            "    }\n"
            "    if ((b & 0xE0u) == 0xC0u) { st->need = 2; st->acc = b & 0x1Fu; }\n"
            "    else if ((b & 0xF0u) == 0xE0u) { st->need = 3; st->acc = b & 0x0Fu; }\n"
            "    else if ((b & 0xF8u) == 0xF0u) { st->need = 4; st->acc = b & 0x07u; }\n"
            "    else {\n"
            "      errno = EILSEQ;\n"
            "      st->need = st->have = st->acc = 0;\n"
            "      return (size_t)-1;\n"
            "    }\n"
            "    st->have = 1;\n"
            "  }\n"
            "  while (st->have < st->need) {\n"
            "    if (used >= avail) return (size_t)-2;\n"
            "    unsigned char b = (unsigned char)p[used++];\n"
            "    if ((b & 0xC0u) != 0x80u) {\n"
            "      errno = EILSEQ;\n"
            "      st->need = st->have = st->acc = 0;\n"
            "      return (size_t)-1;\n"
            "    }\n"
            "    st->acc = (st->acc << 6) | (b & 0x3Fu);\n"
            "    st->have++;\n"
            "  }\n"
            "  unsigned int cp = st->acc;\n"
            "  unsigned int need = st->need;\n"
            "  st->need = st->have = st->acc = 0;\n"
            "  if ((need == 2 && cp < 0x80u) || (need == 3 && cp < 0x800u) ||\n"
            "      (need == 4 && cp < 0x10000u) || cp > 0x10FFFFu ||\n"
            "      (cp >= 0xD800u && cp <= 0xDFFFu)) {\n"
            "    errno = EILSEQ;\n"
            "    return (size_t)-1;\n"
            "  }\n"
            "  if (pwc) *pwc = (wchar_t)cp;\n"
            "  return used;\n"
            "}\n"
            "static size_t mbrlen(const char *s, size_t n, mbstate_t *ps) {\n"
            "  return mbrtowc(NULL, s, n, ps);\n"
            "}\n"
            "static size_t wcrtomb(char *s, wchar_t wc, mbstate_t *ps) {\n"
            "  if (ps) { ps->need = ps->have = ps->acc = 0; }\n"
            "  if (!s) return 1;\n"
            "  if (wc < 0 || (unsigned int)wc > 0x10FFFFu ||\n"
            "      ((unsigned int)wc >= 0xD800u && (unsigned int)wc <= 0xDFFFu)) {\n"
            "    errno = EILSEQ;\n"
            "    return (size_t)-1;\n"
            "  }\n"
            "  int len = _sgcc_utf8_enc((unsigned int)wc, s);\n"
            "  if (len <= 0) { errno = EILSEQ; return (size_t)-1; }\n"
            "  return (size_t)len;\n"
            "}\n"
            "static wint_t btowc(int c) {\n"
            "  if (c == EOF) return WEOF;\n"
            "  if (c >= 0 && c < 128) return (wint_t)c;\n"
            "  return WEOF;\n"
            "}\n"
            "static int wctob(wint_t c) {\n"
            "  if (c >= 0 && c < 128) return (int)c;\n"
            "  return EOF;\n"
            "}\n"
            "static size_t mbsrtowcs(wchar_t *dst, const char **src, size_t len, mbstate_t *ps) {\n"
            "  static mbstate_t defps;\n"
            "  mbstate_t *st = ps ? ps : &defps;\n"
            "  if (!src || !*src) return 0;\n"
            "  const char *p = *src;\n"
            "  size_t count = 0;\n"
            "  for (;;) {\n"
            "    if (dst && count >= len) { *src = p; return count; }\n"
            "    wchar_t wc = 0;\n"
            "    size_t r = mbrtowc(&wc, p, 4, st);\n"
            "    if (r == (size_t)-1) { *src = p; return (size_t)-1; }\n"
            "    if (r == (size_t)-2) { *src = p; errno = EILSEQ; return (size_t)-1; }\n"
            "    if (r == 0) {\n"
            "      if (dst && count < len) { dst[count] = 0; *src = NULL; }\n"
            "      else { *src = p; }\n"
            "      return count;\n"
            "    }\n"
            "    if (dst) {\n"
            "      if (count < len) { dst[count] = wc; count++; }\n"
            "      else { *src = p; return count; }\n"
            "    } else {\n"
            "      count++;\n"
            "    }\n"
            "    p += r;\n"
            "  }\n"
            "}\n"
            "static size_t wcsrtombs(char *dst, const wchar_t **src, size_t len, mbstate_t *ps) {\n"
            "  if (ps) { ps->need = ps->have = ps->acc = 0; }\n"
            "  if (!src || !*src) return 0;\n"
            "  const wchar_t *p = *src;\n"
            "  size_t count = 0;\n"
            "  for (;;) {\n"
            "    if (dst && count >= len) { *src = p; return count; }\n"
            "    wchar_t wc = *p;\n"
            "    if (wc == 0) {\n"
            "      if (dst) {\n"
            "        if (count < len) { dst[count] = 0; *src = NULL; }\n"
            "        else *src = p;\n"
            "      }\n"
            "      return count;\n"
            "    }\n"
            "    char tmp[4];\n"
            "    size_t e = wcrtomb(tmp, wc, NULL);\n"
            "    if (e == (size_t)-1) { *src = p; return (size_t)-1; }\n"
            "    if (dst && count + e > len) { *src = p; return count; }\n"
            "    if (dst) { memcpy(dst + count, tmp, e); }\n"
            "    count += e;\n"
            "    p++;\n"
            "  }\n"
            "}\n"
            "\n"
            "static size_t _sgcc_wcs_ascii(const wchar_t *s, char *buf, size_t cap) {\n"
            "  size_t i = 0;\n"
            "  if (cap == 0) return 0;\n"
            "  while (s && s[i] && s[i] >= 0 && s[i] < 128 && i + 1 < cap) {\n"
            "    buf[i] = (char)s[i];\n"
            "    i++;\n"
            "  }\n"
            "  buf[i] = 0;\n"
            "  return i;\n"
            "}\n"
            "static double wcstod(const wchar_t *s, wchar_t **endp) {\n"
            "  char buf[256];\n"
            "  _sgcc_wcs_ascii(s, buf, sizeof buf);\n"
            "  char *e = buf;\n"
            "  double v = strtod(buf, &e);\n"
            "  if (endp) *endp = (wchar_t *)(s + (e - buf));\n"
            "  return v;\n"
            "}\n"
            "static float wcstof(const wchar_t *s, wchar_t **endp) {\n"
            "  return (float)wcstod(s, endp);\n"
            "}\n"
            "static long double wcstold(const wchar_t *s, wchar_t **endp) {\n"
            "  return (long double)wcstod(s, endp);\n"
            "}\n"
            "static long wcstol(const wchar_t *s, wchar_t **endp, int base) {\n"
            "  char buf[256];\n"
            "  _sgcc_wcs_ascii(s, buf, sizeof buf);\n"
            "  char *e = buf;\n"
            "  long v = strtol(buf, &e, base);\n"
            "  if (endp) *endp = (wchar_t *)(s + (e - buf));\n"
            "  return v;\n"
            "}\n"
            "static long long wcstoll(const wchar_t *s, wchar_t **endp, int base) {\n"
            "  char buf[256];\n"
            "  _sgcc_wcs_ascii(s, buf, sizeof buf);\n"
            "  char *e = buf;\n"
            "  long long v = strtoll(buf, &e, base);\n"
            "  if (endp) *endp = (wchar_t *)(s + (e - buf));\n"
            "  return v;\n"
            "}\n"
            "static unsigned long wcstoul(const wchar_t *s, wchar_t **endp, int base) {\n"
            "  char buf[256];\n"
            "  _sgcc_wcs_ascii(s, buf, sizeof buf);\n"
            "  char *e = buf;\n"
            "  unsigned long v = strtoul(buf, &e, base);\n"
            "  if (endp) *endp = (wchar_t *)(s + (e - buf));\n"
            "  return v;\n"
            "}\n"
            "static unsigned long long wcstoull(const wchar_t *s, wchar_t **endp, int base) {\n"
            "  char buf[256];\n"
            "  _sgcc_wcs_ascii(s, buf, sizeof buf);\n"
            "  char *e = buf;\n"
            "  unsigned long long v = strtoull(buf, &e, base);\n"
            "  if (endp) *endp = (wchar_t *)(s + (e - buf));\n"
            "  return v;\n"
            "}\n"
            "\n"
            "static size_t wcsftime(wchar_t *dst, size_t max, const wchar_t *fmt,\n"
            "                       const struct tm *tm) {\n"
            "  char nfmt[256], nbuf[512];\n"
            "  size_t fi = 0;\n"
            "  for (size_t i = 0; fmt && fmt[i] && fi + 4 < sizeof nfmt; i++) {\n"
            "    unsigned int cp = (unsigned int)fmt[i];\n"
            "    if (cp < 128u) nfmt[fi++] = (char)cp;\n"
            "    else {\n"
            "      char e[4];\n"
            "      int n = _sgcc_utf8_enc(cp, e);\n"
            "      if (n <= 0) return 0;\n"
            "      for (int k = 0; k < n && fi + 4 < sizeof nfmt; k++) nfmt[fi++] = e[k];\n"
            "    }\n"
            "  }\n"
            "  nfmt[fi] = 0;\n"
            "  if (strftime(nbuf, sizeof nbuf, nfmt, tm) == 0) return 0;\n"
            "  size_t count = 0;\n"
            "  const unsigned char *p = (const unsigned char *)nbuf;\n"
            "  while (*p) {\n"
            "    int len = 1;\n"
            "    unsigned int cp = _sgcc_utf8_dec1(p, &len);\n"
            "    if (count + 1 >= max) return 0;\n"
            "    dst[count++] = (wchar_t)cp;\n"
            "    p += len;\n"
            "  }\n"
            "  if (count >= max) return 0;\n"
            "  dst[count] = 0;\n"
            "  return count;\n"
            "}\n"
            "\n"
            "typedef struct {\n"
            "  wchar_t *buf;\n"
            "  size_t cap;\n"
            "  size_t count;\n"
            "  FILE *fp;\n"
            "  int err;\n"
            "  int trunc;\n"
            "} _sgcc_wout_t;\n"
            "\n"
            "static void _sgcc_wout_ch(_sgcc_wout_t *o, wchar_t c) {\n"
            "  if (o->err) return;\n"
            "  if (o->fp) {\n"
            "    char b[4];\n"
            "    int n = _sgcc_utf8_enc((unsigned int)c, b);\n"
            "    if (n <= 0) { o->err = 1; return; }\n"
            "    for (int i = 0; i < n; i++) {\n"
            "      if (fputc((unsigned char)b[i], o->fp) == EOF) { o->err = 1; return; }\n"
            "    }\n"
            "  } else {\n"
            "    if (o->count < o->cap) o->buf[o->count] = c;\n"
            "    else o->trunc = 1;\n"
            "  }\n"
            "  o->count++;\n"
            "}\n"
            "static void _sgcc_wout_spaces(_sgcc_wout_t *o, int n) {\n"
            "  while (n-- > 0) _sgcc_wout_ch(o, L' ');\n"
            "}\n"
            "static void _sgcc_wnum_append(char *d, int *di, int v) {\n"
            "  char t[16];\n"
            "  int n = 0;\n"
            "  unsigned int u = v < 0 ? (unsigned int)(-(v + 1)) + 1u : (unsigned int)v;\n"
            "  if (u == 0) t[n++] = '0';\n"
            "  while (u) { t[n++] = (char)('0' + (u % 10u)); u /= 10u; }\n"
            "  while (n > 0) d[(*di)++] = t[--n];\n"
            "}\n"
            "static int _sgcc_vwprintf_core(_sgcc_wout_t *o, const wchar_t *fmt, va_list ap) {\n"
            "  const wchar_t *p = fmt;\n"
            "  while (*p && !o->err && !o->trunc) {\n"
            "    if (*p != L'%') {\n"
            "      _sgcc_wout_ch(o, *p++);\n"
            "      continue;\n"
            "    }\n"
            "    p++;\n"
            "    if (*p == L'%') {\n"
            "      _sgcc_wout_ch(o, L'%');\n"
            "      p++;\n"
            "      continue;\n"
            "    }\n"
            "    int left = 0, plus = 0, space = 0, alt = 0, zero = 0;\n"
            "    while (*p == L'-' || *p == L'+' || *p == L' ' || *p == L'#' || *p == L'0') {\n"
            "      if (*p == L'-') left = 1;\n"
            "      else if (*p == L'+') plus = 1;\n"
            "      else if (*p == L' ') space = 1;\n"
            "      else if (*p == L'#') alt = 1;\n"
            "      else if (*p == L'0') zero = 1;\n"
            "      p++;\n"
            "    }\n"
            "    int width = 0, have_width = 0, prec = -1, have_prec = 0;\n"
            "    if (*p == L'*') {\n"
            "      width = va_arg(ap, int);\n"
            "      if (width < 0) { left = 1; width = -width; }\n"
            "      have_width = 1;\n"
            "      p++;\n"
            "    } else if (*p >= L'0' && *p <= L'9') {\n"
            "      width = 0;\n"
            "      have_width = 1;\n"
            "      while (*p >= L'0' && *p <= L'9') { width = width * 10 + (int)(*p - L'0'); p++; }\n"
            "    }\n"
            "    if (*p == L'.') {\n"
            "      p++;\n"
            "      have_prec = 1;\n"
            "      if (*p == L'*') {\n"
            "        prec = va_arg(ap, int);\n"
            "        if (prec < 0) { prec = -1; have_prec = 0; }\n"
            "        p++;\n"
            "      } else {\n"
            "        prec = 0;\n"
            "        while (*p >= L'0' && *p <= L'9') { prec = prec * 10 + (int)(*p - L'0'); p++; }\n"
            "      }\n"
            "    }\n"
            "    char lstr[4];\n"
            "    int nlen = 0, lmod = 0;\n"
            "    if (*p == L'h') {\n"
            "      p++;\n"
            "      if (*p == L'h') { lstr[nlen++] = 'h'; lstr[nlen++] = 'h'; lmod = 1; p++; }\n"
            "      else { lstr[nlen++] = 'h'; lmod = 2; }\n"
            "    } else if (*p == L'l') {\n"
            "      p++;\n"
            "      if (*p == L'l') { lstr[nlen++] = 'l'; lstr[nlen++] = 'l'; lmod = 4; p++; }\n"
            "      else { lstr[nlen++] = 'l'; lmod = 3; }\n"
            "    } else if (*p == L'j') { lstr[nlen++] = 'j'; lmod = 5; p++; }\n"
            "    else if (*p == L'z' || *p == L't') { lstr[nlen++] = (char)*p; lmod = 6; p++; }\n"
            "    else if (*p == L'L') { lstr[nlen++] = 'L'; lmod = 7; p++; }\n"
            "    char conv = (char)*p;\n"
            "    if (!conv) break;\n"
            "    p++;\n"
            "    if (conv == 'n') {\n"
            "      void *vp = va_arg(ap, void *);\n"
            "      _sgcc_scan_n_assign(vp, lmod, (int)o->count);\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == 's' || conv == 'c') {\n"
            "      if (conv == 'c') {\n"
            "        int val = va_arg(ap, int);\n"
            "        wchar_t wc = (wchar_t)val;\n"
            "        int w = have_width ? width : 0;\n"
            "        if (w > 1 && !left) _sgcc_wout_spaces(o, w - 1);\n"
            "        _sgcc_wout_ch(o, wc);\n"
            "        if (w > 1 && left) _sgcc_wout_spaces(o, w - 1);\n"
            "      } else if (lmod == 3) {\n"
            "        const wchar_t *ws = va_arg(ap, const wchar_t *);\n"
            "        if (!ws) ws = L\"(null)\";\n"
            "        int slen = 0;\n"
            "        while (ws[slen] && (prec < 0 || slen < prec)) slen++;\n"
            "        int pad = (have_width && width > slen) ? width - slen : 0;\n"
            "        if (!left) _sgcc_wout_spaces(o, pad);\n"
            "        for (int i = 0; i < slen; i++) _sgcc_wout_ch(o, ws[i]);\n"
            "        if (left) _sgcc_wout_spaces(o, pad);\n"
            "      } else {\n"
            "        const char *cs = va_arg(ap, const char *);\n"
            "        if (!cs) cs = \"(null)\";\n"
            "        const unsigned char *q = (const unsigned char *)cs;\n"
            "        int maxb = (prec >= 0) ? prec : 0x7fffffff;\n"
            "        int slen = 0;\n"
            "        const unsigned char *scan = q;\n"
            "        while (*scan && maxb > 0) {\n"
            "          int len = 1;\n"
            "          (void)_sgcc_utf8_dec1(scan, &len);\n"
            "          if (len > maxb) break;\n"
            "          scan += len; maxb -= len; slen++;\n"
            "        }\n"
            "        int pad = (have_width && width > slen) ? width - slen : 0;\n"
            "        if (!left) _sgcc_wout_spaces(o, pad);\n"
            "        maxb = (prec >= 0) ? prec : 0x7fffffff;\n"
            "        while (*q && maxb > 0) {\n"
            "          int len = 1;\n"
            "          unsigned int cp = _sgcc_utf8_dec1(q, &len);\n"
            "          if (len > maxb) break;\n"
            "          _sgcc_wout_ch(o, (wchar_t)cp);\n"
            "          q += len; maxb -= len;\n"
            "        }\n"
            "        if (left) _sgcc_wout_spaces(o, pad);\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    char nspec[80];\n"
            "    int si = 0;\n"
            "    nspec[si++] = '%';\n"
            "    if (left) nspec[si++] = '-';\n"
            "    if (plus) nspec[si++] = '+';\n"
            "    if (space) nspec[si++] = ' ';\n"
            "    if (alt) nspec[si++] = '#';\n"
            "    if (zero) nspec[si++] = '0';\n"
            "    if (have_width) _sgcc_wnum_append(nspec, &si, width);\n"
            "    if (have_prec) { nspec[si++] = '.'; _sgcc_wnum_append(nspec, &si, prec); }\n"
            "    for (int i = 0; i < nlen; i++) nspec[si++] = lstr[i];\n"
            "    nspec[si++] = conv;\n"
            "    nspec[si] = 0;\n"
            "    char tmp[320];\n"
            "    int m = -1;\n"
            "    if (conv == 'p') {\n"
            "      void *vp = va_arg(ap, void *);\n"
            "      m = snprintf(tmp, sizeof tmp, nspec, vp);\n"
            "    } else if (conv == 'd' || conv == 'i') {\n"
            "      if (lmod == 0 || lmod == 1 || lmod == 2) {\n"
            "        int v = va_arg(ap, int);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      } else if (lmod == 3) {\n"
            "        long v = va_arg(ap, long);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      } else if (lmod == 4 || lmod == 5) {\n"
            "        long long v = va_arg(ap, long long);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      } else if (lmod == 6) {\n"
            "        ptrdiff_t v = va_arg(ap, ptrdiff_t);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      }\n"
            "    } else if (conv == 'u' || conv == 'o' || conv == 'x' || conv == 'X') {\n"
            "      if (lmod == 0 || lmod == 1 || lmod == 2) {\n"
            "        unsigned int v = va_arg(ap, unsigned int);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      } else if (lmod == 3) {\n"
            "        unsigned long v = va_arg(ap, unsigned long);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      } else if (lmod == 4 || lmod == 5) {\n"
            "        unsigned long long v = va_arg(ap, unsigned long long);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      } else if (lmod == 6) {\n"
            "        size_t v = va_arg(ap, size_t);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      }\n"
            "    } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||\n"
            "               conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {\n"
            "      if (lmod == 7) {\n"
            "        long double v = va_arg(ap, long double);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      } else {\n"
            "        double v = va_arg(ap, double);\n"
            "        m = snprintf(tmp, sizeof tmp, nspec, v);\n"
            "      }\n"
            "    } else {\n"
            "      _sgcc_wout_ch(o, L'%');\n"
            "      _sgcc_wout_ch(o, (wchar_t)conv);\n"
            "      continue;\n"
            "    }\n"
            "    if (m > 0) {\n"
            "      for (int i = 0; i < m && tmp[i]; i++)\n"
            "        _sgcc_wout_ch(o, (wchar_t)(unsigned char)tmp[i]);\n"
            "    }\n"
            "  }\n"
            "  if (o->err) return -1;\n"
            "  return (int)o->count;\n"
            "}\n"
            "static int vfwprintf(FILE *f, const wchar_t *fmt, va_list ap) {\n"
            "  _sgcc_wout_t o;\n"
            "  memset(&o, 0, sizeof o);\n"
            "  o.fp = f;\n"
            "  return _sgcc_vwprintf_core(&o, fmt, ap);\n"
            "}\n"
            "static int vswprintf(wchar_t *buf, size_t n, const wchar_t *fmt, va_list ap) {\n"
            "  if (!buf || n == 0) return -1;\n"
            "  _sgcc_wout_t o;\n"
            "  memset(&o, 0, sizeof o);\n"
            "  o.buf = buf;\n"
            "  o.cap = n;\n"
            "  int r = _sgcc_vwprintf_core(&o, fmt, ap);\n"
            "  if (r < 0 || o.trunc || o.count >= n) return -1;\n"
            "  buf[o.count] = 0;\n"
            "  return r;\n"
            "}\n"
            "static int fwprintf(FILE *f, const wchar_t *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfwprintf(f, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int swprintf(wchar_t *buf, size_t n, const wchar_t *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vswprintf(buf, n, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int vwprintf(const wchar_t *fmt, va_list ap) {\n"
            "  return vfwprintf(stdout, fmt, ap);\n"
            "}\n"
            "static int wprintf(const wchar_t *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfwprintf(stdout, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "\n"
            "typedef struct {\n"
            "  const wchar_t *s;\n"
            "  int pos;\n"
            "  FILE *f;\n"
            "  int consumed;\n"
            "  wchar_t unget[32];\n"
            "  int nunget;\n"
            "} _sgcc_wscan_t;\n"
            "static wchar_t _sgcc_wscan_get(_sgcc_wscan_t *in) {\n"
            "  if (in->nunget > 0) { in->consumed++; return in->unget[--in->nunget]; }\n"
            "  if (in->s) {\n"
            "    wchar_t c = in->s[in->pos];\n"
            "    if (c == 0) return WEOF;\n"
            "    in->pos++;\n"
            "    in->consumed++;\n"
            "    return c;\n"
            "  }\n"
            "  if (in->f) {\n"
            "    int b0 = fgetc(in->f);\n"
            "    if (b0 == EOF) return WEOF;\n"
            "    unsigned int cp = (unsigned int)b0;\n"
            "    if (b0 >= 0x80) {\n"
            "      int need = 0;\n"
            "      if ((b0 & 0xE0) == 0xC0) { need = 1; cp = (unsigned int)b0 & 0x1Fu; }\n"
            "      else if ((b0 & 0xF0) == 0xE0) { need = 2; cp = (unsigned int)b0 & 0x0Fu; }\n"
            "      else if ((b0 & 0xF8) == 0xF0) { need = 3; cp = (unsigned int)b0 & 0x07u; }\n"
            "      else { cp = 0xFFFDu; need = 0; }\n"
            "      for (int i = 0; i < need; i++) {\n"
            "        int b = fgetc(in->f);\n"
            "        if (b == EOF) break;\n"
            "        cp = (cp << 6) | ((unsigned int)b & 0x3Fu);\n"
            "      }\n"
            "    }\n"
            "    in->consumed++;\n"
            "    return (wchar_t)cp;\n"
            "  }\n"
            "  return WEOF;\n"
            "}\n"
            "static void _sgcc_wscan_unget(_sgcc_wscan_t *in, wchar_t c) {\n"
            "  if (c == WEOF) return;\n"
            "  if (in->nunget < 32) in->unget[in->nunget++] = c;\n"
            "  in->consumed--;\n"
            "}\n"
            "static int _sgcc_wscan_space(wchar_t c) {\n"
            "  return c == L' ' || c == L'\\t' || c == L'\\n' || c == L'\\r' ||\n"
            "         c == L'\\f' || c == L'\\v';\n"
            "}\n"
            "static int _sgcc_wscan_skipws(_sgcc_wscan_t *in) {\n"
            "  for (;;) {\n"
            "    wchar_t c = _sgcc_wscan_get(in);\n"
            "    if (c == WEOF) return EOF;\n"
            "    if (!_sgcc_wscan_space(c)) { _sgcc_wscan_unget(in, c); return 0; }\n"
            "  }\n"
            "}\n"
            "static int _sgcc_wscan_hex(wchar_t c) {\n"
            "  return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') ||\n"
            "         (c >= L'A' && c <= L'F');\n"
            "}\n"
            "static void _sgcc_wscan_store_utf8(char *dst, int *n, wchar_t wc) {\n"
            "  char tmp[4];\n"
            "  int e = _sgcc_utf8_enc((unsigned int)wc, tmp);\n"
            "  if (e <= 0) e = 1;\n"
            "  for (int i = 0; i < e; i++) dst[(*n)++] = tmp[i];\n"
            "}\n"
            "static int _sgcc_vwscan(_sgcc_wscan_t *in, const wchar_t *fmt, va_list ap) {\n"
            "  int assigned = 0;\n"
            "  int input_fail = 0;\n"
            "  const wchar_t *f = fmt;\n"
            "  while (*f && !input_fail) {\n"
            "    if (_sgcc_wscan_space(*f)) {\n"
            "      while (_sgcc_wscan_space(*f)) f++;\n"
            "      if (_sgcc_wscan_skipws(in) == EOF) { input_fail = 1; break; }\n"
            "      continue;\n"
            "    }\n"
            "    if (*f != L'%') {\n"
            "      wchar_t c = _sgcc_wscan_get(in);\n"
            "      if (c == WEOF) { input_fail = 1; break; }\n"
            "      if (c != *f) { _sgcc_wscan_unget(in, c); break; }\n"
            "      f++;\n"
            "      continue;\n"
            "    }\n"
            "    f++;\n"
            "    if (*f == L'%') {\n"
            "      wchar_t c = _sgcc_wscan_get(in);\n"
            "      if (c == WEOF) { input_fail = 1; break; }\n"
            "      if (c != L'%') { _sgcc_wscan_unget(in, c); break; }\n"
            "      f++;\n"
            "      continue;\n"
            "    }\n"
            "    int suppress = 0;\n"
            "    if (*f == L'*') { suppress = 1; f++; }\n"
            "    int width = -1;\n"
            "    if (*f >= L'0' && *f <= L'9') {\n"
            "      width = 0;\n"
            "      while (*f >= L'0' && *f <= L'9') {\n"
            "        width = width * 10 + (int)(*f - L'0');\n"
            "        if (width > 65535) width = 65535;\n"
            "        f++;\n"
            "      }\n"
            "    }\n"
            "    int lmod = 0;\n"
            "    if (*f == L'h') { f++; if (*f == L'h') { lmod = 1; f++; } else lmod = 2; }\n"
            "    else if (*f == L'l') { f++; if (*f == L'l') { lmod = 4; f++; } else lmod = 3; }\n"
            "    else if (*f == L'j') { lmod = 5; f++; }\n"
            "    else if (*f == L'z' || *f == L't') { lmod = 6; f++; }\n"
            "    else if (*f == L'L') { lmod = 7; f++; }\n"
            "    wchar_t conv = *f;\n"
            "    if (!conv) break;\n"
            "    f++;\n"
            "    if (conv == L'n') {\n"
            "      if (!suppress) {\n"
            "        void *vp = va_arg(ap, void *);\n"
            "        _sgcc_scan_n_assign(vp, lmod, in->consumed);\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv != L'c' && conv != L'[' && _sgcc_wscan_skipws(in) == EOF) {\n"
            "      input_fail = 1;\n"
            "      break;\n"
            "    }\n"
            "    if (conv == L'd' || conv == L'i' || conv == L'u' || conv == L'o' ||\n"
            "        conv == L'x' || conv == L'X' || conv == L'p') {\n"
            "      int base = 10;\n"
            "      if (conv == L'd' || conv == L'u') base = 10;\n"
            "      else if (conv == L'o') base = 8;\n"
            "      else if (conv == L'x' || conv == L'X' || conv == L'p') base = 16;\n"
            "      else base = 0;\n"
            "      char tok[128];\n"
            "      int n = 0;\n"
            "      int lim = (width < 0) ? 127 : (width < 127 ? width : 127);\n"
            "      for (;;) {\n"
            "        if (n >= lim) break;\n"
            "        wchar_t c = _sgcc_wscan_get(in);\n"
            "        if (c == WEOF) break;\n"
            "        int ok = 0;\n"
            "        if (c >= L'0' && c <= L'9') ok = 1;\n"
            "        else if (n == 0 && (c == L'+' || c == L'-')) ok = 1;\n"
            "        else if (base == 16 || base == 0) {\n"
            "          if (_sgcc_wscan_hex(c) || c == L'x' || c == L'X') ok = 1;\n"
            "        }\n"
            "        if (!ok) { _sgcc_wscan_unget(in, c); break; }\n"
            "        tok[n++] = (char)c;\n"
            "      }\n"
            "      tok[n] = 0;\n"
            "      if (n == 0) { if (in->s && in->s[in->pos] == 0) input_fail = 1; break; }\n"
            "      char *end = tok;\n"
            "      long long v = 0;\n"
            "      unsigned long long uv = 0;\n"
            "      int uns = (conv == L'u' || conv == L'o' || conv == L'x' || conv == L'X' || conv == L'p');\n"
            "      if (conv == L'p') uv = strtoull(tok, &end, 16);\n"
            "      else if (uns) uv = strtoull(tok, &end, base);\n"
            "      else v = strtoll(tok, &end, base);\n"
            "      int used = (int)(end - tok);\n"
            "      for (int k = n - 1; k >= used; k--) _sgcc_wscan_unget(in, (wchar_t)(unsigned char)tok[k]);\n"
            "      if (used == 0) break;\n"
            "      if (!suppress) {\n"
            "        void *vp = va_arg(ap, void *);\n"
            "        if (conv == L'p') { if (vp) *(void **)vp = (void *)(size_t)uv; }\n"
            "        else _sgcc_scan_assign_int(vp, lmod, v, uv, uns);\n"
            "        assigned++;\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == L'f' || conv == L'e' || conv == L'E' || conv == L'g' ||\n"
            "        conv == L'G' || conv == L'a' || conv == L'A') {\n"
            "      char tok[128];\n"
            "      int n = 0;\n"
            "      int lim = (width < 0) ? 127 : (width < 127 ? width : 127);\n"
            "      for (;;) {\n"
            "        if (n >= lim) break;\n"
            "        wchar_t c = _sgcc_wscan_get(in);\n"
            "        if (c == WEOF) break;\n"
            "        int ok = (c >= L'0' && c <= L'9') || c == L'+' || c == L'-' ||\n"
            "                 c == L'.' || c == L'e' || c == L'E' || c == L'p' || c == L'P' ||\n"
            "                 c == L'x' || c == L'X' || _sgcc_wscan_hex(c);\n"
            "        if (!ok) { _sgcc_wscan_unget(in, c); break; }\n"
            "        tok[n++] = (char)c;\n"
            "      }\n"
            "      tok[n] = 0;\n"
            "      if (n == 0) { if (in->s && in->s[in->pos] == 0) input_fail = 1; break; }\n"
            "      char *end = tok;\n"
            "      double v = strtod(tok, &end);\n"
            "      int used = (int)(end - tok);\n"
            "      for (int k = n - 1; k >= used; k--) _sgcc_wscan_unget(in, (wchar_t)(unsigned char)tok[k]);\n"
            "      if (used == 0) break;\n"
            "      if (!suppress) {\n"
            "        void *vp = va_arg(ap, void *);\n"
            "        if (vp) {\n"
            "          if (lmod == 7) *(long double *)vp = (long double)v;\n"
            "          else if (lmod == 3) *(double *)vp = v;\n"
            "          else *(float *)vp = (float)v;\n"
            "        }\n"
            "        assigned++;\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == L'c') {\n"
            "      int cnt = (width < 0) ? 1 : width;\n"
            "      if (lmod == 3) {\n"
            "        wchar_t *p = suppress ? NULL : (wchar_t *)va_arg(ap, void *);\n"
            "        int i;\n"
            "        for (i = 0; i < cnt; i++) {\n"
            "          wchar_t c = _sgcc_wscan_get(in);\n"
            "          if (c == WEOF) { if (i == 0) input_fail = 1; break; }\n"
            "          if (p) p[i] = c;\n"
            "        }\n"
            "        if (input_fail) break;\n"
            "        if (!suppress && cnt > 0) assigned++;\n"
            "      } else {\n"
            "        char *p = suppress ? NULL : (char *)va_arg(ap, void *);\n"
            "        int bn = 0, i;\n"
            "        for (i = 0; i < cnt; i++) {\n"
            "          wchar_t c = _sgcc_wscan_get(in);\n"
            "          if (c == WEOF) { if (i == 0) input_fail = 1; break; }\n"
            "          if (p) _sgcc_wscan_store_utf8(p, &bn, c);\n"
            "        }\n"
            "        if (input_fail) break;\n"
            "        if (!suppress && cnt > 0) assigned++;\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == L's') {\n"
            "      if (lmod == 3) {\n"
            "        wchar_t *p = suppress ? NULL : (wchar_t *)va_arg(ap, void *);\n"
            "        int cnt = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          wchar_t c = _sgcc_wscan_get(in);\n"
            "          if (c == WEOF) break;\n"
            "          if (_sgcc_wscan_space(c)) { _sgcc_wscan_unget(in, c); break; }\n"
            "          if (p) p[cnt] = c;\n"
            "          cnt++;\n"
            "        }\n"
            "        if (cnt == 0) { if (in->s && in->s[in->pos] == 0) input_fail = 1; break; }\n"
            "        if (!suppress) { p[cnt] = 0; assigned++; }\n"
            "      } else {\n"
            "        char *p = suppress ? NULL : (char *)va_arg(ap, void *);\n"
            "        int cnt = 0, bn = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          wchar_t c = _sgcc_wscan_get(in);\n"
            "          if (c == WEOF) break;\n"
            "          if (_sgcc_wscan_space(c)) { _sgcc_wscan_unget(in, c); break; }\n"
            "          if (p) _sgcc_wscan_store_utf8(p, &bn, c);\n"
            "          cnt++;\n"
            "        }\n"
            "        if (cnt == 0) { if (in->s && in->s[in->pos] == 0) input_fail = 1; break; }\n"
            "        if (!suppress) { p[bn] = 0; assigned++; }\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    if (conv == L'[') {\n"
            "      unsigned char set[256];\n"
            "      memset(set, 0, sizeof set);\n"
            "      int inv = 0;\n"
            "      if (*f == L'^') { inv = 1; f++; }\n"
            "      if (*f == L']') { set[']'] = 1; f++; }\n"
            "      while (*f && *f != L']') {\n"
            "        if (f[1] == L'-' && f[2] && f[2] != L']') {\n"
            "          unsigned char a = (unsigned char)f[0], b = (unsigned char)f[2];\n"
            "          int ci;\n"
            "          for (ci = a; ci <= b; ci++) set[ci] = 1;\n"
            "          f += 3;\n"
            "        } else {\n"
            "          if (*f < 128) set[(unsigned char)*f] = 1;\n"
            "          f++;\n"
            "        }\n"
            "      }\n"
            "      if (*f == L']') f++;\n"
            "      if (lmod == 3) {\n"
            "        wchar_t *p = suppress ? NULL : (wchar_t *)va_arg(ap, void *);\n"
            "        int cnt = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          wchar_t c = _sgcc_wscan_get(in);\n"
            "          if (c == WEOF) break;\n"
            "          int in_set = (c >= 0 && c < 128) ? (set[(unsigned char)c] != 0) : 0;\n"
            "          if (inv) in_set = !in_set;\n"
            "          if (!in_set) { _sgcc_wscan_unget(in, c); break; }\n"
            "          if (p) p[cnt] = c;\n"
            "          cnt++;\n"
            "        }\n"
            "        if (cnt == 0) { if (in->s && in->s[in->pos] == 0) input_fail = 1; break; }\n"
            "        if (!suppress) { p[cnt] = 0; assigned++; }\n"
            "      } else {\n"
            "        char *p = suppress ? NULL : (char *)va_arg(ap, void *);\n"
            "        int cnt = 0, bn = 0;\n"
            "        for (;;) {\n"
            "          if (width >= 0 && cnt >= width) break;\n"
            "          wchar_t c = _sgcc_wscan_get(in);\n"
            "          if (c == WEOF) break;\n"
            "          int in_set = (c >= 0 && c < 128) ? (set[(unsigned char)c] != 0) : 0;\n"
            "          if (inv) in_set = !in_set;\n"
            "          if (!in_set) { _sgcc_wscan_unget(in, c); break; }\n"
            "          if (p) _sgcc_wscan_store_utf8(p, &bn, c);\n"
            "          cnt++;\n"
            "        }\n"
            "        if (cnt == 0) { if (in->s && in->s[in->pos] == 0) input_fail = 1; break; }\n"
            "        if (!suppress) { p[bn] = 0; assigned++; }\n"
            "      }\n"
            "      continue;\n"
            "    }\n"
            "    break;\n"
            "  }\n"
            "  if (assigned > 0) return assigned;\n"
            "  if (input_fail) return EOF;\n"
            "  return 0;\n"
            "}\n"
            "static int vswscanf(const wchar_t *s, const wchar_t *fmt, va_list ap) {\n"
            "  _sgcc_wscan_t in;\n"
            "  memset(&in, 0, sizeof in);\n"
            "  in.s = s;\n"
            "  return _sgcc_vwscan(&in, fmt, ap);\n"
            "}\n"
            "static int vfwscanf(FILE *f, const wchar_t *fmt, va_list ap) {\n"
            "  _sgcc_wscan_t in;\n"
            "  memset(&in, 0, sizeof in);\n"
            "  in.f = f;\n"
            "  return _sgcc_vwscan(&in, fmt, ap);\n"
            "}\n"
            "static int swscanf(const wchar_t *s, const wchar_t *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vswscanf(s, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int fwscanf(FILE *f, const wchar_t *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfwscanf(f, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "static int vwscanf(const wchar_t *fmt, va_list ap) {\n"
            "  return vfwscanf(stdin, fmt, ap);\n"
            "}\n"
            "static int wscanf(const wchar_t *fmt, ...) {\n"
            "  va_list ap;\n"
            "  va_start(ap, fmt);\n"
            "  int r = vfwscanf(stdin, fmt, ap);\n"
            "  va_end(ap);\n"
            "  return r;\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "errno.h") == 0) {
        return
            "#ifndef _SGCC_ERRNO_H\n"
            "#define _SGCC_ERRNO_H\n"
            "extern int errno;\n"
            "#define EPERM 1\n"
            "#define ENOENT 2\n"
            "#define EIO 5\n"
            "#define E2BIG 7\n"
            "#define EBADF 9\n"
            "#define ENOMEM 12\n"
            "#define EACCES 13\n"
            "#define EEXIST 17\n"
            "#define EINVAL 22\n"
            "#define ENOSPC 28\n"
            "#define EROFS 30\n"
            "#define EDOM 33\n"
            "#define ERANGE 34\n"
            "#define EILSEQ 84\n"
            "#endif\n";
    }
    if (strcmp(name, "float.h") == 0) {
        return
            "#ifndef _SGCC_FLOAT_H\n"
            "#define _SGCC_FLOAT_H\n"
            "#define FLT_RADIX 2\n"
            "#define FLT_MANT_DIG 24\n"
            "#define DBL_MANT_DIG 53\n"
            "#define LDBL_MANT_DIG 53\n"
            "#define FLT_DIG 6\n"
            "#define DBL_DIG 15\n"
            "#define LDBL_DIG 15\n"
            "#define FLT_MIN_EXP (-125)\n"
            "#define FLT_MIN_10_EXP (-37)\n"
            "#define FLT_MAX_EXP 128\n"
            "#define FLT_MAX_10_EXP 38\n"
            "#define FLT_MAX 3.4028234e+38f\n"
            "#define FLT_EPSILON 1.1920929e-7f\n"
            "#define FLT_MIN 1.1754944e-38f\n"
            "#define DBL_MIN_EXP (-1021)\n"
            "#define DBL_MIN_10_EXP (-307)\n"
            "#define DBL_MAX_EXP 1024\n"
            "#define DBL_MAX_10_EXP 308\n"
            "#define DBL_MAX 1.7976931348623157e+308\n"
            "#define DBL_EPSILON 2.2204460492503131e-16\n"
            "#define DBL_MIN 2.2250738585072014e-308\n"
            "#define LDBL_MIN_EXP (-1021)\n"
            "#define LDBL_MIN_10_EXP (-307)\n"
            "#define LDBL_MAX_EXP 1024\n"
            "#define LDBL_MAX_10_EXP 308\n"
            "#define LDBL_MAX 1.7976931348623157e+308\n"
            "#define LDBL_EPSILON 2.2204460492503131e-16\n"
            "#define LDBL_MIN 2.2250738585072014e-308\n"
            "#define FLT_ROUNDS 1\n"
            "#define FLT_EVAL_METHOD 0\n"
            "#define DECIMAL_DIG 17\n"
            "#endif\n";
    }
    if (strcmp(name, "inttypes.h") == 0) {
        return
            "#ifndef _SGCC_INTTYPES_H\n"
            "#define _SGCC_INTTYPES_H\n"
            "#include <stdint.h>\n"
            "#include <stddef.h>\n"
            "#include <stdlib.h>\n"
            "typedef struct { intmax_t quot; intmax_t rem; } imaxdiv_t;\n"
            "#if __SIZEOF_INT__ >= 4\n"
            "#define PRId8 \"hhd\"\n"
            "#define PRId16 \"hd\"\n"
            "#define PRId32 \"d\"\n"
            "#define PRId64 \"lld\"\n"
            "#define PRIdLEAST8 \"hhd\"\n"
            "#define PRIdLEAST16 \"hd\"\n"
            "#define PRIdLEAST32 \"d\"\n"
            "#define PRIdLEAST64 \"lld\"\n"
            "#define PRIdFAST8 \"hhd\"\n"
            "#define PRIdFAST16 \"hd\"\n"
            "#define PRIdFAST32 \"d\"\n"
            "#define PRIdFAST64 \"lld\"\n"
            "#define PRIdMAX \"lld\"\n"
            "#define PRIdPTR \"d\"\n"
            "#define PRIi8 \"hhi\"\n"
            "#define PRIi16 \"hi\"\n"
            "#define PRIi32 \"i\"\n"
            "#define PRIi64 \"lli\"\n"
            "#define PRIiLEAST8 \"hhi\"\n"
            "#define PRIiLEAST16 \"hi\"\n"
            "#define PRIiLEAST32 \"i\"\n"
            "#define PRIiLEAST64 \"lli\"\n"
            "#define PRIiFAST8 \"hhi\"\n"
            "#define PRIiFAST16 \"hi\"\n"
            "#define PRIiFAST32 \"i\"\n"
            "#define PRIiFAST64 \"lli\"\n"
            "#define PRIiMAX \"lli\"\n"
            "#define PRIiPTR \"i\"\n"
            "#define PRIo8 \"hho\"\n"
            "#define PRIo16 \"ho\"\n"
            "#define PRIo32 \"o\"\n"
            "#define PRIo64 \"llo\"\n"
            "#define PRIoLEAST8 \"hho\"\n"
            "#define PRIoLEAST16 \"ho\"\n"
            "#define PRIoLEAST32 \"o\"\n"
            "#define PRIoLEAST64 \"llo\"\n"
            "#define PRIoFAST8 \"hho\"\n"
            "#define PRIoFAST16 \"ho\"\n"
            "#define PRIoFAST32 \"o\"\n"
            "#define PRIoFAST64 \"llo\"\n"
            "#define PRIoMAX \"llo\"\n"
            "#define PRIoPTR \"o\"\n"
            "#define PRIu8 \"hhu\"\n"
            "#define PRIu16 \"hu\"\n"
            "#define PRIu32 \"u\"\n"
            "#define PRIu64 \"llu\"\n"
            "#define PRIuLEAST8 \"hhu\"\n"
            "#define PRIuLEAST16 \"hu\"\n"
            "#define PRIuLEAST32 \"u\"\n"
            "#define PRIuLEAST64 \"llu\"\n"
            "#define PRIuFAST8 \"hhu\"\n"
            "#define PRIuFAST16 \"hu\"\n"
            "#define PRIuFAST32 \"u\"\n"
            "#define PRIuFAST64 \"llu\"\n"
            "#define PRIuMAX \"llu\"\n"
            "#define PRIuPTR \"u\"\n"
            "#define PRIx8 \"hhx\"\n"
            "#define PRIx16 \"hx\"\n"
            "#define PRIx32 \"x\"\n"
            "#define PRIx64 \"llx\"\n"
            "#define PRIxLEAST8 \"hhx\"\n"
            "#define PRIxLEAST16 \"hx\"\n"
            "#define PRIxLEAST32 \"x\"\n"
            "#define PRIxLEAST64 \"llx\"\n"
            "#define PRIxFAST8 \"hhx\"\n"
            "#define PRIxFAST16 \"hx\"\n"
            "#define PRIxFAST32 \"x\"\n"
            "#define PRIxFAST64 \"llx\"\n"
            "#define PRIxMAX \"llx\"\n"
            "#define PRIxPTR \"x\"\n"
            "#define PRIX8 \"hhX\"\n"
            "#define PRIX16 \"hX\"\n"
            "#define PRIX32 \"X\"\n"
            "#define PRIX64 \"llX\"\n"
            "#define PRIXLEAST8 \"hhX\"\n"
            "#define PRIXLEAST16 \"hX\"\n"
            "#define PRIXLEAST32 \"X\"\n"
            "#define PRIXLEAST64 \"llX\"\n"
            "#define PRIXFAST8 \"hhX\"\n"
            "#define PRIXFAST16 \"hX\"\n"
            "#define PRIXFAST32 \"X\"\n"
            "#define PRIXFAST64 \"llX\"\n"
            "#define PRIXMAX \"llX\"\n"
            "#define PRIXPTR \"X\"\n"
            "#define SCNd8 \"hhd\"\n"
            "#define SCNd16 \"hd\"\n"
            "#define SCNd32 \"d\"\n"
            "#define SCNd64 \"lld\"\n"
            "#define SCNdLEAST8 \"hhd\"\n"
            "#define SCNdLEAST16 \"hd\"\n"
            "#define SCNdLEAST32 \"d\"\n"
            "#define SCNdLEAST64 \"lld\"\n"
            "#define SCNdFAST8 \"hhd\"\n"
            "#define SCNdFAST16 \"hd\"\n"
            "#define SCNdFAST32 \"d\"\n"
            "#define SCNdFAST64 \"lld\"\n"
            "#define SCNdMAX \"lld\"\n"
            "#define SCNdPTR \"d\"\n"
            "#define SCNi8 \"hhi\"\n"
            "#define SCNi16 \"hi\"\n"
            "#define SCNi32 \"i\"\n"
            "#define SCNi64 \"lli\"\n"
            "#define SCNiLEAST8 \"hhi\"\n"
            "#define SCNiLEAST16 \"hi\"\n"
            "#define SCNiLEAST32 \"i\"\n"
            "#define SCNiLEAST64 \"lli\"\n"
            "#define SCNiFAST8 \"hhi\"\n"
            "#define SCNiFAST16 \"hi\"\n"
            "#define SCNiFAST32 \"i\"\n"
            "#define SCNiFAST64 \"lli\"\n"
            "#define SCNiMAX \"lli\"\n"
            "#define SCNiPTR \"i\"\n"
            "#define SCNo8 \"hho\"\n"
            "#define SCNo16 \"ho\"\n"
            "#define SCNo32 \"o\"\n"
            "#define SCNo64 \"llo\"\n"
            "#define SCNoLEAST8 \"hho\"\n"
            "#define SCNoLEAST16 \"ho\"\n"
            "#define SCNoLEAST32 \"o\"\n"
            "#define SCNoLEAST64 \"llo\"\n"
            "#define SCNoFAST8 \"hho\"\n"
            "#define SCNoFAST16 \"ho\"\n"
            "#define SCNoFAST32 \"o\"\n"
            "#define SCNoFAST64 \"llo\"\n"
            "#define SCNoMAX \"llo\"\n"
            "#define SCNoPTR \"o\"\n"
            "#define SCNu8 \"hhu\"\n"
            "#define SCNu16 \"hu\"\n"
            "#define SCNu32 \"u\"\n"
            "#define SCNu64 \"llu\"\n"
            "#define SCNuLEAST8 \"hhu\"\n"
            "#define SCNuLEAST16 \"hu\"\n"
            "#define SCNuLEAST32 \"u\"\n"
            "#define SCNuLEAST64 \"llu\"\n"
            "#define SCNuFAST8 \"hhu\"\n"
            "#define SCNuFAST16 \"hu\"\n"
            "#define SCNuFAST32 \"u\"\n"
            "#define SCNuFAST64 \"llu\"\n"
            "#define SCNuMAX \"llu\"\n"
            "#define SCNuPTR \"u\"\n"
            "#define SCNx8 \"hhx\"\n"
            "#define SCNx16 \"hx\"\n"
            "#define SCNx32 \"x\"\n"
            "#define SCNx64 \"llx\"\n"
            "#define SCNxLEAST8 \"hhx\"\n"
            "#define SCNxLEAST16 \"hx\"\n"
            "#define SCNxLEAST32 \"x\"\n"
            "#define SCNxLEAST64 \"llx\"\n"
            "#define SCNxFAST8 \"hhx\"\n"
            "#define SCNxFAST16 \"hx\"\n"
            "#define SCNxFAST32 \"x\"\n"
            "#define SCNxFAST64 \"llx\"\n"
            "#define SCNxMAX \"llx\"\n"
            "#define SCNxPTR \"x\"\n"
            "#else\n"
            "#define PRId8 \"hhd\"\n"
            "#define PRId16 \"hd\"\n"
            "#define PRId32 \"ld\"\n"
            "#define PRId64 \"lld\"\n"
            "#define PRIdLEAST8 \"hhd\"\n"
            "#define PRIdLEAST16 \"hd\"\n"
            "#define PRIdLEAST32 \"ld\"\n"
            "#define PRIdLEAST64 \"lld\"\n"
            "#define PRIdFAST8 \"hhd\"\n"
            "#define PRIdFAST16 \"hd\"\n"
            "#define PRIdFAST32 \"ld\"\n"
            "#define PRIdFAST64 \"lld\"\n"
            "#define PRIdMAX \"lld\"\n"
            "#define PRIdPTR \"d\"\n"
            "#define PRIi8 \"hhi\"\n"
            "#define PRIi16 \"hi\"\n"
            "#define PRIi32 \"li\"\n"
            "#define PRIi64 \"lli\"\n"
            "#define PRIiLEAST8 \"hhi\"\n"
            "#define PRIiLEAST16 \"hi\"\n"
            "#define PRIiLEAST32 \"li\"\n"
            "#define PRIiLEAST64 \"lli\"\n"
            "#define PRIiFAST8 \"hhi\"\n"
            "#define PRIiFAST16 \"hi\"\n"
            "#define PRIiFAST32 \"li\"\n"
            "#define PRIiFAST64 \"lli\"\n"
            "#define PRIiMAX \"lli\"\n"
            "#define PRIiPTR \"i\"\n"
            "#define PRIo8 \"hho\"\n"
            "#define PRIo16 \"ho\"\n"
            "#define PRIo32 \"lo\"\n"
            "#define PRIo64 \"llo\"\n"
            "#define PRIoLEAST8 \"hho\"\n"
            "#define PRIoLEAST16 \"ho\"\n"
            "#define PRIoLEAST32 \"lo\"\n"
            "#define PRIoLEAST64 \"llo\"\n"
            "#define PRIoFAST8 \"hho\"\n"
            "#define PRIoFAST16 \"ho\"\n"
            "#define PRIoFAST32 \"lo\"\n"
            "#define PRIoFAST64 \"llo\"\n"
            "#define PRIoMAX \"llo\"\n"
            "#define PRIoPTR \"o\"\n"
            "#define PRIu8 \"hhu\"\n"
            "#define PRIu16 \"hu\"\n"
            "#define PRIu32 \"lu\"\n"
            "#define PRIu64 \"llu\"\n"
            "#define PRIuLEAST8 \"hhu\"\n"
            "#define PRIuLEAST16 \"hu\"\n"
            "#define PRIuLEAST32 \"lu\"\n"
            "#define PRIuLEAST64 \"llu\"\n"
            "#define PRIuFAST8 \"hhu\"\n"
            "#define PRIuFAST16 \"hu\"\n"
            "#define PRIuFAST32 \"lu\"\n"
            "#define PRIuFAST64 \"llu\"\n"
            "#define PRIuMAX \"llu\"\n"
            "#define PRIuPTR \"u\"\n"
            "#define PRIx8 \"hhx\"\n"
            "#define PRIx16 \"hx\"\n"
            "#define PRIx32 \"lx\"\n"
            "#define PRIx64 \"llx\"\n"
            "#define PRIxLEAST8 \"hhx\"\n"
            "#define PRIxLEAST16 \"hx\"\n"
            "#define PRIxLEAST32 \"lx\"\n"
            "#define PRIxLEAST64 \"llx\"\n"
            "#define PRIxFAST8 \"hhx\"\n"
            "#define PRIxFAST16 \"hx\"\n"
            "#define PRIxFAST32 \"lx\"\n"
            "#define PRIxFAST64 \"llx\"\n"
            "#define PRIxMAX \"llx\"\n"
            "#define PRIxPTR \"x\"\n"
            "#define PRIX8 \"hhX\"\n"
            "#define PRIX16 \"hX\"\n"
            "#define PRIX32 \"lX\"\n"
            "#define PRIX64 \"llX\"\n"
            "#define PRIXLEAST8 \"hhX\"\n"
            "#define PRIXLEAST16 \"hX\"\n"
            "#define PRIXLEAST32 \"lX\"\n"
            "#define PRIXLEAST64 \"llX\"\n"
            "#define PRIXFAST8 \"hhX\"\n"
            "#define PRIXFAST16 \"hX\"\n"
            "#define PRIXFAST32 \"lX\"\n"
            "#define PRIXFAST64 \"llX\"\n"
            "#define PRIXMAX \"llX\"\n"
            "#define PRIXPTR \"X\"\n"
            "#define SCNd8 \"hhd\"\n"
            "#define SCNd16 \"hd\"\n"
            "#define SCNd32 \"ld\"\n"
            "#define SCNd64 \"lld\"\n"
            "#define SCNdLEAST8 \"hhd\"\n"
            "#define SCNdLEAST16 \"hd\"\n"
            "#define SCNdLEAST32 \"ld\"\n"
            "#define SCNdLEAST64 \"lld\"\n"
            "#define SCNdFAST8 \"hhd\"\n"
            "#define SCNdFAST16 \"hd\"\n"
            "#define SCNdFAST32 \"ld\"\n"
            "#define SCNdFAST64 \"lld\"\n"
            "#define SCNdMAX \"lld\"\n"
            "#define SCNdPTR \"d\"\n"
            "#define SCNi8 \"hhi\"\n"
            "#define SCNi16 \"hi\"\n"
            "#define SCNi32 \"li\"\n"
            "#define SCNi64 \"lli\"\n"
            "#define SCNiLEAST8 \"hhi\"\n"
            "#define SCNiLEAST16 \"hi\"\n"
            "#define SCNiLEAST32 \"li\"\n"
            "#define SCNiLEAST64 \"lli\"\n"
            "#define SCNiFAST8 \"hhi\"\n"
            "#define SCNiFAST16 \"hi\"\n"
            "#define SCNiFAST32 \"li\"\n"
            "#define SCNiFAST64 \"lli\"\n"
            "#define SCNiMAX \"lli\"\n"
            "#define SCNiPTR \"i\"\n"
            "#define SCNo8 \"hho\"\n"
            "#define SCNo16 \"ho\"\n"
            "#define SCNo32 \"lo\"\n"
            "#define SCNo64 \"llo\"\n"
            "#define SCNoLEAST8 \"hho\"\n"
            "#define SCNoLEAST16 \"ho\"\n"
            "#define SCNoLEAST32 \"lo\"\n"
            "#define SCNoLEAST64 \"llo\"\n"
            "#define SCNoFAST8 \"hho\"\n"
            "#define SCNoFAST16 \"ho\"\n"
            "#define SCNoFAST32 \"lo\"\n"
            "#define SCNoFAST64 \"llo\"\n"
            "#define SCNoMAX \"llo\"\n"
            "#define SCNoPTR \"o\"\n"
            "#define SCNu8 \"hhu\"\n"
            "#define SCNu16 \"hu\"\n"
            "#define SCNu32 \"lu\"\n"
            "#define SCNu64 \"llu\"\n"
            "#define SCNuLEAST8 \"hhu\"\n"
            "#define SCNuLEAST16 \"hu\"\n"
            "#define SCNuLEAST32 \"lu\"\n"
            "#define SCNuLEAST64 \"llu\"\n"
            "#define SCNuFAST8 \"hhu\"\n"
            "#define SCNuFAST16 \"hu\"\n"
            "#define SCNuFAST32 \"lu\"\n"
            "#define SCNuFAST64 \"llu\"\n"
            "#define SCNuMAX \"llu\"\n"
            "#define SCNuPTR \"u\"\n"
            "#define SCNx8 \"hhx\"\n"
            "#define SCNx16 \"hx\"\n"
            "#define SCNx32 \"lx\"\n"
            "#define SCNx64 \"llx\"\n"
            "#define SCNxLEAST8 \"hhx\"\n"
            "#define SCNxLEAST16 \"hx\"\n"
            "#define SCNxLEAST32 \"lx\"\n"
            "#define SCNxLEAST64 \"llx\"\n"
            "#define SCNxFAST8 \"hhx\"\n"
            "#define SCNxFAST16 \"hx\"\n"
            "#define SCNxFAST32 \"lx\"\n"
            "#define SCNxFAST64 \"llx\"\n"
            "#define SCNxMAX \"llx\"\n"
            "#define SCNxPTR \"x\"\n"
            "#endif\n"
            "static intmax_t _sgcc_imaxabs(intmax_t j) { return j < 0 ? -j : j; }\n"
            "#if defined(__arm__) && defined(__thumb2__)\n"
            "static intmax_t imaxabs(intmax_t j) { return _sgcc_imaxabs(j); }\n"
            "static imaxdiv_t imaxdiv(intmax_t num, intmax_t den) { imaxdiv_t r; r.quot = num / den; r.rem = num % den; return r; }\n"
            "#else\n"
            "#define imaxabs(j) _sgcc_imaxabs((intmax_t)(j))\n"
            "#define imaxdiv(num, den) ((imaxdiv_t){ (num) / (den), (num) % (den) })\n"
            "#endif\n"
            "static intmax_t strtoimax(const char *nptr, char **endptr, int base) { return (intmax_t)strtoll(nptr, endptr, base); }\n"
            "static uintmax_t strtoumax(const char *nptr, char **endptr, int base) { return (uintmax_t)strtoull(nptr, endptr, base); }\n"
            "static intmax_t wcstoimax(const wchar_t *nptr, wchar_t **endptr, int base) {\n"
            "  char buf[128]; int i = 0; const wchar_t *p = nptr; char *ep = buf;\n"
            "  while (*p && i < 120) { int n = wctomb(buf + i, *p); if (n < 0) break; i += n; p++; }\n"
            "  buf[i] = 0;\n"
            "  intmax_t v = (intmax_t)strtoll(buf, &ep, base);\n"
            "  if (endptr) {\n"
            "    int used = (int)(ep - buf); int acc = 0; const wchar_t *q = nptr; char tmp[4];\n"
            "    if (used == 0) *endptr = (wchar_t *)nptr;\n"
            "    else {\n"
            "      while (*q && acc < used) { int n = wctomb(tmp, *q); if (n < 0) break; acc += n; q++; }\n"
            "      *endptr = (wchar_t *)q;\n"
            "    }\n"
            "  }\n"
            "  return v;\n"
            "}\n"
            "static uintmax_t wcstoumax(const wchar_t *nptr, wchar_t **endptr, int base) {\n"
            "  char buf[128]; int i = 0; const wchar_t *p = nptr; char *ep = buf;\n"
            "  while (*p && i < 120) { int n = wctomb(buf + i, *p); if (n < 0) break; i += n; p++; }\n"
            "  buf[i] = 0;\n"
            "  uintmax_t v = (uintmax_t)strtoull(buf, &ep, base);\n"
            "  if (endptr) {\n"
            "    int used = (int)(ep - buf); int acc = 0; const wchar_t *q = nptr; char tmp[4];\n"
            "    if (used == 0) *endptr = (wchar_t *)nptr;\n"
            "    else {\n"
            "      while (*q && acc < used) { int n = wctomb(tmp, *q); if (n < 0) break; acc += n; q++; }\n"
            "      *endptr = (wchar_t *)q;\n"
            "    }\n"
            "  }\n"
            "  return v;\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "time.h") == 0) {
        return
            "#ifndef _SGCC_TIME_H\n"
            "#define _SGCC_TIME_H\n"
            "#include <stddef.h>\n"
            "typedef long time_t;\n"
            "typedef unsigned int clock_t;\n"
            "#define CLOCKS_PER_SEC 1000\n"
            "struct tm {\n"
            "  int tm_sec; int tm_min; int tm_hour;\n"
            "  int tm_mday; int tm_mon; int tm_year;\n"
            "  int tm_wday; int tm_yday; int tm_isdst;\n"
            "};\n"
            "unsigned int __sgx_ms(void);\n"
            "static clock_t clock(void) { return (clock_t)__sgx_ms(); }\n"
            "static time_t time(time_t *t) {\n"
            "  time_t v = (time_t)(__sgx_ms() / 1000u);\n"
            "  if (t) *t = v;\n"
            "  return v;\n"
            "}\n"
            "static long long _sgcc_days_from_civil(int y, unsigned m, unsigned d) {\n"
            "  int yy = y - (m <= 2);\n"
            "  long long era = (yy >= 0 ? yy : yy - 399) / 400;\n"
            "  unsigned yoe = (unsigned)(yy - (int)era * 400);\n"
            "  unsigned doy = (153u * (m + (m > 2 ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;\n"
            "  unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;\n"
            "  return era * 146097LL + (long long)doe - 719468LL;\n"
            "}\n"
            "static void _sgcc_civil_from_days(long long z, int *y, unsigned *m, unsigned *d) {\n"
            "  z += 719468LL;\n"
            "  long long era = (z >= 0 ? z : z - 146096LL) / 146097LL;\n"
            "  unsigned doe = (unsigned)(z - era * 146097LL);\n"
            "  unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;\n"
            "  int yy = (int)yoe + (int)era * 400;\n"
            "  unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);\n"
            "  unsigned mp = (5u * doy + 2u) / 153u;\n"
            "  unsigned dd = doy - (153u * mp + 2u) / 5u + 1u;\n"
            "  unsigned mm = mp < 10u ? mp + 3u : mp - 9u;\n"
            "  yy += (mm <= 2u);\n"
            "  *y = yy; *m = mm; *d = dd;\n"
            "}\n"
            "static void _sgcc_fill_tm(struct tm *tm, time_t t) {\n"
            "  long long sec = (long long)t;\n"
            "  long long days = sec / 86400LL;\n"
            "  long long rem = sec % 86400LL;\n"
            "  int y; unsigned m, d;\n"
            "  long long doy;\n"
            "  if (rem < 0) { rem += 86400LL; days--; }\n"
            "  _sgcc_civil_from_days(days, &y, &m, &d);\n"
            "  tm->tm_year = y - 1900;\n"
            "  tm->tm_mon = (int)m - 1;\n"
            "  tm->tm_mday = (int)d;\n"
            "  tm->tm_hour = (int)(rem / 3600LL);\n"
            "  tm->tm_min = (int)((rem / 60LL) % 60LL);\n"
            "  tm->tm_sec = (int)(rem % 60LL);\n"
            "  doy = days - _sgcc_days_from_civil(y, 1u, 1u);\n"
            "  tm->tm_yday = (int)doy;\n"
            "  tm->tm_wday = (int)((days + 4LL) % 7LL);\n"
            "  if (tm->tm_wday < 0) tm->tm_wday += 7;\n"
            "  tm->tm_isdst = 0;\n"
            "}\n"
            "static struct tm _sgcc_gmtime_tm;\n"
            "static struct tm *gmtime(const time_t *timer) {\n"
            "  if (!timer) return NULL;\n"
            "  _sgcc_fill_tm(&_sgcc_gmtime_tm, *timer);\n"
            "  return &_sgcc_gmtime_tm;\n"
            "}\n"
            "static struct tm *localtime(const time_t *timer) {\n"
            "  return gmtime(timer);\n"
            "}\n"
            "static time_t mktime(struct tm *tm) {\n"
            "  int y, mon;\n"
            "  long long days, secs;\n"
            "  time_t t;\n"
            "  if (!tm) return (time_t)-1;\n"
            "  y = tm->tm_year + 1900;\n"
            "  mon = tm->tm_mon;\n"
            "  y += mon / 12;\n"
            "  mon %= 12;\n"
            "  if (mon < 0) { mon += 12; y--; }\n"
            "  days = _sgcc_days_from_civil(y, (unsigned)mon + 1u, 1u) +\n"
            "         (long long)(tm->tm_mday - 1);\n"
            "  secs = days * 86400LL + (long long)tm->tm_hour * 3600LL +\n"
            "         (long long)tm->tm_min * 60LL + (long long)tm->tm_sec;\n"
            "  t = (time_t)secs;\n"
            "  if ((long long)t != secs) return (time_t)-1;\n"
            "  _sgcc_fill_tm(tm, t);\n"
            "  return t;\n"
            "}\n"
            "static double difftime(time_t t1, time_t t0) { return (double)(t1 - t0); }\n"
            "static const char *const _sgcc_wday_abbr[7] = {\n"
            "  \"Sun\", \"Mon\", \"Tue\", \"Wed\", \"Thu\", \"Fri\", \"Sat\"\n"
            "};\n"
            "static const char *const _sgcc_wday_full[7] = {\n"
            "  \"Sunday\", \"Monday\", \"Tuesday\", \"Wednesday\", \"Thursday\", \"Friday\", \"Saturday\"\n"
            "};\n"
            "static const char *const _sgcc_mon_abbr[12] = {\n"
            "  \"Jan\", \"Feb\", \"Mar\", \"Apr\", \"May\", \"Jun\",\n"
            "  \"Jul\", \"Aug\", \"Sep\", \"Oct\", \"Nov\", \"Dec\"\n"
            "};\n"
            "static const char *const _sgcc_mon_full[12] = {\n"
            "  \"January\", \"February\", \"March\", \"April\", \"May\", \"June\",\n"
            "  \"July\", \"August\", \"September\", \"October\", \"November\", \"December\"\n"
            "};\n"
            "static char _sgcc_asctime_buf[26];\n"
            "static void _sgcc_put2(char *p, int v) {\n"
            "  p[0] = (char)('0' + ((v / 10) % 10));\n"
            "  p[1] = (char)('0' + (v % 10));\n"
            "}\n"
            "static char *asctime(const struct tm *tm) {\n"
            "  int w = tm->tm_wday, mo = tm->tm_mon;\n"
            "  int yr = tm->tm_year + 1900;\n"
            "  int i;\n"
            "  const char *wn, *mn;\n"
            "  if (w < 0 || w > 6) w = 0;\n"
            "  if (mo < 0 || mo > 11) mo = 0;\n"
            "  wn = _sgcc_wday_abbr[w];\n"
            "  mn = _sgcc_mon_abbr[mo];\n"
            "  for (i = 0; i < 3; i++) _sgcc_asctime_buf[i] = wn[i];\n"
            "  _sgcc_asctime_buf[3] = ' ';\n"
            "  for (i = 0; i < 3; i++) _sgcc_asctime_buf[4 + i] = mn[i];\n"
            "  _sgcc_asctime_buf[7] = ' ';\n"
            "  _sgcc_asctime_buf[8] = (char)(tm->tm_mday >= 10 ? '0' + tm->tm_mday / 10 : ' ');\n"
            "  _sgcc_asctime_buf[9] = (char)('0' + tm->tm_mday % 10);\n"
            "  _sgcc_asctime_buf[10] = ' ';\n"
            "  _sgcc_put2(_sgcc_asctime_buf + 11, tm->tm_hour);\n"
            "  _sgcc_asctime_buf[13] = ':';\n"
            "  _sgcc_put2(_sgcc_asctime_buf + 14, tm->tm_min);\n"
            "  _sgcc_asctime_buf[16] = ':';\n"
            "  _sgcc_put2(_sgcc_asctime_buf + 17, tm->tm_sec);\n"
            "  _sgcc_asctime_buf[19] = ' ';\n"
            "  _sgcc_asctime_buf[20] = (char)('0' + (yr / 1000) % 10);\n"
            "  _sgcc_asctime_buf[21] = (char)('0' + (yr / 100) % 10);\n"
            "  _sgcc_asctime_buf[22] = (char)('0' + (yr / 10) % 10);\n"
            "  _sgcc_asctime_buf[23] = (char)('0' + yr % 10);\n"
            "  _sgcc_asctime_buf[24] = '\\n';\n"
            "  _sgcc_asctime_buf[25] = 0;\n"
            "  return _sgcc_asctime_buf;\n"
            "}\n"
            "static char *ctime(const time_t *timer) {\n"
            "  struct tm *tm = localtime(timer);\n"
            "  if (!tm) return NULL;\n"
            "  return asctime(tm);\n"
            "}\n"
            "typedef struct { char *s; size_t max; size_t n; int overflow; } _sgcc_sf_t;\n"
            "static void _sgcc_sf_ch(_sgcc_sf_t *o, char c) {\n"
            "  if (o->n + 1u < o->max) o->s[o->n] = c;\n"
            "  else o->overflow = 1;\n"
            "  o->n++;\n"
            "}\n"
            "static void _sgcc_sf_str(_sgcc_sf_t *o, const char *s) {\n"
            "  while (*s) _sgcc_sf_ch(o, *s++);\n"
            "}\n"
            "static void _sgcc_sf_num(_sgcc_sf_t *o, int v, int width, char pad) {\n"
            "  char buf[16];\n"
            "  int i = 0, j;\n"
            "  unsigned int u = v < 0 ? (unsigned int)(-v) : (unsigned int)v;\n"
            "  if (u == 0) buf[i++] = '0';\n"
            "  while (u > 0 && i < 15) { buf[i++] = (char)('0' + u % 10u); u /= 10u; }\n"
            "  while (i < width && i < 15) buf[i++] = pad;\n"
            "  if (v < 0 && pad == '0' && i < 15) buf[i - 1] = '-';\n"
            "  if (v < 0 && pad == ' ') _sgcc_sf_ch(o, '-');\n"
            "  for (j = i - 1; j >= 0; j--) _sgcc_sf_ch(o, buf[j]);\n"
            "}\n"
            "static int _sgcc_iso_week(const struct tm *tm, int *iso_year) {\n"
            "  int y = tm->tm_year + 1900, m = tm->tm_mon + 1, d = tm->tm_mday;\n"
            "  long long days = _sgcc_days_from_civil(y, (unsigned)m, (unsigned)d);\n"
            "  int u = tm->tm_wday == 0 ? 7 : tm->tm_wday;\n"
            "  long long thu = days + (4 - u);\n"
            "  int ty; unsigned tm2, td;\n"
            "  long long tyday;\n"
            "  _sgcc_civil_from_days(thu, &ty, &tm2, &td);\n"
            "  tyday = thu - _sgcc_days_from_civil(ty, 1u, 1u);\n"
            "  if (iso_year) *iso_year = ty;\n"
            "  return (int)((tyday + 7LL) / 7LL);\n"
            "}\n"
            "static size_t strftime(char *s, size_t max, const char *fmt, const struct tm *tm) {\n"
            "  _sgcc_sf_t o;\n"
            "  const char *p;\n"
            "  if (!s || max == 0 || !fmt || !tm) return 0;\n"
            "  o.s = s; o.max = max; o.n = 0; o.overflow = 0;\n"
            "  for (p = fmt; *p; p++) {\n"
            "    if (*p != '%') { _sgcc_sf_ch(&o, *p); continue; }\n"
            "    p++;\n"
            "    if (!*p) break;\n"
            "    switch (*p) {\n"
            "    case '%': _sgcc_sf_ch(&o, '%'); break;\n"
            "    case 'n': _sgcc_sf_ch(&o, '\\n'); break;\n"
            "    case 't': _sgcc_sf_ch(&o, '\\t'); break;\n"
            "    case 'a': _sgcc_sf_str(&o, _sgcc_wday_abbr[tm->tm_wday < 0 || tm->tm_wday > 6 ? 0 : tm->tm_wday]); break;\n"
            "    case 'A': _sgcc_sf_str(&o, _sgcc_wday_full[tm->tm_wday < 0 || tm->tm_wday > 6 ? 0 : tm->tm_wday]); break;\n"
            "    case 'b': case 'h': _sgcc_sf_str(&o, _sgcc_mon_abbr[tm->tm_mon < 0 || tm->tm_mon > 11 ? 0 : tm->tm_mon]); break;\n"
            "    case 'B': _sgcc_sf_str(&o, _sgcc_mon_full[tm->tm_mon < 0 || tm->tm_mon > 11 ? 0 : tm->tm_mon]); break;\n"
            "    case 'C': _sgcc_sf_num(&o, (tm->tm_year + 1900) / 100, 2, '0'); break;\n"
            "    case 'd': _sgcc_sf_num(&o, tm->tm_mday, 2, '0'); break;\n"
            "    case 'e': _sgcc_sf_num(&o, tm->tm_mday, 2, ' '); break;\n"
            "    case 'H': _sgcc_sf_num(&o, tm->tm_hour, 2, '0'); break;\n"
            "    case 'I': { int h = tm->tm_hour % 12; if (h == 0) h = 12; _sgcc_sf_num(&o, h, 2, '0'); } break;\n"
            "    case 'j': _sgcc_sf_num(&o, tm->tm_yday + 1, 3, '0'); break;\n"
            "    case 'm': _sgcc_sf_num(&o, tm->tm_mon + 1, 2, '0'); break;\n"
            "    case 'M': _sgcc_sf_num(&o, tm->tm_min, 2, '0'); break;\n"
            "    case 'p': _sgcc_sf_str(&o, tm->tm_hour < 12 ? \"AM\" : \"PM\"); break;\n"
            "    case 'S': _sgcc_sf_num(&o, tm->tm_sec, 2, '0'); break;\n"
            "    case 'u': _sgcc_sf_num(&o, tm->tm_wday == 0 ? 7 : tm->tm_wday, 1, '0'); break;\n"
            "    case 'w': _sgcc_sf_num(&o, tm->tm_wday, 1, '0'); break;\n"
            "    case 'y': _sgcc_sf_num(&o, (tm->tm_year + 1900) % 100, 2, '0'); break;\n"
            "    case 'Y': _sgcc_sf_num(&o, tm->tm_year + 1900, 4, '0'); break;\n"
            "    case 'U': _sgcc_sf_num(&o, (tm->tm_yday + 7 - tm->tm_wday) / 7, 2, '0'); break;\n"
            "    case 'W': _sgcc_sf_num(&o, (tm->tm_yday + 7 - ((tm->tm_wday + 6) % 7)) / 7, 2, '0'); break;\n"
            "    case 'V': { int iy; int wk = _sgcc_iso_week(tm, &iy); _sgcc_sf_num(&o, wk, 2, '0'); } break;\n"
            "    case 'G': { int iy; (void)_sgcc_iso_week(tm, &iy); _sgcc_sf_num(&o, iy, 4, '0'); } break;\n"
            "    case 'g': { int iy; (void)_sgcc_iso_week(tm, &iy); _sgcc_sf_num(&o, iy % 100, 2, '0'); } break;\n"
            "    case 'z': _sgcc_sf_str(&o, \"\"); break;\n"
            "    case 'Z': _sgcc_sf_str(&o, \"UTC\"); break;\n"
            "    case 'D': case 'x':\n"
            "      _sgcc_sf_num(&o, tm->tm_mon + 1, 2, '0'); _sgcc_sf_ch(&o, '/');\n"
            "      _sgcc_sf_num(&o, tm->tm_mday, 2, '0'); _sgcc_sf_ch(&o, '/');\n"
            "      _sgcc_sf_num(&o, (tm->tm_year + 1900) % 100, 2, '0'); break;\n"
            "    case 'F':\n"
            "      _sgcc_sf_num(&o, tm->tm_year + 1900, 4, '0'); _sgcc_sf_ch(&o, '-');\n"
            "      _sgcc_sf_num(&o, tm->tm_mon + 1, 2, '0'); _sgcc_sf_ch(&o, '-');\n"
            "      _sgcc_sf_num(&o, tm->tm_mday, 2, '0'); break;\n"
            "    case 'R':\n"
            "      _sgcc_sf_num(&o, tm->tm_hour, 2, '0'); _sgcc_sf_ch(&o, ':');\n"
            "      _sgcc_sf_num(&o, tm->tm_min, 2, '0'); break;\n"
            "    case 'T': case 'X':\n"
            "      _sgcc_sf_num(&o, tm->tm_hour, 2, '0'); _sgcc_sf_ch(&o, ':');\n"
            "      _sgcc_sf_num(&o, tm->tm_min, 2, '0'); _sgcc_sf_ch(&o, ':');\n"
            "      _sgcc_sf_num(&o, tm->tm_sec, 2, '0'); break;\n"
            "    case 'r': {\n"
            "      int h = tm->tm_hour % 12; if (h == 0) h = 12;\n"
            "      _sgcc_sf_num(&o, h, 2, '0'); _sgcc_sf_ch(&o, ':');\n"
            "      _sgcc_sf_num(&o, tm->tm_min, 2, '0'); _sgcc_sf_ch(&o, ':');\n"
            "      _sgcc_sf_num(&o, tm->tm_sec, 2, '0'); _sgcc_sf_ch(&o, ' ');\n"
            "      _sgcc_sf_str(&o, tm->tm_hour < 12 ? \"AM\" : \"PM\"); break;\n"
            "    }\n"
            "    case 'c':\n"
            "      _sgcc_sf_str(&o, _sgcc_wday_abbr[tm->tm_wday < 0 || tm->tm_wday > 6 ? 0 : tm->tm_wday]); _sgcc_sf_ch(&o, ' ');\n"
            "      _sgcc_sf_str(&o, _sgcc_mon_abbr[tm->tm_mon < 0 || tm->tm_mon > 11 ? 0 : tm->tm_mon]); _sgcc_sf_ch(&o, ' ');\n"
            "      _sgcc_sf_num(&o, tm->tm_mday, 2, ' '); _sgcc_sf_ch(&o, ' ');\n"
            "      _sgcc_sf_num(&o, tm->tm_hour, 2, '0'); _sgcc_sf_ch(&o, ':');\n"
            "      _sgcc_sf_num(&o, tm->tm_min, 2, '0'); _sgcc_sf_ch(&o, ':');\n"
            "      _sgcc_sf_num(&o, tm->tm_sec, 2, '0'); _sgcc_sf_ch(&o, ' ');\n"
            "      _sgcc_sf_num(&o, tm->tm_year + 1900, 4, '0'); break;\n"
            "    default: _sgcc_sf_ch(&o, '%'); _sgcc_sf_ch(&o, *p); break;\n"
            "    }\n"
            "  }\n"
            "  if (o.overflow) return 0;\n"
            "  s[o.n] = 0;\n"
            "  return o.n;\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "signal.h") == 0) {
        return
            "#ifndef _SGCC_SIGNAL_H\n"
            "#define _SGCC_SIGNAL_H\n"
            "typedef int sig_atomic_t;\n"
            "#define SIGINT 2\n"
            "#define SIGILL 4\n"
            "#define SIGABRT 6\n"
            "#define SIGFPE 8\n"
            "#define SIGSEGV 11\n"
            "#define SIGTERM 15\n"
            "#define SIG_DFL ((void (*)(int))0)\n"
            "#define SIG_IGN ((void (*)(int))1)\n"
            "#define SIG_ERR ((void (*)(int))-1)\n"
            "extern void (*_sgcc_sig_tbl[16])(int);\n"
            "void abort(void);\n"
            "static void (*signal(int sig, void (*fn)(int)))(int) {\n"
            "  void (*old)(int);\n"
            "  if (sig <= 0 || sig >= 16 || fn == SIG_ERR) return SIG_ERR;\n"
            "  old = _sgcc_sig_tbl[sig];\n"
            "  _sgcc_sig_tbl[sig] = fn;\n"
            "  return old;\n"
            "}\n"
            "static int raise(int sig) {\n"
            "  void (*fn)(int);\n"
            "  if (sig <= 0 || sig >= 16) return -1;\n"
            "  fn = _sgcc_sig_tbl[sig];\n"
            "  if (fn == SIG_IGN) return 0;\n"
            "  if (fn == SIG_DFL || fn == 0) {\n"
            "    abort();\n"
            "    return 0;\n"
            "  }\n"
            "  fn(sig);\n"
            "  return 0;\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "setjmp.h") == 0) {
        return
            "#ifndef _SGCC_SETJMP_H\n"
            "#define _SGCC_SETJMP_H\n"
            "typedef unsigned int jmp_buf[12];\n"
            "int setjmp(jmp_buf env);\n"
            "void longjmp(jmp_buf env, int val);\n"
            "#endif\n";
    }
    if (strcmp(name, "iso646.h") == 0) {
        return
            "#ifndef _SGCC_ISO646_H\n"
            "#define _SGCC_ISO646_H\n"
            "#define and &&\n"
            "#define and_eq &=\n"
            "#define bitand &\n"
            "#define bitor |\n"
            "#define compl ~\n"
            "#define not !\n"
            "#define not_eq !=\n"
            "#define or ||\n"
            "#define or_eq |=\n"
            "#define xor ^\n"
            "#define xor_eq ^=\n"
            "#endif\n";
    }
    if (strcmp(name, "locale.h") == 0) {
        return
            "#ifndef _SGCC_LOCALE_H\n"
            "#define _SGCC_LOCALE_H\n"
            "#ifndef NULL\n#define NULL ((void *)0)\n#endif\n"
            "#define LC_ALL 0\n"
            "#define LC_COLLATE 1\n"
            "#define LC_CTYPE 2\n"
            "#define LC_MONETARY 3\n"
            "#define LC_NUMERIC 4\n"
            "#define LC_TIME 5\n"
            "struct lconv {\n"
            "  char *decimal_point; char *thousands_sep; char *grouping;\n"
            "  char *int_curr_symbol; char *currency_symbol;\n"
            "  char *mon_decimal_point; char *mon_thousands_sep; char *mon_grouping;\n"
            "  char *positive_sign; char *negative_sign;\n"
            "  char int_frac_digits; char frac_digits;\n"
            "  char p_cs_precedes; char p_sep_by_space;\n"
            "  char n_cs_precedes; char n_sep_by_space;\n"
            "  char p_sign_posn; char n_sign_posn;\n"
            "  char int_p_cs_precedes; char int_p_sep_by_space;\n"
            "  char int_n_cs_precedes; char int_n_sep_by_space;\n"
            "  char int_p_sign_posn; char int_n_sign_posn;\n"
            "};\n"
            "#include <limits.h>\n"
            "static struct lconv _sgcc_c_lconv = {\n"
            "  \".\", \"\", \"\", \"\", \"\", \"\", \"\", \"\", \"\", \"\",\n"
            "  CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,\n"
            "  CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,\n"
            "  CHAR_MAX, CHAR_MAX\n"
            "};\n"
            "static char *setlocale(int cat, const char *loc) {\n"
            "  (void)cat;\n"
            "  if (!loc || loc[0] == 0 || (loc[0] == 'C' && loc[1] == 0)) return \"C\";\n"
            "  return NULL;\n"
            "}\n"
            "static struct lconv *localeconv(void) { return &_sgcc_c_lconv; }\n"
            "#endif\n";
    }
    if (strcmp(name, "fenv.h") == 0) {
        return
            "#ifndef _SGCC_FENV_H\n"
            "#define _SGCC_FENV_H\n"
            "typedef unsigned int fenv_t;\n"
            "typedef unsigned int fexcept_t;\n"
            "#define FE_INVALID 0x01\n"
            "#define FE_DIVBYZERO 0x02\n"
            "#define FE_OVERFLOW 0x04\n"
            "#define FE_UNDERFLOW 0x08\n"
            "#define FE_INEXACT 0x10\n"
            "#define FE_ALL_EXCEPT 0x1F\n"
            "#define FE_TONEAREST 0\n"
            "#define FE_UPWARD 1\n"
            "#define FE_DOWNWARD 2\n"
            "#define FE_TOWARDZERO 3\n"
            "static const fenv_t _sgcc_dfl_fenv = 0u;\n"
            "#define FE_DFL_ENV (&_sgcc_dfl_fenv)\n"
            "unsigned int __sgcc_get_fpscr(void);\n"
            "void __sgcc_set_fpscr(unsigned int v);\n"
            "static int feclearexcept(int e) {\n"
            "  __sgcc_set_fpscr(__sgcc_get_fpscr() & ~(unsigned int)(e & FE_ALL_EXCEPT));\n"
            "  return 0;\n"
            "}\n"
            "static int fetestexcept(int e) {\n"
            "  return (int)(__sgcc_get_fpscr() & (unsigned int)(e & FE_ALL_EXCEPT));\n"
            "}\n"
            "static int fegetexceptflag(fexcept_t *flagp, int e) {\n"
            "  if (flagp) *flagp = (fexcept_t)(__sgcc_get_fpscr() & (unsigned int)(e & FE_ALL_EXCEPT));\n"
            "  return 0;\n"
            "}\n"
            "static int fesetexceptflag(const fexcept_t *flagp, int e) {\n"
            "  unsigned int mask = (unsigned int)(e & FE_ALL_EXCEPT);\n"
            "  unsigned int v = __sgcc_get_fpscr();\n"
            "  v = (v & ~mask) | ((flagp ? (unsigned int)*flagp : 0u) & mask);\n"
            "  __sgcc_set_fpscr(v);\n"
            "  return 0;\n"
            "}\n"
            "static int feraiseexcept(int e) {\n"
            "  __sgcc_set_fpscr(__sgcc_get_fpscr() | (unsigned int)(e & FE_ALL_EXCEPT));\n"
            "  return 0;\n"
            "}\n"
            "static int fegetround(void) { return (int)((__sgcc_get_fpscr() >> 22) & 3u); }\n"
            "static int fesetround(int r) {\n"
            "  if (r < 0 || r > 3) return -1;\n"
            "  unsigned int v = (__sgcc_get_fpscr() & ~(3u << 22)) | ((unsigned int)r << 22);\n"
            "  __sgcc_set_fpscr(v);\n"
            "  return 0;\n"
            "}\n"
            "static int fegetenv(fenv_t *envp) { if (envp) *envp = __sgcc_get_fpscr(); return 0; }\n"
            "static int fesetenv(const fenv_t *envp) { if (envp) __sgcc_set_fpscr(*envp); return 0; }\n"
            "static int feholdexcept(fenv_t *envp) { fegetenv(envp); feclearexcept(FE_ALL_EXCEPT); return 0; }\n"
            "static int feupdateenv(const fenv_t *envp) {\n"
            "  int ex = fetestexcept(FE_ALL_EXCEPT);\n"
            "  fesetenv(envp);\n"
            "  feraiseexcept(ex);\n"
            "  return 0;\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "wctype.h") == 0) {
        return
            "#ifndef _SGCC_WCTYPE_H\n"
            "#define _SGCC_WCTYPE_H\n"
            "#ifndef WEOF\n"
            "#define WEOF (-1)\n"
            "#endif\n"
            "typedef int wint_t;\n"
            "typedef int wctype_t;\n"
            "typedef int wctrans_t;\n"
            "static int _sgcc_wceq(const char *a, const char *b) {\n"
            "  while (*a && *b) { if (*a != *b) return 0; a++; b++; }\n"
            "  return *a == *b;\n"
            "}\n"
            "static int iswdigit(wint_t c) { return c >= '0' && c <= '9'; }\n"
            "static int iswlower(wint_t c) { return c >= 'a' && c <= 'z'; }\n"
            "static int iswupper(wint_t c) { return c >= 'A' && c <= 'Z'; }\n"
            "static int iswalpha(wint_t c) { return iswlower(c) || iswupper(c); }\n"
            "static int iswalnum(wint_t c) { return iswalpha(c) || iswdigit(c); }\n"
            "static int iswxdigit(wint_t c) { return iswdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }\n"
            "static int iswblank(wint_t c) { return c == ' ' || c == '\\t'; }\n"
            "static int iswspace(wint_t c) { return c == ' ' || c == '\\t' || c == '\\n' || c == '\\r' || c == '\\v' || c == '\\f'; }\n"
            "static int iswcntrl(wint_t c) { return (c >= 0 && c < 32) || c == 127; }\n"
            "static int iswprint(wint_t c) { return c >= 32 && c < 127; }\n"
            "static int iswgraph(wint_t c) { return c > 32 && c < 127; }\n"
            "static int iswpunct(wint_t c) { return iswgraph(c) && !iswalnum(c); }\n"
            "static wint_t towlower(wint_t c) { return iswupper(c) ? c + 32 : c; }\n"
            "static wint_t towupper(wint_t c) { return iswlower(c) ? c - 32 : c; }\n"
            "static wctype_t wctype(const char *p) {\n"
            "  if (!p) return 0;\n"
            "  if (_sgcc_wceq(p, \"alnum\")) return 1;\n"
            "  if (_sgcc_wceq(p, \"alpha\")) return 2;\n"
            "  if (_sgcc_wceq(p, \"blank\")) return 3;\n"
            "  if (_sgcc_wceq(p, \"cntrl\")) return 4;\n"
            "  if (_sgcc_wceq(p, \"digit\")) return 5;\n"
            "  if (_sgcc_wceq(p, \"graph\")) return 6;\n"
            "  if (_sgcc_wceq(p, \"lower\")) return 7;\n"
            "  if (_sgcc_wceq(p, \"print\")) return 8;\n"
            "  if (_sgcc_wceq(p, \"punct\")) return 9;\n"
            "  if (_sgcc_wceq(p, \"space\")) return 10;\n"
            "  if (_sgcc_wceq(p, \"upper\")) return 11;\n"
            "  if (_sgcc_wceq(p, \"xdigit\")) return 12;\n"
            "  return 0;\n"
            "}\n"
            "static int iswctype(wint_t c, wctype_t d) {\n"
            "  switch (d) {\n"
            "  case 1: return iswalnum(c);\n"
            "  case 2: return iswalpha(c);\n"
            "  case 3: return iswblank(c);\n"
            "  case 4: return iswcntrl(c);\n"
            "  case 5: return iswdigit(c);\n"
            "  case 6: return iswgraph(c);\n"
            "  case 7: return iswlower(c);\n"
            "  case 8: return iswprint(c);\n"
            "  case 9: return iswpunct(c);\n"
            "  case 10: return iswspace(c);\n"
            "  case 11: return iswupper(c);\n"
            "  case 12: return iswxdigit(c);\n"
            "  default: return 0;\n"
            "  }\n"
            "}\n"
            "static wctrans_t wctrans(const char *p) {\n"
            "  if (!p) return 0;\n"
            "  if (_sgcc_wceq(p, \"tolower\")) return 1;\n"
            "  if (_sgcc_wceq(p, \"toupper\")) return 2;\n"
            "  return 0;\n"
            "}\n"
            "static wint_t towctrans(wint_t c, wctrans_t d) {\n"
            "  return (d == 1) ? towlower(c) : ((d == 2) ? towupper(c) : c);\n"
            "}\n"
            "#endif\n";
    }
    if (strcmp(name, "complex.h") == 0) {
        return
            "#ifndef _SGCC_COMPLEX_H\n"
            "#define _SGCC_COMPLEX_H\n"
            "#include <math.h>\n"
            "#define complex _Complex\n"
            "#define _Complex_I 1.0i\n"
            "#define I _Complex_I\n"
            "#define CMPLX(r, i) ((double)(r) + (double)(i) * _Complex_I)\n"
            "#define CMPLXF(r, i) ((float)(r) + (float)(i) * 1.0fi)\n"
            "#define CMPLXL(r, i) ((double)(r) + (double)(i) * _Complex_I)\n"
            "#define creal(z) ((double)(__real__ (z)))\n"
            "#define cimag(z) ((double)(__imag__ (z)))\n"
            "#define crealf(z) ((float)(__real__ (z)))\n"
            "#define cimagf(z) ((float)(__imag__ (z)))\n"
            "#define creall(z) ((double)(__real__ (z)))\n"
            "#define cimagl(z) ((double)(__imag__ (z)))\n"
            "static double cabs(double complex z) {\n"
            "  return hypot(creal(z), cimag(z));\n"
            "}\n"
            "static double carg(double complex z) {\n"
            "  return atan2(cimag(z), creal(z));\n"
            "}\n"
            "static double complex conj(double complex z) {\n"
            "  return CMPLX(creal(z), -cimag(z));\n"
            "}\n"
            "static double complex cproj(double complex z) {\n"
            "  if (isinf(creal(z)) || isinf(cimag(z)))\n"
            "    return CMPLX(INFINITY, copysign(0.0, cimag(z)));\n"
            "  return z;\n"
            "}\n"
            "static double complex cexp(double complex z) {\n"
            "  double e = exp(creal(z));\n"
            "  return CMPLX(e * cos(cimag(z)), e * sin(cimag(z)));\n"
            "}\n"
            "static double complex clog(double complex z) {\n"
            "  return CMPLX(log(cabs(z)), carg(z));\n"
            "}\n"
            "static double complex csqrt(double complex z) {\n"
            "  double r = cabs(z), x = creal(z), y = cimag(z), re, im;\n"
            "  if (r == 0.0) return CMPLX(0.0, 0.0);\n"
            "  re = sqrt((r + x) * 0.5);\n"
            "  im = sqrt((r - x) * 0.5);\n"
            "  if (y < 0.0) im = -im;\n"
            "  return CMPLX(re, im);\n"
            "}\n"
            "static double complex cpow(double complex a, double complex b) {\n"
            "  return cexp(b * clog(a));\n"
            "}\n"
            "static double complex csin(double complex z) {\n"
            "  double x = creal(z), y = cimag(z);\n"
            "  return CMPLX(sin(x) * cosh(y), cos(x) * sinh(y));\n"
            "}\n"
            "static double complex ccos(double complex z) {\n"
            "  double x = creal(z), y = cimag(z);\n"
            "  return CMPLX(cos(x) * cosh(y), -sin(x) * sinh(y));\n"
            "}\n"
            "static double complex ctan(double complex z) {\n"
            "  return csin(z) / ccos(z);\n"
            "}\n"
            "static double complex csinh(double complex z) {\n"
            "  double x = creal(z), y = cimag(z);\n"
            "  return CMPLX(sinh(x) * cos(y), cosh(x) * sin(y));\n"
            "}\n"
            "static double complex ccosh(double complex z) {\n"
            "  double x = creal(z), y = cimag(z);\n"
            "  return CMPLX(cosh(x) * cos(y), sinh(x) * sin(y));\n"
            "}\n"
            "static double complex ctanh(double complex z) {\n"
            "  return csinh(z) / ccosh(z);\n"
            "}\n"
            "static double complex casin(double complex z) {\n"
            "  double complex i = CMPLX(0.0, 1.0);\n"
            "  return CMPLX(0.0, -1.0) * clog(i * z + csqrt(CMPLX(1.0, 0.0) - z * z));\n"
            "}\n"
            "static double complex cacos(double complex z) {\n"
            "  return CMPLX(M_PI / 2.0, 0.0) - casin(z);\n"
            "}\n"
            "static double complex catan(double complex z) {\n"
            "  double complex i = CMPLX(0.0, 1.0);\n"
            "  return CMPLX(0.0, 0.5) * (clog(CMPLX(1.0, 0.0) - i * z) -\n"
            "                            clog(CMPLX(1.0, 0.0) + i * z));\n"
            "}\n"
            "static double complex casinh(double complex z) {\n"
            "  return clog(z + csqrt(z * z + CMPLX(1.0, 0.0)));\n"
            "}\n"
            "static double complex cacosh(double complex z) {\n"
            "  return clog(z + csqrt(z * z - CMPLX(1.0, 0.0)));\n"
            "}\n"
            "static double complex catanh(double complex z) {\n"
            "  return 0.5 * (clog(CMPLX(1.0, 0.0) + z) -\n"
            "                clog(CMPLX(1.0, 0.0) - z));\n"
            "}\n"
            "static double complex _sgcc_f2c(float complex z) {\n"
            "  return CMPLX(crealf(z), cimagf(z));\n"
            "}\n"
            "static float complex _sgcc_c2f(double complex z) {\n"
            "  return CMPLXF((float)creal(z), (float)cimag(z));\n"
            "}\n"
            "#define cacosf(z) _sgcc_c2f(cacos(_sgcc_f2c(z)))\n"
            "#define casinf(z) _sgcc_c2f(casin(_sgcc_f2c(z)))\n"
            "#define catanf(z) _sgcc_c2f(catan(_sgcc_f2c(z)))\n"
            "#define ccosf(z) _sgcc_c2f(ccos(_sgcc_f2c(z)))\n"
            "#define csinf(z) _sgcc_c2f(csin(_sgcc_f2c(z)))\n"
            "#define ctanf(z) _sgcc_c2f(ctan(_sgcc_f2c(z)))\n"
            "#define cacoshf(z) _sgcc_c2f(cacosh(_sgcc_f2c(z)))\n"
            "#define casinhf(z) _sgcc_c2f(casinh(_sgcc_f2c(z)))\n"
            "#define catanhf(z) _sgcc_c2f(catanh(_sgcc_f2c(z)))\n"
            "#define ccoshf(z) _sgcc_c2f(ccosh(_sgcc_f2c(z)))\n"
            "#define csinhf(z) _sgcc_c2f(csinh(_sgcc_f2c(z)))\n"
            "#define ctanhf(z) _sgcc_c2f(ctanh(_sgcc_f2c(z)))\n"
            "#define cexpf(z) _sgcc_c2f(cexp(_sgcc_f2c(z)))\n"
            "#define clogf(z) _sgcc_c2f(clog(_sgcc_f2c(z)))\n"
            "#define cpowf(a, b) _sgcc_c2f(cpow(_sgcc_f2c(a), _sgcc_f2c(b)))\n"
            "#define csqrtf(z) _sgcc_c2f(csqrt(_sgcc_f2c(z)))\n"
            "#define cabsf(z) ((float)cabs(_sgcc_f2c(z)))\n"
            "#define cargf(z) ((float)carg(_sgcc_f2c(z)))\n"
            "#define conjf(z) _sgcc_c2f(conj(_sgcc_f2c(z)))\n"
            "#define cprojf(z) _sgcc_c2f(cproj(_sgcc_f2c(z)))\n"
            "#define cacosl(z) cacos(z)\n"
            "#define casinl(z) casin(z)\n"
            "#define catanl(z) catan(z)\n"
            "#define ccosl(z) ccos(z)\n"
            "#define csinl(z) csin(z)\n"
            "#define ctanl(z) ctan(z)\n"
            "#define cacoshl(z) cacosh(z)\n"
            "#define casinhl(z) casinh(z)\n"
            "#define catanhl(z) catanh(z)\n"
            "#define ccoshl(z) ccosh(z)\n"
            "#define csinhl(z) csinh(z)\n"
            "#define ctanhl(z) ctanh(z)\n"
            "#define cexpl(z) cexp(z)\n"
            "#define clogl(z) clog(z)\n"
            "#define cpowl(a, b) cpow(a, b)\n"
            "#define csqrtl(z) csqrt(z)\n"
            "#define cabsl(z) cabs(z)\n"
            "#define cargl(z) carg(z)\n"
            "#define conjl(z) conj(z)\n"
            "#define cprojl(z) cproj(z)\n"
            "#endif\n";
    }
    if (strcmp(name, "tgmath.h") == 0) {
        return
            "#ifndef _SGCC_TGMATH_H\n"
            "#define _SGCC_TGMATH_H\n"
            "#include <math.h>\n"
            "#include <complex.h>\n"
            "static float __sgcc_tg_acosf(float x) { return acosf(x); }\n"
            "static double __sgcc_tg_acos(double x) { return acos(x); }\n"
            "static float __sgcc_tg_asinf(float x) { return asinf(x); }\n"
            "static double __sgcc_tg_asin(double x) { return asin(x); }\n"
            "static float __sgcc_tg_atanf(float x) { return atanf(x); }\n"
            "static double __sgcc_tg_atan(double x) { return atan(x); }\n"
            "static float __sgcc_tg_acoshf(float x) { return acoshf(x); }\n"
            "static double __sgcc_tg_acosh(double x) { return acosh(x); }\n"
            "static float __sgcc_tg_asinhf(float x) { return asinhf(x); }\n"
            "static double __sgcc_tg_asinh(double x) { return asinh(x); }\n"
            "static float __sgcc_tg_atanhf(float x) { return atanhf(x); }\n"
            "static double __sgcc_tg_atanh(double x) { return atanh(x); }\n"
            "static float __sgcc_tg_cosf(float x) { return cosf(x); }\n"
            "static double __sgcc_tg_cos(double x) { return cos(x); }\n"
            "static float __sgcc_tg_sinf(float x) { return sinf(x); }\n"
            "static double __sgcc_tg_sin(double x) { return sin(x); }\n"
            "static float __sgcc_tg_tanf(float x) { return tanf(x); }\n"
            "static double __sgcc_tg_tan(double x) { return tan(x); }\n"
            "static float __sgcc_tg_coshf(float x) { return coshf(x); }\n"
            "static double __sgcc_tg_cosh(double x) { return cosh(x); }\n"
            "static float __sgcc_tg_sinhf(float x) { return sinhf(x); }\n"
            "static double __sgcc_tg_sinh(double x) { return sinh(x); }\n"
            "static float __sgcc_tg_tanhf(float x) { return tanhf(x); }\n"
            "static double __sgcc_tg_tanh(double x) { return tanh(x); }\n"
            "static float __sgcc_tg_expf(float x) { return expf(x); }\n"
            "static double __sgcc_tg_exp(double x) { return exp(x); }\n"
            "static float __sgcc_tg_logf(float x) { return logf(x); }\n"
            "static double __sgcc_tg_log(double x) { return log(x); }\n"
            "static float __sgcc_tg_sqrtf(float x) { return sqrtf(x); }\n"
            "static double __sgcc_tg_sqrt(double x) { return sqrt(x); }\n"
            "static float __sgcc_tg_fabsf(float x) { return fabsf(x); }\n"
            "static double __sgcc_tg_fabs(double x) { return fabs(x); }\n"
            "static float __sgcc_tg_ceilf(float x) { return (float)ceilf(x); }\n"
            "static double __sgcc_tg_ceil(double x) { return ceil(x); }\n"
            "static float __sgcc_tg_floorf(float x) { return (float)floorf(x); }\n"
            "static double __sgcc_tg_floor(double x) { return floor(x); }\n"
            "static float __sgcc_tg_truncf(float x) { return (float)truncf(x); }\n"
            "static double __sgcc_tg_trunc(double x) { return trunc(x); }\n"
            "static float __sgcc_tg_roundf(float x) { return (float)roundf(x); }\n"
            "static double __sgcc_tg_round(double x) { return round(x); }\n"
            "static float __sgcc_tg_nearbyintf(float x) { return (float)nearbyintf(x); }\n"
            "static double __sgcc_tg_nearbyint(double x) { return nearbyint(x); }\n"
            "static float __sgcc_tg_rintf(float x) { return (float)rintf(x); }\n"
            "static double __sgcc_tg_rint(double x) { return rint(x); }\n"
            "static float __sgcc_tg_cbrtf(float x) { return (float)cbrtf(x); }\n"
            "static double __sgcc_tg_cbrt(double x) { return cbrt(x); }\n"
            "static float __sgcc_tg_erff(float x) { return (float)erff(x); }\n"
            "static double __sgcc_tg_erf(double x) { return erf(x); }\n"
            "static float __sgcc_tg_erfcf(float x) { return (float)erfcf(x); }\n"
            "static double __sgcc_tg_erfc(double x) { return erfc(x); }\n"
            "static float __sgcc_tg_tgammaf(float x) { return (float)tgammaf(x); }\n"
            "static double __sgcc_tg_tgamma(double x) { return tgamma(x); }\n"
            "static float __sgcc_tg_lgammaf(float x) { return (float)lgammaf(x); }\n"
            "static double __sgcc_tg_lgamma(double x) { return lgamma(x); }\n"
            "static float __sgcc_tg_exp2f(float x) { return (float)exp2f(x); }\n"
            "static double __sgcc_tg_exp2(double x) { return exp2(x); }\n"
            "static float __sgcc_tg_expm1f(float x) { return (float)expm1f(x); }\n"
            "static double __sgcc_tg_expm1(double x) { return expm1(x); }\n"
            "static float __sgcc_tg_log2f(float x) { return (float)log2f(x); }\n"
            "static double __sgcc_tg_log2(double x) { return log2(x); }\n"
            "static float __sgcc_tg_log10f(float x) { return (float)log10f(x); }\n"
            "static double __sgcc_tg_log10(double x) { return log10(x); }\n"
            "static float __sgcc_tg_log1pf(float x) { return (float)log1pf(x); }\n"
            "static double __sgcc_tg_log1p(double x) { return log1p(x); }\n"
            "static float __sgcc_tg_logbf(float x) { return (float)logbf(x); }\n"
            "static double __sgcc_tg_logb(double x) { return logb(x); }\n"
            "static int __sgcc_tg_ilogb(double x) { return ilogb(x); }\n"
            "static long __sgcc_tg_lrint(double x) { return lrint(x); }\n"
            "static long long __sgcc_tg_llrint(double x) { return llrint(x); }\n"
            "static long __sgcc_tg_lround(double x) { return lround(x); }\n"
            "static long long __sgcc_tg_llround(double x) { return llround(x); }\n"
            "static int __sgcc_tg_ilogbf(float x) { return ilogbf(x); }\n"
            "static long __sgcc_tg_lrintf(float x) { return lrintf(x); }\n"
            "static long long __sgcc_tg_llrintf(float x) { return llrintf(x); }\n"
            "static long __sgcc_tg_lroundf(float x) { return lroundf(x); }\n"
            "static long long __sgcc_tg_llroundf(float x) { return llroundf(x); }\n"
            "static float __sgcc_tg_atan2f(float x, float y) { return atan2f(x, y); }\n"
            "static double __sgcc_tg_atan2(double x, double y) { return atan2(x, y); }\n"
            "static float __sgcc_tg_fmodf(float x, float y) { return fmodf(x, y); }\n"
            "static double __sgcc_tg_fmod(double x, double y) { return fmod(x, y); }\n"
            "static float __sgcc_tg_remainderf(float x, float y) { return remainderf(x, y); }\n"
            "static double __sgcc_tg_remainder(double x, double y) { return remainder(x, y); }\n"
            "static float __sgcc_tg_copysignf(float x, float y) { return copysignf(x, y); }\n"
            "static double __sgcc_tg_copysign(double x, double y) { return copysign(x, y); }\n"
            "static float __sgcc_tg_fdimf(float x, float y) { return fdimf(x, y); }\n"
            "static double __sgcc_tg_fdim(double x, double y) { return fdim(x, y); }\n"
            "static float __sgcc_tg_fmaxf(float x, float y) { return fmaxf(x, y); }\n"
            "static double __sgcc_tg_fmax(double x, double y) { return fmax(x, y); }\n"
            "static float __sgcc_tg_fminf(float x, float y) { return fminf(x, y); }\n"
            "static double __sgcc_tg_fmin(double x, double y) { return fmin(x, y); }\n"
            "static float __sgcc_tg_hypotf(float x, float y) { return hypotf(x, y); }\n"
            "static double __sgcc_tg_hypot(double x, double y) { return hypot(x, y); }\n"
            "static float __sgcc_tg_nextafterf(float x, float y) { return nextafterf(x, y); }\n"
            "static double __sgcc_tg_nextafter(double x, double y) { return nextafter(x, y); }\n"
            "static float __sgcc_tg_fmaf(float a, float b, float c) { return fmaf(a, b, c); }\n"
            "static double __sgcc_tg_fma(double a, double b, double c) { return fma(a, b, c); }\n"
            "static float __sgcc_tg_powf(float x, float y) { return powf(x, y); }\n"
            "static double __sgcc_tg_pow(double x, double y) { return pow(x, y); }\n"
            "static float __sgcc_tg_modff(float x, float *p) { return modff(x, p); }\n"
            "static double __sgcc_tg_modf(double x, double *p) { return modf(x, p); }\n"
            "static float __sgcc_tg_frexpf(float x, int *e) { return frexpf(x, e); }\n"
            "static double __sgcc_tg_frexp(double x, int *e) { return frexp(x, e); }\n"
            "static float __sgcc_tg_ldexpf(float x, int e) { return ldexpf(x, e); }\n"
            "static double __sgcc_tg_ldexp(double x, int e) { return ldexp(x, e); }\n"
            "static float __sgcc_tg_scalbnf(float x, int e) { return scalbnf(x, e); }\n"
            "static double __sgcc_tg_scalbn(double x, int e) { return scalbn(x, e); }\n"
            "static float __sgcc_tg_scalblnf(float x, long e) { return scalblnf(x, e); }\n"
            "static double __sgcc_tg_scalbln(double x, long e) { return scalbln(x, e); }\n"
            "static float __sgcc_tg_nexttowardf(float x, long double y) { return nexttowardf(x, y); }\n"
            "static double __sgcc_tg_nexttoward(double x, long double y) { return nexttoward(x, y); }\n"
            "static float __sgcc_tg_remquof(float x, float y, int *q) { return remquof(x, y, q); }\n"
            "static double __sgcc_tg_remquo(double x, double y, int *q) { return remquo(x, y, q); }\n"
            "static double __sgcc_tg_nan(const char *s) { return nan(s); }\n"
            "static double complex __sgcc_tg_cacos(double complex z) { return cacos(z); }\n"
            "static float complex __sgcc_tg_cacosf(float complex z) { return cacosf(z); }\n"
            "static double complex __sgcc_tg_casin(double complex z) { return casin(z); }\n"
            "static float complex __sgcc_tg_casinf(float complex z) { return casinf(z); }\n"
            "static double complex __sgcc_tg_catan(double complex z) { return catan(z); }\n"
            "static float complex __sgcc_tg_catanf(float complex z) { return catanf(z); }\n"
            "static double complex __sgcc_tg_ccos(double complex z) { return ccos(z); }\n"
            "static float complex __sgcc_tg_ccosf(float complex z) { return ccosf(z); }\n"
            "static double complex __sgcc_tg_csin(double complex z) { return csin(z); }\n"
            "static float complex __sgcc_tg_csinf(float complex z) { return csinf(z); }\n"
            "static double complex __sgcc_tg_ctan(double complex z) { return ctan(z); }\n"
            "static float complex __sgcc_tg_ctanf(float complex z) { return ctanf(z); }\n"
            "static double complex __sgcc_tg_cacosh(double complex z) { return cacosh(z); }\n"
            "static float complex __sgcc_tg_cacoshf(float complex z) { return cacoshf(z); }\n"
            "static double complex __sgcc_tg_casinh(double complex z) { return casinh(z); }\n"
            "static float complex __sgcc_tg_casinhf(float complex z) { return casinhf(z); }\n"
            "static double complex __sgcc_tg_catanh(double complex z) { return catanh(z); }\n"
            "static float complex __sgcc_tg_catanhf(float complex z) { return catanhf(z); }\n"
            "static double complex __sgcc_tg_ccosh(double complex z) { return ccosh(z); }\n"
            "static float complex __sgcc_tg_ccoshf(float complex z) { return ccoshf(z); }\n"
            "static double complex __sgcc_tg_csinh(double complex z) { return csinh(z); }\n"
            "static float complex __sgcc_tg_csinhf(float complex z) { return csinhf(z); }\n"
            "static double complex __sgcc_tg_ctanh(double complex z) { return ctanh(z); }\n"
            "static float complex __sgcc_tg_ctanhf(float complex z) { return ctanhf(z); }\n"
            "static double complex __sgcc_tg_cexp(double complex z) { return cexp(z); }\n"
            "static float complex __sgcc_tg_cexpf(float complex z) { return cexpf(z); }\n"
            "static double complex __sgcc_tg_clog(double complex z) { return clog(z); }\n"
            "static float complex __sgcc_tg_clogf(float complex z) { return clogf(z); }\n"
            "static double complex __sgcc_tg_csqrt(double complex z) { return csqrt(z); }\n"
            "static float complex __sgcc_tg_csqrtf(float complex z) { return csqrtf(z); }\n"
            "static double complex __sgcc_tg_conj(double complex z) { return conj(z); }\n"
            "static float complex __sgcc_tg_conjf(float complex z) { return conjf(z); }\n"
            "static double complex __sgcc_tg_cproj(double complex z) { return cproj(z); }\n"
            "static float complex __sgcc_tg_cprojf(float complex z) { return cprojf(z); }\n"
            "static double __sgcc_tg_cabs(double complex z) { return cabs(z); }\n"
            "static float __sgcc_tg_cabsf(float complex z) { return cabsf(z); }\n"
            "static double __sgcc_tg_carg(double complex z) { return carg(z); }\n"
            "static float __sgcc_tg_cargf(float complex z) { return cargf(z); }\n"
            "static double __sgcc_tg_creal(double complex z) { return __real__ z; }\n"
            "static float __sgcc_tg_crealf(float complex z) { return __real__ z; }\n"
            "static double __sgcc_tg_cimag(double complex z) { return __imag__ z; }\n"
            "static float __sgcc_tg_cimagf(float complex z) { return __imag__ z; }\n"
            "static double complex __sgcc_tg_cpow(double complex a, double complex b) { return cpow(a, b); }\n"
            "static float complex __sgcc_tg_cpowf(float complex a, float complex b) { return cpowf(a, b); }\n"
            "#undef creal\n"
            "#undef cimag\n"
            "#define __SGCC_TG_REAL1(x, FF, F) _Generic((x), float: FF((float)(x)), default: F((double)(x)))\n"
            "#define __SGCC_TG_REAL2(a, b, FF, F) _Generic((a), float: _Generic((b), float: FF((float)(a), (float)(b)), default: F((double)(a), (double)(b))), default: F((double)(a), (double)(b)))\n"
            "#define __SGCC_TG_REAL3(a, b, c, FF, F) _Generic((a), float: _Generic((b), float: _Generic((c), float: FF((float)(a), (float)(b), (float)(c)), default: F((double)(a), (double)(b), (double)(c))), default: F((double)(a), (double)(b), (double)(c))), default: F((double)(a), (double)(b), (double)(c)))\n"
            "#define __SGCC_TG_FIRST1(x, p, FF, F) _Generic((x), float: FF((float)(x), (p)), default: F((double)(x), (p)))\n"
            "#define __SGCC_TG_FIRST2(x, y, FF, F) _Generic((x), float: FF((float)(x), (y)), default: F((double)(x), (y)))\n"
            "#define __SGCC_TG_REMQUO(a, b, q, FF, F) _Generic((a), float: _Generic((b), float: FF((float)(a), (float)(b), (q)), default: F((double)(a), (double)(b), (q))), default: F((double)(a), (double)(b), (q)))\n"
            "#define __SGCC_TG_UNARY_RC(x, FF, F, CF, C) _Generic((x), float: FF((float)(x)), double: F((double)(x)), float _Complex: CF((float _Complex)(x)), double _Complex: C((double _Complex)(x)), default: F((double)(x)))\n"
            "#define __SGCC_TG_UNARY_C(x, CF, C) _Generic((x), float: CF((float _Complex)(x)), float _Complex: CF((float _Complex)(x)), default: C((double _Complex)(x)))\n"
            "#define __SGCC_TG_CREAL(x) _Generic((x), float: __sgcc_tg_crealf((float _Complex)(x)), float _Complex: __sgcc_tg_crealf((float _Complex)(x)), default: __sgcc_tg_creal((double _Complex)(x)))\n"
            "#define __SGCC_TG_CIMAG(x) _Generic((x), float: __sgcc_tg_cimagf((float _Complex)(x)), float _Complex: __sgcc_tg_cimagf((float _Complex)(x)), default: __sgcc_tg_cimag((double _Complex)(x)))\n"
            "#define __SGCC_TG_POW(a, b) _Generic((a), float: _Generic((b), float: __sgcc_tg_powf((float)(a), (float)(b)), float _Complex: __sgcc_tg_cpowf((float _Complex)(a), (float _Complex)(b)), double: __sgcc_tg_pow((double)(a), (double)(b)), double _Complex: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b)), default: __sgcc_tg_pow((double)(a), (double)(b))), double: _Generic((b), float _Complex: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b)), double _Complex: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b)), default: __sgcc_tg_pow((double)(a), (double)(b))), float _Complex: _Generic((b), float: __sgcc_tg_cpowf((float _Complex)(a), (float _Complex)(b)), float _Complex: __sgcc_tg_cpowf((float _Complex)(a), (float _Complex)(b)), default: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b))), double _Complex: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b)), default: _Generic((b), float _Complex: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b)), double _Complex: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b)), default: __sgcc_tg_pow((double)(a), (double)(b))))\n"
            "#define __SGCC_TG_CPOW(a, b) _Generic((a), float: _Generic((b), float: __sgcc_tg_cpowf((float _Complex)(a), (float _Complex)(b)), float _Complex: __sgcc_tg_cpowf((float _Complex)(a), (float _Complex)(b)), default: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b))), float _Complex: _Generic((b), float: __sgcc_tg_cpowf((float _Complex)(a), (float _Complex)(b)), float _Complex: __sgcc_tg_cpowf((float _Complex)(a), (float _Complex)(b)), default: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b))), default: __sgcc_tg_cpow((double _Complex)(a), (double _Complex)(b)))\n"
            "#define acos(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_acosf, __sgcc_tg_acos, __sgcc_tg_cacosf, __sgcc_tg_cacos)\n"
            "#define asin(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_asinf, __sgcc_tg_asin, __sgcc_tg_casinf, __sgcc_tg_casin)\n"
            "#define atan(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_atanf, __sgcc_tg_atan, __sgcc_tg_catanf, __sgcc_tg_catan)\n"
            "#define acosh(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_acoshf, __sgcc_tg_acosh, __sgcc_tg_cacoshf, __sgcc_tg_cacosh)\n"
            "#define asinh(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_asinhf, __sgcc_tg_asinh, __sgcc_tg_casinhf, __sgcc_tg_casinh)\n"
            "#define atanh(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_atanhf, __sgcc_tg_atanh, __sgcc_tg_catanhf, __sgcc_tg_catanh)\n"
            "#define cos(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_cosf, __sgcc_tg_cos, __sgcc_tg_ccosf, __sgcc_tg_ccos)\n"
            "#define sin(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_sinf, __sgcc_tg_sin, __sgcc_tg_csinf, __sgcc_tg_csin)\n"
            "#define tan(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_tanf, __sgcc_tg_tan, __sgcc_tg_ctanf, __sgcc_tg_ctan)\n"
            "#define cosh(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_coshf, __sgcc_tg_cosh, __sgcc_tg_ccoshf, __sgcc_tg_ccosh)\n"
            "#define sinh(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_sinhf, __sgcc_tg_sinh, __sgcc_tg_csinhf, __sgcc_tg_csinh)\n"
            "#define tanh(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_tanhf, __sgcc_tg_tanh, __sgcc_tg_ctanhf, __sgcc_tg_ctanh)\n"
            "#define exp(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_expf, __sgcc_tg_exp, __sgcc_tg_cexpf, __sgcc_tg_cexp)\n"
            "#define log(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_logf, __sgcc_tg_log, __sgcc_tg_clogf, __sgcc_tg_clog)\n"
            "#define sqrt(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_sqrtf, __sgcc_tg_sqrt, __sgcc_tg_csqrtf, __sgcc_tg_csqrt)\n"
            "#define fabs(x) __SGCC_TG_UNARY_RC((x), __sgcc_tg_fabsf, __sgcc_tg_fabs, __sgcc_tg_cabsf, __sgcc_tg_cabs)\n"
            "#define ceil(x) __SGCC_TG_REAL1((x), __sgcc_tg_ceilf, __sgcc_tg_ceil)\n"
            "#define floor(x) __SGCC_TG_REAL1((x), __sgcc_tg_floorf, __sgcc_tg_floor)\n"
            "#define trunc(x) __SGCC_TG_REAL1((x), __sgcc_tg_truncf, __sgcc_tg_trunc)\n"
            "#define round(x) __SGCC_TG_REAL1((x), __sgcc_tg_roundf, __sgcc_tg_round)\n"
            "#define nearbyint(x) __SGCC_TG_REAL1((x), __sgcc_tg_nearbyintf, __sgcc_tg_nearbyint)\n"
            "#define rint(x) __SGCC_TG_REAL1((x), __sgcc_tg_rintf, __sgcc_tg_rint)\n"
            "#define cbrt(x) __SGCC_TG_REAL1((x), __sgcc_tg_cbrtf, __sgcc_tg_cbrt)\n"
            "#define erf(x) __SGCC_TG_REAL1((x), __sgcc_tg_erff, __sgcc_tg_erf)\n"
            "#define erfc(x) __SGCC_TG_REAL1((x), __sgcc_tg_erfcf, __sgcc_tg_erfc)\n"
            "#define tgamma(x) __SGCC_TG_REAL1((x), __sgcc_tg_tgammaf, __sgcc_tg_tgamma)\n"
            "#define lgamma(x) __SGCC_TG_REAL1((x), __sgcc_tg_lgammaf, __sgcc_tg_lgamma)\n"
            "#define exp2(x) __SGCC_TG_REAL1((x), __sgcc_tg_exp2f, __sgcc_tg_exp2)\n"
            "#define expm1(x) __SGCC_TG_REAL1((x), __sgcc_tg_expm1f, __sgcc_tg_expm1)\n"
            "#define log2(x) __SGCC_TG_REAL1((x), __sgcc_tg_log2f, __sgcc_tg_log2)\n"
            "#define log10(x) __SGCC_TG_REAL1((x), __sgcc_tg_log10f, __sgcc_tg_log10)\n"
            "#define log1p(x) __SGCC_TG_REAL1((x), __sgcc_tg_log1pf, __sgcc_tg_log1p)\n"
            "#define logb(x) __SGCC_TG_REAL1((x), __sgcc_tg_logbf, __sgcc_tg_logb)\n"
            "#define ilogb(x) __SGCC_TG_REAL1((x), __sgcc_tg_ilogbf, __sgcc_tg_ilogb)\n"
            "#define lrint(x) __SGCC_TG_REAL1((x), __sgcc_tg_lrintf, __sgcc_tg_lrint)\n"
            "#define llrint(x) __SGCC_TG_REAL1((x), __sgcc_tg_llrintf, __sgcc_tg_llrint)\n"
            "#define lround(x) __SGCC_TG_REAL1((x), __sgcc_tg_lroundf, __sgcc_tg_lround)\n"
            "#define llround(x) __SGCC_TG_REAL1((x), __sgcc_tg_llroundf, __sgcc_tg_llround)\n"
            "#define cacos(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_cacosf, __sgcc_tg_cacos)\n"
            "#define cacosh(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_cacoshf, __sgcc_tg_cacosh)\n"
            "#define casin(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_casinf, __sgcc_tg_casin)\n"
            "#define casinh(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_casinhf, __sgcc_tg_casinh)\n"
            "#define catan(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_catanf, __sgcc_tg_catan)\n"
            "#define catanh(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_catanhf, __sgcc_tg_catanh)\n"
            "#define ccos(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_ccosf, __sgcc_tg_ccos)\n"
            "#define ccosh(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_ccoshf, __sgcc_tg_ccosh)\n"
            "#define cexp(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_cexpf, __sgcc_tg_cexp)\n"
            "#define clog(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_clogf, __sgcc_tg_clog)\n"
            "#define csin(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_csinf, __sgcc_tg_csin)\n"
            "#define csinh(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_csinhf, __sgcc_tg_csinh)\n"
            "#define csqrt(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_csqrtf, __sgcc_tg_csqrt)\n"
            "#define ctan(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_ctanf, __sgcc_tg_ctan)\n"
            "#define ctanh(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_ctanhf, __sgcc_tg_ctanh)\n"
            "#define conj(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_conjf, __sgcc_tg_conj)\n"
            "#define cproj(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_cprojf, __sgcc_tg_cproj)\n"
            "#define cabs(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_cabsf, __sgcc_tg_cabs)\n"
            "#define carg(x) __SGCC_TG_UNARY_C((x), __sgcc_tg_cargf, __sgcc_tg_carg)\n"
            "#define creal(x) __SGCC_TG_CREAL((x))\n"
            "#define cimag(x) __SGCC_TG_CIMAG((x))\n"
            "#define modf(x, p) __SGCC_TG_FIRST1((x), (p), __sgcc_tg_modff, __sgcc_tg_modf)\n"
            "#define frexp(x, p) __SGCC_TG_FIRST1((x), (p), __sgcc_tg_frexpf, __sgcc_tg_frexp)\n"
            "#define ldexp(x, e) __SGCC_TG_FIRST2((x), (e), __sgcc_tg_ldexpf, __sgcc_tg_ldexp)\n"
            "#define scalbn(x, e) __SGCC_TG_FIRST2((x), (e), __sgcc_tg_scalbnf, __sgcc_tg_scalbn)\n"
            "#define scalbln(x, e) __SGCC_TG_FIRST2((x), (e), __sgcc_tg_scalblnf, __sgcc_tg_scalbln)\n"
            "#define nexttoward(x, y) __SGCC_TG_FIRST2((x), (y), __sgcc_tg_nexttowardf, __sgcc_tg_nexttoward)\n"
            "#define remquo(a, b, q) __SGCC_TG_REMQUO((a), (b), (q), __sgcc_tg_remquof, __sgcc_tg_remquo)\n"
            "#define atan2(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_atan2f, __sgcc_tg_atan2)\n"
            "#define fmod(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_fmodf, __sgcc_tg_fmod)\n"
            "#define remainder(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_remainderf, __sgcc_tg_remainder)\n"
            "#define copysign(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_copysignf, __sgcc_tg_copysign)\n"
            "#define fdim(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_fdimf, __sgcc_tg_fdim)\n"
            "#define fmax(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_fmaxf, __sgcc_tg_fmax)\n"
            "#define fmin(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_fminf, __sgcc_tg_fmin)\n"
            "#define hypot(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_hypotf, __sgcc_tg_hypot)\n"
            "#define nextafter(a, b) __SGCC_TG_REAL2((a), (b), __sgcc_tg_nextafterf, __sgcc_tg_nextafter)\n"
            "#define fma(a, b, c) __SGCC_TG_REAL3((a), (b), (c), __sgcc_tg_fmaf, __sgcc_tg_fma)\n"
            "#define pow(a, b) __SGCC_TG_POW((a), (b))\n"
            "#define cpow(a, b) __SGCC_TG_CPOW((a), (b))\n"
            "#define nan(tagp) __sgcc_tg_nan((tagp))\n"
            "#define tg_fabs(x) fabs(x)\n"
            "#define tg_sqrt(x) sqrt(x)\n"
            "#define tg_sin(x) sin(x)\n"
            "#define tg_cos(x) cos(x)\n"
            "#endif\n";
    }
    return NULL;
}

// ---- マクロ表 & 文字列バッファ ----
#define PP_MAX_PARAMS 16

typedef struct pp_macro {
    struct pp_macro *next;
    char *name;
    char *body;
    bool is_func;
    bool is_variadic;
    char *params[PP_MAX_PARAMS];
    int n_params;
    bool expanding;
} pp_macro_t;

typedef struct {
    char *buf;
    size_t len, cap;
} strbuf_t;

static void sb_append(strbuf_t *sb, const char *s, size_t n) {
    if (n == 0) return;
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2 : 4096;
        while (ncap < sb->len + n + 1) ncap *= 2;
        char *nb = (char *)realloc(sb->buf, ncap);
        if (!nb) return;
        sb->buf = nb;
        sb->cap = ncap;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_putc(strbuf_t *sb, char c) { sb_append(sb, &c, 1); }

// 展開しない印（C99 6.10.3.4 の 2）。展開中のマクロの名前が置き換えの中に現れたら、その名前は
// 以後どの走査でも展開しない。展開は文字列で行うので、名前の前にこの 1 バイトを付けて残す。
// 以前は印を残さず、外側のマクロの再走査でまた展開していた（SELF -> SELF + 1 + 1、
// z -> z[0][0]。2026-12-18、意地悪テスト a09）。文字列化・連結・最後の出力で外す
#define PP_NOEXP '\x01'

static void sb_append_unmarked(strbuf_t *sb, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (s[i] != PP_NOEXP) sb_putc(sb, s[i]);
}
static void sb_puts(strbuf_t *sb, const char *s) { if (s) sb_append(sb, s, strlen(s)); }

static char *xstrdup_n(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

typedef struct pp_saved_macro {
    struct pp_saved_macro *next;
    char *name;
    bool was_defined;
    pp_macro_t *saved; // was_defined のときだけ有効
} pp_saved_macro_t;

typedef struct {
    pp_macro_t *macros;
    pp_saved_macro_t *saves; // #pragma push_macro / pop_macro の控え
    const sgcc_opts_t *opts;
    sgcc_diag_t *diag;
    const char *cur_file;
    int cur_line;
    int inc_depth;
    bool in_sys; // 内蔵の標準ヘッダの中
} pp_ctx_t;

// ASCII 英数字・'_' に加え UTF-8 非 ASCII バイト列 (>= 0x80) を識別子として受理
static bool is_id_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80u; }
static bool is_id_cont(unsigned char c)  { return isalnum(c) || c == '_' || c >= 0x80u; }

static pp_macro_t *pp_find(pp_ctx_t *ctx, const char *name, size_t len) {
    for (pp_macro_t *m = ctx->macros; m; m = m->next) {
        if (strlen(m->name) == len && memcmp(m->name, name, len) == 0) return m;
    }
    return NULL;
}

static void pp_free_macro(pp_macro_t *m) {
    free(m->name);
    free(m->body);
    for (int i = 0; i < m->n_params; i++) free(m->params[i]);
    free(m);
}

static void pp_undef(pp_ctx_t *ctx, const char *name, size_t nlen) {
    pp_macro_t **pp = &ctx->macros;
    while (*pp) {
        pp_macro_t *m = *pp;
        if (strlen(m->name) == nlen && memcmp(m->name, name, nlen) == 0) {
            *pp = m->next;
            pp_free_macro(m);
            return;
        }
        pp = &m->next;
    }
}

static void pp_define_full(pp_ctx_t *ctx, const char *name, size_t nlen,
                           bool is_func, bool is_variadic,
                           char **params, int n_params,
                           const char *body, size_t blen) {
    pp_undef(ctx, name, nlen);
    pp_macro_t *m = (pp_macro_t *)calloc(1, sizeof(pp_macro_t));
    if (!m) return;
    m->name = xstrdup_n(name, nlen);
    // 置換の並びのダイグラフ %:%: と %: を ## と # に直す（文字列・文字定数の外だけ）
    strbuf_t nb = {0};
    sb_append(&nb, "", 0);
    for (size_t k = 0; k < blen; ) {
        char c = body[k];
        if (c == '"' || c == '\'') {
            sb_putc(&nb, body[k++]);
            while (k < blen) {
                char ch = body[k++];
                sb_putc(&nb, ch);
                if (ch == '\\' && k < blen) sb_putc(&nb, body[k++]);
                else if (ch == c) break;
            }
            continue;
        }
        if (k + 3 < blen && memcmp(body + k, "%:%:", 4) == 0) { sb_puts(&nb, "##"); k += 4; continue; }
        if (k + 1 < blen && body[k] == '%' && body[k + 1] == ':') { sb_putc(&nb, '#'); k += 2; continue; }
        sb_putc(&nb, body[k++]);
    }
    m->body = nb.buf ? nb.buf : xstrdup_n("", 0);
    m->is_func = is_func;
    m->is_variadic = is_variadic;
    m->n_params = n_params;
    for (int i = 0; i < n_params; i++) m->params[i] = params[i];
    m->next = ctx->macros;
    ctx->macros = m;
}

static void pp_define_obj(pp_ctx_t *ctx, const char *name, size_t nlen, const char *body, size_t blen) {
    pp_define_full(ctx, name, nlen, false, false, NULL, 0, body, blen);
}

static pp_macro_t *pp_clone_macro(const pp_macro_t *m) {
    if (!m) return NULL;
    pp_macro_t *c = (pp_macro_t *)calloc(1, sizeof(pp_macro_t));
    if (!c) return NULL;
    c->name = xstrdup_n(m->name, strlen(m->name));
    c->body = xstrdup_n(m->body, strlen(m->body));
    c->is_func = m->is_func;
    c->is_variadic = m->is_variadic;
    c->n_params = m->n_params;
    for (int i = 0; i < m->n_params; i++)
        c->params[i] = xstrdup_n(m->params[i], strlen(m->params[i]));
    return c;
}

static void pp_save_push(pp_ctx_t *ctx, const char *name, size_t nlen) {
    pp_saved_macro_t *s = (pp_saved_macro_t *)calloc(1, sizeof(pp_saved_macro_t));
    if (!s) return;
    s->name = xstrdup_n(name, nlen);
    s->saved = pp_clone_macro(pp_find(ctx, name, nlen));
    s->was_defined = s->saved != NULL;
    s->next = ctx->saves;
    ctx->saves = s;
}

static void pp_save_pop(pp_ctx_t *ctx, const char *name, size_t nlen) {
    pp_saved_macro_t **pp = &ctx->saves;
    while (*pp) {
        pp_saved_macro_t *s = *pp;
        if (strlen(s->name) == nlen && memcmp(s->name, name, nlen) == 0) {
            *pp = s->next;
            pp_undef(ctx, name, nlen);
            if (s->was_defined && s->saved) {
                s->saved->next = ctx->macros;
                ctx->macros = s->saved;
                s->saved = NULL;
            }
            free(s->name);
            free(s);
            return;
        }
        pp = &s->next;
    }
}

static void pp_free_macros(pp_ctx_t *ctx) {
    pp_macro_t *m = ctx->macros;
    while (m) {
        pp_macro_t *nxt = m->next;
        pp_free_macro(m);
        m = nxt;
    }
    ctx->macros = NULL;
    pp_saved_macro_t *s = ctx->saves;
    while (s) {
        pp_saved_macro_t *nxt = s->next;
        free(s->name);
        pp_free_macro(s->saved);
        free(s);
        s = nxt;
    }
    ctx->saves = NULL;
}

static char *read_file_all(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { fclose(fp); return NULL; }
    for (;;) {
        if (len + 4096 > cap) {
            size_t ncap = cap * 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); fclose(fp); return NULL; }
            buf = nb; cap = ncap;
        }
        size_t got = fread(buf + len, 1, cap - len - 1, fp);
        len += got;
        if (got == 0) break;
    }
    fclose(fp);
    buf[len] = '\0';
    return buf;
}

// 翻訳フェーズ 2: 行継続 (\ + \n) を結合
// 翻訳フェーズ 1 のトライグラフ（C99 5.2.1.1）。文字列・文字定数の中でも置き換える
static char trigraph_char(char c) {
    switch (c) {
    case '=': return '#';
    case '(': return '[';
    case '/': return '\\';
    case ')': return ']';
    case '\'': return '^';
    case '<': return '{';
    case '!': return '|';
    case '>': return '}';
    case '-': return '~';
    default: return 0;
    }
}

static char *splice_lines(const char *src) {
    strbuf_t tg = {0};
    sb_append(&tg, "", 0);
    for (const char *p = src; *p; ) {
        char r;
        if (p[0] == '?' && p[1] == '?' && (r = trigraph_char(p[2])) != 0) {
            sb_putc(&tg, r);
            p += 3;
            continue;
        }
        sb_putc(&tg, *p++);
    }
    src = tg.buf ? tg.buf : "";
    strbuf_t sb = {0};
    sb_append(&sb, "", 0);
    for (const char *p = src; *p; ) {
        if (p[0] == '\\' && p[1] == '\n') { p += 2; continue; }
        if (p[0] == '\\' && p[1] == '\r' && p[2] == '\n') { p += 3; continue; }
        sb_putc(&sb, *p++);
    }
    free(tg.buf);
    // 注釈は空白 1 つに置き換える（C99 5.1.1.2 の段階 3）。以前は注釈を字句のまま残していて、
    // マクロの引数の中の /**/ が文字列化に残った（Q(a/**/b) が "a/**/b"）。
    // 複数行の注釈は、行番号を保つために中の改行の数だけ改行を足す（2026-12-18、意地悪テスト a03）
    const char *in = sb.buf ? sb.buf : "";
    strbuf_t cb = {0};
    sb_append(&cb, "", 0);
    char quote = 0;
    for (const char *p = in; *p; ) {
        if (quote) {
            if (p[0] == '\\' && p[1]) {
                sb_putc(&cb, *p++);
                sb_putc(&cb, *p++);
                continue;
            }
            if (*p == quote || *p == '\n') quote = 0;
            sb_putc(&cb, *p++);
            continue;
        }
        if (*p == '"' || *p == '\'') {
            quote = *p;
            sb_putc(&cb, *p++);
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            sb_putc(&cb, ' ');
            while (*p && *p != '\n') p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            int nl = 0;
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) {
                if (*p == '\n') nl++;
                p++;
            }
            if (*p) p += 2;
            sb_putc(&cb, ' ');
            while (nl-- > 0) sb_putc(&cb, '\n');
            continue;
        }
        sb_putc(&cb, *p++);
    }
    free(sb.buf);
    return cb.buf ? cb.buf : xstrdup_n("", 0);
}

// 文字列化 (#arg、C99 6.10.3.2): 前後の空白を除き、字句の間の空白の並びは 1 つの空白に。
// 文字列・文字定数の中の " と \ にだけ \ を付ける
static void stringify_arg(const char *s0, strbuf_t *out) {
    strbuf_t um = {0};
    sb_append(&um, "", 0);
    sb_append_unmarked(&um, s0, strlen(s0));
    const char *s = um.buf;
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;
    sb_putc(out, '"');
    for (size_t i = 0; i < len; ) {
        char c = s[i];
        if (isspace((unsigned char)c)) {
            while (i < len && isspace((unsigned char)s[i])) i++;
            sb_putc(out, ' ');
            continue;
        }
        if (c == '"' || c == '\'') {
            sb_putc(out, (c == '"') ? '\\' : c);
            if (c == '"') sb_putc(out, c);
            i++;
            while (i < len) {
                char ch = s[i++];
                if (ch == '\\' || ch == '"') sb_putc(out, '\\');
                sb_putc(out, ch);
                if (ch == '\\' && i < len) {
                    char e = s[i++];
                    if (e == '\\' || e == '"') sb_putc(out, '\\');
                    sb_putc(out, e);
                } else if (ch == c) {
                    break;
                }
            }
            continue;
        }
        sb_putc(out, c);
        i++;
    }
    sb_putc(out, '"');
    free(um.buf);
}

// ファイル名などの文字列を文字列リテラルにする（__FILE__・#line の印）
static void quote_str(const char *s, strbuf_t *out) {
    sb_putc(out, '"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') sb_putc(out, '\\');
        sb_putc(out, *s);
    }
    sb_putc(out, '"');
}

static void expand_text(pp_ctx_t *ctx, const char *s, size_t len, strbuf_t *out, int depth);

// トップレベルの展開: 印を外して out に足す
static void expand_top(pp_ctx_t *ctx, const char *s, size_t len, strbuf_t *out) {
    strbuf_t t = {0};
    expand_text(ctx, s, len, &t, 0);
    if (t.buf) sb_append_unmarked(out, t.buf, t.len);
    free(t.buf);
}

// 関数マクロ本体へ引数を置換 (# と ## に対応)
static char *subst_func_macro(pp_ctx_t *ctx, pp_macro_t *m, char **args, int n_args, const char *va_arg) {
    strbuf_t sb = {0};
    sb_append(&sb, "", 0);
    const char *b = m->body;
    size_t blen = strlen(b);
    size_t i = 0;
    bool prev_paste = false; // 直前が ## （右の引数も展開せず生のまま、C99 6.10.3.3 の 2）
    while (i < blen) {
        if (isspace((unsigned char)b[i])) {
            sb_putc(&sb, b[i++]);
            continue;
        }
        const bool after_paste = prev_paste;
        prev_paste = false;
        if (b[i] == '"' || b[i] == '\'') {
            char q = b[i];
            sb_putc(&sb, b[i++]);
            while (i < blen) {
                char ch = b[i++];
                sb_putc(&sb, ch);
                if (ch == '\\' && i < blen) sb_putc(&sb, b[i++]);
                else if (ch == q) break;
            }
            continue;
        }
        // トークン連結 ##
        if (b[i] == '#' && i + 1 < blen && b[i + 1] == '#') {
            while (sb.len > 0 && isspace((unsigned char)sb.buf[sb.len - 1])) sb.buf[--sb.len] = '\0';
            // 左の字句の印を外す（連結でできる字句は新しい字句で、展開してよい）
            size_t ls = sb.len;
            while (ls > 0 && is_id_cont((unsigned char)sb.buf[ls - 1])) ls--;
            if (ls > 0 && ls < sb.len && sb.buf[ls - 1] == PP_NOEXP) {
                memmove(sb.buf + ls - 1, sb.buf + ls, sb.len - ls + 1);
                sb.len--;
            }
            i += 2;
            while (i < blen && isspace((unsigned char)b[i])) i++;
            prev_paste = true;
            continue;
        }
        // 文字列化 #param
        if (b[i] == '#') {
            size_t j = i + 1;
            while (j < blen && isspace((unsigned char)b[j])) j++;
            if (j < blen && is_id_start((unsigned char)b[j])) {
                size_t ps = j;
                while (j < blen && is_id_cont((unsigned char)b[j])) j++;
                size_t pl = j - ps;
                bool matched = false;
                if (m->is_variadic && pl == 11 && memcmp(b + ps, "__VA_ARGS__", 11) == 0) {
                    stringify_arg(va_arg ? va_arg : "", &sb);
                    matched = true;
                } else {
                    for (int k = 0; k < m->n_params; k++) {
                        if (strlen(m->params[k]) == pl && memcmp(m->params[k], b + ps, pl) == 0) {
                            stringify_arg(k < n_args ? args[k] : "", &sb);
                            matched = true;
                            break;
                        }
                    }
                }
                if (matched) { i = j; continue; }
            }
            sb_putc(&sb, b[i++]);
            continue;
        }
        if (is_id_start((unsigned char)b[i])) {
            size_t ps = i;
            while (i < blen && is_id_cont((unsigned char)b[i])) i++;
            size_t pl = i - ps;
            // 次が ## か確認（## の直前・直後は生引数、それ以外は展開済み引数）
            size_t la = i;
            while (la < blen && isspace((unsigned char)b[la])) la++;
            bool next_paste = (la + 1 < blen && b[la] == '#' && b[la + 1] == '#');

            const char *rep = NULL;
            if (m->is_variadic && pl == 11 && memcmp(b + ps, "__VA_ARGS__", 11) == 0) {
                rep = va_arg ? va_arg : "";
            } else {
                for (int k = 0; k < m->n_params; k++) {
                    if (strlen(m->params[k]) == pl && memcmp(m->params[k], b + ps, pl) == 0) {
                        rep = (k < n_args) ? args[k] : "";
                        break;
                    }
                }
            }
            if (rep) {
                if (next_paste || after_paste) {
                    const char *rs = rep;
                    while (*rs && isspace((unsigned char)*rs)) rs++;
                    size_t rl = strlen(rs);
                    while (rl > 0 && isspace((unsigned char)rs[rl - 1])) rl--;
                    // 右の引数の先頭の字句は連結されるので印を外す。左の末尾は ## の処理で外す
                    if (after_paste && rl > 0 && rs[0] == PP_NOEXP) {
                        rs++;
                        rl--;
                    }
                    sb_append(&sb, rs, rl);
                    if (rl == 0 && after_paste && i < blen &&
                        !isspace((unsigned char)b[i]))
                        sb_putc(&sb, ' ');
                } else {
                    strbuf_t ex = {0};
                    expand_text(ctx, rep, strlen(rep), &ex, 0);
                    const char *es = ex.buf ? ex.buf : "";
                    while (*es && isspace((unsigned char)*es)) es++;
                    size_t el = strlen(es);
                    while (el > 0 && isspace((unsigned char)es[el - 1])) el--;
                    sb_append(&sb, es, el);
                    // 空引数置換の直後に演算子等が続くと誤結合 (`+` + `+` -> `++`) するため区切り空白を挿入
                    if (el == 0 && i < blen && !isspace((unsigned char)b[i])) {
                        sb_putc(&sb, ' ');
                    }
                    free(ex.buf);
                }
            } else {
                sb_append(&sb, b + ps, pl);
            }
            continue;
        }
        sb_putc(&sb, b[i++]);
    }
    return sb.buf ? sb.buf : xstrdup_n("", 0);
}

static void expand_text(pp_ctx_t *ctx, const char *line, size_t len, strbuf_t *out, int depth) {
    if (depth > 24) {
        sb_append(out, line, len);
        return;
    }
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)line[i];
        if (c == '"' || c == '\'') {
            char q = (char)c;
            sb_putc(out, q);
            i++;
            while (i < len) {
                char ch = line[i++];
                sb_putc(out, ch);
                if (ch == '\\' && i < len) sb_putc(out, line[i++]);
                else if (ch == q) break;
            }
            continue;
        }
        if (c == '/' && i + 1 < len && line[i + 1] == '/') {
            size_t j = i;
            while (j < len && line[j] != '\n') j++;
            sb_append(out, line + i, j - i);
            i = j;
            continue;
        }
        if (c == (unsigned char)PP_NOEXP) {
            sb_putc(out, (char)c);
            i++;
            while (i < len && is_id_cont((unsigned char)line[i]))
                sb_putc(out, line[i++]);
            continue;
        }
        if (is_id_start(c)) {
            size_t start = i;
            while (i < len && is_id_cont((unsigned char)line[i])) i++;
            size_t wlen = i - start;

            // 動的定義済みマクロ
            if (wlen == 8 && memcmp(line + start, "__LINE__", 8) == 0) {
                char num[16];
                snprintf(num, sizeof(num), "%d", ctx->cur_line);
                sb_puts(out, num);
                continue;
            }
            if (wlen == 8 && memcmp(line + start, "__FILE__", 8) == 0) {
                quote_str(ctx->cur_file ? ctx->cur_file : "<stdin>", out);
                continue;
            }

            // _Pragma("...")（C99 6.10.9）: #pragma と同じく何もしないので、引数ごと消す
            if (wlen == 7 && memcmp(line + start, "_Pragma", 7) == 0) {
                size_t j = i;
                while (j < len && isspace((unsigned char)line[j])) j++;
                if (j < len && line[j] == '(') {
                    int depth = 0;
                    while (j < len) {
                        char ch = line[j++];
                        if (ch == '"') {
                            while (j < len && line[j] != '"') {
                                if (line[j] == '\\') j++;
                                j++;
                            }
                            j++;
                            continue;
                        }
                        if (ch == '(') depth++;
                        else if (ch == ')' && --depth == 0) break;
                    }
                    i = j;
                    continue;
                }
            }

            pp_macro_t *m = pp_find(ctx, line + start, wlen);
            if (m && m->expanding) {
                sb_putc(out, PP_NOEXP);
                sb_append(out, line + start, wlen);
                continue;
            }
            if (!m) {
                sb_append(out, line + start, wlen);
                continue;
            }
            if (!m->is_func) {
                // オブジェクト形式のマクロの ## も連結する（C99 6.10.3.3 の例 hash_hash）
                char *ob = ((strstr(m->body, "##") != NULL)
                                ? subst_func_macro(ctx, m, NULL, 0, NULL)
                                : NULL);
                const char *bd = ob ? ob : m->body;
                m->expanding = true;
                expand_text(ctx, bd, strlen(bd), out, depth + 1);
                m->expanding = false;
                free(ob);
                continue;
            }
            // 関数マクロ: 空白の後に '(' があるか確認
            size_t j = i;
            while (j < len && isspace((unsigned char)line[j])) j++;
            if (j >= len || line[j] != '(') {
                sb_append(out, line + start, wlen);
                continue;
            }
            j++; // skip '('
            char *args[PP_MAX_PARAMS];
            int n_args = 0;
            strbuf_t va_sb = {0};
            int paren = 1;
            size_t arg_start = j;
            while (j < len && paren > 0) {
                char ch = line[j];
                if (ch == '"' || ch == '\'') {
                    j++;
                    while (j < len) {
                        if (line[j] == '\\' && j + 1 < len) { j += 2; continue; }
                        if (line[j] == ch) { j++; break; }
                        j++;
                    }
                    continue;
                }
                if (ch == '(') { paren++; j++; continue; }
                if (ch == ')') {
                    paren--;
                    if (paren == 0) {
                        size_t al = j - arg_start;
                        if (n_args > 0 || al > 0 || m->n_params > 0) {
                            if (n_args < m->n_params && n_args < PP_MAX_PARAMS) {
                                args[n_args++] = xstrdup_n(line + arg_start, al);
                            } else if (m->is_variadic) {
                                if (va_sb.len > 0) sb_putc(&va_sb, ',');
                                sb_append(&va_sb, line + arg_start, al);
                            }
                        }
                        j++;
                        break;
                    }
                    j++;
                    continue;
                }
                if (ch == ',' && paren == 1) {
                    size_t al = j - arg_start;
                    if (n_args < m->n_params && n_args < PP_MAX_PARAMS) {
                        args[n_args++] = xstrdup_n(line + arg_start, al);
                    } else if (m->is_variadic) {
                        if (va_sb.len > 0) sb_putc(&va_sb, ',');
                        sb_append(&va_sb, line + arg_start, al);
                    }
                    j++;
                    arg_start = j;
                    continue;
                }
                j++;
            }
            i = j;
            char *sub = subst_func_macro(ctx, m, args, n_args, va_sb.buf);
            for (int k = 0; k < n_args; k++) free(args[k]);
            free(va_sb.buf);
            // 展開結果が関数マクロ名で終わり、後続入力が '(' なら結合して再スキャン (例: CAT(A,B)(x) -> AB(x))
            size_t k_next = i;
            while (k_next < len && isspace((unsigned char)line[k_next])) k_next++;
            bool need_rescan = false;
            if (k_next < len && line[k_next] == '(') {
                strbuf_t tmp_out = {0};
                m->expanding = true;
                expand_text(ctx, sub, strlen(sub), &tmp_out, depth + 1);
                m->expanding = false;
                free(sub);
                const char *ts = tmp_out.buf ? tmp_out.buf : "";
                size_t tl = tmp_out.len;
                while (tl > 0 && isspace((unsigned char)ts[tl - 1])) tl--;
                size_t id_end = tl, id_start = tl;
                while (id_start > 0 && is_id_cont((unsigned char)ts[id_start - 1])) id_start--;
                if (id_end > id_start && is_id_start((unsigned char)ts[id_start]) &&
                    !(id_start > 0 && ts[id_start - 1] == PP_NOEXP)) {
                    pp_macro_t *fm = pp_find(ctx, ts + id_start, id_end - id_start);
                    if (fm && fm->is_func && !fm->expanding) {
                        need_rescan = true;
                        strbuf_t combined = {0};
                        sb_append(&combined, ts, tl);
                        sb_append(&combined, line + i, len - i);
                        free(tmp_out.buf);
                        expand_text(ctx, combined.buf, combined.len, out, depth + 1);
                        free(combined.buf);
                        break;
                    }
                }
                if (!need_rescan) {
                    sb_append(out, ts, tmp_out.len);
                    free(tmp_out.buf);
                }
            } else {
                m->expanding = true;
                expand_text(ctx, sub, strlen(sub), out, depth + 1);
                m->expanding = false;
                free(sub);
            }
            continue;
        }
        sb_putc(out, (char)c);
        i++;
    }
}

// ---- #if / #elif 定数式評価器 ----
typedef struct {
    const char *p;
} pp_expr_t;

static void pe_skip(pp_expr_t *e) {
    while (*e->p && isspace((unsigned char)*e->p)) e->p++;
}

// #if の値は intmax_t か uintmax_t（C99 6.10.1）。どちらかが符号なしなら通常の算術変換で符号なし
typedef struct {
    int64_t v;
    bool u;
} pv_t;

static pv_t pv(int64_t v, bool u) { pv_t r = {v, u}; return r; }

static pv_t pe_cond(pp_expr_t *e);

static pv_t pe_primary(pp_expr_t *e) {
    pe_skip(e);
    if (*e->p == '(') {
        e->p++;
        pv_t v = pe_cond(e);
        pe_skip(e);
        if (*e->p == ')') e->p++;
        return v;
    }
    if (*e->p == '\'' || (e->p[0] == 'L' && e->p[1] == '\'')) {
        if (*e->p == 'L') e->p++;
        e->p++;
        int64_t v = 0;
        while (*e->p && *e->p != '\'') {
            int c;
            if (*e->p == '\\' && e->p[1]) {
                e->p++;
                char k = *e->p++;
                if (k == 'n') c = '\n';
                else if (k == 't') c = '\t';
                else if (k == 'r') c = '\r';
                else if (k == 'a') c = '\a';
                else if (k == 'b') c = '\b';
                else if (k == 'f') c = '\f';
                else if (k == 'v') c = '\v';
                else if (k >= '0' && k <= '7') {
                    c = k - '0';
                    for (int n = 0; n < 2 && *e->p >= '0' && *e->p <= '7'; n++) c = c * 8 + (*e->p++ - '0');
                } else if (k == 'x') {
                    c = (int)strtol(e->p, (char **)&e->p, 16);
                } else c = (unsigned char)k;
            } else {
                c = (unsigned char)*e->p++;
            }
            v = (v << 8) | (c & 0xFF);
        }
        if (*e->p == '\'') e->p++;
        return pv(v, false);
    }
    if (isdigit((unsigned char)*e->p)) {
        char *ep = NULL;
        const char *st = e->p;
        unsigned long long uv = strtoull(st, &ep, 0);
        e->p = ep;
        bool u = false;
        while (*e->p == 'u' || *e->p == 'U' || *e->p == 'l' || *e->p == 'L') {
            if (*e->p == 'u' || *e->p == 'U') u = true;
            e->p++;
        }
        // intmax_t に入らない 8 進・16 進は uintmax_t（6.4.4.1）
        if (uv > (unsigned long long)INT64_MAX) u = true;
        return pv((int64_t)uv, u);
    }
    if (is_id_start((unsigned char)*e->p)) {
        while (is_id_cont((unsigned char)*e->p)) e->p++;
        return pv(0, false); // 展開のあとに残った識別子は 0（C99 6.10.1）
    }
    return pv(0, false);
}

static pv_t pe_unary(pp_expr_t *e) {
    pe_skip(e);
    if (*e->p == '+') { e->p++; return pe_unary(e); }
    if (*e->p == '-') { e->p++; pv_t r = pe_unary(e); r.v = (int64_t)(0u - (uint64_t)r.v); return r; }
    if (*e->p == '~') { e->p++; pv_t r = pe_unary(e); r.v = ~r.v; return r; }
    if (*e->p == '!') { e->p++; pv_t r = pe_unary(e); return pv(r.v == 0, false); }
    return pe_primary(e);
}

// 二項の算術（通常の算術変換: どちらかが符号なしなら符号なしで計算）
static pv_t pe_arith(pv_t a, pv_t b, char op) {
    bool u = a.u || b.u;
    uint64_t x = (uint64_t)a.v, y = (uint64_t)b.v;
    int64_t r = 0;
    switch (op) {
    case '*': r = (int64_t)(x * y); break;
    case '/':
        if (y == 0) r = 0;
        else if (u) r = (int64_t)(x / y);
        else if (a.v == INT64_MIN && b.v == -1) r = INT64_MIN;
        else r = a.v / b.v;
        break;
    case '%':
        if (y == 0) r = 0;
        else if (u) r = (int64_t)(x % y);
        else if (b.v == -1) r = 0;
        else r = a.v % b.v;
        break;
    case '+': r = (int64_t)(x + y); break;
    case '-': r = (int64_t)(x - y); break;
    case '&': r = (int64_t)(x & y); break;
    case '^': r = (int64_t)(x ^ y); break;
    case '|': r = (int64_t)(x | y); break;
    default: break;
    }
    return pv(r, u);
}

static bool pe_less(pv_t a, pv_t b) {
    if (a.u || b.u) return (uint64_t)a.v < (uint64_t)b.v;
    return a.v < b.v;
}

static pv_t pe_mul(pp_expr_t *e) {
    pv_t v = pe_unary(e);
    for (;;) {
        pe_skip(e);
        char op = *e->p;
        if (op != '*' && op != '/' && op != '%') break;
        e->p++;
        v = pe_arith(v, pe_unary(e), op);
    }
    return v;
}

static pv_t pe_add(pp_expr_t *e) {
    pv_t v = pe_mul(e);
    for (;;) {
        pe_skip(e);
        char op = *e->p;
        if (op != '+' && op != '-') break;
        e->p++;
        v = pe_arith(v, pe_mul(e), op);
    }
    return v;
}

static pv_t pe_shift(pp_expr_t *e) {
    pv_t v = pe_add(e);
    for (;;) {
        pe_skip(e);
        if (e->p[0] == '<' && e->p[1] == '<') {
            e->p += 2;
            pv_t r = pe_add(e);
            v.v = (int64_t)((uint64_t)v.v << (r.v & 63));
        } else if (e->p[0] == '>' && e->p[1] == '>') {
            e->p += 2;
            pv_t r = pe_add(e);
            v.v = v.u ? (int64_t)((uint64_t)v.v >> (r.v & 63)) : (v.v >> (r.v & 63));
        } else {
            break;
        }
    }
    return v;
}

static pv_t pe_rel(pp_expr_t *e) {
    pv_t v = pe_shift(e);
    for (;;) {
        pe_skip(e);
        if (e->p[0] == '<' && e->p[1] == '=') { e->p += 2; pv_t r = pe_shift(e); v = pv(!pe_less(r, v), false); }
        else if (e->p[0] == '>' && e->p[1] == '=') { e->p += 2; pv_t r = pe_shift(e); v = pv(!pe_less(v, r), false); }
        else if (e->p[0] == '<' && e->p[1] != '<') { e->p++; pv_t r = pe_shift(e); v = pv(pe_less(v, r), false); }
        else if (e->p[0] == '>' && e->p[1] != '>') { e->p++; pv_t r = pe_shift(e); v = pv(pe_less(r, v), false); }
        else break;
    }
    return v;
}

static pv_t pe_eq(pp_expr_t *e) {
    pv_t v = pe_rel(e);
    for (;;) {
        pe_skip(e);
        if (e->p[0] == '=' && e->p[1] == '=') { e->p += 2; pv_t r = pe_rel(e); v = pv(v.v == r.v, false); }
        else if (e->p[0] == '!' && e->p[1] == '=') { e->p += 2; pv_t r = pe_rel(e); v = pv(v.v != r.v, false); }
        else break;
    }
    return v;
}

static pv_t pe_band(pp_expr_t *e) {
    pv_t v = pe_eq(e);
    for (;;) {
        pe_skip(e);
        if (e->p[0] == '&' && e->p[1] != '&') { e->p++; v = pe_arith(v, pe_eq(e), '&'); }
        else break;
    }
    return v;
}

static pv_t pe_bxor(pp_expr_t *e) {
    pv_t v = pe_band(e);
    for (;;) {
        pe_skip(e);
        if (*e->p == '^') { e->p++; v = pe_arith(v, pe_band(e), '^'); }
        else break;
    }
    return v;
}

static pv_t pe_bor(pp_expr_t *e) {
    pv_t v = pe_bxor(e);
    for (;;) {
        pe_skip(e);
        if (e->p[0] == '|' && e->p[1] != '|') { e->p++; v = pe_arith(v, pe_bxor(e), '|'); }
        else break;
    }
    return v;
}

static pv_t pe_land(pp_expr_t *e) {
    pv_t v = pe_bor(e);
    for (;;) {
        pe_skip(e);
        if (e->p[0] == '&' && e->p[1] == '&') { e->p += 2; pv_t r = pe_bor(e); v = pv(v.v && r.v, false); }
        else break;
    }
    return v;
}

static pv_t pe_lor(pp_expr_t *e) {
    pv_t v = pe_land(e);
    for (;;) {
        pe_skip(e);
        if (e->p[0] == '|' && e->p[1] == '|') { e->p += 2; pv_t r = pe_land(e); v = pv(v.v || r.v, false); }
        else break;
    }
    return v;
}

static pv_t pe_cond(pp_expr_t *e) {
    pv_t v = pe_lor(e);
    pe_skip(e);
    if (*e->p == '?') {
        e->p++;
        pv_t t = pe_cond(e);
        pe_skip(e);
        if (*e->p == ':') e->p++;
        pv_t f = pe_cond(e);
        pv_t r = v.v ? t : f;
        r.u = t.u || f.u;
        return r;
    }
    return v;
}

// #if / #elif 式の defined(X) / defined X を 1/0 へ置換してからマクロ展開・評価
static bool eval_pp_if(pp_ctx_t *ctx, const char *expr, size_t len) {
    strbuf_t pre = {0};
    sb_append(&pre, "", 0);
    size_t i = 0;
    while (i < len) {
        if (i + 7 <= len && memcmp(expr + i, "defined", 7) == 0 &&
            (i == 0 || !is_id_cont((unsigned char)expr[i - 1])) &&
            (i + 7 == len || !is_id_cont((unsigned char)expr[i + 7]))) {
            i += 7;
            while (i < len && isspace((unsigned char)expr[i])) i++;
            bool paren = false;
            if (i < len && expr[i] == '(') { paren = true; i++; while (i < len && isspace((unsigned char)expr[i])) i++; }
            size_t ns = i;
            while (i < len && is_id_cont((unsigned char)expr[i])) i++;
            bool def = pp_find(ctx, expr + ns, i - ns) != NULL;
            if (paren) {
                while (i < len && isspace((unsigned char)expr[i])) i++;
                if (i < len && expr[i] == ')') i++;
            }
            sb_puts(&pre, def ? "1" : "0");
            continue;
        }
        sb_putc(&pre, expr[i++]);
    }
    strbuf_t exp = {0};
    expand_top(ctx, pre.buf ? pre.buf : "", pre.len, &exp);
    free(pre.buf);
    pp_expr_t pe = { exp.buf ? exp.buf : "" };
    pv_t val = pe_cond(&pe);
    free(exp.buf);
    return val.v != 0;
}

static void pp_scan_parens(const char *s, size_t n, int *depth,
                           bool *in_block, char *in_quote, bool *esc) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (*in_block) {
            if (c == '*' && i + 1 < n && s[i + 1] == '/') {
                *in_block = false;
                i++;
            }
            continue;
        }
        if (*in_quote) {
            if (*esc) { *esc = false; continue; }
            if (c == '\\') { *esc = true; continue; }
            if (c == *in_quote) *in_quote = 0;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') break;
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            *in_block = true;
            i++;
            continue;
        }
        if (c == '"' || c == '\'') {
            *in_quote = c;
            *esc = false;
            continue;
        }
        if (c == '(') (*depth)++;
        else if (c == ')' && *depth > 0) (*depth)--;
    }
    *in_quote = 0;
    *esc = false;
}

static bool pp_run(pp_ctx_t *ctx, const char *raw_src, const char *filename, strbuf_t *out) {
    if (ctx->inc_depth > 16) {
        sgcc_error(ctx->diag, filename, 1, "#include nesting too deep");
        return false;
    }
    ctx->inc_depth++;
    const char *prev_file = ctx->cur_file;
    int prev_line = ctx->cur_line;
    ctx->cur_file = filename;

    char *src = splice_lines(raw_src);
    // 条件の入れ子は 256 段まで（C99 5.2.4.1 の下限は 63）。以前は 32 段で、越えた分を黙って
    // 捨てて #endif の対応がずれた（2026-12-18、意地悪テスト a10）。越えたら誤りにする
    enum { PP_IF_MAX = 256 };
    static bool cond_stack_s[18][PP_IF_MAX], seen_true_s[18][PP_IF_MAX];
    bool *cond_stack = cond_stack_s[ctx->inc_depth];
    bool *seen_true = seen_true_s[ctx->inc_depth];
    int sp = 0;
    bool active = true;

    const char *p = src;
    int lineno = 1;
    char line_name[512];
    bool have_line_name = false;
    while (*p) {
        ctx->cur_line = lineno;
        ctx->cur_file = have_line_name ? line_name : filename;
        const char *ls = p;
        while (*p && *p != '\n') p++;
        size_t llen = (size_t)(p - ls);
        if (llen > 0 && ls[llen - 1] == '\r') llen--;
        if (*p == '\n') p++;

        size_t i = 0;
        while (i < llen && (ls[i] == ' ' || ls[i] == '\t')) i++;

        // 指令は # か、そのダイグラフ %:（C99 6.4.6）
        bool is_dir = (i < llen && ls[i] == '#');
        if (!is_dir && i + 1 < llen && ls[i] == '%' && ls[i + 1] == ':') {
            is_dir = true;
            i++;
        }
        if (is_dir) {
            i++;
            while (i < llen && (ls[i] == ' ' || ls[i] == '\t')) i++;
            size_t ds = i;
            while (i < llen && is_id_cont((unsigned char)ls[i])) i++;
            size_t dlen = i - ds;
            while (i < llen && (ls[i] == ' ' || ls[i] == '\t')) i++;

            // 行末の // コメントを除去
            size_t eff_end = llen;
            for (size_t k = i; k + 1 < llen; k++) {
                if (ls[k] == '/' && ls[k + 1] == '/') { eff_end = k; break; }
            }

            if (dlen == 2 && memcmp(ls + ds, "if", 2) == 0) {
                bool cond = active && eval_pp_if(ctx, ls + i, eff_end - i);
                if (sp >= PP_IF_MAX)
                    sgcc_error(ctx->diag, filename, lineno,
                               "#if nesting deeper than %d", PP_IF_MAX);
                else {
                    cond_stack[sp] = active;
                    seen_true[sp] = cond;
                    active = cond;
                    sp++;
                }
            } else if (dlen == 4 && memcmp(ls + ds, "elif", 4) == 0) {
                if (sp > 0) {
                    bool parent = cond_stack[sp - 1];
                    bool cond = parent && !seen_true[sp - 1] && eval_pp_if(ctx, ls + i, eff_end - i);
                    active = cond;
                    if (cond) seen_true[sp - 1] = true;
                }
            } else if (dlen == 5 && memcmp(ls + ds, "ifdef", 5) == 0) {
                size_t ns = i;
                while (i < eff_end && is_id_cont((unsigned char)ls[i])) i++;
                bool defined = pp_find(ctx, ls + ns, i - ns) != NULL;
                if (sp >= PP_IF_MAX)
                    sgcc_error(ctx->diag, filename, lineno,
                               "#if nesting deeper than %d", PP_IF_MAX);
                else {
                    cond_stack[sp] = active;
                    seen_true[sp] = active && defined;
                    active = active && defined;
                    sp++;
                }
            } else if (dlen == 6 && memcmp(ls + ds, "ifndef", 6) == 0) {
                size_t ns = i;
                while (i < eff_end && is_id_cont((unsigned char)ls[i])) i++;
                bool defined = pp_find(ctx, ls + ns, i - ns) != NULL;
                if (sp >= PP_IF_MAX)
                    sgcc_error(ctx->diag, filename, lineno,
                               "#if nesting deeper than %d", PP_IF_MAX);
                else {
                    cond_stack[sp] = active;
                    seen_true[sp] = active && !defined;
                    active = active && !defined;
                    sp++;
                }
            } else if (dlen == 4 && memcmp(ls + ds, "else", 4) == 0) {
                if (sp > 0) {
                    bool parent = cond_stack[sp - 1];
                    active = parent && !seen_true[sp - 1];
                    seen_true[sp - 1] = true;
                }
            } else if (dlen == 5 && memcmp(ls + ds, "endif", 5) == 0) {
                if (sp > 0) {
                    sp--;
                    active = cond_stack[sp];
                }
            } else if (active && dlen == 6 && memcmp(ls + ds, "define", 6) == 0) {
                size_t ns = i;
                while (i < eff_end && is_id_cont((unsigned char)ls[i])) i++;
                size_t nlen = i - ns;
                bool is_func = false, is_variadic = false;
                char *params[PP_MAX_PARAMS];
                int n_params = 0;
                if (i < eff_end && ls[i] == '(') {
                    is_func = true;
                    i++;
                    while (i < eff_end && ls[i] != ')') {
                        while (i < eff_end && isspace((unsigned char)ls[i])) i++;
                        if (i < eff_end && ls[i] == ')') break;
                        if (i + 3 <= eff_end && memcmp(ls + i, "...", 3) == 0) {
                            is_variadic = true;
                            i += 3;
                            while (i < eff_end && isspace((unsigned char)ls[i])) i++;
                            break;
                        }
                        size_t ps = i;
                        while (i < eff_end && is_id_cont((unsigned char)ls[i])) i++;
                        if (i > ps && n_params < PP_MAX_PARAMS) {
                            params[n_params++] = xstrdup_n(ls + ps, i - ps);
                        }
                        while (i < eff_end && isspace((unsigned char)ls[i])) i++;
                        if (i < eff_end && ls[i] == ',') i++;
                    }
                    if (i < eff_end && ls[i] == ')') i++;
                }
                while (i < eff_end && (ls[i] == ' ' || ls[i] == '\t')) i++;
                size_t blen = eff_end - i;
                while (blen > 0 && (ls[i + blen - 1] == ' ' || ls[i + blen - 1] == '\t')) blen--;
                if (nlen > 0) {
                    pp_define_full(ctx, ls + ns, nlen, is_func, is_variadic, params, n_params, ls + i, blen);
                } else {
                    for (int k = 0; k < n_params; k++) free(params[k]);
                }
            } else if (active && dlen == 5 && memcmp(ls + ds, "undef", 5) == 0) {
                size_t ns = i;
                while (i < eff_end && is_id_cont((unsigned char)ls[i])) i++;
                if (i > ns) pp_undef(ctx, ls + ns, i - ns);
            } else if (active && dlen == 6 && memcmp(ls + ds, "pragma", 6) == 0) {
                size_t k = i;
                while (k < eff_end && (ls[k] == ' ' || ls[k] == '\t')) k++;
                bool is_push = k + 10 <= eff_end && memcmp(ls + k, "push_macro", 10) == 0;
                bool is_pop = k + 9 <= eff_end && memcmp(ls + k, "pop_macro", 9) == 0;
                if (is_push || is_pop) {
                    k += is_push ? 10 : 9;
                    while (k < eff_end && (ls[k] == ' ' || ls[k] == '\t')) k++;
                    if (k < eff_end && ls[k] == '(') {
                        k++;
                        while (k < eff_end && (ls[k] == ' ' || ls[k] == '\t')) k++;
                        if (k < eff_end && ls[k] == '"') {
                            k++;
                            size_t ns = k;
                            while (k < eff_end && ls[k] != '"' && ls[k] != '\n') k++;
                            if (k < eff_end && ls[k] == '"') {
                                if (is_push) pp_save_push(ctx, ls + ns, k - ns);
                                else pp_save_pop(ctx, ls + ns, k - ns);
                            }
                        }
                    }
                }
            } else if (active && dlen == 4 && memcmp(ls + ds, "line", 4) == 0) {
                strbuf_t lx = {0};
                expand_top(ctx, ls + i, eff_end - i, &lx);
                if (lx.buf) {
                    char *ep = NULL;
                    long nl = strtol(lx.buf, &ep, 10);
                    if (ep != lx.buf && nl > 0) lineno = (int)nl - 1;
                    while (*ep == ' ' || *ep == '\t') ep++;
                    if (*ep == '"') {
                        char *q = ep + 1;
                        size_t qn = 0;
                        while (*q && *q != '"' && *q != '\n') {
                            if (*q == '\\' && q[1]) q++;
                            if (qn + 1 < sizeof(line_name)) line_name[qn++] = *q;
                            q++;
                        }
                        line_name[qn] = '\0';
                        have_line_name = (qn > 0);
                    }
                    free(lx.buf);
                }
            } else if (active && dlen == 5 && memcmp(ls + ds, "error", 5) == 0) {
                sgcc_error(ctx->diag, filename, lineno, "#error %.*s", (int)(eff_end - i), ls + i);
                free(src);
                ctx->cur_file = prev_file;
                ctx->cur_line = prev_line;
                ctx->inc_depth--;
                return false;
            } else if (active && dlen == 7 && memcmp(ls + ds, "include", 7) == 0) {
                if (i < eff_end && (ls[i] == '"' || ls[i] == '<')) {
                    char endq = (ls[i] == '"') ? '"' : '>';
                    i++;
                    size_t ps = i;
                    while (i < eff_end && ls[i] != endq) i++;
                    char inc_name[256];
                    size_t ilen = i - ps;
                    if (ilen >= sizeof(inc_name)) ilen = sizeof(inc_name) - 1;
                    memcpy(inc_name, ls + ps, ilen);
                    inc_name[ilen] = '\0';

                    char *inc_src = NULL;
                    char full[512];
                    if (endq == '"') {
                        const char *sl = strrchr(filename, '/');
                        if (sl) {
                            size_t dsz = (size_t)(sl - filename + 1);
                            if (dsz + ilen < sizeof(full)) {
                                memcpy(full, filename, dsz);
                                memcpy(full + dsz, inc_name, ilen + 1);
                                inc_src = read_file_all(full);
                            }
                        }
                        if (!inc_src) {
                            snprintf(full, sizeof(full), "%s", inc_name);
                            inc_src = read_file_all(full);
                        }
                    }
                    for (int k = 0; !inc_src && ctx->opts && k < ctx->opts->n_incs; k++) {
                        snprintf(full, sizeof(full), "%s/%s", ctx->opts->inc_dirs[k], inc_name);
                        inc_src = read_file_all(full);
                    }
                    if (!inc_src) {
                        const char *builtin = lookup_builtin_header(inc_name);
                        if (builtin) {
                            snprintf(full, sizeof(full), "<%s>", inc_name);
                            const bool outer = !ctx->in_sys;
                            if (outer) sb_putc(out, SGCC_SYS_BEGIN);
                            ctx->in_sys = true;
                            bool ok = pp_run(ctx, builtin, full, out);
                            if (outer) {
                                ctx->in_sys = false;
                                sb_putc(out, SGCC_SYS_END);
                            }
                            if (!ok) {
                                free(src);
                                ctx->cur_file = prev_file;
                                ctx->cur_line = prev_line;
                                ctx->inc_depth--;
                                return false;
                            }
                            sb_putc(out, '\n');
                            lineno++;
                            continue;
                        }
                        sgcc_error(ctx->diag, filename, lineno, "cannot open include file '%s'", inc_name);
                        free(src);
                        ctx->cur_file = prev_file;
                        ctx->cur_line = prev_line;
                        ctx->inc_depth--;
                        return false;
                    }
                    bool ok = pp_run(ctx, inc_src, full, out);
                    free(inc_src);
                    if (!ok) {
                        free(src);
                        ctx->cur_file = prev_file;
                        ctx->cur_line = prev_line;
                        ctx->inc_depth--;
                        return false;
                    }
                }
            }
            sb_putc(out, '\n');
        } else if (active) {
            /* 関数マクロの呼び出しが複数行にまたがる場合は、括弧が閉じるまで
             * 論理行としてつなぐ（C99 6.4.2.1 の改行は空白）。 */
            strbuf_t logical = {0};
            int pdepth = 0;
            bool in_block = false;
            char in_quote = 0;
            bool esc = false;
            const char *cur_ls = ls;
            size_t cur_len = llen;
            for (;;) {
                sb_append(&logical, cur_ls, cur_len);
                pp_scan_parens(cur_ls, cur_len, &pdepth, &in_block,
                               &in_quote, &esc);
                if ((pdepth <= 0 && !in_block) || !*p) break;
                // 括弧の中の #if などは指令（マクロの引数の中なら C99 では未定義）
                if (!in_block) {
                    const char *q = p;
                    while ((*q == ' ') || (*q == '\t')) q++;
                    if (*q == '#') break;
                }
                sb_putc(&logical, '\n');
                const char *nls = p;
                while (*p && *p != '\n') p++;
                size_t nl = (size_t)(p - nls);
                if (nl > 0 && nls[nl - 1] == '\r') nl--;
                if (*p == '\n') p++;
                lineno++;
                cur_ls = nls;
                cur_len = nl;
            }
            expand_top(ctx, logical.buf ? logical.buf : "", logical.len, out);
            free(logical.buf);
            sb_putc(out, '\n');
        } else {
            sb_putc(out, '\n');
        }
        lineno++;
    }

    free(src);
    ctx->cur_file = prev_file;
    ctx->cur_line = prev_line;
    ctx->inc_depth--;
    return true;
}

static bool pp_str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char x = *a++, y = *b++;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return *a == '\0' && *b == '\0';
}

static void pp_init_predefs(pp_ctx_t *ctx, const sgcc_opts_t *opts, const sgcc_target_t *tgt) {
    pp_define_obj(ctx, "__STDC__", 8, "1", 1);
    pp_define_obj(ctx, "__STDC_VERSION__", 16, "199901L", 7);
    pp_define_obj(ctx, "__STDC_HOSTED__", 15, "1", 1);
    pp_define_obj(ctx, "__SGCC__", 8, "1", 1);
    pp_define_obj(ctx, "__DATE__", 8, "\"Dec 14 2026\"", 13);
    pp_define_obj(ctx, "__TIME__", 8, "\"00:00:00\"", 10);
    if (tgt && tgt->predef_macros) {
        for (int i = 0; tgt->predef_macros[i]; i++) {
            const char *m = tgt->predef_macros[i];
            const char *eq = strchr(m, '=');
            if (eq) pp_define_obj(ctx, m, (size_t)(eq - m), eq + 1, strlen(eq + 1));
            else    pp_define_obj(ctx, m, strlen(m), "1", 1);
        }
    }
    if (tgt && strcmp(tgt->name, "6502") == 0) {
        const char *cpu = (opts && opts->cpu_name) ? opts->cpu_name : "6502";
        if (pp_str_eq_ci(cpu, "65c02") || pp_str_eq_ci(cpu, "cmos6502") ||
            pp_str_eq_ci(cpu, "w65c02") || pp_str_eq_ci(cpu, "65sc02")) {
            pp_define_obj(ctx, "__SGCC_CPU_65C02__", 19, "1", 1);
            pp_define_obj(ctx, "__65C02__", 9, "1", 1);
        } else {
            pp_define_obj(ctx, "__SGCC_CPU_6502__", 18, "1", 1);
        }
    }
    if (tgt && strcmp(tgt->name, "x86") == 0) {
        const char *cpu = (opts && opts->cpu_name) ? opts->cpu_name : "8086";
        if (strcmp(cpu, "186") == 0 || strcmp(cpu, "80186") == 0 ||
            strcmp(cpu, "i186") == 0) {
            pp_define_obj(ctx, "__SGCC_CPU_186__", 16, "1", 1);
        } else if (strcmp(cpu, "286") == 0 || strcmp(cpu, "80286") == 0 ||
                   strcmp(cpu, "i286") == 0) {
            pp_define_obj(ctx, "__SGCC_CPU_286__", 16, "1", 1);
        } else {
            pp_define_obj(ctx, "__SGCC_CPU_8086__", 17, "1", 1);
        }
        const char *fpu = (opts && opts->fpu_name) ? opts->fpu_name : "none";
        if (strcmp(fpu, "none") == 0 || strcmp(fpu, "off") == 0 ||
            strcmp(fpu, "no") == 0 || strcmp(fpu, "0") == 0) {
            pp_define_obj(ctx, "__SGCC_FPU__", 13, "0", 1);
            pp_define_obj(ctx, "__SGCC_FPU_NONE__", 18, "1", 1);
        } else if (strcmp(fpu, "287") == 0) {
            pp_define_obj(ctx, "__SGCC_FPU__", 13, "1", 1);
            pp_define_obj(ctx, "__SGCC_FPU_287__", 17, "1", 1);
        } else {
            pp_define_obj(ctx, "__SGCC_FPU__", 13, "1", 1);
            pp_define_obj(ctx, "__SGCC_FPU_8087__", 18, "1", 1);
        }
    }
    if (opts) {
        for (int i = 0; i < opts->n_defs; i++) {
            const char *m = opts->defines[i];
            const char *eq = strchr(m, '=');
            if (eq) pp_define_obj(ctx, m, (size_t)(eq - m), eq + 1, strlen(eq + 1));
            else    pp_define_obj(ctx, m, strlen(m), "1", 1);
        }
    }
}

char *sgcc_preprocess_string(const char *src, const char *filename,
                             const sgcc_opts_t *opts, const sgcc_target_t *tgt,
                             sgcc_diag_t *diag) {
    pp_ctx_t ctx = {0};
    ctx.opts = opts;
    ctx.diag = diag;
    pp_init_predefs(&ctx, opts, tgt);

    strbuf_t out = {0};
    sb_append(&out, "", 0);
    bool ok = pp_run(&ctx, src, filename ? filename : "<stdin>", &out);
    pp_free_macros(&ctx);
    if (!ok) {
        free(out.buf);
        return NULL;
    }
    if (!out.buf) return xstrdup_n("", 0);
    return (char *)realloc(out.buf, (out.len + 1)); // 倍々で伸ばした余りを返す
}

char *sgcc_preprocess_file(const char *path, const sgcc_opts_t *opts,
                           const sgcc_target_t *tgt, sgcc_diag_t *diag) {
    char *raw = read_file_all(path);
    if (!raw) {
        sgcc_error(diag, path, 0, "cannot open source file");
        return NULL;
    }
    char *res = sgcc_preprocess_string(raw, path, opts, tgt, diag);
    free(raw);
    return res;
}
