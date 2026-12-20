// make.c — sgnano 向け POSIX make 互換ビルドツール (MIT License)
// 2026-12-14
//   対応機能:
//     - 変数: = (再帰), := (即時), ?= (条件), += (追記), コマンドライン VAR=VAL
//     - 自動変数: $@, $<, $^, $+, $*
//     - 関数: $(subst ...), $(patsubst ...), $(notdir ...), $(dir ...), $(basename ...)
//     - ルール: 明示ルール, パターンルール (%.sgx: %.c), .PHONY, レシピ修飾子 (@, -, +)
//     - 条件分岐: ifeq / ifneq / ifdef / ifndef / else / endif
//     - include / -include, 行継続 (\), コメント (#)
//     - オプション: -f FILE, -C DIR, -n, -s, -k, -B, -h

#ifndef MAKE_HOST_TEST
#include <sgx_api.h>
extern const sgx_api_t *sgx;
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MK_MAX_VARS   128
#define MK_MAX_RULES  128
#define MK_MAX_DEPS   64
#define MK_MAX_CMDS   32
#define MK_MAX_PHONY  64

// ---- 端末出力ラッパ ----
static void mk_out(const char *s, size_t n) {
    if (n == 0) return;
#ifndef MAKE_HOST_TEST
    if (sgx && sgx->term_write) sgx->term_write(s, (uint32_t)n);
#else
    fwrite(s, 1, n, stdout);
    fflush(stdout);
#endif
}

static void mk_puts(const char *s) { if (s) mk_out(s, strlen(s)); }

static void mk_errf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void mk_errf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
#ifndef MAKE_HOST_TEST
    if (sgx && sgx->term_write_err) sgx->term_write_err(buf, (uint32_t)len);
    else if (sgx && sgx->term_write) sgx->term_write(buf, (uint32_t)len);
#else
    fwrite(buf, 1, len, stderr);
#endif
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

static char *xstrndup(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (p) { memcpy(p, s, n); p[n] = '\0'; }
    return p;
}

// ---- 文字列バッファ ----
typedef struct {
    char *buf;
    size_t len, cap;
} sb_t;

static void sb_add(sb_t *sb, const char *s, size_t n) {
    if (n == 0) return;
    if (sb->len + n + 1 > sb->cap) {
        size_t nc = sb->cap ? sb->cap * 2 : 128;
        while (nc < sb->len + n + 1) nc *= 2;
        char *nb = (char *)realloc(sb->buf, nc);
        if (!nb) return;
        sb->buf = nb; sb->cap = nc;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_putc(sb_t *sb, char c) { sb_add(sb, &c, 1); }
static void sb_puts(sb_t *sb, const char *s) { if (s) sb_add(sb, s, strlen(s)); }

// ---- データ構造 ----
typedef struct {
    char *name;
    char *val;
    bool from_cli;
} mk_var_t;

typedef struct {
    char *target;
    bool is_pattern;
    char *deps[MK_MAX_DEPS];
    int n_deps;
    char *cmds[MK_MAX_CMDS];
    int n_cmds;
} mk_rule_t;

typedef struct {
    const char *at;    // $@
    const char *lt;    // $<
    const char *caret; // $^
    const char *plus;  // $+
    const char *star;  // $*
} auto_vars_t;

typedef struct {
    mk_var_t vars[MK_MAX_VARS];
    int n_vars;
    mk_rule_t rules[MK_MAX_RULES];
    int n_rules;
    char *phonies[MK_MAX_PHONY];
    int n_phonies;
    char *default_target;

    // 状態・オプション
    char workdir[256];
    bool opt_dry_run;     // -n
    bool opt_silent;      // -s
    bool opt_keep_going;  // -k
    bool opt_always_make; // -B
    int inc_depth;

    // 循環依存検出用スタック
    const char *building[32];
    int n_building;
} mk_ctx_t;

// ---- パス・ファイル時刻ヘルパ ----
static void resolve_path(const mk_ctx_t *ctx, const char *p, char *out, size_t out_sz) {
    if (!ctx->workdir[0] || p[0] == '/' || (isalpha((unsigned char)p[0]) && p[1] == ':')) {
        snprintf(out, out_sz, "%s", p);
    } else {
        size_t dl = strlen(ctx->workdir);
        if (dl > 0 && (ctx->workdir[dl - 1] == '/' || ctx->workdir[dl - 1] == ':'))
            snprintf(out, out_sz, "%s%s", ctx->workdir, p);
        else
            snprintf(out, out_sz, "%s/%s", ctx->workdir, p);
    }
}

static bool file_mtime(const mk_ctx_t *ctx, const char *path, uint64_t *out_mtime) {
    char full[512];
    resolve_path(ctx, path, full, sizeof(full));
#ifndef MAKE_HOST_TEST
    if (!sgx || !sgx->stat) return false;
    sgx_stat_t st;
    if (sgx->stat(full, &st) != 0) return false;
    *out_mtime = (uint64_t)st.mtime;
    return true;
#else
    struct stat st;
    if (stat(full, &st) != 0) return false;
    *out_mtime = (uint64_t)st.st_mtime;
    return true;
#endif
}

// ---- 変数管理 & 展開 ----
static mk_var_t *var_find(mk_ctx_t *ctx, const char *name) {
    for (int i = 0; i < ctx->n_vars; i++) {
        if (strcmp(ctx->vars[i].name, name) == 0) return &ctx->vars[i];
    }
    return NULL;
}

static void var_set(mk_ctx_t *ctx, const char *name, const char *val, bool from_cli) {
    mk_var_t *v = var_find(ctx, name);
    if (v) {
        if (v->from_cli && !from_cli) return;
        free(v->val);
        v->val = xstrdup(val);
        if (from_cli) v->from_cli = true;
        return;
    }
    if (ctx->n_vars >= MK_MAX_VARS) return;
    ctx->vars[ctx->n_vars].name = xstrdup(name);
    ctx->vars[ctx->n_vars].val = xstrdup(val);
    ctx->vars[ctx->n_vars].from_cli = from_cli;
    ctx->n_vars++;
}

static char *expand_str(mk_ctx_t *ctx, const char *s, const auto_vars_t *av, int depth);

static void eval_func(mk_ctx_t *ctx, const char *fn, const char *args_raw,
                      const auto_vars_t *av, int depth, sb_t *out) {
    if (strcmp(fn, "subst") == 0 || strcmp(fn, "patsubst") == 0) {
        // 3 引数 (a,b,text)
        const char *c1 = strchr(args_raw, ',');
        if (!c1) return;
        const char *c2 = strchr(c1 + 1, ',');
        if (!c2) return;
        char *a_raw = xstrndup(args_raw, (size_t)(c1 - args_raw));
        char *b_raw = xstrndup(c1 + 1, (size_t)(c2 - (c1 + 1)));
        char *a = expand_str(ctx, a_raw, av, depth + 1);
        char *b = expand_str(ctx, b_raw, av, depth + 1);
        char *text = expand_str(ctx, c2 + 1, av, depth + 1);
        free(a_raw); free(b_raw);

        if (strcmp(fn, "subst") == 0) {
            size_t al = strlen(a);
            if (al == 0) {
                sb_puts(out, text);
            } else {
                const char *p = text;
                while (*p) {
                    const char *m = strstr(p, a);
                    if (!m) { sb_puts(out, p); break; }
                    sb_add(out, p, (size_t)(m - p));
                    sb_puts(out, b);
                    p = m + al;
                }
            }
        } else {
            // patsubst: 語ごとに % パターン置換
            const char *pct_a = strchr(a, '%');
            const char *pct_b = strchr(b, '%');
            const char *p = text;
            bool first = true;
            while (*p) {
                while (*p && isspace((unsigned char)*p)) p++;
                if (!*p) break;
                const char *ws = p;
                while (*p && !isspace((unsigned char)*p)) p++;
                size_t wl = (size_t)(p - ws);
                if (!first) sb_putc(out, ' ');
                first = false;
                if (pct_a) {
                    size_t pre = (size_t)(pct_a - a);
                    size_t suf = strlen(pct_a + 1);
                    if (wl >= pre + suf &&
                        memcmp(ws, a, pre) == 0 &&
                        memcmp(ws + wl - suf, pct_a + 1, suf) == 0) {
                        if (pct_b) {
                            sb_add(out, b, (size_t)(pct_b - b));
                            sb_add(out, ws + pre, wl - pre - suf);
                            sb_puts(out, pct_b + 1);
                        } else {
                            sb_puts(out, b);
                        }
                        continue;
                    }
                } else if (wl == strlen(a) && memcmp(ws, a, wl) == 0) {
                    sb_puts(out, b);
                    continue;
                }
                sb_add(out, ws, wl);
            }
        }
        free(a); free(b); free(text);
        return;
    }

    // 1 引数系: notdir / dir / basename
    char *text = expand_str(ctx, args_raw, av, depth + 1);
    const char *p = text;
    bool first = true;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        const char *ws = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        size_t wl = (size_t)(p - ws);
        if (!first) sb_putc(out, ' ');
        first = false;

        const char *sl = NULL;
        for (size_t i = 0; i < wl; i++) if (ws[i] == '/') sl = ws + i;

        if (strcmp(fn, "notdir") == 0) {
            if (sl) sb_add(out, sl + 1, (size_t)(ws + wl - (sl + 1)));
            else sb_add(out, ws, wl);
        } else if (strcmp(fn, "dir") == 0) {
            if (sl) sb_add(out, ws, (size_t)(sl - ws + 1));
            else sb_puts(out, "./");
        } else if (strcmp(fn, "basename") == 0) {
            const char *dot = NULL;
            const char *start = sl ? sl + 1 : ws;
            for (const char *q = start; q < ws + wl; q++) if (*q == '.') dot = q;
            if (dot) sb_add(out, ws, (size_t)(dot - ws));
            else sb_add(out, ws, wl);
        }
    }
    free(text);
}

static char *expand_str(mk_ctx_t *ctx, const char *s, const auto_vars_t *av, int depth) {
    sb_t sb = {0};
    sb_add(&sb, "", 0);
    if (!s || depth > 16) {
        if (s) sb_puts(&sb, s);
        return sb.buf ? sb.buf : xstrdup("");
    }
    const char *p = s;
    while (*p) {
        if (*p != '$') {
            sb_putc(&sb, *p++);
            continue;
        }
        p++;
        if (*p == '$') { sb_putc(&sb, '$'); p++; continue; }
        if (*p == '\0') { sb_putc(&sb, '$'); break; }

        char close = 0;
        const char *start = p;
        if (*p == '(' || *p == '{') {
            close = (*p == '(') ? ')' : '}';
            p++;
            start = p;
            int nest = 1;
            while (*p && nest > 0) {
                if (*p == (close == ')' ? '(' : '{')) nest++;
                else if (*p == close) nest--;
                if (nest > 0) p++;
            }
            size_t len = (size_t)(p - start);
            if (*p == close) p++;

            // 関数呼び出し判定: "func args"
            const char *sp = NULL;
            for (size_t i = 0; i < len; i++) {
                if (isspace((unsigned char)start[i])) { sp = start + i; break; }
            }
            if (sp) {
                char *fn = xstrndup(start, (size_t)(sp - start));
                const char *a = sp;
                while (a < start + len && isspace((unsigned char)*a)) a++;
                char *args = xstrndup(a, (size_t)(start + len - a));
                eval_func(ctx, fn, args, av, depth, &sb);
                free(fn);
                free(args);
                continue;
            }
            char *name = xstrndup(start, len);
            if (av) {
                if (strcmp(name, "@") == 0 && av->at)    { sb_puts(&sb, av->at); free(name); continue; }
                if (strcmp(name, "<") == 0 && av->lt)    { sb_puts(&sb, av->lt); free(name); continue; }
                if (strcmp(name, "^") == 0 && av->caret) { sb_puts(&sb, av->caret); free(name); continue; }
                if (strcmp(name, "+") == 0 && av->plus)  { sb_puts(&sb, av->plus); free(name); continue; }
                if (strcmp(name, "*") == 0 && av->star)  { sb_puts(&sb, av->star); free(name); continue; }
            }
            mk_var_t *v = var_find(ctx, name);
            if (v) {
                char *ev = expand_str(ctx, v->val, av, depth + 1);
                sb_puts(&sb, ev);
                free(ev);
            } else {
                const char *env = getenv(name);
                if (env) sb_puts(&sb, env);
            }
            free(name);
        } else {
            char one[2] = {*p++, '\0'};
            if (av) {
                if (one[0] == '@' && av->at)    { sb_puts(&sb, av->at); continue; }
                if (one[0] == '<' && av->lt)    { sb_puts(&sb, av->lt); continue; }
                if (one[0] == '^' && av->caret) { sb_puts(&sb, av->caret); continue; }
                if (one[0] == '+' && av->plus)  { sb_puts(&sb, av->plus); continue; }
                if (one[0] == '*' && av->star)  { sb_puts(&sb, av->star); continue; }
            }
            mk_var_t *v = var_find(ctx, one);
            if (v) {
                char *ev = expand_str(ctx, v->val, av, depth + 1);
                sb_puts(&sb, ev);
                free(ev);
            }
        }
    }
    return sb.buf ? sb.buf : xstrdup("");
}

// ---- Makefile パーサ ----
static char *trim_inplace(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t l = strlen(s);
    while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
    return s;
}

static bool is_phony(const mk_ctx_t *ctx, const char *name) {
    for (int i = 0; i < ctx->n_phonies; i++) {
        if (strcmp(ctx->phonies[i], name) == 0) return true;
    }
    return false;
}

static mk_rule_t *find_or_add_rule(mk_ctx_t *ctx, const char *target) {
    for (int i = 0; i < ctx->n_rules; i++) {
        if (strcmp(ctx->rules[i].target, target) == 0) return &ctx->rules[i];
    }
    if (ctx->n_rules >= MK_MAX_RULES) return NULL;
    mk_rule_t *r = &ctx->rules[ctx->n_rules++];
    memset(r, 0, sizeof(*r));
    r->target = xstrdup(target);
    r->is_pattern = (strchr(target, '%') != NULL);
    if (!ctx->default_target && !r->is_pattern && target[0] != '.') {
        ctx->default_target = xstrdup(target);
    }
    return r;
}

static bool parse_makefile(mk_ctx_t *ctx, const char *path);

static bool eval_cond_line(mk_ctx_t *ctx, const char *kw, const char *rest) {
    while (*rest && isspace((unsigned char)*rest)) rest++;
    if (strcmp(kw, "ifdef") == 0 || strcmp(kw, "ifndef") == 0) {
        char *nm = expand_str(ctx, rest, NULL, 0);
        char *t = trim_inplace(nm);
        mk_var_t *v = var_find(ctx, t);
        bool def = (v && v->val && v->val[0] != '\0');
        free(nm);
        return (strcmp(kw, "ifdef") == 0) ? def : !def;
    }
    // ifeq / ifneq (a,b)
    if (*rest == '(') {
        rest++;
        const char *comma = strchr(rest, ',');
        const char *end = strrchr(rest, ')');
        if (comma && end && comma < end) {
            char *ar = xstrndup(rest, (size_t)(comma - rest));
            char *br = xstrndup(comma + 1, (size_t)(end - (comma + 1)));
            char *a = expand_str(ctx, ar, NULL, 0);
            char *b = expand_str(ctx, br, NULL, 0);
            bool eq = (strcmp(trim_inplace(a), trim_inplace(b)) == 0);
            free(ar); free(br); free(a); free(b);
            return (strcmp(kw, "ifeq") == 0) ? eq : !eq;
        }
    }
    return false;
}

static bool parse_makefile(mk_ctx_t *ctx, const char *path) {
    if (ctx->inc_depth > 12) return false;
    char full[512];
    resolve_path(ctx, path, full, sizeof(full));
    FILE *fp = fopen(full, "rb");
    if (!fp) return false;
    ctx->inc_depth++;

    // 行連結しながら読み込み
    char linebuf[2048];
    mk_rule_t *cur_rules[16];
    int n_cur_rules = 0;

    bool cond_stack[16];
    bool active = true;
    int cdepth = 0;

    for (;;) {
        size_t pos = 0;
        bool got_any = false;
        while (pos + 2 < sizeof(linebuf)) {
            if (!fgets(linebuf + pos, (int)(sizeof(linebuf) - pos), fp)) break;
            got_any = true;
            size_t l = strlen(linebuf + pos);
            while (l > 0 && (linebuf[pos + l - 1] == '\n' || linebuf[pos + l - 1] == '\r')) {
                linebuf[pos + --l] = '\0';
            }
            if (l > 0 && linebuf[pos + l - 1] == '\\') {
                linebuf[pos + l - 1] = ' ';
                pos += l;
                continue;
            }
            pos += l;
            break;
        }
        if (!got_any) break;

        // レシピ行（先頭 TAB）
        if (linebuf[0] == '\t') {
            if (active && n_cur_rules > 0) {
                for (int i = 0; i < n_cur_rules; i++) {
                    mk_rule_t *r = cur_rules[i];
                    if (r->n_cmds < MK_MAX_CMDS) {
                        r->cmds[r->n_cmds++] = xstrdup(linebuf + 1);
                    }
                }
            }
            continue;
        }

        // コメント除去（エスケープ \# は無視）
        for (size_t i = 0; linebuf[i]; i++) {
            if (linebuf[i] == '#') { linebuf[i] = '\0'; break; }
        }
        char *s = trim_inplace(linebuf);
        if (*s == '\0') continue;

        // 条件分岐ディレクティブ
        if (strncmp(s, "ifeq", 4) == 0 && (isspace((unsigned char)s[4]) || s[4] == '(')) {
            if (cdepth < 16) cond_stack[cdepth++] = active;
            active = active && eval_cond_line(ctx, "ifeq", s + 4);
            continue;
        }
        if (strncmp(s, "ifneq", 5) == 0 && (isspace((unsigned char)s[5]) || s[5] == '(')) {
            if (cdepth < 16) cond_stack[cdepth++] = active;
            active = active && eval_cond_line(ctx, "ifneq", s + 5);
            continue;
        }
        if (strncmp(s, "ifdef", 5) == 0 && isspace((unsigned char)s[5])) {
            if (cdepth < 16) cond_stack[cdepth++] = active;
            active = active && eval_cond_line(ctx, "ifdef", s + 5);
            continue;
        }
        if (strncmp(s, "ifndef", 6) == 0 && isspace((unsigned char)s[6])) {
            if (cdepth < 16) cond_stack[cdepth++] = active;
            active = active && eval_cond_line(ctx, "ifndef", s + 6);
            continue;
        }
        if (strcmp(s, "else") == 0) {
            if (cdepth > 0) active = cond_stack[cdepth - 1] && !active;
            continue;
        }
        if (strcmp(s, "endif") == 0) {
            if (cdepth > 0) active = cond_stack[--cdepth];
            continue;
        }
        if (!active) continue;

        n_cur_rules = 0;

        // include / -include
        if ((strncmp(s, "include ", 8) == 0) || (strncmp(s, "-include ", 9) == 0)) {
            bool optional = (s[0] == '-');
            char *rest = expand_str(ctx, s + (optional ? 9 : 8), NULL, 0);
            char *p = rest;
            while (*p) {
                while (*p && isspace((unsigned char)*p)) p++;
                if (!*p) break;
                char *ws = p;
                while (*p && !isspace((unsigned char)*p)) p++;
                if (*p) *p++ = '\0';
                if (!parse_makefile(ctx, ws) && !optional) {
                    mk_errf("make: cannot include '%s'\n", ws);
                }
            }
            free(rest);
            continue;
        }

        // 変数代入かルールか判定（先に出現するのが '=' か ':' か）
        char *eq = NULL;
        char *col = NULL;
        for (char *p = s; *p; p++) {
            if (*p == ':' && p[1] == '=') { eq = p; break; }
            if (*p == '?' && p[1] == '=') { eq = p; break; }
            if (*p == '+' && p[1] == '=') { eq = p; break; }
            if (*p == '=') { eq = p; break; }
            if (*p == ':') {
                // ドライブレター (A:/...) を誤認しないよう、直前が英字1文字かつ先頭か空白直後ならスキップ
                if (p > s && isalpha((unsigned char)p[-1]) && (p - 1 == s || isspace((unsigned char)p[-2])) &&
                    (p[1] == '/' || p[1] == '\\')) {
                    continue;
                }
                col = p;
                break;
            }
        }

        if (eq && !col) {
            char kind = '=';
            char *val_start = eq + 1;
            if (*eq == ':' || *eq == '?' || *eq == '+') {
                kind = *eq;
                val_start = eq + 2;
            }
            *eq = '\0';
            char *vname = trim_inplace(s);
            char *vval = trim_inplace(val_start);
            if (kind == ':') {
                char *ev = expand_str(ctx, vval, NULL, 0);
                var_set(ctx, vname, ev, false);
                free(ev);
            } else if (kind == '?') {
                if (!var_find(ctx, vname)) var_set(ctx, vname, vval, false);
            } else if (kind == '+') {
                mk_var_t *ex = var_find(ctx, vname);
                if (ex) {
                    sb_t sb = {0};
                    sb_puts(&sb, ex->val);
                    if (ex->val[0] && vval[0]) sb_putc(&sb, ' ');
                    sb_puts(&sb, vval);
                    var_set(ctx, vname, sb.buf ? sb.buf : "", false);
                    free(sb.buf);
                } else {
                    var_set(ctx, vname, vval, false);
                }
            } else {
                var_set(ctx, vname, vval, false);
            }
            continue;
        }

        if (col) {
            *col = '\0';
            char *lhs_exp = expand_str(ctx, s, NULL, 0);
            char *rhs_exp = expand_str(ctx, col + 1, NULL, 0);

            // 依存リストを分解
            char *deps[MK_MAX_DEPS];
            int nd = 0;
            char *p = rhs_exp;
            while (*p && nd < MK_MAX_DEPS) {
                while (*p && isspace((unsigned char)*p)) p++;
                if (!*p) break;
                char *ws = p;
                while (*p && !isspace((unsigned char)*p)) p++;
                if (*p) *p++ = '\0';
                deps[nd++] = ws;
            }

            // ターゲットリストを分解
            p = lhs_exp;
            while (*p) {
                while (*p && isspace((unsigned char)*p)) p++;
                if (!*p) break;
                char *ts = p;
                while (*p && !isspace((unsigned char)*p)) p++;
                if (*p) *p++ = '\0';

                if (strcmp(ts, ".PHONY") == 0) {
                    for (int i = 0; i < nd && ctx->n_phonies < MK_MAX_PHONY; i++) {
                        ctx->phonies[ctx->n_phonies++] = xstrdup(deps[i]);
                    }
                    continue;
                }
                mk_rule_t *r = find_or_add_rule(ctx, ts);
                if (r) {
                    for (int i = 0; i < nd && r->n_deps < MK_MAX_DEPS; i++) {
                        r->deps[r->n_deps++] = xstrdup(deps[i]);
                    }
                    if (n_cur_rules < 16) cur_rules[n_cur_rules++] = r;
                }
            }
            free(lhs_exp);
            free(rhs_exp);
        }
    }

    fclose(fp);
    ctx->inc_depth--;
    return true;
}

// ---- コマンド実行 ----
#ifndef MAKE_HOST_TEST
static bool find_sgx_cmd(const char *cmd, char *out, size_t out_sz) {
    sgx_stat_t st;
    // 直接パス
    if (sgx->stat(cmd, &st) == 0 && !st.is_dir) {
        snprintf(out, out_sz, "%s", cmd);
        return true;
    }
    // 拡張子 .sgx 付き
    snprintf(out, out_sz, "%s.sgx", cmd);
    if (sgx->stat(out, &st) == 0 && !st.is_dir) return true;
    // S:/bin / S:/sbin / A:/bin（外部ストレージの bin）
    static const char *const dirs[] = {"S:/bin", "S:/sbin", "A:/bin", NULL};
    for (int i = 0; dirs[i]; i++) {
        snprintf(out, out_sz, "%s/%s.sgx", dirs[i], cmd);
        if (sgx->stat(out, &st) == 0 && !st.is_dir) return true;
        snprintf(out, out_sz, "%s/%s", dirs[i], cmd);
        if (sgx->stat(out, &st) == 0 && !st.is_dir) return true;
    }
    return false;
}

#define MK_MAX_ARGS 128u // 1 行の命令の引数の数
static int run_recipe_cmd(const mk_ctx_t *ctx, const char *cmdline) {
    // 簡易トークナイズ (空白区切り・単/二重引用符対応)
    char *copy = xstrdup(cmdline);
    const char *argv[MK_MAX_ARGS + 1u];
    int argc = 0;
    char *p = copy;
    while (*p && argc < (int)MK_MAX_ARGS) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char *dst = p;
        argv[argc++] = dst;
        while (*p && !isspace((unsigned char)*p)) {
            if (*p == '\'' || *p == '"') {
                char q = *p++;
                while (*p && *p != q) *dst++ = *p++;
                if (*p == q) p++;
            } else {
                *dst++ = *p++;
            }
        }
        if (*p) p++;
        *dst = '\0';
    }
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p) { // 黙って捨てず、誤りにする（2026-12-19）
        mk_errf("make: too many arguments (max %u)\n", MK_MAX_ARGS);
        free(copy);
        return 2;
    }
    if (argc == 0) { free(copy); return 0; }

    // 組み込み echo
    if (strcmp(argv[0], "echo") == 0) {
        for (int i = 1; i < argc; i++) {
            if (i > 1) mk_puts(" ");
            mk_puts(argv[i]);
        }
        mk_puts("\n");
        free(copy);
        return 0;
    }

    char prog[256];
    if (!find_sgx_cmd(argv[0], prog, sizeof(prog))) {
        mk_errf("make: %s: command not found\n", argv[0]);
        free(copy);
        return 127;
    }

    // サブタスクは実行ファイルの親ディレクトリ (S:/bin) が program_dir になるため、
    // 相対パス引数を make 自身の作業ディレクトリ基準の絶対パスへ解決して渡す。
    char base_dir[256] = "";
    const char *pdir = (sgx && sgx->program_dir) ? sgx->program_dir() : "";
    if (ctx->workdir[0]) {
        if ((isalpha((unsigned char)ctx->workdir[0]) && ctx->workdir[1] == ':') || ctx->workdir[0] == '/') {
            snprintf(base_dir, sizeof(base_dir), "%s", ctx->workdir);
        } else if (pdir && pdir[0]) {
            size_t pl = strlen(pdir);
            if (pdir[pl - 1] == '/' || pdir[pl - 1] == ':')
                snprintf(base_dir, sizeof(base_dir), "%s%s", pdir, ctx->workdir);
            else
                snprintf(base_dir, sizeof(base_dir), "%s/%s", pdir, ctx->workdir);
        } else {
            snprintf(base_dir, sizeof(base_dir), "%s", ctx->workdir);
        }
    } else if (pdir && pdir[0]) {
        snprintf(base_dir, sizeof(base_dir), "%s", pdir);
    }

    const char *spawn_argv[MK_MAX_ARGS];
    char *allocated[MK_MAX_ARGS];
    int n_alloc = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool is_abs = (a[0] == '/') || (isalpha((unsigned char)a[0]) && a[1] == ':');
        bool is_opt = (a[0] == '-');
        if (base_dir[0] && !is_abs && !is_opt && a[0] != '\0') {
            size_t bl = strlen(base_dir);
            size_t al = strlen(a);
            char *full = (char *)malloc(bl + al + 2);
            if (full) {
                if (base_dir[bl - 1] == '/' || base_dir[bl - 1] == ':')
                    snprintf(full, bl + al + 2, "%s%s", base_dir, a);
                else
                    snprintf(full, bl + al + 2, "%s/%s", base_dir, a);
                spawn_argv[i - 1] = full;
                allocated[n_alloc++] = full;
                continue;
            }
        }
        spawn_argv[i - 1] = a;
    }

    int id = sgx->spawn(prog, argc - 1, spawn_argv);
    for (int i = 0; i < n_alloc; i++) free(allocated[i]);
    free(copy);
    if (id < 0) {
        mk_errf("make: failed to spawn '%s'\n", prog);
        return 126;
    }
    int code = 0;
    // 最大 120 秒待ち（100ms 刻みで停止要求チェック）
    for (int iter = 0; iter < 1200; iter++) {
        if (sgx->stop_requested && sgx->stop_requested()) {
            sgx->program_stop(id);
            return 130;
        }
        if (sgx->program_wait(id, 100000u, &code) == 0) return code;
    }
    sgx->program_stop(id);
    mk_errf("make: command timed out\n");
    return 124;
}
#else
static int run_recipe_cmd(const mk_ctx_t *ctx, const char *cmdline) {
    char full[2560];
    if (ctx->workdir[0]) {
        snprintf(full, sizeof(full), "cd '%s' && %s", ctx->workdir, cmdline);
    } else {
        snprintf(full, sizeof(full), "%s", cmdline);
    }
    int st = system(full);
    if (st == -1) return 127;
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    return 1;
}
#endif

// ---- パターンルール照合 ----
static bool match_pattern(const char *pat, const char *str, char *stem_out, size_t stem_sz) {
    const char *pct = strchr(pat, '%');
    if (!pct) return false;
    size_t pre = (size_t)(pct - pat);
    size_t suf = strlen(pct + 1);
    size_t sl = strlen(str);
    if (sl < pre + suf) return false;
    if (memcmp(str, pat, pre) != 0) return false;
    if (memcmp(str + sl - suf, pct + 1, suf) != 0) return false;
    size_t stl = sl - pre - suf;
    if (stl >= stem_sz) stl = stem_sz - 1;
    memcpy(stem_out, str + pre, stl);
    stem_out[stl] = '\0';
    return true;
}

static char *subst_stem(const char *pat, const char *stem) {
    const char *pct = strchr(pat, '%');
    if (!pct) return xstrdup(pat);
    sb_t sb = {0};
    sb_add(&sb, pat, (size_t)(pct - pat));
    sb_puts(&sb, stem);
    sb_puts(&sb, pct + 1);
    return sb.buf ? sb.buf : xstrdup("");
}

// ---- ターゲットビルド再帰 ----
static int build_target(mk_ctx_t *ctx, const char *target) {
    // 循環依存チェック
    for (int i = 0; i < ctx->n_building; i++) {
        if (strcmp(ctx->building[i], target) == 0) {
            mk_errf("make: circular dependency on '%s'\n", target);
            return 1;
        }
    }
    if (ctx->n_building >= 32) return 1;
    ctx->building[ctx->n_building++] = target;

    // 1. 明示ルール検索
    mk_rule_t *rule = NULL;
    char stem[256] = "";
    for (int i = 0; i < ctx->n_rules; i++) {
        if (!ctx->rules[i].is_pattern && strcmp(ctx->rules[i].target, target) == 0) {
            rule = &ctx->rules[i];
            break;
        }
    }

    // 2. 明示ルールにレシピが無ければパターンルールも探索
    mk_rule_t *pat_rule = NULL;
    if (!rule || rule->n_cmds == 0) {
        for (int i = 0; i < ctx->n_rules; i++) {
            if (!ctx->rules[i].is_pattern) continue;
            if (match_pattern(ctx->rules[i].target, target, stem, sizeof(stem))) {
                // パターンルールの最初の依存ファイルが存在するか別ルールがあるか確認
                if (ctx->rules[i].n_deps > 0) {
                    char *d0 = subst_stem(ctx->rules[i].deps[0], stem);
                    uint64_t dummy = 0;
                    bool exists = file_mtime(ctx, d0, &dummy);
                    free(d0);
                    if (!exists) continue;
                }
                pat_rule = &ctx->rules[i];
                break;
            }
        }
    }

    uint64_t tgt_mtime = 0;
    bool tgt_exists = file_mtime(ctx, target, &tgt_mtime);
    bool phony = is_phony(ctx, target);

    if (!rule && !pat_rule) {
        ctx->n_building--;
        if (tgt_exists) return 0;
        mk_errf("make: *** No rule to make target '%s'.  Stop.\n", target);
        return 2;
    }

    // 依存リストを構築（明示 + パターン）
    char *all_deps[MK_MAX_DEPS];
    int n_all_deps = 0;
    if (rule) {
        for (int i = 0; i < rule->n_deps && n_all_deps < MK_MAX_DEPS; i++)
            all_deps[n_all_deps++] = xstrdup(rule->deps[i]);
    }
    if (pat_rule) {
        for (int i = 0; i < pat_rule->n_deps && n_all_deps < MK_MAX_DEPS; i++)
            all_deps[n_all_deps++] = subst_stem(pat_rule->deps[i], stem);
    }

    // 依存を先にビルド
    bool need_build = phony || !tgt_exists || ctx->opt_always_make;
    int dep_err = 0;
    for (int i = 0; i < n_all_deps; i++) {
        int rc = build_target(ctx, all_deps[i]);
        if (rc != 0) {
            dep_err = rc;
            if (!ctx->opt_keep_going) break;
        }
        if (!need_build) {
            uint64_t dm = 0;
            if (!file_mtime(ctx, all_deps[i], &dm) || dm > tgt_mtime) {
                need_build = true;
            }
        }
    }

    if (dep_err != 0) {
        for (int i = 0; i < n_all_deps; i++) free(all_deps[i]);
        ctx->n_building--;
        return dep_err;
    }

    mk_rule_t *exec_rule = (rule && rule->n_cmds > 0) ? rule : pat_rule;
    int rc = 0;
    if (need_build && exec_rule && exec_rule->n_cmds > 0) {
        // 自動変数を構築 ($^ は重複除去、$+ はそのまま)
        sb_t sb_caret = {0}, sb_plus = {0};
        for (int i = 0; i < n_all_deps; i++) {
            if (i > 0) sb_putc(&sb_plus, ' ');
            sb_puts(&sb_plus, all_deps[i]);
            bool dup = false;
            for (int j = 0; j < i; j++) {
                if (strcmp(all_deps[j], all_deps[i]) == 0) { dup = true; break; }
            }
            if (!dup) {
                if (sb_caret.len > 0) sb_putc(&sb_caret, ' ');
                sb_puts(&sb_caret, all_deps[i]);
            }
        }
        auto_vars_t av = {
            .at = target,
            .lt = (n_all_deps > 0) ? all_deps[0] : "",
            .caret = sb_caret.buf ? sb_caret.buf : "",
            .plus = sb_plus.buf ? sb_plus.buf : "",
            .star = stem
        };

        for (int i = 0; i < exec_rule->n_cmds; i++) {
            char *cmd = expand_str(ctx, exec_rule->cmds[i], &av, 0);
            const char *p = cmd;
            bool quiet = ctx->opt_silent;
            bool ignore_err = false;
            bool force_exec = false;
            while (*p == '@' || *p == '-' || *p == '+' || isspace((unsigned char)*p)) {
                if (*p == '@') quiet = true;
                else if (*p == '-') ignore_err = true;
                else if (*p == '+') force_exec = true;
                p++;
            }
            if (*p != '\0') {
                if (!quiet || ctx->opt_dry_run) {
                    mk_puts(p);
                    mk_puts("\n");
                }
                if (!ctx->opt_dry_run || force_exec) {
                    int crc = run_recipe_cmd(ctx, p);
                    if (crc != 0 && !ignore_err) {
                        mk_errf("make: *** [%s] Error %d\n", target, crc);
                        free(cmd);
                        rc = 2;
                        break;
                    }
                }
            }
            free(cmd);
        }
        free(sb_caret.buf);
        free(sb_plus.buf);
    }

    for (int i = 0; i < n_all_deps; i++) free(all_deps[i]);
    ctx->n_building--;
    return rc;
}

static void free_ctx(mk_ctx_t *ctx) {
    for (int i = 0; i < ctx->n_vars; i++) {
        free(ctx->vars[i].name);
        free(ctx->vars[i].val);
    }
    for (int i = 0; i < ctx->n_rules; i++) {
        free(ctx->rules[i].target);
        for (int j = 0; j < ctx->rules[i].n_deps; j++) free(ctx->rules[i].deps[j]);
        for (int j = 0; j < ctx->rules[i].n_cmds; j++) free(ctx->rules[i].cmds[j]);
    }
    for (int i = 0; i < ctx->n_phonies; i++) free(ctx->phonies[i]);
    free(ctx->default_target);
}

static int make_main_impl(int argc, char **argv) {
    mk_ctx_t *ctx = (mk_ctx_t *)calloc(1, sizeof(mk_ctx_t));
    if (!ctx) return 2;

    var_set(ctx, "CC", "sgcc", false);
    var_set(ctx, "MAKE", "make", false);

    const char *makefile = NULL;
    const char *targets[32];
    int n_targets = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!a) continue;
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            mk_puts("Usage: make [OPTIONS] [VAR=VAL ...] [TARGET ...]\n"
                    "  -f FILE    Read FILE as a makefile\n"
                    "  -C DIR     Change working directory to DIR\n"
                    "  -n         Dry run (print commands without executing)\n"
                    "  -s         Silent (do not echo commands)\n"
                    "  -k         Keep going when some targets fail\n"
                    "  -B         Unconditionally make all targets\n");
            free_ctx(ctx);
            free(ctx);
            return 0;
        }
        if (strcmp(a, "-f") == 0 && i + 1 < argc) {
            makefile = argv[++i];
        } else if (strcmp(a, "-C") == 0 && i + 1 < argc) {
            snprintf(ctx->workdir, sizeof(ctx->workdir), "%s", argv[++i]);
        } else if (strcmp(a, "-n") == 0) {
            ctx->opt_dry_run = true;
        } else if (strcmp(a, "-s") == 0) {
            ctx->opt_silent = true;
        } else if (strcmp(a, "-k") == 0) {
            ctx->opt_keep_going = true;
        } else if (strcmp(a, "-B") == 0) {
            ctx->opt_always_make = true;
        } else if (strchr(a, '=') != NULL && a[0] != '-') {
            const char *eq = strchr(a, '=');
            char *nm = xstrndup(a, (size_t)(eq - a));
            var_set(ctx, nm, eq + 1, true);
            free(nm);
        } else if (a[0] == '-') {
            mk_errf("make: unknown option '%s'\n", a);
            free_ctx(ctx);
            free(ctx);
            return 2;
        } else if (n_targets < 32) {
            targets[n_targets++] = a;
        }
    }

    bool loaded = false;
    if (makefile) {
        loaded = parse_makefile(ctx, makefile);
        if (!loaded) {
            mk_errf("make: %s: No such file or directory\n", makefile);
            free_ctx(ctx);
            free(ctx);
            return 2;
        }
    } else {
        static const char *const defaults[] = {"GNUmakefile", "makefile", "Makefile", NULL};
        for (int i = 0; defaults[i]; i++) {
            if (parse_makefile(ctx, defaults[i])) { loaded = true; break; }
        }
        if (!loaded) {
            mk_errf("make: *** No targets specified and no makefile found.  Stop.\n");
            free_ctx(ctx);
            free(ctx);
            return 2;
        }
    }

    int rc = 0;
    if (n_targets == 0) {
        if (!ctx->default_target) {
            mk_errf("make: *** No targets.  Stop.\n");
            rc = 2;
        } else {
            rc = build_target(ctx, ctx->default_target);
        }
    } else {
        for (int i = 0; i < n_targets; i++) {
            int r = build_target(ctx, targets[i]);
            if (r != 0) {
                rc = r;
                if (!ctx->opt_keep_going) break;
            }
        }
    }

    free_ctx(ctx);
    free(ctx);
    return rc;
}

#ifndef MAKE_HOST_TEST
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return make_main_impl(argc, argv);
}
#else
int main(int argc, char **argv) {
    return make_main_impl(argc, argv);
}
#endif
