// Ruby のファイル操作のクラス（2026-10-11、SPEC_rubyfile.md）。IO・File・Dir・SystemCallError・Errno::*。フラッシュ。
// C のメソッドは「開いたファイルの置き場（PSRAM）の読み書き」と下回り（rbfs）の呼び出しだけ。ブロックを取るメソッドや便利なメソッドは
// 前置き（rbfile_prelude、Ruby）に書き、実行のたびにコンパイルして利用者のプログラムより先に走らせる（rbrun.c）。
// 【mruby/c の制限】前置きでは ensure を使わない（正常に抜けたとき走らず、ブロックの中の例外で VM が止まった）。rescue で受けて投げ直す
#include "rbfile.h"
#include "rbfs.h"
#include "rbpath.h"
#include <stdio.h>
#include <string.h>
#include "mrubyc.h"
#include "mem/vmem.h"

#define FH_MAX 8u // 同時に開けるファイル
#define FILE_MAX_BYTES (4u * 1024u * 1024u)
#define PATH_MAX_BYTES 260u
#define H_STDIN (-1)
#define H_STDOUT (-2)
#define H_STDERR (-3)

typedef struct {
    bool used, rd, wr, app, dirty;
    char path[PATH_MAX_BYTES]; // 絶対パス
    uint8_t *buf;              // 中身（PSRAM）
    uint32_t len, cap, pos;
} fh_t;

typedef struct { // 実行のたびに PSRAM に取る（SRAM を食わない）
    fh_t fh[FH_MAX];
    char cwd[PATH_MAX_BYTES];
} rbfile_state_t;

static rbfile_state_t *S;
static mrbc_class *cls_io, *cls_file, *cls_dir, *cls_syserr, *cls_eof;
static mrbc_class *cls_errno[RBFS_ENODEV + 1];

// ---- 標準入力（2026-10-11 の時点では無い。ファイラーに行の入力を足すときにここを差し替える）----
// buf へ最大 max バイト読み、読んだ数を返す。0 = 入力の終わり
__attribute__((weak)) unsigned rb_stdin_read(unsigned char *buf, unsigned max) {
    (void)buf;
    (void)max;
    return 0;
}

// ---- 例外 ----
static void raise_fs(mrbc_vm *vm, rbfs_err_t e, const char *path) {
    mrbc_class *c =
        ((((e <= RBFS_ENODEV) && cls_errno[e]) ? cls_errno[e] : cls_syserr));
    if ((e == RBFS_ENOTSUP))
        c = MRBC_CLASS(NotImplementedError);
    char m[PATH_MAX_BYTES + 48];
    snprintf(m, sizeof m, "%s @ %s", rbfs_strerror(e), (path ? path : ""));
    mrbc_raise(vm, c, m);
}

static bool arg_str(mrbc_vm *vm, mrbc_value *v, int argc, int i,
                    const char **s) {
    if (((argc < i) || (mrbc_type(v[i]) != MRBC_TT_STRING))) {
        mrbc_raise(vm, MRBC_CLASS(TypeError), "a String is expected");
        return false;
    }
    *s = mrbc_string_cstr((&v[i]));
    return true;
}

// パスを解く（失敗なら例外を出して false）
static bool resolve(mrbc_vm *vm, const char *in, char *out) {
    if ((!rb_path_resolve(S->cwd, in, out, PATH_MAX_BYTES))) {
        raise_fs(vm, RBFS_EINVAL, in);
        return false;
    }
    return true;
}

// ---- 開いたファイル ----
static int handle_of(mrbc_value *self) {
    return (*(int32_t *)self->instance->data);
}

static fh_t *fh_of(mrbc_vm *vm, mrbc_value *self) {
    const int h = handle_of(self);
    if ((((h < 0) || (h >= (int)FH_MAX)) || (!S->fh[h].used))) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "closed stream");
        return NULL;
    }
    return (&S->fh[h]);
}

static bool fh_grow(fh_t *f, uint32_t need) {
    if ((need <= f->cap))
        return true;
    if ((need > FILE_MAX_BYTES))
        return false;
    uint32_t cap = ((f->cap ? f->cap : 4096u));
    while ((cap < need))
        cap *= 2u;
    if ((cap > FILE_MAX_BYTES))
        cap = FILE_MAX_BYTES;
    uint8_t *nb = pmem_alloc(cap, 4, VMEM_PLANE, "ruby file");
    if ((!nb))
        return false;
    if (f->buf) {
        memcpy(nb, f->buf, f->len);
        pmem_free(f->buf);
    }
    f->buf = nb;
    f->cap = cap;
    return true;
}

static rbfs_err_t fh_flush(fh_t *f) {
    if ((!f->dirty))
        return RBFS_OK;
    const rbfs_err_t e = rbfs_write(f->path, f->buf, f->len);
    if ((!e))
        f->dirty = false;
    return e;
}

static void fh_release(fh_t *f) {
    if (f->buf)
        pmem_free(f->buf);
    memset(f, 0, sizeof *f);
}

static mrbc_value new_io(mrbc_vm *vm, mrbc_class *cls, int32_t h) {
    mrbc_value o = mrbc_instance_new(vm, cls, sizeof(int32_t));
    *(int32_t *)o.instance->data = h;
    return o;
}

// File.__open(path, mode)
static void c_file_open(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in, *mode = "r";
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    if (((argc >= 2) && (mrbc_type(v[2]) == MRBC_TT_STRING)))
        mode = mrbc_string_cstr((&v[2]));
    char abs[PATH_MAX_BYTES];
    if ((!resolve(vm, in, abs)))
        return;
    const char m0 = mode[0];
    const bool plus = ((strchr(mode, '+') != NULL));
    if ((((m0 != 'r') && (m0 != 'w')) && (m0 != 'a'))) {
        mrbc_raisef(vm, MRBC_CLASS(ArgumentError), "invalid access mode %s",
                    mode);
        return;
    }
    int h = -1;
    for (unsigned i = 0; (i < FH_MAX); (i++))
        if ((!S->fh[i].used)) {
            h = (int)i;
            break;
        }
    if ((h < 0)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "too many open files");
        return;
    }
    fh_t *f = (&S->fh[h]);
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", abs);
    f->rd = (((m0 == 'r') || plus));
    f->wr = (((m0 != 'r') || plus));
    f->app = ((m0 == 'a'));
    bool dir = false;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((e == RBFS_OK) && dir)) {
        raise_fs(vm, RBFS_EISDIR, abs);
        return;
    }
    if (((e != RBFS_OK) && (e != RBFS_ENOENT))) {
        raise_fs(vm, e, abs);
        return;
    }
    const bool exists = ((e == RBFS_OK));
    if (((m0 == 'r') && (!exists))) {
        raise_fs(vm, RBFS_ENOENT, abs);
        return;
    }
    if ((f->wr && (!rbfs_writable(abs)))) {
        raise_fs(vm, RBFS_EROFS, abs);
        return;
    }
    if ((exists && (m0 != 'w'))) { // 中身を読む（"w" は空から）
        if ((size > FILE_MAX_BYTES)) {
            raise_fs(vm, RBFS_ENOMEM, abs);
            return;
        }
        if ((!fh_grow(f, (size ? size : 1u)))) {
            raise_fs(vm, RBFS_ENOMEM, abs);
            fh_release(f);
            return;
        }
        uint32_t got = 0;
        e = rbfs_read(abs, f->buf, size, (&got));
        if (e) {
            fh_release(f);
            raise_fs(vm, e, abs);
            return;
        }
        f->len = got;
    }
    if (((m0 == 'w') || (!exists)))
        f->dirty = true; // 作る・空にする: 閉じるときに書く
    if (f->app)
        f->pos = f->len;
    f->used = true;
    v[0] = new_io(vm, cls_file, h);
}

// IO#__read(n = nil): n バイト（nil なら残り全部）。n を指定して終わりなら nil
static void c_read(mrbc_vm *vm, mrbc_value v[], int argc) {
    const int h = handle_of((&v[0]));
    const bool has_n = (((argc >= 1) && (mrbc_type(v[1]) == MRBC_TT_INTEGER)));
    if ((h == H_STDIN)) {
        uint8_t b[256];
        const unsigned want = ((has_n ? (unsigned)v[1].i : sizeof b));
        const unsigned n =
            rb_stdin_read(b, ((want < sizeof b) ? want : sizeof b));
        if ((!n)) {
            if (has_n) {
                SET_NIL_RETURN();
            } else {
                v[0] = mrbc_string_new(vm, "", 0);
            }
            return;
        }
        v[0] = mrbc_string_new(vm, b, (int)n);
        return;
    }
    if ((h < 0)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for reading");
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if ((!f))
        return;
    if ((!f->rd)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for reading");
        return;
    }
    uint32_t n = ((f->len - f->pos));
    if (has_n) {
        if ((v[1].i < 0)) {
            mrbc_raise(vm, MRBC_CLASS(ArgumentError), "negative length");
            return;
        }
        if (((!n) && (v[1].i > 0))) {
            SET_NIL_RETURN();
            return;
        }
        if (((uint32_t)v[1].i < n))
            n = (uint32_t)v[1].i;
    }
    v[0] = mrbc_string_new(vm, (f->buf + f->pos), (int)n);
    f->pos += n;
}

// IO#gets(sep = "\n"): sep まで（sep を含む）。nil なら残り全部。終わりなら nil
static void c_gets(mrbc_vm *vm, mrbc_value v[], int argc) {
    const int h = handle_of((&v[0]));
    if ((h == H_STDIN)) { // 標準入力: 1 バイトずつ改行まで
        uint8_t line[256];
        unsigned n = 0;
        while (((n < sizeof line) && rb_stdin_read((&line[n]), 1))) {
            if ((line[(n++)] == '\n'))
                break;
        }
        if ((!n)) {
            SET_NIL_RETURN();
            return;
        }
        v[0] = mrbc_string_new(vm, line, (int)n);
        return;
    }
    if ((h < 0)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for reading");
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if ((!f))
        return;
    if ((!f->rd)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for reading");
        return;
    }
    if ((f->pos >= f->len)) {
        SET_NIL_RETURN();
        return;
    }
    const char *sep = "\n";
    int sl = 1;
    if ((argc >= 1)) {
        if ((mrbc_type(v[1]) == MRBC_TT_NIL))
            sep = NULL;
        else if ((mrbc_type(v[1]) == MRBC_TT_STRING)) {
            sep = mrbc_string_cstr((&v[1]));
            sl = mrbc_string_size((&v[1]));
        }
    }
    uint32_t end = f->len;
    if ((sep && (sl > 0))) {
        for (uint32_t i = f->pos; ((i + (uint32_t)sl) <= f->len); (i++))
            if (((f->buf[i] == (uint8_t)sep[0]) &&
                 (!memcmp((f->buf + i), sep, (size_t)sl)))) {
                end = ((i + (uint32_t)sl));
                break;
            }
    }
    v[0] = mrbc_string_new(vm, (f->buf + f->pos), (int)(end - f->pos));
    f->pos = end;
}

// IO#getbyte
static void c_getbyte(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    const int h = handle_of((&v[0]));
    if ((h == H_STDIN)) {
        uint8_t b;
        if (rb_stdin_read((&b), 1)) {
            SET_INT_RETURN(b);
        } else {
            SET_NIL_RETURN();
        }
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if ((!f))
        return;
    if ((!f->rd)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for reading");
        return;
    }
    if ((f->pos >= f->len)) {
        SET_NIL_RETURN();
        return;
    }
    SET_INT_RETURN(f->buf[(f->pos++)]);
}

// IO#getc（UTF-8 の 1 文字）
static void c_getc(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    if ((handle_of((&v[0])) == H_STDIN)) {
        uint8_t b[4];
        if ((!rb_stdin_read(b, 1))) {
            SET_NIL_RETURN();
            return;
        }
        const unsigned need =
            ((((b[0] & 0xE0) == 0xC0)
                  ? 2
                  : (((b[0] & 0xF0) == 0xE0)
                         ? 3
                         : (((b[0] & 0xF8) == 0xF0) ? 4 : 1))));
        unsigned n = 1;
        while (((n < need) && rb_stdin_read((&b[n]), 1)))
            n++;
        v[0] = mrbc_string_new(vm, b, (int)n);
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if ((!f))
        return;
    if ((!f->rd)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for reading");
        return;
    }
    if ((f->pos >= f->len)) {
        SET_NIL_RETURN();
        return;
    }
    const uint8_t c = f->buf[f->pos];
    uint32_t n = ((
        ((c & 0xE0) == 0xC0)
            ? 2u
            : (((c & 0xF0) == 0xE0) ? 3u : (((c & 0xF8) == 0xF0) ? 4u : 1u))));
    if (((f->pos + n) > f->len))
        n = ((f->len - f->pos));
    v[0] = mrbc_string_new(vm, (f->buf + f->pos), (int)n);
    f->pos += n;
}

// IO#write(str): 書いたバイト数
static void c_write(mrbc_vm *vm, mrbc_value v[], int argc) {
    if ((argc < 1)) {
        SET_INT_RETURN(0);
        return;
    }
    mrbc_value s = v[1];
    if ((mrbc_type(s) != MRBC_TT_STRING)) {
        mrbc_raise(vm, MRBC_CLASS(TypeError),
                   "a String is expected (call to_s)");
        return;
    }
    const uint32_t n = (uint32_t)mrbc_string_size((&s));
    const int h = handle_of((&v[0]));
    if (((h == H_STDOUT) || (h == H_STDERR))) {
        hal_write(1, mrbc_string_cstr((&s)), (int)n);
        SET_INT_RETURN((mrbc_int_t)n);
        return;
    }
    if ((h == H_STDIN)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for writing");
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if ((!f))
        return;
    if ((!f->wr)) {
        mrbc_raise(vm, MRBC_CLASS(IOError), "not opened for writing");
        return;
    }
    if (f->app)
        f->pos = f->len;
    if ((!fh_grow(f, (f->pos + n)))) {
        raise_fs(vm, RBFS_ENOMEM, f->path);
        return;
    }
    if ((f->pos > f->len))
        memset((f->buf + f->len), 0,
               (f->pos - f->len)); // 終わりより先へ seek していたら 0 で埋める
    memcpy((f->buf + f->pos), mrbc_string_cstr((&s)), n);
    f->pos += n;
    if ((f->pos > f->len))
        f->len = f->pos;
    f->dirty = true;
    SET_INT_RETURN((mrbc_int_t)n);
}

static void c_pos(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    if ((handle_of((&v[0])) < 0)) {
        SET_INT_RETURN(0);
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if (f)
        SET_INT_RETURN((mrbc_int_t)f->pos);
}

// IO#seek(off, whence = 0)  whence: 0 = 先頭から、1 = いまの位置から、2 = 終わりから
static void c_seek(mrbc_vm *vm, mrbc_value v[], int argc) {
    fh_t *f = fh_of(vm, (&v[0]));
    if ((!f))
        return;
    if (((argc < 1) || (mrbc_type(v[1]) != MRBC_TT_INTEGER))) {
        mrbc_raise(vm, MRBC_CLASS(TypeError), "an Integer is expected");
        return;
    }
    const int whence =
        ((((argc >= 2) && (mrbc_type(v[2]) == MRBC_TT_INTEGER)) ? (int)v[2].i
                                                                : 0));
    const int64_t base =
        (((whence == 1) ? (int64_t)f->pos
                        : ((whence == 2) ? (int64_t)f->len : 0)));
    const int64_t p = ((base + (int64_t)v[1].i));
    if (((p < 0) || (p > (int64_t)FILE_MAX_BYTES))) {
        raise_fs(vm, RBFS_EINVAL, f->path);
        return;
    }
    f->pos = (uint32_t)p;
    SET_INT_RETURN(0);
}

static void c_eof(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    if ((handle_of((&v[0])) == H_STDIN)) {
        SET_BOOL_RETURN(1);
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if (f)
        SET_BOOL_RETURN((f->pos >= f->len));
}

// 受け手がクラスか（mruby/c はクラスメソッドとインスタンスメソッドを同じ表に入れるので、同じ名前の read・write・size などは
// 1 つのメソッドで受け手を見て振り分ける。mruby/c には Class の定数も無い）
static void c_is_class(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    SET_BOOL_RETURN((mrbc_type(v[0]) == MRBC_TT_CLASS));
}

static void c_file_stat(mrbc_vm *vm, mrbc_value v[], int argc);

// File#size（開いているファイルの大きさ）と File.size(path)
static void c_size(mrbc_vm *vm, mrbc_value v[], int argc) {
    if ((mrbc_type(v[0]) == MRBC_TT_CLASS)) {
        const char *in;
        if ((!arg_str(vm, v, argc, 1, (&in))))
            return;
        char abs[PATH_MAX_BYTES];
        if ((!resolve(vm, in, abs)))
            return;
        bool dir = false;
        uint32_t size = 0;
        const rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
        if (e) {
            raise_fs(vm, e, abs);
            return;
        }
        SET_INT_RETURN((mrbc_int_t)size);
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if (f)
        SET_INT_RETURN((mrbc_int_t)f->len);
}

static void c_path(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    const int h = handle_of((&v[0]));
    if ((h < 0)) {
        v[0] = mrbc_string_new_cstr(
            vm, ((h == H_STDIN) ? "<STDIN>"
                                : ((h == H_STDOUT) ? "<STDOUT>" : "<STDERR>")));
        return;
    }
    fh_t *f = fh_of(vm, (&v[0]));
    if (f)
        v[0] = mrbc_string_new_cstr(vm, f->path);
}

static void c_flush(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    if ((handle_of((&v[0])) < 0))
        return; // 標準出力はすぐ出している
    fh_t *f = fh_of(vm, (&v[0]));
    if ((!f))
        return;
    const rbfs_err_t e = fh_flush(f);
    if (e)
        raise_fs(vm, e, f->path);
}

static void c_close(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    const int h = handle_of((&v[0]));
    if ((((h < 0) || (h >= (int)FH_MAX)) || (!S->fh[h].used))) {
        SET_NIL_RETURN();
        return;
    } // 二度閉じても何もしない（CRuby と同じ）
    fh_t *f = (&S->fh[h]);
    const rbfs_err_t e = fh_flush(f);
    char p[PATH_MAX_BYTES];
    snprintf(p, sizeof p, "%s", f->path);
    fh_release(f);
    if (e) {
        raise_fs(vm, e, p);
        return;
    }
    SET_NIL_RETURN();
}

static void c_closed(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)vm;
    (void)argc;
    const int h = handle_of((&v[0]));
    SET_BOOL_RETURN(((h >= 0) && ((h >= (int)FH_MAX) || (!S->fh[h].used))));
}

// IO.__std(n): 0 = 標準入力、1 = 標準出力、2 = 標準エラー
static void c_io_std(mrbc_vm *vm, mrbc_value v[], int argc) {
    const int n =
        ((((argc >= 1) && (mrbc_type(v[1]) == MRBC_TT_INTEGER)) ? (int)v[1].i
                                                                : 1));
    v[0] = new_io(vm, cls_io,
                  ((n == 0) ? H_STDIN : ((n == 2) ? H_STDERR : H_STDOUT)));
}

// ---- File・Dir のクラスメソッド ----
// File.__stat(path): 無ければ nil、あれば [フォルダか, 大きさ]
static void c_file_stat(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in;
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    char abs[PATH_MAX_BYTES];
    if ((!rb_path_resolve(S->cwd, in, abs, sizeof abs))) {
        SET_NIL_RETURN();
        return;
    }
    bool dir = false;
    uint32_t size = 0;
    const rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((e == RBFS_ENOENT) || (e == RBFS_ENODEV))) {
        SET_NIL_RETURN();
        return;
    }
    if (e) {
        raise_fs(vm, e, abs);
        return;
    }
    mrbc_value a = mrbc_array_new(vm, 2);
    mrbc_value d = mrbc_bool_value(dir),
               s = mrbc_integer_value((mrbc_int_t)size);
    mrbc_array_push((&a), (&d));
    mrbc_array_push((&a), (&s));
    v[0] = a;
}

static void c_file_delete(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in;
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    char abs[PATH_MAX_BYTES];
    if ((!resolve(vm, in, abs)))
        return;
    bool dir = false;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((!e) && dir))
        e = RBFS_EISDIR; // File.delete はフォルダを消さない（Dir.rmdir）
    if ((!e))
        e = rbfs_delete(abs);
    if (e) {
        raise_fs(vm, e, abs);
        return;
    }
    SET_INT_RETURN(1);
}

static void c_file_rename(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *a, *b;
    if (((!arg_str(vm, v, argc, 1, (&a))) || (!arg_str(vm, v, argc, 2, (&b)))))
        return;
    char abs1[PATH_MAX_BYTES], abs2[PATH_MAX_BYTES];
    if (((!resolve(vm, a, abs1)) || (!resolve(vm, b, abs2))))
        return;
    if ((rb_path_drive(abs1) != rb_path_drive(abs2))) {
        mrbc_raise(vm, MRBC_CLASS(NotImplementedError),
                   "rename across drives (use File.read and File.write)");
        return;
    }
    const rbfs_err_t e = rbfs_rename(abs1, abs2);
    if (e) {
        raise_fs(vm, e, abs1);
        return;
    }
    SET_INT_RETURN(0);
}

static void c_file_expand_path(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in;
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    char base[PATH_MAX_BYTES], abs[PATH_MAX_BYTES];
    snprintf(base, sizeof base, "%s", S->cwd);
    if (((argc >= 2) &&
         (mrbc_type(v[2]) == MRBC_TT_STRING))) { // File.expand_path(path, dir)
        if ((!rb_path_resolve(S->cwd, mrbc_string_cstr((&v[2])), base,
                              sizeof base))) {
            raise_fs(vm, RBFS_EINVAL, mrbc_string_cstr((&v[2])));
            return;
        }
    }
    if ((!rb_path_resolve(base, in, abs, sizeof abs))) {
        raise_fs(vm, RBFS_EINVAL, in);
        return;
    }
    v[0] = mrbc_string_new_cstr(vm, abs);
}

static void c_dir_mkdir(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in;
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    char abs[PATH_MAX_BYTES];
    if ((!resolve(vm, in, abs)))
        return;
    const rbfs_err_t e = rbfs_mkdir(abs);
    if (e) {
        raise_fs(vm, e, abs);
        return;
    }
    SET_INT_RETURN(0);
}

static void c_dir_rmdir(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in;
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    char abs[PATH_MAX_BYTES];
    if ((!resolve(vm, in, abs)))
        return;
    bool dir = false;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((!e) && (!dir)))
        e = RBFS_ENOTDIR;
    if ((!e))
        e = rbfs_delete(abs);
    if (e) {
        raise_fs(vm, e, abs);
        return;
    }
    SET_INT_RETURN(0);
}

typedef struct {
    mrbc_vm *vm;
    mrbc_value *ary;
} ent_ctx_t;
static void ent_push(const char *name, unsigned nl, bool is_dir, uint32_t size,
                     void *user) {
    (void)is_dir;
    (void)size;
    ent_ctx_t *c = user;
    mrbc_value s = mrbc_string_new(c->vm, name, (int)nl);
    mrbc_array_push(c->ary, (&s));
}

// Dir.__entries(path): 名前の配列（"." と ".." は前置きが足す）
static void c_dir_entries(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in;
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    char abs[PATH_MAX_BYTES];
    if ((!resolve(vm, in, abs)))
        return;
    bool dir = true;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((!e) && (!dir)))
        e = RBFS_ENOTDIR;
    if (e) {
        raise_fs(vm, e, abs);
        return;
    }
    mrbc_value a = mrbc_array_new(vm, 0);
    ent_ctx_t c = {vm, (&a)};
    e = rbfs_list(abs, ent_push, (&c));
    if (e) {
        mrbc_decref((&a));
        raise_fs(vm, e, abs);
        return;
    }
    v[0] = a;
}

static void c_dir_pwd(mrbc_vm *vm, mrbc_value v[], int argc) {
    (void)argc;
    v[0] = mrbc_string_new_cstr(vm, S->cwd);
}

static void c_dir_chdir(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *in;
    if ((!arg_str(vm, v, argc, 1, (&in))))
        return;
    char abs[PATH_MAX_BYTES];
    if ((!resolve(vm, in, abs)))
        return;
    bool dir = false;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((!e) && (!dir)))
        e = RBFS_ENOTDIR;
    if (e) {
        raise_fs(vm, e, abs);
        return;
    }
    snprintf(S->cwd, sizeof S->cwd, "%s", abs);
    SET_INT_RETURN(0);
}

// ---- 名前の部品（パスを解かない文字列の処理。CRuby と同じく "/" で切る）----
static void c_file_basename(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *p;
    if ((!arg_str(vm, v, argc, 1, (&p))))
        return;
    int n = (int)strlen(p);
    while (((n > 1) && ((p[(n - 1)] == '/') || (p[(n - 1)] == '\\'))))
        n--; // 終わりの区切りは除く
    int s = n;
    while (((((s > 0) && (p[(s - 1)] != '/')) && (p[(s - 1)] != '\\')) &&
            (!((s == 2) && (p[1] == ':')))))
        s--;
    int e = n;
    if (((argc >= 2) &&
         (mrbc_type(v[2]) ==
          MRBC_TT_STRING))) { // 終わりの suffix を除く（".*" なら拡張子を）
        const char *suf = mrbc_string_cstr((&v[2]));
        const int sl = (int)strlen(suf);
        if ((!strcmp(suf, ".*"))) {
            for (int k = (e - 1); (k > s); (k--))
                if ((p[k] == '.')) {
                    e = k;
                    break;
                }
        } else if (((sl < (e - s)) &&
                    (!memcmp(((p + e) - sl), suf, (size_t)sl))))
            e -= sl;
    }
    v[0] = mrbc_string_new(vm, (p + s), (e - s));
}

static void c_file_dirname(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *p;
    if ((!arg_str(vm, v, argc, 1, (&p))))
        return;
    int n = (int)strlen(p);
    while (((n > 1) && ((p[(n - 1)] == '/') || (p[(n - 1)] == '\\'))))
        n--;
    while ((((n > 0) && (p[(n - 1)] != '/')) && (p[(n - 1)] != '\\')))
        n--;
    if ((n == 0)) {
        v[0] = mrbc_string_new_cstr(
            vm, (((strlen(p) >= 2) && (p[1] == ':')) ? "" : "."));
        return;
    }
    while ((((n > 1) && ((p[(n - 1)] == '/') || (p[(n - 1)] == '\\'))) &&
            (!((n == 3) && (p[1] == ':')))))
        n--;
    v[0] = mrbc_string_new(vm, p, n);
}

static void c_file_extname(mrbc_vm *vm, mrbc_value v[], int argc) {
    const char *p;
    if ((!arg_str(vm, v, argc, 1, (&p))))
        return;
    const char *b = ((p + strlen(p)));
    while ((((b > p) && (b[-1] != '/')) && (b[-1] != '\\')))
        b--;
    const char *dot = strrchr(b, '.');
    if ((((!dot) || (dot == b)) || (!dot[1]))) {
        v[0] = mrbc_string_new_cstr(vm, "");
        return;
    } // ".bashrc" は拡張子なし
    v[0] = mrbc_string_new_cstr(vm, dot);
}

// ---- 前置き（Ruby）----
const char rbfile_prelude[] =
    "class SystemCallError < StandardError; end\n"
    "class IO\n"
    "  def read(n = nil) = __read(n)\n"
    "  def readpartial(n) = (s = __read(n)) ? s : raise(EOFError, 'end of file reached')\n"
    "  def readline(*a) = (l = gets(*a)) ? l : raise(EOFError, 'end of file reached')\n"
    "  def readchar = (c = getc) ? c : raise(EOFError, 'end of file reached')\n"
    "  def readbyte = (b = getbyte) ? b : raise(EOFError, 'end of file reached')\n"
    "  def readlines(sep = \"\\n\") = __lines(sep)\n"
    "  def __lines(sep)\n"
    "    r = []\n"
    "    while (l = gets(sep)); r << l; end\n"
    "    r\n"
    "  end\n"
    "  def each_line(sep = \"\\n\")\n"
    "    while (l = gets(sep)); yield l; end\n"
    "    self\n"
    "  end\n"
    "  def each(sep = \"\\n\", &b) = each_line(sep, &b)\n"
    "  def each_byte\n"
    "    while (c = getbyte); yield c; end\n"
    "    self\n"
    "  end\n"
    "  def each_char\n"
    "    while (c = getc); yield c; end\n"
    "    self\n"
    "  end\n"
    "  def print(*a)\n"
    "    a.each { |x| write(x.to_s) }\n"
    "    nil\n"
    "  end\n"
    "  def puts(*a)\n"
    "    if a.empty?\n"
    "      write(\"\\n\")\n"
    "      return nil\n"
    "    end\n"
    "    a.each do |x|\n"
    "      if x.is_a?(Array)\n"
    "        x.each { |y| puts(y) }\n"
    "      else\n"
    "        s = x.nil? ? '' : x.to_s\n"
    "        write(s)\n"
    "        write(\"\\n\") if s.size == 0 || s[-1] != \"\\n\"\n"
    "      end\n"
    "    end\n"
    "    nil\n"
    "  end\n"
    "  def p(*a)\n"
    "    a.each { |x| write(x.inspect + \"\\n\") }\n"
    "    a.size <= 1 ? a[0] : a\n"
    "  end\n"
    "  def <<(x)\n"
    "    write(x.to_s)\n"
    "    self\n"
    "  end\n"
    "  def putc(c)\n"
    "    write(c.is_a?(Integer) ? (c & 255).chr : c.to_s[0])\n"
    "    c\n"
    "  end\n"
    "  def rewind\n"
    "    seek(0)\n"
    "    0\n"
    "  end\n"
    "  def tell = pos\n"
    "  def pos=(n)\n"
    "    seek(n)\n"
    "    n\n"
    "  end\n"
    "  def eof = eof?\n"
    "  def sync = true\n"
    "  def sync=(v)\n"
    "    v\n"
    "  end\n"
    "  def binmode = self\n"
    "  def to_io = self\n"
    "end\n"
    "class File < IO\n"
    "  SEPARATOR = '/'\n"
    "  def self.open(path, mode = 'r')\n"
    "    f = __open(path, mode)\n"
    "    return f unless block_given?\n"
    "    begin\n"
    "      r = yield f\n"
    "    rescue => e\n"
    "      f.close\n"
    "      raise e\n"
    "    end\n"
    "    f.close\n"
    "    r\n"
    "  end\n"
    "  def self.new(path, mode = 'r') = __open(path, mode)\n"
    "  # read・write・readlines はクラスメソッドとインスタンスメソッドが同じ名前（mruby/c は表が 1 つ）: 受け手で振り分ける\n"
    "  def read(a = nil) = __cls? ? open(a, 'rb') { |f| f.__read(nil) } : __read(a)\n"
    "  def write(*a)\n"
    "    return open(a[0], 'wb') { |f| f.__write(a[1].to_s) } if __cls?\n"
    "    n = 0\n"
    "    a.each { |x| n += __write(x.to_s) }\n"
    "    n\n"
    "  end\n"
    "  def readlines(a = \"\\n\", sep = \"\\n\") = __cls? ? open(a) { |f| f.__lines(sep) } : __lines(a)\n"
    "  def self.binread(path) = read(path)\n"
    "  def self.binwrite(path, s) = write(path, s)\n"
    "  def self.foreach(path, sep = \"\\n\")\n"
    "    open(path) { |f| f.each_line(sep) { |l| yield l } }\n"
    "    nil\n"
    "  end\n"
    "  def self.exist?(p) = !__stat(p).nil?\n"
    "  def self.file?(p) = (s = __stat(p)) ? !s[0] : false\n"
    "  def self.directory?(p) = (s = __stat(p)) ? s[0] : false\n"
    "  def self.size?(p) = (s = __stat(p)) && s[1] > 0 ? s[1] : nil\n"
    "  def self.zero?(p) = (s = __stat(p)) ? s[1] == 0 && !s[0] : false\n"
    "  def self.empty?(p) = zero?(p)\n"
    "  def self.delete(*ps)\n"
    "    ps.each { |p| __delete(p) }\n"
    "    ps.size\n"
    "  end\n"
    "  def self.unlink(*ps) = delete(*ps)\n"
    "  def self.rename(a, b) = __rename(a, b)\n"
    "  def self.join(*parts)\n"
    "    s = ''\n"
    "    parts.each do |x|\n"
    "      x = x.is_a?(Array) ? join(*x) : x.to_s\n"
    "      if s.size == 0 then s = x.dup\n"
    "      else\n"
    "        s = s[0, s.size - 1] while s.size > 0 && s[-1] == '/'\n"
    "        x = x[1, x.size - 1] while x.size > 0 && x[0] == '/'\n"
    "        s = s + '/' + x\n"
    "      end\n"
    "    end\n"
    "    s\n"
    "  end\n"
    "end\n"
    "class Dir\n"
    "  def self.entries(p) = ['.', '..'] + __entries(p)\n"
    "  def self.children(p) = __entries(p)\n"
    "  def self.each_child(p)\n"
    "    __entries(p).each { |e| yield e }\n"
    "    nil\n"
    "  end\n"
    "  def self.exist?(p) = File.directory?(p)\n"
    "  def self.empty?(p) = File.directory?(p) && __entries(p).empty?\n"
    "  def self.getwd = pwd\n"
    "  def self.delete(p) = rmdir(p)\n"
    "  def self.unlink(p) = rmdir(p)\n"
    "  def self.chdir(p = nil)\n"
    "    p ||= pwd[0, 3]\n"
    "    return __chdir(p) unless block_given?\n"
    "    old = pwd\n"
    "    __chdir(p)\n"
    "    begin\n"
    "      r = yield p\n"
    "    rescue => e\n"
    "      __chdir(old)\n"
    "      raise e\n"
    "    end\n"
    "    __chdir(old)\n"
    "    r\n"
    "  end\n"
    "end\n"
    "STDIN = IO.__std(0)\n"
    "STDOUT = IO.__std(1)\n"
    "STDERR = IO.__std(2)\n"
    "$stdin = STDIN\n"
    "$stdout = STDOUT\n"
    "$stderr = STDERR\n"
    "class Object\n"
    "  def gets(*a) = $stdin.gets(*a)\n"
    "end\n";

// ---- 初めと終わり ----
bool rbfile_init(mrbc_vm *vm, const char *cwd) {
    if ((!S)) {
        S = pmem_alloc(sizeof *S, 8, VMEM_HEAP_HIGH, "ruby files");
        if ((!S))
            return false;
    }
    memset(S, 0, sizeof *S);
    snprintf(S->cwd, sizeof S->cwd, "%s", ((cwd && cwd[0]) ? cwd : "A:/"));

    cls_io = mrbc_define_class(vm, "IO", 0);
    cls_file = mrbc_define_class(vm, "File", cls_io);
    cls_dir = mrbc_define_class(vm, "Dir", 0);
    cls_syserr =
        mrbc_define_class(vm, "SystemCallError", MRBC_CLASS(StandardError));
    cls_eof = mrbc_define_class(vm, "EOFError", MRBC_CLASS(IOError));
    mrbc_class *errno_mod = mrbc_define_module(vm, "Errno");
    static const struct {
        rbfs_err_t e;
        const char *name;
    } en[] = {
        {RBFS_ENOENT, "ENOENT"},   {RBFS_EEXIST, "EEXIST"},
        {RBFS_EACCES, "EACCES"},   {RBFS_ENOTEMPTY, "ENOTEMPTY"},
        {RBFS_ENOTDIR, "ENOTDIR"}, {RBFS_EISDIR, "EISDIR"},
        {RBFS_EROFS, "EROFS"},     {RBFS_ENOSPC, "ENOSPC"},
        {RBFS_EIO, "EIO"},         {RBFS_EINVAL, "EINVAL"},
        {RBFS_ENOMEM, "ENOMEM"},   {RBFS_ENODEV, "ENODEV"},
    };
    memset(cls_errno, 0, sizeof cls_errno);
    for (unsigned i = 0; (i < (sizeof en / sizeof en[0])); (i++))
        cls_errno[en[i].e] =
            mrbc_define_class_under(vm, errno_mod, en[i].name, cls_syserr);

    mrbc_define_method(vm, cls_io, "__std", c_io_std);
    mrbc_define_method(vm, cls_io, "__read", c_read);
    mrbc_define_method(vm, cls_io, "gets", c_gets);
    mrbc_define_method(vm, cls_io, "getbyte", c_getbyte);
    mrbc_define_method(vm, cls_io, "getc", c_getc);
    mrbc_define_method(vm, cls_io, "write", c_write);
    mrbc_define_method(vm, cls_io, "__write", c_write);
    mrbc_define_method(vm, cls_io, "__cls?", c_is_class);
    mrbc_define_method(vm, cls_io, "pos", c_pos);
    mrbc_define_method(vm, cls_io, "seek", c_seek);
    mrbc_define_method(vm, cls_io, "eof?", c_eof);
    mrbc_define_method(vm, cls_io, "flush", c_flush);
    mrbc_define_method(vm, cls_io, "close", c_close);
    mrbc_define_method(vm, cls_io, "closed?", c_closed);
    mrbc_define_method(vm, cls_file, "size", c_size);
    mrbc_define_method(vm, cls_file, "path", c_path);
    mrbc_define_method(vm, cls_file, "__open", c_file_open);
    mrbc_define_method(vm, cls_file, "__stat", c_file_stat);
    mrbc_define_method(vm, cls_file, "__delete", c_file_delete);
    mrbc_define_method(vm, cls_file, "__rename", c_file_rename);
    mrbc_define_method(vm, cls_file, "expand_path", c_file_expand_path);
    mrbc_define_method(vm, cls_file, "basename", c_file_basename);
    mrbc_define_method(vm, cls_file, "dirname", c_file_dirname);
    mrbc_define_method(vm, cls_file, "extname", c_file_extname);
    mrbc_define_method(vm, cls_dir, "mkdir", c_dir_mkdir);
    mrbc_define_method(vm, cls_dir, "rmdir", c_dir_rmdir);
    mrbc_define_method(vm, cls_dir, "__entries", c_dir_entries);
    mrbc_define_method(vm, cls_dir, "pwd", c_dir_pwd);
    mrbc_define_method(vm, cls_dir, "__chdir", c_dir_chdir);
    return true;
}

// 実行の終わり: 書き換えたまま閉じていないファイルを書き、置き場を返す（CRuby も終わるときに書き出す）
void rbfile_finish(void) {
    if ((!S))
        return;
    for (unsigned i = 0; (i < FH_MAX); (i++)) {
        fh_t *f = (&S->fh[i]);
        if ((!f->used))
            continue;
        const rbfs_err_t e = fh_flush(f);
        if (e)
            printf("[ruby] could not write %s: %s\n", f->path,
                   rbfs_strerror(e));
        fh_release(f);
    }
    rbfs_finish();
    pmem_free(S);
    S = NULL;
}
