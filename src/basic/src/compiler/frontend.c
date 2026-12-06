/*
 * frontend.c - glue between the flex scanner, the bison parser and the
 * rest of the compiler: the per-line node arena, parsing one line, the
 * normalized text LIST shows, and the line numbers RENUM rewrites.
 */
#include "sgbasic/compiler.h"
#include "ast.h"
#include "parser.h"
#include "lexer_extra.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------- arena */

typedef struct Chunk {
    struct Chunk *next;
    size_t used, cap;
    double data[]; /* the nodes and strings, 8-byte aligned */
} Chunk;

#define CHUNK_BYTES 4096

typedef struct {
    Chunk *chunks;       /* first one is kept between lines */
    Chunk *cur;          /* the one allocations come from */
    struct LexExtra lex; /* the one scanner, made on first use */
    VM *arena_vm;
} AstArena;

#ifdef SGB_MULTI_INST
static AstArena *ast_slots[SGB_MAX_INST];
static AstArena *ast_get(bool create) {
    const unsigned slot = sgb_slot();
    if (((!ast_slots[slot]) && create))
        ast_slots[slot] = calloc(1, sizeof(AstArena));
    return ast_slots[slot];
}
void ast_forget(void) {
    ast_slots[sgb_slot()] = NULL;
}
#else
static AstArena ast_one;
static AstArena *ast_get(bool create) {
    (void)create;
    return (&ast_one);
}
void ast_forget(void) {
    memset((&ast_one), 0, sizeof(ast_one));
}
#endif

void ast_reset(void) {
    AstArena *a = ast_get(false);
    // cppcheck-suppress knownConditionTrueFalse ; ast_get は確保に失敗すると NULL（cppcheck は失敗の道を見ない。2026-11-28）
    if (((!a) || (!a->chunks)))
        return;
    Chunk *c = a->chunks->next;
    while (c) {
        Chunk *n = c->next;
        free(c);
        c = n;
    }
    a->chunks->next = NULL;
    a->chunks->used = 0;
    a->cur = a->chunks;
}

static void *arena_alloc(size_t n) {
    AstArena *a = ast_get(true);
    // cppcheck-suppress knownConditionTrueFalse ; ast_get は確保に失敗すると NULL（cppcheck は失敗の道を見ない。2026-11-28）
    if ((!a))
        abort();
    n = ((((n + sizeof(double)) - 1) & (~(sizeof(double) - 1))));
    if (((!a->cur) || ((a->cur->used + n) > a->cur->cap))) {
        size_t cap = (((n > CHUNK_BYTES) ? n : CHUNK_BYTES));
        Chunk *c = malloc((sizeof(Chunk) + cap));
        if ((!c)) {
            if (a->arena_vm)
                vm_error(a->arena_vm, ERR_OM);
            abort();
        }
        c->cap = cap;
        c->used = 0;
        c->next = NULL;
        if ((!a->chunks))
            a->chunks = c;
        else
            a->cur->next = c;
        a->cur = c;
    }
    void *p = (((char *)a->cur->data + a->cur->used));
    a->cur->used += n;
    return p;
}

Node *ast_node(NodeKind kind) {
    Node *n = arena_alloc(sizeof(Node));
    memset(n, 0, sizeof(*n));
    n->kind = kind;
    n->op = -1;
    return n;
}

char *ast_strdup(const char *s, size_t n) {
    char *p = arena_alloc((n + 1));
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

Node *ast_append(Node *list, Node *item) {
    if ((!list))
        return item;
    Node *t = list;
    while (t->next)
        t = t->next;
    t->next = item;
    return list;
}

int ast_count(const Node *list) {
    int n = 0;
    for (; list; (list = list->next))
        n++;
    return n;
}

void lex_out_grow(struct LexExtra *ex, size_t need) {
    size_t cap = ((ex->ocap ? ex->ocap : 64));
    while ((cap < need))
        cap *= 2;
    char *p = realloc(ex->out, cap);
    if ((!p)) {
        ex->oom = true;
        return;
    }
    ex->out = p;
    ex->ocap = cap;
}

/* -------------------------------------------------------------- parsing */

int sgb_yyparse(void *scanner, Parse *ps);
int sgb_yylex(SGB_YYSTYPE *lval, void *scanner);

static void *scanner_for(AstArena *a, VM *vm) {
    void *s = lex_scanner((&a->lex));
    if ((!s))
        vm_error(vm, ERR_OM);
    return s;
}

Node *ast_parse_line(VM *vm, const char *text, size_t len,
                     const char *proc_name) {
    return ast_parse_line_ctx(vm, text, len, proc_name, 0);
}

Node *ast_parse_line_ctx(VM *vm, const char *text, size_t len,
                         const char *proc_name, int ctx) {
    AstArena *a = ast_get(true);
    // cppcheck-suppress knownConditionTrueFalse ; ast_get は確保に失敗すると NULL（cppcheck は失敗の道を見ない。2026-11-28）
    if ((!a))
        vm_error(vm, ERR_OM);
    a->arena_vm = vm;
    ast_reset();
    void *sc = scanner_for(a, vm);
    a->lex.out = NULL;
    a->lex.proc_name = (((proc_name && proc_name[0]) ? proc_name : NULL));
    lex_begin((&a->lex), text, len);
    a->lex.field_pos = ((ctx == 1));
    Parse ps = {NULL, 0};
    int rc = sgb_yyparse(sc, (&ps));
    a->lex.proc_name = NULL;
    if (((rc != 0) || ps.err))
        vm_error(vm, ps.err ? (ErrCode)ps.err : ERR_SN);
    return ps.result;
}

/* ------------------------------------------------------------ LIST text */

/* Upper case outside strings, REM and DATA, "?" spelled PRINT: the text
 * the program keeps and LIST shows (R02 kept crunched tokens and expanded
 * them, which came out the same way). */
void line_normalize(const char *in, size_t len, byte **out, size_t *outlen) {
    *out = NULL;
    *outlen = 0;
    AstArena *a = ast_get(true);
    // cppcheck-suppress knownConditionTrueFalse ; ast_get は確保に失敗すると NULL（cppcheck は失敗の道を見ない。2026-11-28）
    if ((!a))
        return;
    ast_reset();
    void *sc = lex_scanner((&a->lex));
    if ((!sc))
        return;
    a->lex.proc_name = NULL;
    a->lex.out = malloc((len + 16));
    a->lex.olen = 0;
    a->lex.ocap = ((len + 16));
    a->lex.oom = ((a->lex.out == NULL));
    if (a->lex.oom)
        return;
    lex_begin((&a->lex), in, len);
    SGB_YYSTYPE v;
    while ((sgb_yylex((&v), sc) != 0)) {
    }
    if (a->lex.oom) {
        free(a->lex.out);
    } else {
        a->lex.out[a->lex.olen] = 0;
        *out = (byte *)a->lex.out;
        *outlen = a->lex.olen;
    }
    a->lex.out = NULL;
}

/* ----------------------------------------------------------------- RENUM */

/* Rewrite the line numbers after GOTO, GO TO, GOSUB, THEN, ELSE, RESTORE,
 * RUN and RESUME (and the lists after ON ... GOTO / GOSUB). */
byte *line_renumber(const byte *text, size_t len, const int (*map)[2], int nmap,
                    size_t *outlen) {
    AstArena *a = ast_get(true);
    // cppcheck-suppress knownConditionTrueFalse ; ast_get は確保に失敗すると NULL（cppcheck は失敗の道を見ない。2026-11-28）
    if ((!a))
        return NULL;
    ast_reset();
    void *sc = lex_scanner((&a->lex));
    size_t cap = ((len + 64));
    byte *out = malloc(cap);
    if (((!sc) || (!out))) {
        free(out);
        return NULL;
    }
    a->lex.proc_name = NULL;
    a->lex.out = NULL;
    lex_begin((&a->lex), (const char *)text, len);

    size_t o = 0, copied = 0;
    int want = 0;              /* 1 one number may follow, 2 a list */
    bool after_number = false; /* in a list, just after a number */
    bool after_go = false;
    SGB_YYSTYPE v;
    int t;
    while (((t = sgb_yylex((&v), sc)) != 0)) {
        int next_want = 0;
        if (((t == TOK_NUMBER) && want)) {
            const size_t s = a->lex.tok_start, e = a->lex.pos;
            unsigned long old = 0;
            bool digits = true;
            for (size_t i = s; (i < e); (i++)) {
                if ((!isdigit(text[i]))) {
                    digits = false;
                    break;
                }
                old = (((old * 10) + (unsigned long)(text[i] - '0')));
            }
            int repl = -1;
            for (int m = 0; (digits && (m < nmap)); (m++))
                if (((unsigned long)map[m][0] == old))
                    repl = map[m][1];
            if ((repl >= 0)) {
                char num[16];
                int n = snprintf(num, sizeof(num), "%d", repl);
                size_t need =
                    (((((o + (s - copied)) + (size_t)n) + (len - e)) + 1));
                if ((need > cap)) {
                    cap = ((need * 2));
                    byte *p = realloc(out, cap);
                    if ((!p)) {
                        free(out);
                        return NULL;
                    }
                    out = p;
                }
                memcpy((out + o), (text + copied), (s - copied));
                o += ((s - copied));
                memcpy((out + o), num, (size_t)n);
                o += (size_t)n;
                copied = e;
            }
            if ((want == 2)) {
                next_want = 2;
                after_number = true;
            }
        } else if ((((t == ',') && (want == 2)) && after_number)) {
            next_want = 2;
            after_number = false;
        } else if (((t == TOK_GOTO) || (t == TOK_GOSUB))) {
            next_want = 2;
            after_number = false;
        } else if (((((((t == TOK_THEN) || (t == TOK_ELSE)) ||
                       (t == TOK_RESTORE)) ||
                      (t == TOK_RUN)) ||
                     (t == TOK_RESUME)) ||
                    ((t == TOK_TO) && after_go))) {
            next_want = 1;
        }
        after_go = ((t == TOK_GO));
        want = next_want;
        if (((want == 2) && (t == TOK_NUMBER)))
            want = 2;
    }
    size_t need = (((o + (len - copied)) + 1));
    if ((need > cap)) {
        byte *p = realloc(out, need);
        if ((!p)) {
            free(out);
            return NULL;
        }
        out = p;
    }
    memcpy((out + o), (text + copied), (len - copied));
    o += ((len - copied));
    out[o] = 0;
    *outlen = o;
    return out;
}
