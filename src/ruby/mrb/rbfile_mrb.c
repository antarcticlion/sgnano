// Ruby のファイル操作（2026-10-16、mruby への差し替え）: 自前の IO・File・Dir・SystemCallError・Errno::* を mruby の C の口で。
// mruby 標準の mruby-io は MRB_NO_STDIO と組めず、open・read などを HAL を通さずに POSIX へ出すので使わない（SPEC_mruby.md）。
// 中身は共通の層（rbfh.h）。口は mruby/c 版（src/ruby/rbfile.c、SPEC_rubyfile.md）と同じにする。
// C のメソッドは小さな部品だけにして、ブロックを取るものや便利なメソッドは前置き（rbfile_mrb_prelude、Ruby）に書く。
// IO の番号は @fd: 0 以上 = rbfh のハンドル、-1 = 標準入力、-2 = 標準出力、-3 = 標準エラー
#include "rbfh.h"
#include "rbvm_internal.h"
#include <stdio.h>
#include <string.h>
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/class.h>
#include <mruby/string.h>
#include <mruby/variable.h>

#define H_STDIN (-1)
#define H_STDOUT (-2)
#define H_STDERR (-3)

int rb_out_write(
    const void *buf,
    int n); // 端末へ（本体は rbrun.c の mrbc_hal_write、ホスト試験は stdout）
int rb_err_write(const void *buf,
                 int n); // stderr へ（本体は rbcore_mrb.c、2026-11-06）
unsigned rb_stdin_read(unsigned char *buf,
                       unsigned max); // 標準入力（いまは無い。0 = 終わり）

#define cls_io (rb_vm_ctx(mrb)->cls_io)
#define cls_file (rb_vm_ctx(mrb)->cls_file)
#define cls_syserr (rb_vm_ctx(mrb)->cls_syserr)
#define cls_ioerr (rb_vm_ctx(mrb)->cls_ioerr)
#define cls_errno (rb_vm_ctx(mrb)->cls_errno)

// ---- 例外 ----
static mrb_noreturn void raise_fs(mrb_state *mrb, rbfs_err_t e,
                                  const char *path) {
    struct RClass *c =
        ((((e <= RBFS_ENODEV) && cls_errno[e]) ? cls_errno[e] : cls_syserr));
    if ((e == RBFS_ENOTSUP))
        c = E_NOTIMP_ERROR;
    mrb_raisef(mrb, c, "%s @ %s", rbfs_strerror(e), (path ? path : ""));
}

static int fd_of(mrb_state *mrb, mrb_value self) {
    mrb_value v = mrb_iv_get(mrb, self, mrb_intern_lit(mrb, "@fd"));
    return ((mrb_integer_p(v) ? (int)mrb_integer(v) : -100));
}
static int open_fd(
    mrb_state *mrb,
    mrb_value self) { // 開いているファイルのハンドル（閉じていれば IOError）
    const int h = fd_of(mrb, self);
    if (((h >= 0) && rbfh_valid(h)))
        return h;
    if (((h < 0) && (h >= H_STDERR)))
        return h;
    mrb_raise(mrb, cls_ioerr, "closed stream");
}
static mrb_value new_io(mrb_state *mrb, struct RClass *c, int fd) {
    mrb_value o = mrb_obj_new(mrb, c, 0, NULL);
    mrb_iv_set(mrb, o, mrb_intern_lit(mrb, "@fd"), mrb_fixnum_value(fd));
    return o;
}

// ---- File.__open(path, mode) ----
static mrb_value f_open(mrb_state *mrb, mrb_value self) {
    const char *path, *mode = "r";
    mrb_get_args(mrb, "z|z", (&path), (&mode));
    int fl = 0;
    const bool plus = ((strchr(mode, '+') != NULL));
    switch (mode[0]) {
    case 'r':
        fl = ((RBFH_RD | (plus ? RBFH_WR : 0)));
        break;
    case 'w':
        fl = ((((RBFH_WR | RBFH_CREAT) | RBFH_TRUNC) | (plus ? RBFH_RD : 0)));
        break;
    case 'a':
        fl = ((((RBFH_WR | RBFH_CREAT) | RBFH_APPEND) | (plus ? RBFH_RD : 0)));
        break;
    default:
        mrb_raisef(mrb, E_ARGUMENT_ERROR, "invalid access mode %s", mode);
    }
    rbfs_err_t e;
    const int h = rbfh_open(path, fl, (&e));
    if ((h < 0)) {
        if (((e == RBFS_ENOMEM) && rbfh_valid((RBFH_MAX - 1))))
            mrb_raise(mrb, cls_ioerr, "too many open files");
        char abs[RBFH_PATH];
        if ((!rbfh_resolve(path, abs)))
            snprintf(abs, sizeof abs, "%s", path);
        raise_fs(mrb, e, abs);
    }
    return new_io(mrb, cls_file, h);
}

// ---- IO の部品 ----
// __read(n = nil): n バイト（nil なら残り全部）。n を指定して終わりなら nil
static mrb_value io_read(mrb_state *mrb, mrb_value self) {
    mrb_value nv = mrb_nil_value();
    mrb_get_args(mrb, "|o", (&nv));
    const int h = open_fd(mrb, self);
    if ((h ==
         H_STDIN)) { // CRuby と同じく、read は終わり（Ctrl-D）まで、read(n) は n バイトか終わりまで待つ
        const bool all = (!mrb_integer_p(nv));
        const mrb_int want = ((all ? 0 : mrb_integer(nv)));
        if (((!all) && (want < 0)))
            mrb_raise(mrb, E_ARGUMENT_ERROR, "negative length");
        if (((!all) && (!want)))
            return mrb_str_new_lit(mrb, "");
        mrb_value out = mrb_str_new_capa(mrb, 64);
        unsigned char b[256];
        for (;;) {
            const mrb_int room =
                ((all ? (mrb_int)sizeof b : (want - RSTRING_LEN(out))));
            if ((room <= 0))
                break;
            const unsigned n = rb_stdin_read(
                b, ((room < (mrb_int)sizeof b) ? (unsigned)room : sizeof b));
            if ((!n))
                break;
            mrb_str_cat(mrb, out, (const char *)b, n);
        }
        if (((!all) && (!RSTRING_LEN(out))))
            return mrb_nil_value();
        return out;
    }
    if (((h < 0) || (!rbfh_readable(h))))
        mrb_raise(mrb, cls_ioerr, "not opened for reading");
    uint32_t left = ((rbfh_size(h) - rbfh_tell(h)));
    if ((!mrb_nil_p(nv))) {
        const mrb_int n = mrb_as_int(mrb, nv);
        if ((n < 0))
            mrb_raise(mrb, E_ARGUMENT_ERROR, "negative length");
        if (((!left) && (n > 0)))
            return mrb_nil_value();
        if (((uint32_t)n < left))
            left = (uint32_t)n;
    }
    mrb_value s =
        mrb_str_new(mrb, ((const char *)rbfh_data(h) + rbfh_tell(h)), left);
    rbfh_seek(h, left, 1);
    return s;
}

// gets(sep = "\n"): sep まで（sep を含む）。nil なら残り全部。終わりなら nil
static mrb_value io_gets(mrb_state *mrb, mrb_value self) {
    mrb_value sv = mrb_str_new_lit(mrb, "\n");
    mrb_get_args(mrb, "|o", (&sv));
    const int h = open_fd(mrb, self);
    if ((h == H_STDIN)) {
        unsigned char line[256];
        unsigned n = 0;
        while (((n < sizeof line) && rb_stdin_read((&line[n]), 1))) {
            if ((line[(n++)] == '\n'))
                break;
        }
        return (
            (n ? mrb_str_new(mrb, (const char *)line, n) : mrb_nil_value()));
    }
    if (((h < 0) || (!rbfh_readable(h))))
        mrb_raise(mrb, cls_ioerr, "not opened for reading");
    const uint32_t pos = rbfh_tell(h), len = rbfh_size(h);
    if ((pos >= len))
        return mrb_nil_value();
    const uint8_t *d = rbfh_data(h);
    uint32_t end = len;
    if ((mrb_string_p(sv) && (RSTRING_LEN(sv) > 0))) {
        const char *sep = RSTRING_PTR(sv);
        const uint32_t sl = (uint32_t)RSTRING_LEN(sv);
        for (uint32_t i = pos; ((i + sl) <= len); (i++))
            if (((d[i] == (uint8_t)sep[0]) && (!memcmp((d + i), sep, sl)))) {
                end = ((i + sl));
                break;
            }
    }
    mrb_value s = mrb_str_new(mrb, ((const char *)d + pos), (end - pos));
    rbfh_seek(h, end, 0);
    return s;
}

static mrb_value io_getbyte(mrb_state *mrb, mrb_value self) {
    const int h = open_fd(mrb, self);
    uint8_t b;
    if ((h == H_STDIN))
        return (
            (rb_stdin_read((&b), 1) ? mrb_fixnum_value(b) : mrb_nil_value()));
    if (((h < 0) || (!rbfh_readable(h))))
        mrb_raise(mrb, cls_ioerr, "not opened for reading");
    return (
        ((rbfh_read(h, (&b), 1) == 1) ? mrb_fixnum_value(b) : mrb_nil_value()));
}

// getc: UTF-8 の 1 文字
static mrb_value io_getc(mrb_state *mrb, mrb_value self) {
    const int h = open_fd(mrb, self);
    uint8_t b[4];
    if ((h == H_STDIN)) {
        if ((!rb_stdin_read(b, 1)))
            return mrb_nil_value();
        const unsigned need =
            ((((b[0] & 0xE0) == 0xC0)
                  ? 2
                  : (((b[0] & 0xF0) == 0xE0)
                         ? 3
                         : (((b[0] & 0xF8) == 0xF0) ? 4 : 1))));
        unsigned n = 1;
        while (((n < need) && rb_stdin_read((&b[n]), 1)))
            n++;
        return mrb_str_new(mrb, (const char *)b, n);
    }
    if (((h < 0) || (!rbfh_readable(h))))
        mrb_raise(mrb, cls_ioerr, "not opened for reading");
    if ((rbfh_read(h, b, 1) != 1))
        return mrb_nil_value();
    const uint32_t need = ((((b[0] & 0xE0) == 0xC0)
                                ? 2u
                                : (((b[0] & 0xF0) == 0xE0)
                                       ? 3u
                                       : (((b[0] & 0xF8) == 0xF0) ? 4u : 1u))));
    int32_t got = (((need > 1) ? rbfh_read(h, (b + 1), (need - 1u)) : 0));
    if ((got < 0))
        got = 0;
    return mrb_str_new(mrb, (const char *)b, (1 + got));
}

// __write(str): 書いたバイト数
static mrb_value io_write(mrb_state *mrb, mrb_value self) {
    mrb_value s;
    mrb_get_args(mrb, "S", (&s));
    const int h = open_fd(mrb, self);
    if ((h == H_STDOUT)) {
        rb_out_write(RSTRING_PTR(s), (int)RSTRING_LEN(s));
        return mrb_fixnum_value(RSTRING_LEN(s));
    }
    if ((h == H_STDERR)) {
        rb_err_write(RSTRING_PTR(s), (int)RSTRING_LEN(s));
        return mrb_fixnum_value(RSTRING_LEN(s));
    } // 2026-11-06: stderr を分ける
    if (((h < 0) || (!rbfh_writable(h))))
        mrb_raise(mrb, cls_ioerr, "not opened for writing");
    const int32_t n = rbfh_write(h, RSTRING_PTR(s), (uint32_t)RSTRING_LEN(s));
    if ((n < 0))
        raise_fs(mrb, (rbfs_err_t)(-n), rbfh_path(h));
    return mrb_fixnum_value(n);
}

static mrb_value io_pos(mrb_state *mrb, mrb_value self) {
    const int h = open_fd(mrb, self);
    return mrb_fixnum_value(((h >= 0) ? rbfh_tell(h) : 0));
}

// seek(off, whence = 0)
static mrb_value io_seek(mrb_state *mrb, mrb_value self) {
    mrb_int off, whence = 0;
    mrb_get_args(mrb, "i|i", (&off), (&whence));
    const int h = open_fd(mrb, self);
    if ((h < 0))
        mrb_raise(mrb, cls_ioerr, "the stream cannot seek");
    if ((rbfh_seek(h, off, (int)whence) < 0))
        raise_fs(mrb, RBFS_EINVAL, rbfh_path(h));
    return mrb_fixnum_value(0);
}

static mrb_value io_eof(mrb_state *mrb, mrb_value self) {
    const int h = open_fd(mrb, self);
    return mrb_bool_value(((h < 0) || (rbfh_tell(h) >= rbfh_size(h))));
}

static mrb_value io_size(mrb_state *mrb, mrb_value self) {
    const int h = open_fd(mrb, self);
    return mrb_fixnum_value(((h >= 0) ? rbfh_size(h) : 0));
}

static mrb_value io_path(mrb_state *mrb, mrb_value self) {
    const int h = open_fd(mrb, self);
    if ((h < 0))
        return mrb_str_new_cstr(
            mrb,
            ((h == H_STDIN) ? "<STDIN>"
                            : ((h == H_STDOUT) ? "<STDOUT>" : "<STDERR>")));
    return mrb_str_new_cstr(mrb, rbfh_path(h));
}

static mrb_value io_flush(mrb_state *mrb, mrb_value self) {
    const int h = open_fd(mrb, self);
    if ((h >= 0)) {
        const rbfs_err_t e = rbfh_flush(h);
        if (e)
            raise_fs(mrb, e, rbfh_path(h));
    }
    return self;
}

static mrb_value io_close(mrb_state *mrb, mrb_value self) {
    const int h = fd_of(mrb, self);
    if (((h < 0) || (!rbfh_valid(h))))
        return mrb_nil_value(); // 二度閉じても何もしない（CRuby と同じ）
    char p[RBFH_PATH];
    snprintf(p, sizeof p, "%s", rbfh_path(h));
    const rbfs_err_t e = rbfh_close(h);
    if (e)
        raise_fs(mrb, e, p);
    return mrb_nil_value();
}

static mrb_value io_closed(mrb_state *mrb, mrb_value self) {
    const int h = fd_of(mrb, self);
    return mrb_bool_value(((h >= 0) && (!rbfh_valid(h))));
}

// ---- File・Dir のクラスメソッド ----
// File.__stat(path): 無ければ nil、あれば [フォルダか, 大きさ, 属性, 書いた日時, 作った日時, 開いた日時]（日時は Time。分からなければ Time.at(0)）
mrb_value rbtime_mrb_at(mrb_state *mrb, uint32_t utc);
static mrb_value f_stat(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_get_args(mrb, "z", (&path));
    rbfs_st_t st;
    const rbfs_err_t e = rbfh_stat_ex(path, (&st));
    if ((((e == RBFS_ENOENT) || (e == RBFS_ENODEV)) || (e == RBFS_EINVAL)))
        return mrb_nil_value();
    if (e)
        raise_fs(mrb, e, path);
    const mrb_value v[6] = {
        mrb_bool_value(st.is_dir),    mrb_int_value(mrb, (mrb_int)st.size),
        mrb_fixnum_value(st.attr),    rbtime_mrb_at(mrb, st.mtime),
        rbtime_mrb_at(mrb, st.ctime), rbtime_mrb_at(mrb, st.atime)};
    return mrb_ary_new_from_values(mrb, 6, v);
}

// File.__set_attr(path, 属性): 読み出し専用・隠し・システム・アーカイブの印をそのとおりに（フォルダの印は変えない。2026-10-16）
static mrb_value f_set_attr(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_int a;
    mrb_get_args(mrb, "zi", (&path), (&a));
    const rbfs_err_t e = rbfh_set_attr(path, (uint8_t)a);
    if (e)
        raise_fs(mrb, e, path);
    return mrb_fixnum_value(1);
}

static mrb_value f_delete1(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_get_args(mrb, "z", (&path));
    const rbfs_err_t e = rbfh_delete(path, false);
    if (e)
        raise_fs(mrb, e, path);
    return mrb_fixnum_value(1);
}

static mrb_value f_rename(mrb_state *mrb, mrb_value self) {
    const char *a, *b;
    mrb_get_args(mrb, "zz", (&a), (&b));
    const rbfs_err_t e = rbfh_rename(a, b);
    if ((e == RBFS_ENOTSUP))
        mrb_raise(
            mrb, E_NOTIMP_ERROR,
            "rename across drives or folders of this kind (use File.read and File.write)");
    if (e)
        raise_fs(mrb, e, a);
    return mrb_fixnum_value(0);
}

static mrb_value f_expand_path(mrb_state *mrb, mrb_value self) {
    const char *in, *base = NULL;
    mrb_get_args(mrb, "z|z", (&in), (&base));
    char b[RBFH_PATH], abs[RBFH_PATH];
    if (base) {
        if ((!rbfh_resolve(base, b)))
            raise_fs(mrb, RBFS_EINVAL, base);
    } else
        snprintf(b, sizeof b, "%s", rbfh_cwd());
    extern bool rb_path_resolve(const char *cwd, const char *in, char *out,
                                unsigned n);
    if ((!rb_path_resolve(b, in, abs, sizeof abs)))
        raise_fs(mrb, RBFS_EINVAL, in);
    return mrb_str_new_cstr(mrb, abs);
}

// basename / dirname / extname: パスを解かない文字列の処理（CRuby と同じく "/" で切る。"\" も区切りに数える）
static mrb_value f_basename(mrb_state *mrb, mrb_value self) {
    const char *p, *suf = NULL;
    mrb_get_args(mrb, "z|z", (&p), (&suf));
    int n = (int)strlen(p);
    while (((n > 1) && ((p[(n - 1)] == '/') || (p[(n - 1)] == '\\'))))
        n--;
    int s = n;
    while (((((s > 0) && (p[(s - 1)] != '/')) && (p[(s - 1)] != '\\')) &&
            (!((s == 2) && (p[1] == ':')))))
        s--;
    int e = n;
    if (suf) {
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
    return mrb_str_new(mrb, (p + s), (e - s));
}

static mrb_value f_dirname(mrb_state *mrb, mrb_value self) {
    const char *p;
    mrb_get_args(mrb, "z", (&p));
    int n = (int)strlen(p);
    while (((n > 1) && ((p[(n - 1)] == '/') || (p[(n - 1)] == '\\'))))
        n--;
    while ((((n > 0) && (p[(n - 1)] != '/')) && (p[(n - 1)] != '\\')))
        n--;
    if ((n == 0))
        return mrb_str_new_cstr(
            mrb, (((strlen(p) >= 2) && (p[1] == ':')) ? "" : "."));
    while ((((n > 1) && ((p[(n - 1)] == '/') || (p[(n - 1)] == '\\'))) &&
            (!((n == 3) && (p[1] == ':')))))
        n--;
    return mrb_str_new(mrb, p, n);
}

static mrb_value f_extname(mrb_state *mrb, mrb_value self) {
    const char *p;
    mrb_get_args(mrb, "z", (&p));
    const char *b = ((p + strlen(p)));
    while ((((b > p) && (b[-1] != '/')) && (b[-1] != '\\')))
        b--;
    const char *dot = strrchr(b, '.');
    if ((((!dot) || (dot == b)) || (!dot[1])))
        return mrb_str_new_lit(mrb, ""); // ".bashrc" は拡張子なし
    return mrb_str_new_cstr(mrb, dot);
}

static mrb_value d_mkdir(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_int mode = 0;
    mrb_get_args(mrb, "z|i", (&path), (&mode));
    const rbfs_err_t e = rbfh_mkdir(path);
    if (e)
        raise_fs(mrb, e, path);
    return mrb_fixnum_value(0);
}

static mrb_value d_rmdir(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_get_args(mrb, "z", (&path));
    const rbfs_err_t e = rbfh_delete(path, true);
    if (e)
        raise_fs(mrb, e, path);
    return mrb_fixnum_value(0);
}

typedef struct {
    mrb_state *mrb;
    mrb_value ary;
} ent_ctx_t;
static void ent_push(const char *name, unsigned nl, bool is_dir, uint32_t size,
                     void *user) {
    (void)is_dir;
    (void)size;
    ent_ctx_t *c = user;
    mrb_ary_push(c->mrb, c->ary, mrb_str_new(c->mrb, name, nl));
}

// Dir.__entries(path): 名前の配列（"." と ".." は前置きが足す）
static mrb_value d_entries(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_get_args(mrb, "z", (&path));
    ent_ctx_t c = {mrb, mrb_ary_new(mrb)};
    const rbfs_err_t e = rbfh_list(path, ent_push, (&c));
    if (e)
        raise_fs(mrb, e, path);
    return c.ary;
}

static mrb_value d_pwd(mrb_state *mrb, mrb_value self) {
    return mrb_str_new_cstr(mrb, rbfh_cwd());
}

static mrb_value d_chdir(mrb_state *mrb, mrb_value self) {
    const char *path;
    mrb_get_args(mrb, "z", (&path));
    const rbfs_err_t e = rbfh_chdir(path);
    if (e)
        raise_fs(mrb, e, path);
    return mrb_fixnum_value(0);
}

static mrb_value io_std(mrb_state *mrb, mrb_value self) {
    mrb_int n = 1;
    mrb_get_args(mrb, "|i", (&n));
    return new_io(mrb, cls_io,
                  ((n == 0) ? H_STDIN : ((n == 2) ? H_STDERR : H_STDOUT)));
}

// ---- 前置き（Ruby。mruby では ensure・クラスメソッドがふつうに使える）----
const char rbfile_mrb_prelude[] =
    "class IO\n"
    "  SEEK_SET = 0\n"
    "  SEEK_CUR = 1\n"
    "  SEEK_END = 2\n"
    "  def read(n = nil) = __read(n)\n"
    "  def readpartial(n) = (s = __read(n)) ? s : raise(EOFError, 'end of file reached')\n"
    "  def readline(*a) = (l = gets(*a)) ? l : raise(EOFError, 'end of file reached')\n"
    "  def readchar = (c = getc) ? c : raise(EOFError, 'end of file reached')\n"
    "  def readbyte = (b = getbyte) ? b : raise(EOFError, 'end of file reached')\n"
    "  def readlines(sep = \"\\n\")\n"
    "    r = []\n"
    "    while (l = gets(sep)); r << l; end\n"
    "    r\n"
    "  end\n"
    "  def each_line(sep = \"\\n\")\n"
    "    while (l = gets(sep)); yield l; end\n"
    "    self\n"
    "  end\n"
    "  alias each each_line\n"
    "  def each_byte\n"
    "    while (c = getbyte); yield c; end\n"
    "    self\n"
    "  end\n"
    "  def each_char\n"
    "    while (c = getc); yield c; end\n"
    "    self\n"
    "  end\n"
    "  def write(*a) = a.sum(0) { |x| __write(x.to_s) }\n"
    "  def print(*a)\n"
    "    a.each { |x| __write(x.to_s) }\n"
    "    nil\n"
    "  end\n"
    "  def puts(*a)\n"
    "    return __write(\"\\n\") && nil if a.empty?\n"
    "    a.flatten.each do |x|\n"
    "      s = x.nil? ? '' : x.to_s\n"
    "      __write(s)\n"
    "      __write(\"\\n\") unless s.end_with?(\"\\n\")\n"
    "    end\n"
    "    nil\n"
    "  end\n"
    "  def p(*a)\n"
    "    a.each { |x| __write(x.inspect + \"\\n\") }\n"
    "    a.size <= 1 ? a[0] : a\n"
    "  end\n"
    "  def <<(x)\n"
    "    __write(x.to_s)\n"
    "    self\n"
    "  end\n"
    "  def putc(c)\n"
    "    __write(c.is_a?(Integer) ? (c & 255).chr : c.to_s[0])\n"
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
    "      yield f\n"
    "    ensure\n"
    "      f.close\n"
    "    end\n"
    "  end\n"
    "  def self.new(path, mode = 'r') = __open(path, mode)\n"
    "  def self.read(path) = open(path, 'rb') { |f| f.read }\n"
    "  def self.binread(path) = read(path)\n"
    "  def self.write(path, s) = open(path, 'wb') { |f| f.write(s) }\n"
    "  def self.binwrite(path, s) = write(path, s)\n"
    "  def self.readlines(path, sep = \"\\n\") = open(path) { |f| f.readlines(sep) }\n"
    "  def self.foreach(path, sep = \"\\n\", &b)\n"
    "    open(path) { |f| f.each_line(sep, &b) }\n"
    "    nil\n"
    "  end\n"
    "  def self.exist?(p) = !__stat(p).nil?\n"
    "  def self.file?(p) = (s = __stat(p)) ? !s[0] : false\n"
    "  def self.directory?(p) = (s = __stat(p)) ? s[0] : false\n"
    "  def self.size(p) = (s = __stat(p)) ? s[1] : raise(Errno::ENOENT, \"No such file or directory @ #{p}\")\n"
    "  def self.size?(p) = (s = __stat(p)) && s[1] > 0 ? s[1] : nil\n"
    "  def self.zero?(p) = (s = __stat(p)) ? s[1] == 0 && !s[0] : false\n"
    "  def self.empty?(p) = zero?(p)\n"
    "  def self.delete(*ps)\n"
    "    ps.each { |p| __delete(p) }\n"
    "    ps.size\n"
    "  end\n"
    "  def self.unlink(*ps) = delete(*ps)\n"
    "  def self.rename(a, b) = __rename(a, b)\n"
    "  ATTR_READONLY = 0x01\n"
    "  ATTR_HIDDEN = 0x02\n"
    "  ATTR_SYSTEM = 0x04\n"
    "  ATTR_DIRECTORY = 0x10\n"
    "  ATTR_ARCHIVE = 0x20\n"
    "  class Stat\n"
    "    include Comparable\n"
    "    def initialize(a) = @a = a\n"
    "    def directory? = @a[0]\n"
    "    def file? = !@a[0]\n"
    "    def ftype = @a[0] ? 'directory' : 'file'\n"
    "    def size = @a[1]\n"
    "    def size? = @a[1] > 0 ? @a[1] : nil\n"
    "    def zero? = !@a[0] && @a[1] == 0\n"
    "    def attributes = @a[2]\n"
    "    def readonly? = @a[2] & 1 != 0\n"
    "    def hidden? = @a[2] & 2 != 0\n"
    "    def system? = @a[2] & 4 != 0\n"
    "    def archive? = @a[2] & 0x20 != 0\n"
    "    def readable? = true\n"
    "    def writable? = @a[2] & 1 == 0\n"
    "    def executable? = @a[0]\n"
    "    def mode = (@a[0] ? 0o40755 : 0o100644) & ~(@a[2] & 1 != 0 ? 0o222 : 0)\n"
    "    def mtime = @a[3]\n"
    "    def ctime = @a[4]\n"
    "    def birthtime = @a[4]\n"
    "    def atime = @a[5]\n"
    "    def <=>(o) = mtime <=> o.mtime\n"
    "    def inspect = \"#<File::Stat size=#{size}, attributes=0x#{format('%02x', attributes)}, mtime=#{mtime}>\"\n"
    "  end\n"
    "  def self.stat(p) = Stat.new(__stat(p) || raise(Errno::ENOENT, \"No such file or directory @ rb_file_s_stat - #{p}\"))\n"
    "  def self.lstat(p) = stat(p)\n"
    "  def self.mtime(p) = stat(p).mtime\n"
    "  def self.atime(p) = stat(p).atime\n"
    "  def self.ctime(p) = stat(p).ctime\n"
    "  def self.birthtime(p) = stat(p).birthtime\n"
    "  def self.readable?(p) = exist?(p)\n"
    "  def self.writable?(p) = (s = __stat(p)) ? s[2] & 1 == 0 : false\n"
    "  def self.executable?(p) = directory?(p)\n"
    "  def self.attributes(p) = stat(p).attributes\n"
    "  def self.set_attributes(p, a)\n"
    "    __set_attr(p, a)\n"
    "    a\n"
    "  end\n"
    "  def self.chmod(mode, *ps)\n"
    "    ps.each { |p| a = attributes(p); __set_attr(p, mode & 0o200 == 0 ? a | 1 : a & ~1) }\n"
    "    ps.size\n"
    "  end\n"
    "  def stat = File.stat(path)\n"
    "  def mtime = stat.mtime\n"
    "  def atime = stat.atime\n"
    "  def ctime = stat.ctime\n"
    "  def birthtime = stat.birthtime\n"
    "  def chmod(mode) = File.chmod(mode, path)\n"
    "  def self.join(*parts)\n"
    "    s = ''\n"
    "    parts.flatten.each do |x|\n"
    "      x = x.to_s\n"
    "      if s.empty? then s = x.dup\n"
    "      else\n"
    "        s = s.chomp('/') while s.end_with?('/')\n"
    "        x = x[1..] while x.start_with?('/')\n"
    "        s = s + '/' + x\n"
    "      end\n"
    "    end\n"
    "    s\n"
    "  end\n"
    "end\n"
    "class Dir\n"
    "  def self.entries(p) = ['.', '..'] + __entries(p)\n"
    "  def self.children(p) = __entries(p)\n"
    "  def self.each_child(p, &b)\n"
    "    __entries(p).each(&b)\n"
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
    "      yield p\n"
    "    ensure\n"
    "      __chdir(old)\n"
    "    end\n"
    "  end\n"
    "end\n"
    "STDIN = IO.__std(0)\n"
    "STDOUT = IO.__std(1)\n"
    "STDERR = IO.__std(2)\n"
    "$stdin = STDIN\n"
    "$stdout = STDOUT\n"
    "$stderr = STDERR\n"
    "module Kernel\n"
    "  def gets(*a) = $stdin.gets(*a)\n"
    "end\n";

// ---- 定める（rbfh_init のあと、前置きを走らせる前）----
bool rbfile_mrb_init(mrb_state *mrb) {
    cls_io = mrb_define_class(mrb, "IO", mrb->object_class);
    cls_file = mrb_define_class(mrb, "File", cls_io);
    struct RClass *dir = mrb_define_class(mrb, "Dir", mrb->object_class);
    cls_syserr = mrb_define_class(mrb, "SystemCallError", E_STANDARD_ERROR);
    cls_ioerr = mrb_define_class(mrb, "IOError", E_STANDARD_ERROR);
    mrb_define_class(mrb, "EOFError", cls_ioerr);
    struct RClass *errno_mod = mrb_define_module(mrb, "Errno");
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
            mrb_define_class_under(mrb, errno_mod, en[i].name, cls_syserr);

    mrb_define_class_method(mrb, cls_io, "__std", io_std, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, cls_io, "__read", io_read, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, cls_io, "__write", io_write, MRB_ARGS_REQ(1));
    mrb_define_method(mrb, cls_io, "gets", io_gets, MRB_ARGS_OPT(1));
    mrb_define_method(mrb, cls_io, "getbyte", io_getbyte, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_io, "getc", io_getc, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_io, "pos", io_pos, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_io, "seek", io_seek, MRB_ARGS_ARG(1, 1));
    mrb_define_method(mrb, cls_io, "eof?", io_eof, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_io, "flush", io_flush, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_io, "close", io_close, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_io, "closed?", io_closed, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_file, "size", io_size, MRB_ARGS_NONE());
    mrb_define_method(mrb, cls_file, "path", io_path, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, cls_file, "__open", f_open,
                            MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, cls_file, "__stat", f_stat, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, cls_file, "__delete", f_delete1,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, cls_file, "__set_attr", f_set_attr,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, cls_file, "__rename", f_rename,
                            MRB_ARGS_REQ(2));
    mrb_define_class_method(mrb, cls_file, "expand_path", f_expand_path,
                            MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, cls_file, "basename", f_basename,
                            MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, cls_file, "dirname", f_dirname,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, cls_file, "extname", f_extname,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, dir, "mkdir", d_mkdir, MRB_ARGS_ARG(1, 1));
    mrb_define_class_method(mrb, dir, "rmdir", d_rmdir, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, dir, "__entries", d_entries, MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, dir, "pwd", d_pwd, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, dir, "__chdir", d_chdir, MRB_ARGS_REQ(1));
    return true;
}
