// Ruby のファイル操作のパス（2026-10-11、SPEC_rubyfile.md）。下回りに依らない純粋な関数（ホスト試験 test_ruby.py でも使う）。
// 絶対パスの形は "A:/dir/name"（ドライブ文字は大文字、ルートは "A:/"、終わりに / を付けない）
#include "rbpath.h"
#include <string.h>

static char up(char c) {
    return ((((c >= 'a') && (c <= 'z')) ? (char)(c - 32) : c));
}
static bool is_drive(const char *p) {
    return (((((p[0] >= 'A') && (p[0] <= 'Z')) ||
              ((p[0] >= 'a') && (p[0] <= 'z'))) &&
             (p[1] == ':')));
}

// 名前を 1 つ足す（"." は無視、".." は 1 つ戻る）。out は "X:/..." の形で、len は今の長さ
static bool push(char *out, unsigned n, unsigned *len, const char *name,
                 unsigned nl) {
    if (((nl == 1) && (name[0] == '.')))
        return true;
    if ((((nl == 2) && (name[0] == '.')) && (name[1] == '.'))) {
        if (((*len) > 3u)) { // ルート（"X:/"）より上へは行かない
            unsigned k = (*len);
            while (((k > 3u) && (out[(k - 1u)] != '/')))
                k--;
            *len = (((k > 3u) ? (k - 1u)
                              : 3u)); // 区切りも消す（ルートなら "X:/" のまま）
            out[(*len)] = 0;
        }
        return true;
    }
    const unsigned need = (((((*len) > 3u) ? 1u : 0u) + nl));
    if (((((*len) + need) + 1u) > n))
        return false;
    if (((*len) > 3u))
        out[((*len)++)] = '/';
    memcpy((out + (*len)), name, nl);
    *len += nl;
    out[(*len)] = 0;
    return true;
}

// in の名前を区切りごとに足す
static bool push_all(char *out, unsigned n, unsigned *len, const char *in) {
    const char *p = in;
    while ((*p)) {
        while ((((*p) == '/') || ((*p) == '\\')))
            p++;
        if ((!(*p)))
            break;
        const char *s = p;
        while ((((*p) && ((*p) != '/')) && ((*p) != '\\')))
            p++;
        if ((!push(out, n, len, s, (unsigned)(p - s))))
            return false;
    }
    return true;
}

bool rb_path_resolve(const char *cwd, const char *in, char *out, unsigned n) {
    if (((!in) || (n < 4u)))
        return false;
    unsigned len = 0;
    if (is_drive(in)) { // "B:/x" "B:x" -> B: のルートから
        out[0] = up(in[0]);
        out[1] = ':';
        out[2] = '/';
        out[3] = 0;
        len = 3;
        return push_all(out, n, (&len), (in + 2));
    }
    if (((!cwd) || (!is_drive(cwd))))
        return false; // ドライブが無い
    out[0] = up(cwd[0]);
    out[1] = ':';
    out[2] = '/';
    out[3] = 0;
    len = 3;
    if ((((in[0] != '/') && (in[0] != '\\')) &&
         (!push_all(out, n, (&len), (cwd + 2)))))
        return false; // 相対: いまのフォルダから
    return push_all(out, n, (&len), in);
}

char rb_path_drive(const char *abs) {
    return (((abs && is_drive(abs)) ? up(abs[0]) : 0));
}
const char *rb_path_rel(const char *abs) {
    return (((abs[2] == '/') ? (abs + 3) : (abs + 2)));
} // "dir/name"（ルートは ""）

const char *rb_path_base(const char *abs) {
    const char *s = strrchr(abs, '/');
    return ((s ? (s + 1) : (is_drive(abs) ? (abs + 2) : abs)));
}

void rb_path_parent(const char *abs, char *out, unsigned n) {
    const char *b = rb_path_base(abs);
    unsigned k = (unsigned)(b - abs);
    if ((k > 3u))
        k--; // 区切りを除く（ルートの "X:/" は残す）
    if ((k >= n))
        k = ((n - 1u));
    memcpy(out, abs, k);
    out[k] = 0;
}
