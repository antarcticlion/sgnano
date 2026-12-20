// bat.c — シンタックスハイライト & 内蔵ページャ付き cat (MIT License)
// 2026-12-14
//   対応言語: C/C++, Python, Ruby, SG BASIC, Shell (sh/csh), JSON, Markdown, CMake/Makefile, INI/CFG
//   オプション: -n/--number, -p/--plain (-pp), -l/--language, -r/--line-range M:N,
//               --paging=auto|always|never, --color=auto|always|never, -h/--help
//   出力が端末かつ 1 画面を超える場合は sgcurses による内蔵ページャで閲覧可能。

#include <curses.h>
#ifndef BAT_HOST_TEST
#include <sgx_api.h>
extern const sgx_api_t *sgx;
#endif
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- 端末出力ラッパ（実機は sgx->term_write / term_write_err、ホストは stdout / stderr）----
static char g_obuf[1024];
static size_t g_olen = 0;

static void bat_flush(void) {
    if (g_olen == 0) return;
#ifndef BAT_HOST_TEST
    if (sgx && sgx->term_write) sgx->term_write(g_obuf, (uint32_t)g_olen);
#else
    fwrite(g_obuf, 1, g_olen, stdout);
    fflush(stdout);
#endif
    g_olen = 0;
}

static void bat_write(const char *s, size_t n) {
    while (n > 0) {
        size_t space = sizeof(g_obuf) - g_olen;
        size_t chunk = (n < space) ? n : space;
        memcpy(g_obuf + g_olen, s, chunk);
        g_olen += chunk;
        s += chunk;
        n -= chunk;
        if (g_olen == sizeof(g_obuf)) bat_flush();
    }
}

static void bat_puts(const char *s) {
    if (s) bat_write(s, strlen(s));
}

static void bat_putc(char c) {
    bat_write(&c, 1);
}

static void bat_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void bat_printf(const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t len = ((size_t)n < sizeof(tmp)) ? (size_t)n : (sizeof(tmp) - 1);
        bat_write(tmp, len);
    }
}

static void bat_errf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void bat_errf(const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = ((size_t)n < sizeof(tmp)) ? (size_t)n : (sizeof(tmp) - 1);
#ifndef BAT_HOST_TEST
    if (sgx && sgx->term_write_err) sgx->term_write_err(tmp, (uint32_t)len);
    else if (sgx && sgx->term_write) sgx->term_write(tmp, (uint32_t)len);
#else
    fwrite(tmp, 1, len, stderr);
#endif
}

#define BAT_MAX_FILE (2u * 1024u * 1024u)

enum {
    LANG_PLAIN = 0,
    LANG_C,
    LANG_PYTHON,
    LANG_RUBY,
    LANG_BASIC,
    LANG_SHELL,
    LANG_JSON,
    LANG_MARKDOWN,
    LANG_MAKE,
    LANG_INI
};

enum {
    TOK_PLAIN = 0,
    TOK_KEYWORD,
    TOK_TYPE,
    TOK_STRING,
    TOK_NUMBER,
    TOK_COMMENT,
    TOK_PREPROC,
    TOK_KEY
};

enum {
    PAGING_AUTO = 0,
    PAGING_ALWAYS,
    PAGING_NEVER
};

enum {
    COLOR_AUTO = 0,
    COLOR_ALWAYS,
    COLOR_NEVER
};

enum {
    ML_NONE = 0,
    ML_C_COMMENT,
    ML_PY_DQ3,
    ML_PY_SQ3
};

static const char *lang_name(int lang) {
    switch (lang) {
    case LANG_C:        return "C/C++";
    case LANG_PYTHON:   return "Python";
    case LANG_RUBY:     return "Ruby";
    case LANG_BASIC:    return "BASIC";
    case LANG_SHELL:    return "Shell";
    case LANG_JSON:     return "JSON";
    case LANG_MARKDOWN: return "Markdown";
    case LANG_MAKE:     return "Make/CMake";
    case LANG_INI:      return "INI/CFG";
    default:            return "Plain Text";
    }
}

static int ci_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static int parse_lang(const char *s) {
    if (!s) return LANG_PLAIN;
    if (ci_eq(s, "c") || ci_eq(s, "h") || ci_eq(s, "cpp") || ci_eq(s, "cxx") ||
        ci_eq(s, "cc") || ci_eq(s, "hpp") || ci_eq(s, "c++")) return LANG_C;
    if (ci_eq(s, "py") || ci_eq(s, "python")) return LANG_PYTHON;
    if (ci_eq(s, "rb") || ci_eq(s, "ruby")) return LANG_RUBY;
    if (ci_eq(s, "bas") || ci_eq(s, "basic") || ci_eq(s, "sgb")) return LANG_BASIC;
    if (ci_eq(s, "sh") || ci_eq(s, "bash") || ci_eq(s, "csh") || ci_eq(s, "shell") || ci_eq(s, "sgsh")) return LANG_SHELL;
    if (ci_eq(s, "json")) return LANG_JSON;
    if (ci_eq(s, "md") || ci_eq(s, "markdown")) return LANG_MARKDOWN;
    if (ci_eq(s, "make") || ci_eq(s, "makefile") || ci_eq(s, "cmake") || ci_eq(s, "mk")) return LANG_MAKE;
    if (ci_eq(s, "ini") || ci_eq(s, "cfg") || ci_eq(s, "conf") || ci_eq(s, "toml")) return LANG_INI;
    return LANG_PLAIN;
}

static int detect_lang(const char *path) {
    if (!path) return LANG_PLAIN;
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/' || *p == '\\' || *p == ':') base = p + 1;
    }
    if (ci_eq(base, "Makefile") || ci_eq(base, "CMakeLists.txt")) return LANG_MAKE;
    const char *dot = strrchr(base, '.');
    if (!dot || dot[1] == '\0') return LANG_PLAIN;
    return parse_lang(dot + 1);
}

static bool word_in_list(const char *w, size_t len, const char *const *list, bool ci) {
    for (int i = 0; list[i]; i++) {
        const char *k = list[i];
        size_t kl = strlen(k);
        if (kl != len) continue;
        bool match = true;
        for (size_t j = 0; j < len; j++) {
            unsigned char ca = (unsigned char)w[j];
            unsigned char cb = (unsigned char)k[j];
            if (ci) { ca = (unsigned char)tolower(ca); cb = (unsigned char)tolower(cb); }
            if (ca != cb) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

static const char *const k_c_kw[] = {
    "auto","break","case","const","continue","default","do","else","enum","extern",
    "for","goto","if","inline","register","restrict","return","sizeof","static","struct",
    "switch","typedef","union","volatile","while","class","namespace","template","typename",
    "public","private","protected","virtual","override","new","delete","this","true","false","nullptr","NULL", NULL
};
static const char *const k_c_type[] = {
    "void","char","short","int","long","float","double","signed","unsigned","bool","size_t",
    "ssize_t","ptrdiff_t","int8_t","int16_t","int32_t","int64_t","uint8_t","uint16_t","uint32_t","uint64_t","FILE", NULL
};
static const char *const k_py_kw[] = {
    "False","None","True","and","as","assert","async","await","break","class","continue",
    "def","del","elif","else","except","finally","for","from","global","if","import",
    "in","is","lambda","nonlocal","not","or","pass","raise","return","try","while","with","yield", NULL
};
static const char *const k_rb_kw[] = {
    "BEGIN","END","alias","and","begin","break","case","class","def","defined?","do","else",
    "elsif","end","ensure","false","for","if","in","module","next","nil","not","or","redo",
    "rescue","retry","return","self","super","then","true","undef","unless","until","when","while","yield","require", NULL
};
static const char *const k_bas_kw[] = {
    "AND","AS","CALL","CASE","CLOSE","CLS","COLOR","DATA","DEF","DIM","DO","ELSE","ELSEIF",
    "END","EXIT","FOR","FUNCTION","GOSUB","GOTO","IF","INPUT","LET","LINE","LOOP","MOD",
    "NEXT","NOT","ON","OPEN","OR","PRINT","READ","REM","RESTORE","RETURN","SELECT","STEP",
    "STOP","SUB","SYSTEM","THEN","TO","UNTIL","WEND","WHILE", NULL
};
static const char *const k_sh_kw[] = {
    "if","then","else","elif","fi","endif","case","esac","switch","endsw","breaksw","default",
    "for","foreach","while","until","do","done","end","in","function","return","exit","break",
    "continue","set","setenv","unset","export","local","alias","source","shift","goto", NULL
};

static bool is_id_start(unsigned char c) { return isalpha(c) || c == '_'; }
static bool is_id_cont(unsigned char c)  { return isalnum(c) || c == '_'; }

// 1 行のトークン種別を tok[0..len-1] へ書き込む。戻り値は次行へ引き継ぐ複数行状態。
static uint8_t highlight_line(int lang, const char *s, size_t len, uint8_t state, uint8_t *tok) {
    memset(tok, TOK_PLAIN, len);
    if (lang == LANG_PLAIN || len == 0) return ML_NONE;

    // 行全体系: Markdown / INI / Make
    if (lang == LANG_MARKDOWN) {
        size_t i = 0;
        while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i < len && s[i] == '#') {
            memset(tok + i, TOK_KEY, len - i);
            return ML_NONE;
        }
        if (i < len && (s[i] == '>' || s[i] == '-' || s[i] == '*')) {
            tok[i] = TOK_KEYWORD;
        }
        // インラインコード `...`
        for (size_t j = 0; j < len; j++) {
            if (s[j] == '`') {
                tok[j++] = TOK_STRING;
                while (j < len && s[j] != '`') tok[j++] = TOK_STRING;
                if (j < len) tok[j] = TOK_STRING;
            }
        }
        return ML_NONE;
    }

    if (lang == LANG_INI) {
        size_t i = 0;
        while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i < len && (s[i] == '#' || s[i] == ';')) {
            memset(tok + i, TOK_COMMENT, len - i);
            return ML_NONE;
        }
        if (i < len && s[i] == '[') {
            memset(tok + i, TOK_KEY, len - i);
            return ML_NONE;
        }
        size_t eq = i;
        while (eq < len && s[eq] != '=') eq++;
        if (eq < len && s[eq] == '=') {
            memset(tok + i, TOK_KEY, eq - i);
            for (size_t j = eq + 1; j < len; j++) {
                if (s[j] == '#' || s[j] == ';') {
                    memset(tok + j, TOK_COMMENT, len - j);
                    break;
                }
                tok[j] = TOK_STRING;
            }
        }
        return ML_NONE;
    }

    size_t i = 0;
    // 前行からの複数行継続
    if (state == ML_C_COMMENT) {
        while (i < len) {
            tok[i] = TOK_COMMENT;
            if (i + 1 < len && s[i] == '*' && s[i + 1] == '/') {
                tok[i + 1] = TOK_COMMENT;
                i += 2;
                state = ML_NONE;
                break;
            }
            i++;
        }
        if (state != ML_NONE) return state;
    } else if (state == ML_PY_DQ3 || state == ML_PY_SQ3) {
        char q = (state == ML_PY_DQ3) ? '"' : '\'';
        while (i < len) {
            tok[i] = TOK_STRING;
            if (i + 2 < len && s[i] == q && s[i + 1] == q && s[i + 2] == q) {
                tok[i + 1] = TOK_STRING;
                tok[i + 2] = TOK_STRING;
                i += 3;
                state = ML_NONE;
                break;
            }
            i++;
        }
        if (state != ML_NONE) return state;
    }

    // C プリプロセッサ行
    if (lang == LANG_C && i == 0) {
        size_t p = 0;
        while (p < len && (s[p] == ' ' || s[p] == '\t')) p++;
        if (p < len && s[p] == '#') {
            memset(tok + p, TOK_PREPROC, len - p);
            return ML_NONE;
        }
    }

    while (i < len) {
        unsigned char c = (unsigned char)s[i];

        // コメント
        if (lang == LANG_C && c == '/' && i + 1 < len && s[i + 1] == '/') {
            memset(tok + i, TOK_COMMENT, len - i);
            break;
        }
        if (lang == LANG_C && c == '/' && i + 1 < len && s[i + 1] == '*') {
            tok[i] = TOK_COMMENT; tok[i + 1] = TOK_COMMENT;
            i += 2;
            state = ML_C_COMMENT;
            while (i < len) {
                tok[i] = TOK_COMMENT;
                if (i + 1 < len && s[i] == '*' && s[i + 1] == '/') {
                    tok[i + 1] = TOK_COMMENT;
                    i += 2;
                    state = ML_NONE;
                    break;
                }
                i++;
            }
            continue;
        }
        if ((lang == LANG_PYTHON || lang == LANG_RUBY || lang == LANG_SHELL || lang == LANG_MAKE) && c == '#') {
            memset(tok + i, TOK_COMMENT, len - i);
            break;
        }
        if (lang == LANG_BASIC && c == '\'') {
            memset(tok + i, TOK_COMMENT, len - i);
            break;
        }

        // Python 三重クォート
        if (lang == LANG_PYTHON && (c == '"' || c == '\'') &&
            i + 2 < len && s[i + 1] == (char)c && s[i + 2] == (char)c) {
            uint8_t st = (c == '"') ? ML_PY_DQ3 : ML_PY_SQ3;
            tok[i] = TOK_STRING; tok[i + 1] = TOK_STRING; tok[i + 2] = TOK_STRING;
            i += 3;
            state = st;
            while (i < len) {
                tok[i] = TOK_STRING;
                if (i + 2 < len && s[i] == (char)c && s[i + 1] == (char)c && s[i + 2] == (char)c) {
                    tok[i + 1] = TOK_STRING; tok[i + 2] = TOK_STRING;
                    i += 3;
                    state = ML_NONE;
                    break;
                }
                i++;
            }
            continue;
        }

        // 文字列リテラル
        if (c == '"' || (c == '\'' && lang != LANG_BASIC)) {
            char q = (char)c;
            size_t start = i;
            tok[i++] = TOK_STRING;
            while (i < len) {
                tok[i] = TOK_STRING;
                if (s[i] == '\\' && i + 1 < len) {
                    tok[i + 1] = TOK_STRING;
                    i += 2;
                    continue;
                }
                if (s[i] == q) { i++; break; }
                i++;
            }
            // JSON のキー ("key":)
            if (lang == LANG_JSON && q == '"') {
                size_t k = i;
                while (k < len && (s[k] == ' ' || s[k] == '\t')) k++;
                if (k < len && s[k] == ':') {
                    memset(tok + start, TOK_KEY, i - start);
                }
            }
            continue;
        }

        // シェル/Make 変数 ($VAR / ${VAR})
        if ((lang == LANG_SHELL || lang == LANG_MAKE) && c == '$') {
            tok[i++] = TOK_KEY;
            if (i < len && (s[i] == '{' || s[i] == '(')) {
                char close = (s[i] == '{') ? '}' : ')';
                tok[i++] = TOK_KEY;
                while (i < len && s[i] != close) tok[i++] = TOK_KEY;
                if (i < len) tok[i++] = TOK_KEY;
            } else {
                while (i < len && is_id_cont((unsigned char)s[i])) tok[i++] = TOK_KEY;
            }
            continue;
        }

        // 数値
        if (isdigit(c) && (i == 0 || !is_id_cont((unsigned char)s[i - 1]))) {
            tok[i++] = TOK_NUMBER;
            while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '.' || s[i] == '_')) {
                tok[i++] = TOK_NUMBER;
            }
            continue;
        }

        // 識別子・キーワード
        if (is_id_start(c)) {
            size_t start = i;
            while (i < len && is_id_cont((unsigned char)s[i])) i++;
            size_t wl = i - start;
            uint8_t cls = TOK_PLAIN;
            if (lang == LANG_C) {
                if (word_in_list(s + start, wl, k_c_kw, false)) cls = TOK_KEYWORD;
                else if (word_in_list(s + start, wl, k_c_type, false)) cls = TOK_TYPE;
            } else if (lang == LANG_PYTHON) {
                if (word_in_list(s + start, wl, k_py_kw, false)) cls = TOK_KEYWORD;
            } else if (lang == LANG_RUBY) {
                if (word_in_list(s + start, wl, k_rb_kw, false)) cls = TOK_KEYWORD;
            } else if (lang == LANG_BASIC) {
                if (wl == 3 && ci_eq("REM", "REM") &&
                    tolower((unsigned char)s[start]) == 'r' &&
                    tolower((unsigned char)s[start + 1]) == 'e' &&
                    tolower((unsigned char)s[start + 2]) == 'm') {
                    memset(tok + start, TOK_COMMENT, len - start);
                    break;
                }
                if (word_in_list(s + start, wl, k_bas_kw, true)) cls = TOK_KEYWORD;
            } else if (lang == LANG_SHELL) {
                if (word_in_list(s + start, wl, k_sh_kw, false)) cls = TOK_KEYWORD;
            } else if (lang == LANG_JSON) {
                if ((wl == 4 && memcmp(s + start, "true", 4) == 0) ||
                    (wl == 5 && memcmp(s + start, "false", 5) == 0) ||
                    (wl == 4 && memcmp(s + start, "null", 4) == 0)) {
                    cls = TOK_KEYWORD;
                }
            } else if (lang == LANG_MAKE) {
                if (i < len && s[i] == '(') cls = TOK_KEYWORD;
            }
            if (cls != TOK_PLAIN) memset(tok + start, cls, wl);
            continue;
        }

        i++;
    }
    return state;
}

static const char *tok_ansi(uint8_t t) {
    switch (t) {
    case TOK_KEYWORD: return "\x1b[1;35m";
    case TOK_TYPE:    return "\x1b[1;36m";
    case TOK_STRING:  return "\x1b[32m";
    case TOK_NUMBER:  return "\x1b[33m";
    case TOK_COMMENT: return "\x1b[90m";
    case TOK_PREPROC: return "\x1b[31m";
    case TOK_KEY:     return "\x1b[1;33m";
    default:          return "\x1b[0m";
    }
}

static attr_t tok_curses_attr(uint8_t t) {
    switch (t) {
    case TOK_KEYWORD: return COLOR_PAIR(1) | A_BOLD; // Magenta
    case TOK_TYPE:    return COLOR_PAIR(2) | A_BOLD; // Cyan
    case TOK_STRING:  return COLOR_PAIR(3);          // Green
    case TOK_NUMBER:  return COLOR_PAIR(4);          // Yellow
    case TOK_COMMENT: return COLOR_PAIR(5);          // Blue/Dim
    case TOK_PREPROC: return COLOR_PAIR(6) | A_BOLD; // Red
    case TOK_KEY:     return COLOR_PAIR(4) | A_BOLD; // Bright Yellow
    default:          return A_NORMAL;
    }
}

typedef struct {
    const char *ptr;
    size_t len;
    uint32_t lineno;
    uint8_t start_state;
} bat_line_t;

static char *read_all_stream(FILE *fp, bool is_stdin, size_t *out_len) {
    size_t cap = 4096;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    for (;;) {
        if (len + 4096 > cap) {
            if (cap >= BAT_MAX_FILE) break;
            size_t ncap = cap * 2;
            if (ncap > BAT_MAX_FILE) ncap = BAT_MAX_FILE;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
            cap = ncap;
        }
#ifndef BAT_HOST_TEST
        if (is_stdin) {
            int got = (sgx && sgx->stdin_read)
                          ? sgx->stdin_read(buf + len, (uint32_t)(cap - len - 1))
                          : -1;
            if (got <= 0) break;
            len += (size_t)got;
            continue;
        }
#else
        (void)is_stdin;
#endif
        size_t got = fread(buf + len, 1, cap - len - 1, fp);
        len += got;
        if (got == 0) break;
    }
    buf[len] = '\0';
    *out_len = len;
    return buf;
}

static bat_line_t *split_lines(const char *buf, size_t len, int lang, size_t *out_n) {
    size_t cap = 256, n = 0;
    bat_line_t *arr = (bat_line_t *)malloc(cap * sizeof(bat_line_t));
    if (!arr) return NULL;

    uint8_t state = ML_NONE;
    uint8_t *tmp_tok = (uint8_t *)malloc(4096);
    size_t tmp_cap = 4096;
    if (!tmp_tok) { free(arr); return NULL; }

    size_t pos = 0;
    uint32_t lno = 1;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        size_t llen = pos - start;
        if (llen > 0 && buf[start + llen - 1] == '\r') llen--;
        if (pos < len && buf[pos] == '\n') pos++;

        if (n >= cap) {
            cap *= 2;
            bat_line_t *na = (bat_line_t *)realloc(arr, cap * sizeof(bat_line_t));
            if (!na) { free(tmp_tok); free(arr); return NULL; }
            arr = na;
        }
        arr[n].ptr = buf + start;
        arr[n].len = llen;
        arr[n].lineno = lno++;
        arr[n].start_state = state;

        if (llen > tmp_cap) {
            uint8_t *nt = (uint8_t *)realloc(tmp_tok, llen);
            if (nt) { tmp_tok = nt; tmp_cap = llen; }
        }
        if (llen <= tmp_cap) {
            state = highlight_line(lang, arr[n].ptr, llen, state, tmp_tok);
        }
        n++;
    }
    free(tmp_tok);
    *out_n = n;
    return arr;
}

static void print_stream_bat(const char *label, int lang,
                             const bat_line_t *lines, size_t n_lines,
                             uint32_t range_from, uint32_t range_to,
                             bool show_header, bool show_lineno, bool use_color) {
    if (show_header) {
        if (use_color) bat_puts("\x1b[36m");
        bat_puts("-------+------------------------------------------------------------------------\n");
        if (use_color) bat_puts("\x1b[0m");
        bat_printf("       | %s%s%s  (%s, %u lines)\n",
                   use_color ? "\x1b[1;36m" : "", label, use_color ? "\x1b[0m" : "",
                   lang_name(lang), (unsigned)n_lines);
        if (use_color) bat_puts("\x1b[36m");
        bat_puts("-------+------------------------------------------------------------------------\n");
        if (use_color) bat_puts("\x1b[0m");
    }

    uint8_t *tok = NULL;
    size_t tok_cap = 0;

    for (size_t i = 0; i < n_lines; i++) {
        uint32_t lno = lines[i].lineno;
        if (range_from > 0 && lno < range_from) continue;
        if (range_to > 0 && lno > range_to) break;

        if (show_lineno) {
            if (use_color) bat_puts("\x1b[36m");
            bat_printf("%6u | ", (unsigned)lno);
            if (use_color) bat_puts("\x1b[0m");
        }

        size_t llen = lines[i].len;
        if (use_color && lang != LANG_PLAIN && llen > 0) {
            if (llen > tok_cap) {
                uint8_t *nt = (uint8_t *)realloc(tok, llen);
                if (!nt) { bat_write(lines[i].ptr, llen); bat_putc('\n'); continue; }
                tok = nt; tok_cap = llen;
            }
            highlight_line(lang, lines[i].ptr, llen, lines[i].start_state, tok);
            uint8_t cur = TOK_PLAIN;
            for (size_t j = 0; j < llen; j++) {
                if (tok[j] != cur) {
                    bat_puts(tok_ansi(tok[j]));
                    cur = tok[j];
                }
                bat_putc(lines[i].ptr[j]);
            }
            if (cur != TOK_PLAIN) bat_puts("\x1b[0m");
        } else {
            bat_write(lines[i].ptr, llen);
        }
        bat_putc('\n');
    }

    if (show_header) {
        if (use_color) bat_puts("\x1b[36m");
        bat_puts("-------+------------------------------------------------------------------------\n");
        if (use_color) bat_puts("\x1b[0m");
    }
    free(tok);
    bat_flush();
}

static void run_pager(const char *label, int lang,
                      const bat_line_t *lines, size_t n_lines,
                      uint32_t range_from, uint32_t range_to,
                      bool show_lineno, bool use_color) {
    // 範囲で絞り込んだインデックス配列を作成
    size_t *vis = (size_t *)malloc((n_lines ? n_lines : 1) * sizeof(size_t));
    if (!vis) return;
    size_t n_vis = 0;
    for (size_t i = 0; i < n_lines; i++) {
        uint32_t lno = lines[i].lineno;
        if (range_from > 0 && lno < range_from) continue;
        if (range_to > 0 && lno > range_to) break;
        vis[n_vis++] = i;
    }

    if (!initscr()) { free(vis); return; }
    cbreak();
    noecho();
    keypad(stdscr, true);
    curs_set(0);
    mousemask(ALL_MOUSE_EVENTS, NULL);
    sg_pad_enable(true);

    if (has_colors()) {
        start_color();
        init_pair(1, COLOR_MAGENTA, COLOR_BLACK);
        init_pair(2, COLOR_CYAN, COLOR_BLACK);
        init_pair(3, COLOR_GREEN, COLOR_BLACK);
        init_pair(4, COLOR_YELLOW, COLOR_BLACK);
        init_pair(5, COLOR_CYAN, COLOR_BLACK);
        init_pair(6, COLOR_RED, COLOR_BLACK);
        init_pair(7, COLOR_WHITE, COLOR_BLUE);
    }

    int body_h = LINES - 2;
    if (body_h < 1) body_h = 1;
    int top = 0;
    int xoff = 0;

    uint8_t *tok = NULL;
    size_t tok_cap = 0;

    for (;;) {
        werase(stdscr);
        // ヘッダ
        attrset(COLOR_PAIR(7) | A_BOLD);
        mvhline(0, 0, ' ', COLS);
        mvprintw(0, 1, "bat: %s  [%s]  %u lines", label, lang_name(lang), (unsigned)n_vis);
        attrset(A_NORMAL);

        int gutter_w = show_lineno ? 8 : 0;
        int text_w = COLS - gutter_w;
        if (text_w < 1) text_w = 1;

        for (int r = 0; r < body_h; r++) {
            int vi = top + r;
            if (vi >= (int)n_vis) {
                attrset(COLOR_PAIR(5));
                mvaddch(1 + r, 0, '~');
                attrset(A_NORMAL);
                continue;
            }
            const bat_line_t *ln = &lines[vis[vi]];
            if (show_lineno) {
                attrset(COLOR_PAIR(5));
                mvprintw(1 + r, 0, "%6u| ", (unsigned)ln->lineno);
                attrset(A_NORMAL);
            } else {
                move(1 + r, 0);
            }

            if (use_color && lang != LANG_PLAIN && ln->len > 0) {
                if (ln->len > tok_cap) {
                    uint8_t *nt = (uint8_t *)realloc(tok, ln->len);
                    if (nt) { tok = nt; tok_cap = ln->len; }
                }
                if (ln->len <= tok_cap) {
                    highlight_line(lang, ln->ptr, ln->len, ln->start_state, tok);
                }
            }

            int col = 0;
            for (size_t j = (size_t)xoff; j < ln->len && col < text_w; j++) {
                unsigned char c = (unsigned char)ln->ptr[j];
                if (c == '\t') {
                    int sp = 4 - (col % 4);
                    attrset(A_NORMAL);
                    for (int k = 0; k < sp && col < text_w; k++, col++) addch(' ');
                    continue;
                }
                if (use_color && lang != LANG_PLAIN && ln->len <= tok_cap) {
                    attrset(tok_curses_attr(tok[j]));
                } else {
                    attrset(A_NORMAL);
                }
                if (c >= 0x80u) {
                    // UTF-8 1 文字分まとめて出力
                    size_t ulen = 1;
                    if ((c & 0xE0u) == 0xC0u) ulen = 2;
                    else if ((c & 0xF0u) == 0xE0u) ulen = 3;
                    else if ((c & 0xF8u) == 0xF0u) ulen = 4;
                    if (j + ulen > ln->len) ulen = ln->len - j;
                    addnstr(ln->ptr + j, (int)ulen);
                    j += ulen - 1;
                    col += 2;
                } else if (c >= 32 && c < 127) {
                    addch(c);
                    col++;
                } else {
                    addch('.');
                    col++;
                }
            }
            attrset(A_NORMAL);
        }

        // フッタ
        int pct = (n_vis == 0u || n_vis <= (size_t)body_h) ? 100
                  : (int)(((top + body_h) * 100) / (int)n_vis);
        if (pct > 100) pct = 100;
        attrset(COLOR_PAIR(7) | A_REVERSE);
        mvhline(LINES - 1, 0, ' ', COLS);
        mvprintw(LINES - 1, 1, "Line %d-%d/%u (%d%%)  [j/k/Up/Dn]Scroll [Space/PgDn]Page [g/G]Top/End [q]Quit",
                 n_vis ? (top + 1) : 0,
                 (top + body_h < (int)n_vis) ? (top + body_h) : (int)n_vis,
                 (unsigned)n_vis, pct);
        attrset(A_NORMAL);
        refresh();

        int ch = getch();
        if (ch == ERR || ch == 'q' || ch == 'Q' || ch == 27 || ch == KEY_PAD_B) break;
        int max_top = (int)n_vis - body_h;
        if (max_top < 0) max_top = 0;

        if (ch == 'j' || ch == KEY_DOWN || ch == '\n' || ch == KEY_PAD_DOWN) {
            if (top < max_top) top++;
        } else if (ch == 'k' || ch == KEY_UP || ch == KEY_PAD_UP) {
            if (top > 0) top--;
        } else if (ch == ' ' || ch == KEY_NPAGE || ch == 'f' || ch == KEY_PAD_R) {
            top += body_h;
            if (top > max_top) top = max_top;
        } else if (ch == 'b' || ch == KEY_PPAGE || ch == KEY_PAD_L) {
            top -= body_h;
            if (top < 0) top = 0;
        } else if (ch == 'g' || ch == KEY_HOME) {
            top = 0;
        } else if (ch == 'G' || ch == KEY_END) {
            top = max_top;
        } else if (ch == KEY_RIGHT || ch == 'l') {
            xoff += 4;
        } else if (ch == KEY_LEFT || ch == 'h') {
            xoff -= 4;
            if (xoff < 0) xoff = 0;
        } else if (ch == KEY_MOUSE) {
            MEVENT ev;
            if (getmouse(&ev) == OK) {
                if (ev.bstate & BUTTON4_PRESSED) {
                    top -= 3; if (top < 0) top = 0;
                } else if (ev.bstate & BUTTON5_PRESSED) {
                    top += 3; if (top > max_top) top = max_top;
                }
            }
        }
    }

    free(tok);
    free(vis);
    endwin();
}

static bool parse_range(const char *s, uint32_t *from, uint32_t *to) {
    if (!s || !*s) return false;
    const char *colon = strchr(s, ':');
    if (!colon) {
        char *ep = NULL;
        unsigned long v = strtoul(s, &ep, 10);
        if (ep == s || *ep != '\0') return false;
        *from = (uint32_t)v;
        *to = (uint32_t)v;
        return true;
    }
    if (colon > s) {
        char *ep = NULL;
        unsigned long v = strtoul(s, &ep, 10);
        if (ep != colon) return false;
        *from = (uint32_t)v;
    }
    if (colon[1] != '\0') {
        char *ep = NULL;
        unsigned long v = strtoul(colon + 1, &ep, 10);
        if (ep == colon + 1 || *ep != '\0') return false;
        *to = (uint32_t)v;
    }
    return true;
}

static int bat_main_impl(int argc, char **argv) {
    bool opt_number = false;
    int opt_plain = 0;
    int opt_lang = -1;
    int opt_paging = PAGING_NEVER; // 既定はページャを使わずそのまま出力（必要時は less へパイプ、または --paging=always）
    int opt_color = COLOR_AUTO;
    uint32_t range_from = 0, range_to = 0;

    const char **files = malloc(((size_t)argc + 1u) * sizeof *files);
    if (!files) { bat_errf("bat: out of memory\n"); return 1; }
    int n_files = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!a) continue;
        if (strcmp(a, "--") == 0) {
            for (int j = i + 1; j < argc; j++) files[n_files++] = argv[j];
            break;
        }
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            bat_puts("Usage: bat [OPTIONS] [FILE...]\n"
                     "  -n, --number              Show line numbers only (no header)\n"
                     "  -p, --plain               Plain style (-pp disables paging too)\n"
                     "  -l, --language <lang>     Set syntax language (c,py,rb,bas,sh,json,md,make,ini)\n"
                     "  -r, --line-range <M:N>    Print only lines M through N\n"
                     "  --paging=auto|always|never\n"
                     "  --color=auto|always|never\n");
            bat_flush();
            free(files);
            return 0;
        }
        if (strcmp(a, "-n") == 0 || strcmp(a, "--number") == 0) {
            opt_number = true;
        } else if (strcmp(a, "-p") == 0 || strcmp(a, "--plain") == 0) {
            opt_plain++;
        } else if (strcmp(a, "-pp") == 0) {
            opt_plain += 2;
        } else if (strcmp(a, "-l") == 0 && i + 1 < argc) {
            opt_lang = parse_lang(argv[++i]);
        } else if (strncmp(a, "--language=", 11) == 0) {
            opt_lang = parse_lang(a + 11);
        } else if (strcmp(a, "-r") == 0 && i + 1 < argc) {
            if (!parse_range(argv[++i], &range_from, &range_to)) {
                bat_errf("bat: invalid line range\n");
                free(files);
                return 1;
            }
        } else if (strncmp(a, "--line-range=", 13) == 0) {
            if (!parse_range(a + 13, &range_from, &range_to)) {
                bat_errf("bat: invalid line range\n");
                free(files);
                return 1;
            }
        } else if (strncmp(a, "--paging=", 9) == 0) {
            const char *v = a + 9;
            if (strcmp(v, "always") == 0) opt_paging = PAGING_ALWAYS;
            else if (strcmp(v, "never") == 0) opt_paging = PAGING_NEVER;
            else opt_paging = PAGING_AUTO;
        } else if (strncmp(a, "--color=", 8) == 0) {
            const char *v = a + 8;
            if (strcmp(v, "always") == 0) opt_color = COLOR_ALWAYS;
            else if (strcmp(v, "never") == 0) opt_color = COLOR_NEVER;
            else opt_color = COLOR_AUTO;
        } else if (a[0] == '-' && a[1] != '\0') {
            bat_errf("bat: unknown option: %s\n", a);
            free(files);
            return 1;
        } else {
            files[n_files++] = a;
        }
    }

    bool is_pipe = false;
#ifndef BAT_HOST_TEST
    if (sgx && sgx->run_context) {
        is_pipe = (sgx->run_context() == SGX_RUN_PIPE);
    }
#else
    is_pipe = true; // ホスト単体テストでは常にストリーム出力
#endif

    bool use_color = (opt_color == COLOR_ALWAYS) || (opt_color == COLOR_AUTO && !is_pipe);
    bool show_header = (opt_plain == 0) && !opt_number;
    bool show_lineno = (opt_plain == 0);
    if (opt_plain >= 2 && opt_paging == PAGING_AUTO) opt_paging = PAGING_NEVER;

    if (n_files == 0) {
        files[0] = "-";
        n_files = 1;
    }

    int rc = 0;
    for (int fi = 0; fi < n_files; fi++) {
        const char *path = files[fi];
        bool is_stdin = (strcmp(path, "-") == 0);
        FILE *fp = is_stdin ? stdin : fopen(path, "rb");
        if (!fp) {
            bat_errf("bat: cannot open '%s'\n", path);
            rc = 1;
            continue;
        }
        size_t len = 0;
        char *buf = read_all_stream(fp, is_stdin, &len);
        if (!is_stdin) fclose(fp);
        if (!buf) {
            bat_errf("bat: out of memory\n");
            rc = 1;
            continue;
        }

        int lang = (opt_lang >= 0) ? opt_lang : (is_stdin ? LANG_PLAIN : detect_lang(path));
        size_t n_lines = 0;
        bat_line_t *lines = split_lines(buf, len, lang, &n_lines);
        if (!lines) {
            free(buf);
            bat_errf("bat: out of memory\n");
            rc = 1;
            continue;
        }

        // 表示対象行数をカウント
        size_t vis_count = 0;
        for (size_t i = 0; i < n_lines; i++) {
            uint32_t lno = lines[i].lineno;
            if (range_from > 0 && lno < range_from) continue;
            if (range_to > 0 && lno > range_to) break;
            vis_count++;
        }

        bool do_pager = false;
        if (!is_pipe) {
            if (opt_paging == PAGING_ALWAYS) do_pager = true;
            else if (opt_paging == PAGING_AUTO && vis_count > 24 && n_files == 1) do_pager = true;
        }

        const char *label = is_stdin ? "<STDIN>" : path;
        if (do_pager) {
            run_pager(label, lang, lines, n_lines, range_from, range_to, show_lineno, use_color);
        } else {
            print_stream_bat(label, lang, lines, n_lines, range_from, range_to, show_header, show_lineno, use_color);
        }

        free(lines);
        free(buf);
    }
    free(files);
    return rc;
}

#ifndef BAT_HOST_TEST
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return bat_main_impl(argc, argv);
}
#else
int main(int argc, char **argv) {
    return bat_main_impl(argc, argv);
}
#endif
