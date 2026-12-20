// sgas_pp.c — sgas の x86・6502・Z80・68000 の前処理（.include と .macro）。2026-12-18（E-2）
//
// 4 つのバックエンドはそれぞれ 1 つのファイルを丸ごと読んで組む。ここではその読み込みの
// 代わりに、.include のファイルを差し込み、.macro の定義を取り除いて呼び出しを展開した
// 1 枚の文字列を返す。M33（sgas.c）は自前の .macro を持つので使わない。
//
// - .include "name"（include も可）: 含めているファイルのフォルダからの相対。16 段まで
// - .macro name [p1[=既定], p2 ...] 〜 .endm（.endmacro も可）。本体の \p1 を引数に、
//   \@ を展開ごとに違う数に置き換える。.exitm でその展開を打ち切る。展開の入れ子は 32 段まで
// - 呼び出しは行頭（ラベル `name:` のあとも可）にマクロの名前。引数はコンマで区切る
//   （"..." と ( ) の中のコンマでは区切らない）
// - どちらも含まないファイルは、今までどおり読んだままを返す（行の番号も変わらない）
#include "sgas_pp.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PP_MAX_INC = 16,
    PP_MAX_EXP = 32,
    PP_MAX_PARAMS = 16,
};

typedef struct pp_macro {
    char *name;
    int n_params;
    char *params[PP_MAX_PARAMS];
    char *defs[PP_MAX_PARAMS];
    char *body; // 行を '\n' でつないだもの
    struct pp_macro *next;
} pp_macro_t;

typedef struct {
    char *buf;
    size_t len, cap;
    pp_macro_t *macros;
    pp_macro_t *cur; // 定義の途中
    unsigned serial; // \@ の数
    sgas_pp_error_fn err;
    bool failed;
    bool no_macros; // M33: .macro は sgas.c が自分で扱うので .include だけ
} pp_t;

static void pp_error(pp_t *p, const char *file, int line, const char *msg) {
    char m[600];
    snprintf(m, sizeof m, "%s:%d: error: %s\n", file ? file : "?", line, msg);
    if (p->err) p->err(m);
    p->failed = true;
}

static bool out_put(pp_t *p, const char *s, size_t n) {
    if (p->len + n + 2 > p->cap) {
        size_t nc = p->cap ? p->cap : 4096;
        while (p->len + n + 2 > nc) nc *= 2;
        char *nb = (char *)realloc(p->buf, nc);
        if (!nb) {
            p->failed = true;
            return false;
        }
        p->buf = nb;
        p->cap = nc;
    }
    memcpy(p->buf + p->len, s, n);
    p->len += n;
    p->buf[p->len] = 0;
    return true;
}

static char *read_all(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    for (;;) {
        if (len + 4096 > cap) {
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                fclose(fp);
                return NULL;
            }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, cap - len - 1, fp);
        len += got;
        if (got == 0) break;
    }
    fclose(fp);
    buf[len] = 0;
    return buf;
}

static char *dupn(const char *s, size_t n) {
    char *d = (char *)malloc(n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static bool ci_eqn(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

static bool is_ident(int c) {
    return isalnum(c) || c == '_' || c == '.' || c == '$' || c == '@';
}

// 行頭の語が word（大文字小文字を問わない）で、後ろが語の切れ目なら、その後ろを返す
static const char *word_at(const char *s, const char *word) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(word);
    if (!ci_eqn(s, word, n)) return NULL;
    if (is_ident((unsigned char)s[n])) return NULL;
    return s + n;
}

// ; から後ろ（文字列・'x' の中は除く）を落とした写しの長さ
static size_t code_len(const char *s, size_t n) {
    char q = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (q) {
            if (c == '\\' && i + 1 < n) {
                i++;
                continue;
            }
            if (c == q) q = 0;
        } else if (c == '"') {
            q = c;
        } else if (c == '\'' && i + 2 < n && s[i + 2] == '\'') {
            i += 2;
        } else if (c == ';') {
            return i;
        }
    }
    return n;
}

static pp_macro_t *find_macro(pp_t *p, const char *name, size_t n) {
    for (pp_macro_t *m = p->macros; m; m = m->next)
        if (strlen(m->name) == n && ci_eqn(m->name, name, n)) return m;
    return NULL;
}

static void free_macros(pp_t *p) {
    pp_macro_t *m = p->macros;
    while (m) {
        pp_macro_t *nx = m->next;
        free(m->name);
        for (int i = 0; i < m->n_params; i++) {
            free(m->params[i]);
            free(m->defs[i]);
        }
        free(m->body);
        free(m);
        m = nx;
    }
    p->macros = NULL;
    if (p->cur) {
        free(p->cur->name);
        for (int i = 0; i < p->cur->n_params; i++) {
            free(p->cur->params[i]);
            free(p->cur->defs[i]);
        }
        free(p->cur->body);
        free(p->cur);
        p->cur = NULL;
    }
}

// a, b, (c, d), "e, f" を最上位のコンマで分ける。各要素は前後の空白を落とした写し
static int split_args(const char *s, size_t n, char **out, int max) {
    int cnt = 0;
    size_t i = 0;
    while (i <= n && cnt < max) {
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        size_t st = i;
        int depth = 0;
        char q = 0;
        while (i < n) {
            char c = s[i];
            if (q) {
                if (c == '\\' && i + 1 < n) i++;
                else if (c == q) q = 0;
            } else if (c == '"') {
                q = c;
            } else if (c == '(' || c == '[') {
                depth++;
            } else if ((c == ')' || c == ']') && depth > 0) {
                depth--;
            } else if (c == ',' && depth == 0) {
                break;
            }
            i++;
        }
        size_t en = i;
        while (en > st && (s[en - 1] == ' ' || s[en - 1] == '\t')) en--;
        out[cnt++] = dupn(s + st, en - st);
        if (i >= n) break;
        i++; // ','
    }
    return cnt;
}

static void process_text(pp_t *p, const char *text, const char *file, int depth_inc,
                         int depth_exp);

static void define_start(pp_t *p, const char *rest, size_t n, const char *file, int line) {
    while (n > 0 && (*rest == ' ' || *rest == '\t')) {
        rest++;
        n--;
    }
    size_t k = 0;
    while (k < n && is_ident((unsigned char)rest[k])) k++;
    if (k == 0) {
        pp_error(p, file, line, ".macro needs a name");
        return;
    }
    pp_macro_t *m = (pp_macro_t *)calloc(1, sizeof *m);
    if (!m) {
        p->failed = true;
        return;
    }
    m->name = dupn(rest, k);
    const char *a = rest + k;
    size_t an = n - k;
    while (an > 0 && (*a == ' ' || *a == '\t' || *a == ',')) {
        a++;
        an--;
    }
    if (an > 0) {
        char *ps[PP_MAX_PARAMS];
        int np = split_args(a, an, ps, PP_MAX_PARAMS);
        for (int i = 0; i < np; i++) {
            char *eq = strchr(ps[i], '=');
            if (eq) {
                *eq = 0;
                m->defs[i] = dupn(eq + 1, strlen(eq + 1));
            }
            size_t pl = strlen(ps[i]);
            while (pl > 0 && (ps[i][pl - 1] == ' ' || ps[i][pl - 1] == '\t')) ps[i][--pl] = 0;
            m->params[i] = ps[i];
        }
        m->n_params = np;
    }
    m->body = dupn("", 0);
    p->cur = m;
}

static void define_line(pp_t *p, const char *s, size_t n) {
    pp_macro_t *m = p->cur;
    size_t ol = strlen(m->body);
    char *nb = (char *)realloc(m->body, ol + n + 2);
    if (!nb) {
        p->failed = true;
        return;
    }
    memcpy(nb + ol, s, n);
    nb[ol + n] = '\n';
    nb[ol + n + 1] = 0;
    m->body = nb;
}

// マクロの本体に引数を入れた文字列を作る
static char *substitute(pp_t *p, const pp_macro_t *m, char **args, int nargs) {
    size_t cap = strlen(m->body) * 2 + 64, len = 0;
    char *o = (char *)malloc(cap);
    if (!o) return NULL;
    unsigned serial = p->serial++;
    for (const char *s = m->body; *s;) {
        const char *ins = NULL;
        size_t insn = 0;
        size_t skip = 1;
        char num[16];
        if (*s == '\\' && s[1] == '@') {
            snprintf(num, sizeof num, "%u", serial);
            ins = num;
            insn = strlen(num);
            skip = 2;
        } else if (*s == '\\' && is_ident((unsigned char)s[1])) {
            size_t k = 1;
            while (is_ident((unsigned char)s[k]) && s[k] != '.') k++;
            for (int i = 0; i < m->n_params; i++) {
                if (strlen(m->params[i]) == k - 1 && ci_eqn(m->params[i], s + 1, k - 1)) {
                    if (i < nargs && args[i][0]) ins = args[i];
                    else ins = m->defs[i] ? m->defs[i] : "";
                    insn = strlen(ins);
                    skip = k;
                    break;
                }
            }
        }
        if (!ins) {
            ins = s;
            insn = 1;
        }
        if (len + insn + 2 > cap) {
            cap = (len + insn + 2) * 2;
            char *no = (char *)realloc(o, cap);
            if (!no) {
                free(o);
                return NULL;
            }
            o = no;
        }
        memcpy(o + len, ins, insn);
        len += insn;
        s += skip;
    }
    o[len] = 0;
    return o;
}

static void include_file(pp_t *p, const char *rest, size_t n, const char *file, int line,
                         int depth_inc, int depth_exp) {
    const char *q = memchr(rest, '"', n);
    const char *e = q ? memchr(q + 1, '"', n - (size_t)(q + 1 - rest)) : NULL;
    if (!q || !e) {
        pp_error(p, file, line, ".include needs a quoted file name");
        return;
    }
    if (depth_inc >= PP_MAX_INC) {
        pp_error(p, file, line, ".include nested too deeply");
        return;
    }
    size_t nl = (size_t)(e - q - 1);
    char path[512];
    const char *slash = NULL;
    for (const char *t = file; *t; t++)
        if (*t == '/' || *t == '\\') slash = t;
    bool abs = (nl > 0 && (q[1] == '/' || q[1] == '\\')) || (nl > 1 && q[2] == ':');
    size_t dl = (slash && !abs) ? (size_t)(slash - file + 1) : 0;
    if (dl + nl + 1 > sizeof path) {
        pp_error(p, file, line, ".include path too long");
        return;
    }
    memcpy(path, file, dl);
    memcpy(path + dl, q + 1, nl);
    path[dl + nl] = 0;
    char *t = read_all(path);
    if (!t) {
        char m[600];
        snprintf(m, sizeof m, "cannot open include file '%s'", path);
        pp_error(p, file, line, m);
        return;
    }
    process_text(p, t, path, depth_inc + 1, depth_exp);
    free(t);
}

static void process_line(pp_t *p, const char *s, size_t n, const char *file, int line,
                         int depth_inc, int depth_exp, bool *exitm) {
    size_t cn = code_len(s, n);
    char *code = dupn(s, cn);
    if (!code) {
        p->failed = true;
        return;
    }
    const char *r;
    if (p->cur) {
        if (word_at(code, ".endm") || word_at(code, ".endmacro")) {
            p->cur->next = p->macros;
            p->macros = p->cur;
            p->cur = NULL;
        } else if (word_at(code, ".macro")) {
            pp_error(p, file, line, ".macro inside .macro is not supported");
        } else {
            define_line(p, s, n);
        }
        free(code);
        return;
    }
    if (!p->no_macros && (r = word_at(code, ".macro")) != NULL) {
        define_start(p, r, strlen(r), file, line);
        free(code);
        return;
    }
    if (!p->no_macros && (word_at(code, ".endm") || word_at(code, ".endmacro"))) {
        pp_error(p, file, line, ".endm without .macro");
        free(code);
        return;
    }
    if ((r = word_at(code, ".include")) != NULL || (r = word_at(code, "include")) != NULL) {
        include_file(p, r, strlen(r), file, line, depth_inc, depth_exp);
        free(code);
        return;
    }
    if (depth_exp > 0 && word_at(code, ".exitm")) {
        *exitm = true;
        free(code);
        return;
    }
    // ラベル（name:）のあとの語がマクロの名前か
    const char *t = code;
    while (*t == ' ' || *t == '\t') t++;
    const char *lab_end = NULL;
    {
        const char *u = t;
        while (is_ident((unsigned char)*u)) u++;
        if (u > t && *u == ':') {
            lab_end = u + 1;
            t = u + 1;
            while (*t == ' ' || *t == '\t') t++;
        }
    }
    const char *w = t;
    while (is_ident((unsigned char)*w)) w++;
    pp_macro_t *m = (w > t && !p->no_macros) ? find_macro(p, t, (size_t)(w - t)) : NULL;
    if (!m) {
        out_put(p, s, n);
        out_put(p, "\n", 1);
        free(code);
        return;
    }
    if (depth_exp >= PP_MAX_EXP) {
        pp_error(p, file, line, "macro expansion nested too deeply");
        free(code);
        return;
    }
    if (lab_end) {
        out_put(p, code, (size_t)(lab_end - code));
        out_put(p, "\n", 1);
    }
    char *args[PP_MAX_PARAMS];
    int na = 0;
    const char *a = w;
    while (*a == ' ' || *a == '\t') a++;
    if (*a) na = split_args(a, strlen(a), args, PP_MAX_PARAMS);
    if (na > m->n_params && !(m->n_params == 0 && na == 1 && args[0][0] == 0)) {
        char msg[200];
        snprintf(msg, sizeof msg, "macro '%s' takes %d argument(s), got %d", m->name,
                 m->n_params, na);
        pp_error(p, file, line, msg);
    } else {
        char *body = substitute(p, m, args, na);
        if (body) {
            process_text(p, body, file, depth_inc, depth_exp + 1);
            free(body);
        } else {
            p->failed = true;
        }
    }
    for (int i = 0; i < na; i++) free(args[i]);
    free(code);
}

static void process_text(pp_t *p, const char *text, const char *file, int depth_inc,
                         int depth_exp) {
    int line = 0;
    bool exitm = false;
    const char *s = text;
    while (*s && !p->failed && !exitm) {
        const char *nl = strchr(s, '\n');
        size_t n = nl ? (size_t)(nl - s) : strlen(s);
        size_t k = n;
        if (k > 0 && s[k - 1] == '\r') k--;
        line++;
        process_line(p, s, k, file, line, depth_inc, depth_exp, &exitm);
        s = nl ? nl + 1 : s + n;
    }
}

static bool has_word(const char *text, const char *w) {
    size_t n = strlen(w);
    for (const char *s = text; *s; s++)
        if (ci_eqn(s, w, n)) return true;
    return false;
}

static char *pp_load(const char *path, sgas_pp_error_fn err, bool *reported, bool macros) {
    if (reported) *reported = false;
    char *src = read_all(path);
    if (!src) return NULL;
    if (!has_word(src, "include") &&
        !(macros && (has_word(src, ".macro") || has_word(src, ".endm"))))
        return src;
    pp_t p;
    memset(&p, 0, sizeof p);
    p.err = err;
    p.no_macros = !macros;
    process_text(&p, src, path, 0, 0);
    if (!p.failed && p.cur) pp_error(&p, path, 0, ".macro without .endm");
    free(src);
    free_macros(&p);
    if (p.failed) {
        free(p.buf);
        if (reported) *reported = true; // 誤りはもう知らせた
        return NULL;
    }
    if (!p.buf) return dupn("", 0);
    return p.buf;
}

char *sgas_pp_load(const char *path, sgas_pp_error_fn err, bool *reported) {
    return pp_load(path, err, reported, true);
}

char *sgas_pp_load_include(const char *path, sgas_pp_error_fn err, bool *reported) {
    return pp_load(path, err, reported, false);
}
