/*
 * lexer_extra.h - state shared by the scanner (lexer.l) and its callers
 */
#ifndef SGBASIC_LEXER_EXTRA_H
#define SGBASIC_LEXER_EXTRA_H

#include <stdbool.h>
#include <stddef.h>

struct LexExtra {
    void *scanner;
    const char *src;  /* the line being scanned */
    size_t len, rd;   /* its length, how much flex has read */
    size_t pos;       /* offset just after the last match */
    size_t tok_start; /* offset of the last match */
    int name_next;    /* the next word is a name (after ".", AS...) */
    int end_exit;     /* the last word was END or EXIT (END SUB is no header) */
    const char *proc_name; /* procedure being compiled, upper case */
    int field_pos;         /* a TYPE / CLASS line where a field name may
                                 * come next ("Name As String") */

    /* normalized copy of the line (LIST shows it); NULL = not wanted */
    char *out;
    size_t olen, ocap;
    bool oom;
};

void *lex_scanner(struct LexExtra *ex);
void lex_begin(struct LexExtra *ex, const char *src, size_t len);
bool lex_is_keyword(const char *word);

/* normalized output: every match is copied as written, then words and
 * numbers are turned to upper case; strings, REM and DATA text are kept */
static inline void lex_out(struct LexExtra *ex, const char *s, size_t n);
static inline void lex_out_unput(struct LexExtra *ex, size_t n) {
    if (ex->out)
        ex->olen = (((n <= ex->olen) ? (ex->olen - n) : 0));
}

void lex_out_grow(struct LexExtra *ex, size_t need);

static inline void lex_out(struct LexExtra *ex, const char *s, size_t n) {
    if ((!ex->out))
        return;
    if ((((ex->olen + n) + 8) > ex->ocap))
        lex_out_grow(ex, ((ex->olen + n) + 8));
    if (ex->oom)
        return;
    for (size_t i = 0; (i < n); (i++))
        ex->out[(ex->olen++)] = s[i];
}

static inline void lex_upper(struct LexExtra *ex) {
    if (((!ex->out) || ex->oom))
        return;
    size_t n = ((ex->pos - ex->tok_start));
    for (size_t i = ((ex->olen >= n) ? (ex->olen - n) : 0); (i < ex->olen);
         (i++))
        if (((ex->out[i] >= 'a') && (ex->out[i] <= 'z')))
            ex->out[i] = (char)((ex->out[i] - 'a') + 'A');
}

static inline void lex_keep(struct LexExtra *ex) {
    (void)ex;
}

/* "?" is shown as PRINT, as R02 did */
static inline void lex_print_word(struct LexExtra *ex) {
    if ((((!ex->out) || ex->oom) || (ex->olen == 0)))
        return;
    ex->olen--;
    lex_out(ex, "PRINT", 5);
}

#endif
