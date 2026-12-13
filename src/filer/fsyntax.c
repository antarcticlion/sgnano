// テキストビュアー・エディタの色分け（2026-11-13、ユーザー指示）。fsyntax.h の説明を先に。
// 1 行を符号位置の並びで受け、字ごとに種類（予約語・型と組み込み・定数・文字列・数・注釈・前処理）を決める。
// 行をまたぐのは C の /* */、Python の ''' / """、Ruby の =begin / =end だけ（状態を返して次の行へ渡す）。
#include "filer/fsyntax.h"
#include "video/text.h"

#include <string.h>
#include <strings.h>

static const char *const C_KW[] = {"_Alignas",
                                   "_Alignof",
                                   "_Bool",
                                   "_Noreturn",
                                   "_Static_assert",
                                   "alignas",
                                   "alignof",
                                   "auto",
                                   "break",
                                   "case",
                                   "catch",
                                   "char",
                                   "class",
                                   "co_await",
                                   "co_return",
                                   "co_yield",
                                   "concept",
                                   "const",
                                   "consteval",
                                   "constexpr",
                                   "constinit",
                                   "continue",
                                   "decltype",
                                   "default",
                                   "delete",
                                   "do",
                                   "double",
                                   "else",
                                   "enum",
                                   "explicit",
                                   "extern",
                                   "final",
                                   "float",
                                   "for",
                                   "friend",
                                   "goto",
                                   "if",
                                   "inline",
                                   "int",
                                   "long",
                                   "mutable",
                                   "namespace",
                                   "new",
                                   "noexcept",
                                   "operator",
                                   "override",
                                   "private",
                                   "protected",
                                   "public",
                                   "register",
                                   "requires",
                                   "restrict",
                                   "return",
                                   "short",
                                   "signed",
                                   "sizeof",
                                   "static",
                                   "static_assert",
                                   "struct",
                                   "switch",
                                   "template",
                                   "throw",
                                   "try",
                                   "typedef",
                                   "typename",
                                   "union",
                                   "unsigned",
                                   "using",
                                   "virtual",
                                   "void",
                                   "volatile",
                                   "while",
                                   NULL};
static const char *const C_TYPE[] = {
    "FILE",      "bool",   "char16_t", "char32_t",  "int16_t",  "int32_t",
    "int64_t",   "int8_t", "intptr_t", "ptrdiff_t", "size_t",   "ssize_t",
    "std",       "string", "uint16_t", "uint32_t",  "uint64_t", "uint8_t",
    "uintptr_t", "vector", "wchar_t",  NULL};
static const char *const C_CONST[] = {"NULL", "false", "nullptr",
                                      "this", "true",  NULL};
static const char *const RB_KW[] = {
    "BEGIN",    "END",   "__FILE__", "__LINE__", "__method__", "alias",
    "and",      "begin", "break",    "case",     "class",      "def",
    "defined?", "do",    "else",     "elsif",    "end",        "ensure",
    "for",      "if",    "in",       "module",   "next",       "not",
    "or",       "redo",  "rescue",   "retry",    "return",     "super",
    "then",     "undef", "unless",   "until",    "when",       "while",
    "yield",    NULL};
static const char *const RB_TYPE[] = {
    "attr_accessor", "attr_reader", "attr_writer",
    "extend",        "format",      "gets",
    "include",       "lambda",      "load",
    "loop",          "p",           "print",
    "private",       "proc",        "protected",
    "public",        "puts",        "raise",
    "rand",          "require",     "require_relative",
    "sleep",         "sprintf",     NULL};
static const char *const RB_CONST[] = {"false", "nil", "self", "true", NULL};
static const char *const PY_KW[] = {
    "and",     "as",       "assert", "async",    "await", "break",  "case",
    "class",   "continue", "def",    "del",      "elif",  "else",   "except",
    "finally", "for",      "from",   "global",   "if",    "import", "in",
    "is",      "lambda",   "match",  "nonlocal", "not",   "or",     "pass",
    "raise",   "return",   "try",    "while",    "with",  "yield",  NULL};
static const char *const PY_TYPE[] = {
    "Exception",     "IndexError", "KeyError",   "OSError", "RuntimeError",
    "StopIteration", "TypeError",  "ValueError", "abs",     "all",
    "any",           "bool",       "bytearray",  "bytes",   "chr",
    "dict",          "divmod",     "enumerate",  "filter",  "float",
    "getattr",       "hasattr",    "hex",        "input",   "int",
    "isinstance",    "iter",       "len",        "list",    "map",
    "max",           "memoryview", "min",        "next",    "object",
    "open",          "ord",        "pow",        "print",   "range",
    "repr",          "round",      "set",        "setattr", "sorted",
    "str",           "sum",        "super",      "tuple",   "type",
    "zip",           NULL};
static const char *const PY_CONST[] = {"False", "None", "True", "self", NULL};
// SG BASIC の予約語（src/basic/src/compiler/keywords.def と同じ）。大文字小文字を区別しない
static const char *const BAS_KW[] = {
    "AND",    "APPEND",  "AS",       "ATTR",      "AUTO",     "BASE",
    "BEEP",   "BYREF",   "BYVAL",    "CALL",      "CHAIN",    "CHDIR",
    "CLASS",  "CLEAR",   "CLOSE",    "CLS",       "COLOR",    "COMMON",
    "CONT",   "DATA",    "DEF",      "DEFDBL",    "DEFINT",   "DEFSNG",
    "DEFSTR", "DEFVAR",  "DELETE",   "DIM",       "EDIT",     "ELSE",
    "END",    "ENVIRON", "EQV",      "ERASE",     "ERROR",    "EXIT",
    "FIELD",  "FILES",   "FN",       "FOR",       "FUNCTION", "GET",
    "GO",     "GOSUB",   "GOTO",     "IF",        "IMP",      "INPUT",
    "KILL",   "LET",     "LINE",     "LIST",      "LLIST",    "LOAD",
    "LOCATE", "LPRINT",  "LSET",     "MERGE",     "MKDIR",    "MOD",
    "NAME",   "NEW",     "NEXT",     "NOT",       "NOTHING",  "NULL",
    "ON",     "OPEN",    "OPTION",   "OR",        "OUT",      "OUTPUT",
    "PLAY",   "POKE",    "PRESERVE", "PRINT",     "PRIVATE",  "PSET",
    "PUBLIC", "PUT",     "RANDOM",   "RANDOMIZE", "READ",     "REDIM",
    "RENUM",  "RESTORE", "RESUME",   "RETURN",    "RMDIR",    "RSET",
    "RUN",    "SAVE",    "SCREEN",   "SET",       "SHELL",    "SOUND",
    "STATIC", "STEP",    "STOP",     "SUB",       "SWAP",     "SYSTEM",
    "THEN",   "TO",      "TROFF",    "TRON",      "TYPE",     "USING",
    "WAIT",   "WEND",    "WHILE",    "WIDTH",     "WRITE",    "XOR",
    NULL};
static const char *const BAS_TYPE[] = {
    "ABS",      "ASC",      "ATN",     "CDBL",    "CHR$",     "CINT",
    "COMMAND$", "COS",      "CSNG",    "CSRLIN",  "CVAR",     "CVD",
    "CVI",      "CVS",      "DATE$",   "EMPTY",   "ENVIRON$", "EOF",
    "ERL",      "ERR",      "EXP",     "FIX",     "FRE",      "HEX$",
    "INKEY$",   "INP",      "INPUT$",  "INSTR",   "INT",      "ISEMPTY",
    "ISNULL",   "LBOUND",   "LEFT$",   "LEN",     "LOC",      "LOF",
    "LOG",      "LPOS",     "MACHINE", "MID$",    "MKD$",     "MKI$",
    "MKS$",     "OCT$",     "PEEK",    "PEN",     "POS",      "RGB",
    "RIGHT$",   "RND",      "SGN",     "SIN",     "SPACE$",   "SQR",
    "STICK",    "STR$",     "STRIG",   "STRING$", "TAN",      "TIME$",
    "TIMER",    "TYPENAME", "UBOUND",  "USR",     "VAL",      "VARPTR",
    "VARPTR$",  "VARTYPE",  NULL};

unsigned syn_from_name(const char *name) {
    const char *dot = ((name ? strrchr(name, '.') : NULL));
    if ((!dot))
        return SYN_NONE;
    static const struct {
        const char *ext;
        unsigned lang;
    } t[] = {{".c", SYN_C},     {".h", SYN_C},       {".cpp", SYN_C},
             {".cc", SYN_C},    {".cxx", SYN_C},     {".hpp", SYN_C},
             {".hh", SYN_C},    {".ino", SYN_C},     {".S", SYN_C},
             {".rb", SYN_RUBY}, {".py", SYN_PYTHON}, {".bas", SYN_BASIC}};
    for (unsigned i = 0; (i < (sizeof t / sizeof t[0])); (i++))
        if ((!strcasecmp(dot, t[i].ext)))
            return t[i].lang;
    return SYN_NONE;
}
const char *syn_label(unsigned lang) {
    static const char *const n[SYN_LANGS] = {"plain", "C/C++", "mruby",
                                             "MicroPython", "SG BASIC"};
    return (((lang < SYN_LANGS) ? n[lang] : "plain"));
}
uint32_t syn_attr(unsigned cls, uint32_t plain) {
    switch (cls) {
    case SYN_K_KEYWORD:
        return TATTR(14, 0); // 明黄（テキスト面の色は PC-98 の 16 色、text.c）
    case SYN_K_TYPE:
        return TATTR(13, 0); // 明水
    case SYN_K_CONST:
        return TATTR(11, 0); // 明紫
    case SYN_K_STRING:
        return TATTR(12, 0); // 明緑
    case SYN_K_NUMBER:
        return TATTR(6, 0); // 黄
    case SYN_K_COMMENT:
        return TATTR(5, 0); // 水
    case SYN_K_PREPROC:
        return TATTR(10, 0); // 明赤
    default:
        return plain;
    }
}

static bool is_ident(uint8_t c) {
    return ((((((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z'))) ||
              ((c >= '0') && (c <= '9'))) ||
             (c == '_')));
}
static bool is_digit(uint8_t c) {
    return (((c >= '0') && (c <= '9')));
}
// 表は名前の順に並べてある（BASIC は大文字小文字を区別しない順）。二分探索で引く（1 画面の名前が数百あり、
// 頭から strcmp で比べるとアプリ時間を越えた）
static bool in_list(const char *const *l, const char *w, bool nocase) {
    unsigned lo = 0, hi = 0;
    while (l[hi])
        hi++;
    while ((lo < hi)) {
        const unsigned mid = (((lo + hi) / 2u));
        const int c = ((nocase ? strcasecmp(l[mid], w) : strcmp(l[mid], w)));
        if ((!c))
            return true;
        if ((c < 0))
            lo = ((mid + 1u));
        else
            hi = mid;
    }
    return false;
}
static void mark(uint8_t *k, unsigned a, unsigned b, uint8_t v) {
    for (unsigned i = a; (i < b); (i++))
        k[i] = v;
}
// cp[i..] が文字列 s で始まるか
static bool starts(const uint8_t *cp, unsigned n, unsigned i, const char *s) {
    for (unsigned k = 0; s[k]; (k++))
        if ((((i + k) >= n) || (cp[(i + k)] != (uint8_t)s[k])))
            return false;
    return true;
}

// 前の行から続く状態（C の注釈・Python の三重の引用符・Ruby の =begin）を
// 読み終える。この行で終わるならその状態を返し、続きを読むなら -1（*pi に次の位置）
static int resume_state(const uint8_t *cp, unsigned n, uint8_t state,
                        uint8_t *k, unsigned *pi) {
    unsigned i = 0;
    if ((state == SYN_S_C_COMMENT)) {
        while (((i < n) && (!starts(cp, n, i, "*/"))))
            k[(i++)] = SYN_K_COMMENT;
        if ((i >= n))
            return SYN_S_C_COMMENT;
        k[i] = ((k[(i + 1)] = SYN_K_COMMENT));
        i += 2;
    } else if (((state == SYN_S_PY_SQ3) || (state == SYN_S_PY_DQ3))) {
        const char *q = (((state == SYN_S_PY_SQ3) ? "'''" : "\"\"\""));
        while (((i < n) && (!starts(cp, n, i, q))))
            k[(i++)] = SYN_K_STRING;
        if ((i >= n))
            return state;
        mark(k, i, (i + 3), SYN_K_STRING);
        i += 3;
    } else if ((state == SYN_S_RB_BEGIN)) {
        mark(k, 0, n, SYN_K_COMMENT);
        return ((starts(cp, n, 0, "=end") ? 0 : SYN_S_RB_BEGIN));
    }
    *pi = i;
    return -1;
}

// 文字列（BASIC は " だけで逃がし \\ が無い。Ruby は ` も）。次に読む位置を返す
static unsigned scan_string(unsigned lang, const uint8_t *cp, unsigned n,
                            unsigned i, uint8_t *k) {
    const uint8_t c = cp[i];
    unsigned j = ((i + 1));
    while (((j < n) && (cp[j] != c))) {
        if (((cp[j] == '\\') && (lang != SYN_BASIC)))
            j++;
        j++;
    }
    if ((j > n))
        j = n;
    mark(k, i, ((j < n) ? (j + 1) : n), SYN_K_STRING);
    return (((j < n) ? (j + 1) : n));
}

// C の前処理（行頭の # から行末まで。中の文字列・注釈はそのまま前処理の色）。
// 次に読む位置を返す
static unsigned scan_preproc(const uint8_t *cp, unsigned n, unsigned i,
                             uint8_t *k) {
    unsigned j = i;
    while (((j < n) && ((cp[j] == ' ') || (cp[j] == '\t'))))
        j++;
    if (((j >= n) || (cp[j] != '#')))
        return i;
    while ((((j < n) && (!starts(cp, n, j, "//"))) &&
            (!starts(cp, n, j, "/*")))) {
        // 文字列の中の // や /* は注釈ではない（#define X "a/*b"。
        // 行をまたぐ状態の追跡と同じ読み方にする）
        if (((cp[j] == '"') || (cp[j] == '\''))) {
            const unsigned e = scan_string(SYN_C, cp, n, j, k);
            mark(k, j, e, SYN_K_PREPROC);
            j = e;
            continue;
        }
        k[(j++)] = SYN_K_PREPROC;
    }
    return j;
}

// open（長さ len）で始まり close で終わる塊（C の /* */・三重の引用符）に
// 色 v を付ける。行の中で閉じたら true（*pi に閉じたあとの位置）、
// 閉じなければ行末まで
static bool scan_block(const uint8_t *cp, unsigned n, unsigned *pi,
                       unsigned len, const char *close, uint8_t v,
                       uint8_t *k) {
    const unsigned i = (*pi);
    unsigned j = ((i + len));
    while (((j < n) && (!starts(cp, n, j, close))))
        j++;
    if ((j >= n)) {
        mark(k, i, n, v);
        return false;
    }
    const unsigned end = ((j + (unsigned)strlen(close)));
    mark(k, i, end, v);
    *pi = end;
    return true;
}

// 数の始まりか（16 進・小数・指数・型の後ろの字。BASIC の &H も）
static bool number_start(unsigned lang, const uint8_t *cp, unsigned n,
                         unsigned i) {
    const uint8_t c = cp[i];
    if (is_digit(c))
        return true;
    if ((((c == '.') && ((i + 1) < n)) && is_digit(cp[(i + 1)])))
        return true;
    return (((((lang == SYN_BASIC) && (c == '&')) && ((i + 1) < n)) &&
             ((cp[(i + 1)] == 'H') || (cp[(i + 1)] == 'h'))));
}

// Python の飾り（@名前）か、Ruby の記号（:名前。:: の後ろは除く）の始まりか
static bool sym_start(unsigned lang, const uint8_t *cp, unsigned n,
                      unsigned i) {
    const uint8_t c = cp[i];
    if (((lang == SYN_PYTHON) && (c == '@')))
        return true;
    if ((((lang != SYN_RUBY) || (c != ':')) || ((i + 1) >= n)))
        return false;
    if ((!((cp[(i + 1)] == '_') ||
           ((unsigned)((cp[(i + 1)] | 0x20u) - 'a') < 26u))))
        return false;
    return (!((i > 0) && (cp[(i - 1)] == ':')));
}

// 名前の種類: 予約語・定数・型と組み込み・ふつう
static uint8_t word_class(unsigned lang, const char *w, unsigned l) {
    const bool nocase = ((lang == SYN_BASIC));
    const char *const *kw = BAS_KW;
    const char *const *ty = BAS_TYPE;
    const char *const *co = NULL;
    if ((lang == SYN_C)) {
        kw = C_KW;
        ty = C_TYPE;
        co = C_CONST;
    } else if ((lang == SYN_RUBY)) {
        kw = RB_KW;
        ty = RB_TYPE;
        co = RB_CONST;
    } else if ((lang == SYN_PYTHON)) {
        kw = PY_KW;
        ty = PY_TYPE;
        co = PY_CONST;
    }
    if (in_list(kw, w, nocase))
        return SYN_K_KEYWORD;
    if ((co && in_list(co, w, nocase)))
        return SYN_K_CONST;
    if (in_list(ty, w, nocase))
        return SYN_K_TYPE;
    if ((((lang == SYN_RUBY) && (w[0] >= 'A')) && (w[0] <= 'Z')))
        return SYN_K_TYPE; // 定数・クラスの名前
    if (((((lang == SYN_C) && (l > 2)) && (w[(l - 2)] == '_')) &&
         (w[(l - 1)] == 't')))
        return SYN_K_TYPE; // xxx_t
    return SYN_K_PLAIN;
}

// 名前を読んで色を付ける（*pi に次の位置）。
// BASIC の REM なら行末まで注釈にして true
static bool scan_word(unsigned lang, const uint8_t *cp, unsigned n,
                      unsigned *pi, uint8_t *k) {
    const unsigned i = (*pi);
    unsigned j = i;
    while (((j < n) && (is_ident(cp[j]) || (cp[j] > 0x7Fu))))
        j++;
    if ((((lang == SYN_RUBY) && (j < n)) && ((cp[j] == '?') || (cp[j] == '!'))))
        j++; // defined? empty? map!
    if ((((lang == SYN_BASIC) && (j < n)) &&
         (((cp[j] == '$') || (cp[j] == '%')) || (cp[j] == '#'))))
        j++; // CHR$ A%
    char w[24];
    const unsigned l = ((j - i));
    if ((l < sizeof w)) {
        for (unsigned q = 0; (q < l); (q++))
            w[q] = (((cp[(i + q)] < 0x80u) ? (char)cp[(i + q)] : '?'));
        w[l] = 0;
        mark(k, i, j, word_class(lang, w, l));
        if (((lang == SYN_BASIC) && (!strcasecmp(w, "REM")))) {
            mark(k, i, n, SYN_K_COMMENT); // BASIC の REM は行末まで注釈
            return true;
        }
    }
    *pi = j;
    return false;
}

// 名前のように続く字（. と、Ruby のインスタンス変数なら @ も）を読み、
// 色 v を付ける
static unsigned scan_name_like(const uint8_t *cp, unsigned n, unsigned i,
                               uint8_t extra, uint8_t v, uint8_t *k) {
    unsigned j = ((i + 1));
    while (((j < n) && (is_ident(cp[j]) || (cp[j] == extra))))
        j++;
    mark(k, i, j, v);
    return j;
}

uint8_t syn_classify(unsigned lang, const uint8_t *cp, unsigned n,
                     uint8_t state, uint8_t *k) {
    memset(k, SYN_K_PLAIN, n);
    if (((lang == SYN_NONE) || (lang >= SYN_LANGS)))
        return 0;
    unsigned i = 0;
    const int r = resume_state(cp, n, state, k, (&i)); // 行をまたぐ状態の続き
    if ((r >= 0))
        return (uint8_t)r;
    if ((((lang == SYN_RUBY) && (i == 0)) && starts(cp, n, 0, "=begin"))) {
        mark(k, 0, n, SYN_K_COMMENT);
        return SYN_S_RB_BEGIN;
    }
    if ((lang == SYN_C))
        i = scan_preproc(cp, n, i, k);
    bool line_start = true; // BASIC の行番号（行の頭の数）
    while ((i < n)) {
        const uint8_t c = cp[i];
        // 行末までの注釈
        if (((((lang == SYN_C) && starts(cp, n, i, "//")) ||
              (((lang == SYN_RUBY) || (lang == SYN_PYTHON)) && (c == '#'))) ||
             ((lang == SYN_BASIC) && (c == '\'')))) {
            mark(k, i, n, SYN_K_COMMENT);
            return 0;
        }
        if (((lang == SYN_C) && starts(cp, n, i, "/*"))) {
            if ((!scan_block(cp, n, (&i), 2, "*/", SYN_K_COMMENT, k)))
                return SYN_S_C_COMMENT;
            continue;
        }
        // Python の三重の引用符
        if (((lang == SYN_PYTHON) &&
             (starts(cp, n, i, "'''") || starts(cp, n, i, "\"\"\"")))) {
            const bool sq = ((c == '\''));
            if ((!scan_block(cp, n, (&i), 3, (sq ? "'''" : "\"\"\""),
                             SYN_K_STRING, k)))
                return ((sq ? SYN_S_PY_SQ3 : SYN_S_PY_DQ3));
            continue;
        }
        if ((((c == '"') || ((c == '\'') && (lang != SYN_BASIC))) ||
             ((c == '`') && (lang == SYN_RUBY)))) {
            i = scan_string(lang, cp, n, i, k);
            line_start = false;
            continue;
        }
        if (number_start(lang, cp, n, i)) {
            if (((i > 0) && is_ident(cp[(i - 1)]))) {
                i++;
                continue;
            } // 名前の一部
            const uint8_t v =
                (((line_start && (lang == SYN_BASIC)) ? SYN_K_PREPROC
                                                      : SYN_K_NUMBER));
            i = scan_name_like(cp, n, i, '.', v, k);
            line_start = false;
            continue;
        }
        if (sym_start(lang, cp, n, i)) {
            i = scan_name_like(
                cp, n, i, '.',
                ((lang == SYN_PYTHON) ? SYN_K_PREPROC : SYN_K_CONST), k);
            continue;
        }
        if (((lang == SYN_RUBY) && (c == '@'))) { // インスタンス変数（@名前）
            i = scan_name_like(cp, n, i, '@', SYN_K_CONST, k);
            continue;
        }
        if ((is_ident(c) || (c > 0x7Fu))) { // 予約語・型と組み込み・定数
            if (scan_word(lang, cp, n, (&i), k))
                return 0;
            line_start = false;
            continue;
        }
        if (((c != ' ') && (c != '\t')))
            line_start = false;
        i++;
    }
    return 0;
}

// ---- 行をまたぐ状態の追跡（バイトごと）----
// 字の分け方（syn_classify）と同じ決まりで、注釈・文字列・行の注釈の中かを追う。違うのは Shift_JIS の 2 バイト目の '\\' くらい
enum { LN_C, LN_RB, LN_PY };
void syn_track_reset(syn_track_t *t) {
    memset(t, 0, sizeof *t);
}

static void lane_c(syn_lane_t *s, uint8_t b) {
    if ((s->ml == SYN_S_C_COMMENT)) {
        if (((s->p == '*') && (b == '/'))) {
            s->ml = 0;
            s->p = 0;
        } else
            s->p = b;
        return;
    }
    if (s->lc)
        return;
    if (s->str) {
        if (s->esc)
            s->esc = 0;
        else if ((b == '\\'))
            s->esc = 1;
        else if ((b == s->str))
            s->str = 0;
        return;
    }
    if (((s->p == '/') && (b == '/'))) {
        s->lc = 1;
        return;
    }
    if (((s->p == '/') && (b == '*'))) {
        s->ml = SYN_S_C_COMMENT;
        s->p = 0;
        return;
    }
    if (((b == '"') || (b == '\''))) {
        s->str = b;
        s->p = 0;
        return;
    }
    s->p = b;
}
static void lane_rb(syn_lane_t *s, uint8_t b) {
    if (((s->ml == SYN_S_RB_BEGIN) || s->lc))
        return;
    if (s->str) {
        if (s->esc)
            s->esc = 0;
        else if ((b == '\\'))
            s->esc = 1;
        else if ((b == s->str))
            s->str = 0;
        return;
    }
    if ((b == '#')) {
        s->lc = 1;
        return;
    }
    if ((((b == '"') || (b == '\'')) || (b == '`')))
        s->str = b;
}
static void lane_py(syn_lane_t *s, uint8_t b) {
    if (((s->ml == SYN_S_PY_SQ3) ||
         (s->ml == SYN_S_PY_DQ3))) { // p = 続いた閉じの引用符の数
        const uint8_t q = (((s->ml == SYN_S_PY_SQ3) ? '\'' : '"'));
        if (s->esc) {
            s->esc = 0;
            s->p = 0;
        } else if ((b == '\\')) {
            s->esc = 1;
            s->p = 0;
        } else if ((b == q)) {
            if (((++s->p) >= 3u)) {
                s->ml = 0;
                s->p = 0;
            }
        } else
            s->p = 0;
        return;
    }
    if (s->lc)
        return;
    if (s->str) {
        if (s->p) { // 開きの引用符が続いている（p = その数）
            if ((b == s->str)) {
                if (((++s->p) == 3u)) {
                    s->ml = (((s->str == '\'') ? SYN_S_PY_SQ3 : SYN_S_PY_DQ3));
                    s->str = 0;
                    s->p = 0;
                }
                return;
            }
            if ((s->p == 2u)) {
                s->str = 0;
                s->p = 0;
                lane_py(s, b);
                return;
            } // "" = 空の文字列
            s->p = 0;
        }
        if (s->esc)
            s->esc = 0;
        else if ((b == '\\'))
            s->esc = 1;
        else if ((b == s->str))
            s->str = 0;
        return;
    }
    if ((b == '#')) {
        s->lc = 1;
        return;
    }
    if (((b == '"') || (b == '\''))) {
        s->str = b;
        s->p = 1;
    }
}
void syn_track_byte(syn_track_t *t, uint8_t b) {
    if ((b == '\n')) {
        for (unsigned i = 0; (i < 3); (i++)) {
            syn_lane_t *s = (&t->l[i]);
            s->lc = 0;
            s->str = 0;
            s->esc = 0;
            // 直前の文字は行をまたがない（2026-11-17: C の「// の 2 つ目の /」が残り、次の行の頭の "/*" を "//" と読んで注釈を見落とした。
            // stb_vorbis.c の "#endif // ..." の 2 行あとの "/* Version history"）。Python の三連引用符の途中だけは数を持ち越す
            s->p = ((((i == LN_PY) &&
                      ((s->ml == SYN_S_PY_SQ3) || (s->ml == SYN_S_PY_DQ3)))
                         ? s->p
                         : 0));
        }
        syn_lane_t *r = (&t->l[LN_RB]); // Ruby の =begin / =end は行の頭で
        if ((r->ml == SYN_S_RB_BEGIN)) {
            if (((t->col >= 4u) && (!memcmp(t->head, "=end", 4))))
                r->ml = 0;
        } else if (((t->col >= 6u) && (!memcmp(t->head, "=begin", 6))))
            r->ml = SYN_S_RB_BEGIN;
        t->col = 0;
        return;
    }
    if ((t->col < sizeof t->head))
        t->head[t->col] = (char)b;
    if ((t->col < 255u))
        t->col++;
    lane_c((&t->l[LN_C]), b);
    lane_rb((&t->l[LN_RB]), b);
    lane_py((&t->l[LN_PY]), b);
}
uint8_t syn_track_pack(const syn_track_t *t) {
    const uint8_t py = (((t->l[LN_PY].ml == SYN_S_PY_SQ3)
                             ? 1u
                             : ((t->l[LN_PY].ml == SYN_S_PY_DQ3) ? 2u : 0u)));
    return (uint8_t)(((t->l[LN_C].ml ? 1u : 0u) | (py << 1)) |
                     (t->l[LN_RB].ml ? 8u : 0u));
}
uint8_t syn_unpack(uint8_t v, unsigned lang) {
    switch (lang) {
    case SYN_C:
        return (((v & 1u) ? SYN_S_C_COMMENT : 0u));
    case SYN_PYTHON:
        return (((((v >> 1) & 3u) == 1u)
                     ? SYN_S_PY_SQ3
                     : ((((v >> 1) & 3u) == 2u) ? SYN_S_PY_DQ3 : 0u)));
    case SYN_RUBY:
        return (((v & 8u) ? SYN_S_RB_BEGIN : 0u));
    default:
        return 0u;
    }
}
