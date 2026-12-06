/*
 * lexer.l - SG BASIC words (R03)
 *
 * Keywords are whole words, looked up in keywords.def after the scanner has
 * read the whole word: "TOTAL" and "PRINTX" are names, "FORI=1TO10" is no
 * longer FOR I = 1 TO 10.  Upper and lower case are the same.
 *
 * Exceptions, all from R02:
 *  - a word that starts with FN is FN + name (DEF FNSQ(X), FNSQ(3));
 *  - TAB( and SPC( are keywords only with the "(" right after them;
 *  - a keyword with "#" right after it is the keyword (PRINT#1, INPUT#2);
 *  - a word right before ".name" is a name (Sound.Play, Machine.Line);
 *  - "?" is PRINT;
 *  - REM and "'" run to the end of the line; DATA keeps its text as written
 *    up to a ":" outside quotes.
 * And after ".", AS, NEW, SUB, FUNCTION, TYPE and CLASS the next word is a
 * name even when it is a keyword (Machine.Color, FUNCTION Get, AS INT).
 *
 * The scanner also normalizes a line for LIST (upper case outside strings,
 * REM and DATA) and finds line numbers for RENUM; see source.c.
 */
%option reentrant bison-bridge noyywrap nounput noinput never-interactive
%option nodefault warn prefix="sgb_yy" extra-type="struct LexExtra *"

%{
#include "sgbasic/compiler.h"
#include "parser.h"
#include "lexer_extra.h"

#include <ctype.h>
#include <string.h>

#define YYSTYPE SGB_YYSTYPE
#undef YY_BUF_SIZE
#define YY_BUF_SIZE 1024

/* read the line from the extra data, not from a FILE */
#define YY_INPUT(buf, result, max) \
    do { \
        struct LexExtra *ex_ = yyget_extra(yyscanner); \
        size_t n_ = ex_->len - ex_->rd; \
        if (n_ > (size_t)(max)) n_ = (size_t)(max); \
        memcpy((buf), ex_->src + ex_->rd, n_); \
        ex_->rd += n_; \
        (result) = (int)n_; \
    } while (0)

/* every match: remember where it starts, copy it to the normalized output */
#define YY_USER_ACTION \
    yyextra->tok_start = yyextra->pos; \
    yyextra->pos += (size_t)yyleng; \
    lex_out(yyextra, yytext, (size_t)yyleng);

/* give back all but n characters of the match (keeps pos and the output) */
#define LESS(n) \
    do { \
        size_t back_ = (size_t)yyleng - (size_t)(n); \
        yyextra->pos -= back_; \
        lex_out_unput(yyextra, back_); \
        yyless(n); \
    } while (0)

static int word(struct LexExtra *ex, const char *text, size_t len,
                YYSTYPE *lval, bool forced_name);
%}

D       [0-9]
ID      [A-Za-z][A-Za-z0-9_]*

%x REMS DATAS

%%

[ \t\r\n]+              { /* spaces */ }

\"[^"\n]*\"?            {
                            yyextra->name_next = 0;
                            lex_keep(yyextra);
                            Node *n = ast_node(E_STR);
                            size_t len = (size_t)yyleng - 1;
                            if (len > 0 && yytext[yyleng - 1] == '"')
                                len--;
                            n->s = ast_strdup(yytext + 1, len);
                            n->slen = (int)len;
                            yylval->n = n;
                            return TOK_STRING;
                        }

({D}+"."?{D}*|"."{D}+)([EeDd][+-]?{D}+)?[%!#]? {
                            yyextra->name_next = 0;
                            lex_upper(yyextra);
                            Node *n = ast_node(E_NUM);
                            n->s = ast_strdup(yytext, (size_t)yyleng);
                            yylval->n = n;
                            return TOK_NUMBER;
                        }

"&"[Hh][0-9A-Fa-f]*     |
"&"[Oo][0-7]*           {
                            yyextra->name_next = 0;
                            lex_upper(yyextra);
                            Node *n = ast_node(E_AMP);
                            n->s = ast_strdup(yytext, (size_t)yyleng);
                            yylval->n = n;
                            return TOK_AMP;
                        }

"<"[ \t]*">"            { yyextra->name_next = 0; return TOK_NE; }
"<"[ \t]*"="            { yyextra->name_next = 0; return TOK_LE; }
">"[ \t]*"="            { yyextra->name_next = 0; return TOK_GE; }

"?"                     { yyextra->name_next = 0; lex_print_word(yyextra); return TOK_PRINT; }

"'"[^\n]*               { lex_keep(yyextra); }

[Tt][Aa][Bb]/"("        {
                            if (yyextra->name_next)
                                return word(yyextra, yytext, (size_t)yyleng, yylval, true);
                            lex_upper(yyextra);
                            return TOK_TAB;
                        }
[Ss][Pp][Cc]/"("        {
                            if (yyextra->name_next)
                                return word(yyextra, yytext, (size_t)yyleng, yylval, true);
                            lex_upper(yyextra);
                            return TOK_SPC;
                        }

{ID}/"."[A-Za-z]        { return word(yyextra, yytext, (size_t)yyleng, yylval, true); }

{ID}[$%!#]?             {
                            int t = word(yyextra, yytext, (size_t)yyleng, yylval, false);
                            if (t < 0) {
                                /* FN + name, or keyword + '#': give the rest back */
                                LESS(-t);
                                t = word(yyextra, yytext, (size_t)-t, yylval, false);
                            }
                            if (t == TOK_REM)
                                BEGIN(REMS);
                            else if (t == TOK_DATA)
                                BEGIN(DATAS);
                            return t;
                        }

"."                     { yyextra->name_next = 1; return '.'; }

[-+*/\\^=<>(),;:#]      { yyextra->name_next = 0; return yytext[0]; }

.                       { return TOK_BADCHAR; }

<REMS>[^\n]+            { lex_keep(yyextra); BEGIN(INITIAL); }
<REMS>\n                { BEGIN(INITIAL); }

<DATAS>([^:"\n]|\"[^"\n]*\"?)+ {
                            lex_keep(yyextra);
                            BEGIN(INITIAL);
                            Node *n = ast_node(E_STR);
                            n->s = ast_strdup(yytext, (size_t)yyleng);
                            n->slen = yyleng;
                            yylval->n = n;
                            return TOK_DATATEXT;
                        }
<DATAS>":"              { BEGIN(INITIAL); return ':'; }
<DATAS>\n               { BEGIN(INITIAL); }

%%

typedef struct {
    const char *text;
    int tok;
    int value;
} KwEnt;

static const KwEnt keywords[] = {
#define KW(text, tok, value) { text, TOK_##tok, value },
#include "keywords.def"
#undef KW
};

static int kw_find(const char *s, size_t n, int *value)
{
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
        const char *k = keywords[i].text;
        if (k[0] != s[0] || strlen(k) != n || memcmp(k, s, n) != 0)
            continue;
        *value = keywords[i].value;
        return keywords[i].tok;
    }
    return 0;
}

/* Return the token for a word.  A negative result -n asks the caller to
 * keep only the first n characters and call again. */
static int word(struct LexExtra *ex, const char *text, size_t len,
                YYSTYPE *lval, bool forced_name)
{
    char up[BASIC_MAX_NAME + 2];
    size_t n = len;
    if (n > BASIC_MAX_NAME + 1)
        n = BASIC_MAX_NAME + 1;
    for (size_t i = 0; i < n; i++)
        up[i] = (char)toupper((unsigned char)text[i]);
    up[n] = 0;
    lex_upper(ex);

    int suffix = -1;
    size_t base = n;
    switch (up[n - 1]) {
    case '$': suffix = VT_STRING; base = n - 1; break;
    case '%': suffix = VT_INT; base = n - 1; break;
    case '!': suffix = VT_FLOAT; base = n - 1; break;
    case '#': suffix = VT_DOUBLE; base = n - 1; break;
    default: break;
    }

    bool name = forced_name || ex->name_next;
    ex->name_next = 0;
    if (ex->proc_name && base == strlen(ex->proc_name) &&
        !memcmp(up, ex->proc_name, base))
        name = true;
    if (name && base == 3 && !memcmp(up, "NEW", 3) && suffix < 0)
        name = false;                           /* AS NEW Counter */

    if (!name && ex->field_pos) {
        /* in a TYPE / CLASS body a line is a field unless it starts with
         * one of these, so "Name As String" names a field called NAME */
        int value = 0;
        int tok = suffix < 0 ? kw_find(up, n, &value) : 0;
        if (tok == TOK_ACCESS || tok == TOK_DIM) {
            lval->i = value;
            return tok;
        }
        ex->field_pos = 0;
        if (tok != TOK_SUB && tok != TOK_FUNCTION && tok != TOK_END &&
            tok != TOK_REM)
            name = true;
    }
    ex->field_pos = 0;
    if (!name) {
        int value = 0;
        int tok = kw_find(up, n, &value);
        if (!tok && suffix == VT_DOUBLE && kw_find(up, base, &value))
            return -(int)base;                  /* PRINT#1 */
        if (!tok && base > 2 && up[0] == 'F' && up[1] == 'N')
            return -2;                          /* FNSQ(X) */
        if (tok) {
            lval->i = value;
            bool after_end = ex->end_exit;
            ex->end_exit = tok == TOK_END || tok == TOK_EXIT;
            if (tok == TOK_AS || tok == TOK_NEW)
                ex->name_next = 1;
            /* SUB Name / FUNCTION Get: the name follows, but not in END SUB,
             * EXIT FUNCTION ... ELSE */
            if ((tok == TOK_SUB || tok == TOK_FUNCTION || tok == TOK_TYPE ||
                 tok == TOK_CLASS) && !after_end)
                ex->name_next = 1;
            return tok;
        }
    }
    ex->end_exit = 0;
    if (base > BASIC_MAX_NAME)
        return TOK_BADCHAR;                     /* name too long */
    Node *nd = ast_node(E_REF);
    nd->s = ast_strdup(up, base);
    nd->op = suffix;
    lval->n = nd;
    return TOK_NAME;
}

void *lex_scanner(struct LexExtra *ex)
{
    if (!ex->scanner) {
        yyscan_t s;
        if (sgb_yylex_init_extra(ex, &s))
            return NULL;
        ex->scanner = s;
    }
    yyset_extra(ex, ex->scanner);
    return ex->scanner;
}

void lex_begin(struct LexExtra *ex, const char *src, size_t len)
{
    struct yyguts_t *yyg = (struct yyguts_t *)ex->scanner;
    ex->src = src;
    ex->len = len;
    ex->rd = 0;
    ex->pos = 0;
    ex->tok_start = 0;
    ex->name_next = 0;
    ex->field_pos = 0;
    ex->end_exit = 0;
    sgb_yyrestart(NULL, ex->scanner);
    BEGIN(INITIAL);
}

/* is this upper-case word a keyword (FUNCTION Get: R02 assigned the result
 * of a keyword-named function without making a variable of that name) */
bool lex_is_keyword(const char *word)
{
    int value;
    return kw_find(word, strlen(word), &value) != 0;
}
