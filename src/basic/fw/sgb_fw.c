// sgbasic の内蔵の入口と、sgb_fw.h で読み替えた libc の口の実体（2026-10-31）。
// 入口は src/sgx/sgx.c の sgx_session_start_builtin から、SGX のプログラムと同じ関数の表・タスク・止め方で呼ばれる（ヒープは PSRAM の sgx_heap）。
// 大域の変数は走らせるたびに初めの状態へ戻す（SGX なら像を読み込み直すので要らなかった）
#include "sgx_api.h"
#include "sgx_heap.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

const sgx_api_t
    *sgx; // sgb_fw.h で sgb_sgx に読み替わる（sgbasic のソースが見る関数の表）
void sgb_interrupt_reset(
    void); // src/vm/core.c（このインスタンスの basic_interrupt を 0 へ）
void vm_command_line_forget(
    void); // src/vm/builtins.c（このインスタンスの COMMAND$ を忘れる）
void ast_forget(
    void); // src/compiler/frontend.c（字句・構文の作業場。前の回のヒープを指したまま）
void sg_str_forget(
    void); // src/vm/strheap.c（文字列ヒープのページの並び。同じ）
int sgbasic_main(int argc, char **argv);

unsigned sgb_slot(void) {
    if (((!sgx) || (!sgx->program_id)))
        return 0u;
    const int id = sgx->program_id();
    return ((((id >= 0) && ((unsigned)id < SGB_MAX_INST)) ? (unsigned)id : 0u));
}

void *malloc(size_t n) {
    return sgx_heap_malloc(n);
}
void free(void *p) {
    sgx_heap_free(p);
}
void *calloc(size_t a, size_t b) {
    return sgx_heap_calloc(a, b);
}
void *realloc(void *p, size_t n) {
    return sgx_heap_realloc(p, n);
}
char *strdup(const char *s) {
    const size_t n = ((strlen(s) + 1u));
    char *d = malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}
char *strndup(const char *s, size_t m) {
    size_t n = 0;
    while (((n < m) && s[n]))
        n++;
    char *d = malloc((n + 1u));
    if (d) {
        memcpy(d, s, n);
        d[n] = 0;
    }
    return d;
}
void exit(int code) {
    sgx->exit(code);
    for (;;) {
    }
} // SGX の終わり方（タスクの入口へ戻る）
void abort(void) {
    sgx->log("abort\n", 6);
    sgx->exit(134);
    for (;;) {
    }
}

// 文字列から倍精度へ（strtod の代わり）。[空白][符号]数字[.数字][e|E[符号]数字]。仮数が 19 桁まで・10 の指数が ±22 までなら
// 掛け算か割り算 1 回で正しく丸まる（どちらも double で正確に表せる）。その外は 10 の累乗をくり返して近い値（BASIC の 9 桁の表示では差は見えない）
static const double p10[23] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                               1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                               1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
double strtod(const char *s, char **end) {
    const char *p = s;
    while ((((((((*p) == ' ') || ((*p) == '\t')) || ((*p) == '\n')) ||
              ((*p) == '\r')) ||
             ((*p) == '\f')) ||
            ((*p) == '\v')))
        p++;
    bool neg = false;
    if ((((*p) == '+') || ((*p) == '-'))) {
        neg = (((*p) == '-'));
        p++;
    }
    uint64_t m = 0;
    int digits = 0, e10 = 0;
    bool any = false;
    for (; (((*p) >= '0') && ((*p) <= '9')); (p++), (any = true)) {
        if ((digits < 19)) {
            m = (((m * 10u) + (uint64_t)((*p) - '0')));
            if (m)
                digits++;
        } else
            e10++;
    }
    if (((*p) == '.')) {
        p++;
        for (; (((*p) >= '0') && ((*p) <= '9')); (p++), (any = true)) {
            if ((digits < 19)) {
                m = (((m * 10u) + (uint64_t)((*p) - '0')));
                if (m)
                    digits++;
                e10--;
            }
        }
    }
    if ((!any)) {
        if (end)
            *end = (char *)s;
        return 0.0;
    }
    if ((((*p) == 'e') || ((*p) == 'E'))) {
        const char *q = ((p + 1));
        bool eneg = false;
        int ev = 0;
        bool ed = false;
        if ((((*q) == '+') || ((*q) == '-'))) {
            eneg = (((*q) == '-'));
            q++;
        }
        for (; (((*q) >= '0') && ((*q) <= '9')); (q++), (ed = true))
            if ((ev < 100000))
                ev = (((ev * 10) + ((*q) - '0')));
        if (ed) {
            e10 += ((eneg ? (-ev) : ev));
            p = q;
        }
    }
    if (end)
        *end = (char *)p;
    double v = (double)m;
    if ((m == 0))
        return ((neg ? -0.0 : 0.0));
    if ((((e10 >= 0) && (e10 <= 22)) && (m < (1ull << 53))))
        v *= p10[e10];
    else if ((((e10 < 0) && (e10 >= -22)) && (m < (1ull << 53))))
        v /= p10[(-e10)];
    else {
        int e = e10;
        while ((e > 22)) {
            v *= 1e22;
            e -= 22;
            if ((v > 1.7976931348623157e308))
                break;
        }
        while ((e < -22)) {
            v /= 1e22;
            e += 22;
            if ((v == 0.0))
                break;
        }
        if (((e > 22) || (e < -22)))
            return ((
                neg ? (-v)
                    : v)); // 途中で抜けた（あふれ・0）: 表 p10 の外を読まない（cppcheck、2026-11-01）
        if ((e >= 0))
            v *= p10[e];
        else
            v /= p10[(-e)];
    }
    return ((neg ? (-v) : v));
}

float strtof(const char *s, char **end) {
    return (float)strtod(s, end);
}
double atof(const char *s) {
    return strtod(s, NULL);
}

// 内蔵の入口（sgx_entry_t の形）
const char *
sgx_macro_source(void); // src/sgx/sgx.c（このライブラリは src/ を取り込まない）
const char *sgb_macro_source(void) {
    return sgx_macro_source();
} // 表計算のマクロ（--macro、2026-11-15）
// Sheet（src/basic/src/vm/sheet.c の弱い口）をファームの表計算のマクロ（src/sgx/sgx.c の sgx_macro_*）へ（2026-11-15）
bool sgx_macro_active(void);
int sgx_macro_parse_ref(const char *ref, int *row, int *col);
void sgx_macro_ref_name(int row, int col, char *out, unsigned n);
int sgx_macro_get(int row, int col, sgx_macro_value_t *out);
int sgx_macro_set_number(int row, int col, double v);
int sgx_macro_set(int row, int col, const char *s);
int sgx_macro_set_formula(int row, int col, const char *f);
int sgx_macro_clear(int row, int col);
int sgx_macro_formula(int row, int col, char *out, uint32_t n);
int sgx_macro_bounds(int *r0, int *c0, int *r1, int *c1);
void sgx_macro_recalc(void);
const char *sgx_macro_name(void);
bool sgb_sheet_active(void) {
    return sgx_macro_active();
}
int sgb_sheet_parse(const char *ref, int *row, int *col) {
    return sgx_macro_parse_ref(ref, row, col);
}
void sgb_sheet_refname(int row, int col, char *out, unsigned n) {
    sgx_macro_ref_name(row, col, out, n);
}
int sgb_sheet_get(int row, int col, int *kind, double *num, char *text,
                  unsigned n) {
    sgx_macro_value_t v;
    const int e = sgx_macro_get(row, col, (&v));
    if (e)
        return e;
    *kind = v.kind;
    *num = v.num;
    if (n) {
        unsigned k = 0;
        while ((((k + 1u) < n) && v.text[k])) {
            text[k] = v.text[k];
            k++;
        }
        text[k] = 0;
    }
    return 0;
}
int sgb_sheet_set_number(int row, int col, double v) {
    return sgx_macro_set_number(row, col, v);
}
int sgb_sheet_set(int row, int col, const char *s) {
    return sgx_macro_set(row, col, s);
}
int sgb_sheet_set_formula(int row, int col, const char *f) {
    return sgx_macro_set_formula(row, col, f);
}
int sgb_sheet_clear(int row, int col) {
    return sgx_macro_clear(row, col);
}
int sgb_sheet_formula(int row, int col, char *out, unsigned n) {
    return sgx_macro_formula(row, col, out, n);
}
int sgb_sheet_bounds(int *r0, int *c0, int *r1, int *c1) {
    return sgx_macro_bounds(r0, c0, r1, c1);
}
void sgb_sheet_recalc(void) {
    sgx_macro_recalc();
}
const char *sgb_sheet_name(void) {
    return sgx_macro_name();
}

int sgbasic_builtin_main(const sgx_api_t *api, int argc, char **argv) {
    sgx = api;
    sgx_heap_reset();
    ast_forget();
    sg_str_forget();
    vm_command_line_forget();
    sgb_interrupt_reset();
    return sgbasic_main(argc, argv);
}
