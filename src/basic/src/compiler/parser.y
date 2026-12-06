/*
 * parser.y - SG BASIC grammar (R03): one program line -> syntax tree
 *
 * The tree goes to codegen.c, which emits the same register bytecode the
 * R02 recursive-descent compiler did.  Things that need the symbol tables
 * (is this name a SUB, a label, a field of the class being compiled?) are
 * decided there, not here, so the grammar only describes the shape.
 *
 * Conflicts are resolved with precedence, all in the way the R02 parser
 * behaved:
 *  - after IF ... THEN the statements run to the end of the line, and an
 *    ELSE belongs to the nearest IF (IFX below ':' and ELSE);
 *  - "name (" is always the name's own argument list or subscript, never a
 *    parenthesized first argument (LOW below '(');
 *  - a PRINT item takes as much of the expression as it can (LOW below the
 *    operators), so PRINT A -1 prints A-1.
 */
%code requires {
#include "ast.h"
#include <stdint.h>
typedef struct Parse {
    Node *result;
    int err;                    /* ERR_* found by an action, 0 = syntax */
} Parse;
}

%code {
#include "sgbasic/compiler.h"
#include <ctype.h>
#include <string.h>

int sgb_yylex(SGB_YYSTYPE *lval, void *scanner);
static void sgb_yyerror(void *scanner, Parse *ps, const char *msg)
{
    (void)scanner;
    (void)ps;
    (void)msg;
}

static Node *mk(NodeKind k, Node *a, Node *b)
{
    Node *n = ast_node(k);
    n->a = a;
    n->b = b;
    return n;
}

static Node *mkop(NodeKind k, int op, Node *a, Node *b)
{
    Node *n = mk(k, a, b);
    n->op = op;
    return n;
}

/* A line number written after GOTO and friends: digits only, 0..65529. */
static Node *line_target(Parse *ps, Node *num)
{
    Node *t = ast_node(S_TARGET);
    unsigned long v = 0;
    const char *s = num->s;
    if (!*s)
        ps->err = ERR_SN;
    for (; *s; s++) {
        if (!isdigit((unsigned char)*s)) {
            ps->err = ERR_SN;
            break;
        }
        v = v * 10 + (unsigned long)(*s - '0');
        if (v > BASIC_MAX_LINENO) {
            ps->err = ERR_SN;
            break;
        }
    }
    t->ival = (int)v;
    t->s = NULL;
    return t;
}

static Node *label_target(Node *name)
{
    Node *t = ast_node(S_TARGET);
    t->ival = -1;
    t->s = name->s;
    return t;
}

#define CHECK(ps) do { if ((ps)->err) YYABORT; } while (0)
}

%define api.pure full
%define api.prefix {sgb_yy}
%define api.token.prefix {TOK_}
%lex-param {void *scanner}
%parse-param {void *scanner} {Parse *ps}

%union {
    Node *n;
    int i;
}

/* tokens that carry a node */
%token <n> NAME NUMBER AMP STRING DATATEXT
/* keywords; FUNC / FUNC0 / PSTMT* / DEFTYPE / ACCESS / BOUND / VARPTR carry
 * the built-in or platform code of the word (keywords.def) */
%token <i> FUNC FUNC0 PSTMT0 PSTMT1 PSTMT2 PSTMT12 DEFTYPE ACCESS BOUND VARPTR
%token END FOR NEXT DATA INPUT DIM READ LET GOTO RUN IF RESTORE GOSUB RETURN
%token REM STOP ON NULL_ WAIT LOAD SAVE DEF POKE PRINT CONT LIST CLEAR GET
%token NEW GO ELSE WHILE WEND SWAP ERASE OPTION LINE WRITE RANDOMIZE TRON
%token TROFF ERROR RESUME OPEN CLOSE FIELD LSET RSET PUT TO FN THEN STEP USING
%token BASE AS RANDOM OUTPUT APPEND NOT AND OR XOR EQV IMP MOD FILES NAME_
%token LPRINT PSET COMMON CHAIN SUB FUNCTION TYPE CLASS CALL SET REDIM
%token PRESERVE BYVAL BYREF NOTHING EXIT EMPTY LPOS TAB SPC NE LE GE BADCHAR

%type <n> line stmts stmt simple if_stmt else_part ref args_opt exprlist
%type <n> args_np expr primary target targets pitems pitem witems wlist
%type <n> litems lvlist dimlist dimitem dims_opt as_opt type_spec fileno
%type <n> closelist fitems fitem namelist ranges range clear_list clear_elem
%type <n> chain_opts chain_opt proc_head type_head params_opt params param
%type <n> commonlist commonitem nextlist step_opt list_range
%type <i> open_mode byref_opt preserve_opt sep

%precedence IFX
%precedence ':' ELSE
%precedence LOW
%left IMP
%left EQV
%left XOR
%left OR
%left AND
%precedence NOT
%left '=' NE LE GE '<' '>'
%left '+' '-'
%left MOD
%left '\\'
%left '*' '/'
%precedence UNARY
%left '^'
%precedence '('

%%

line:
      stmts                     { ps->result = $1; }
    ;

stmts:
      stmt                      { $$ = $1; }
    | stmts ':' stmt            { $$ = ast_append($1, $3); }
    ;

stmt:
      %empty                    { $$ = ast_node(S_EMPTY); }
    | simple                    { $$ = $1; CHECK(ps); }
    | if_stmt                   { $$ = $1; }
    ;

if_stmt:
      IF expr THEN NUMBER %prec IFX
        { $$ = mk(S_IF, $2, line_target(ps, $4)); $$->ival = 1; CHECK(ps); }
    | IF expr THEN NUMBER ELSE else_part
        { $$ = mk(S_IF, $2, line_target(ps, $4)); $$->ival = 1; $$->c = $6; CHECK(ps); }
    | IF expr THEN stmts %prec IFX
        { $$ = mk(S_IF, $2, $4); }
    | IF expr THEN stmts ELSE else_part
        { $$ = mk(S_IF, $2, $4); $$->c = $6; }
    | IF expr GOTO target
        { $$ = mk(S_IF, $2, $4); $$->ival = 2; }
    ;

/* ELSE 100 is a jump (S_TARGET), anything else statements */
else_part:
      NUMBER                    { $$ = line_target(ps, $1); CHECK(ps); }
    | stmts %prec IFX           { $$ = $1; }
    ;

target:
      NUMBER                    { $$ = line_target(ps, $1); CHECK(ps); }
    | NAME                      { $$ = label_target($1); }
    ;

targets:
      target                    { $$ = $1; }
    | targets ',' target        { $$ = ast_append($1, $3); }
    ;

simple:
      ref '=' expr              { $$ = mk(S_ASSIGN, $1, $3); }
    | LET ref '=' expr          { $$ = mk(S_ASSIGN, $2, $4); $$->ival = 1; }
    | ref                       { $$ = mk(S_CALLSTMT, $1, NULL); }
    | ref args_np               { $$ = mk(S_CALLSTMT, $1, $2); $$->ival = 1; }
    | ref AS type_spec          { $$ = mk(S_FIELDDECL, $1, $3); }
    | SET ref '=' expr          { $$ = mk(S_SET, $2, $4); }
    | CALL ref                  { $$ = mk(S_CALL, $2, NULL); }
    | CALL ref args_np          { $$ = mk(S_CALL, $2, $3); $$->ival = 1; }
    | PRINT pitems              { $$ = mkop(S_PRINT, 0, NULL, $2); }
    | PRINT '#' expr ',' pitems { $$ = mkop(S_PRINT, 1, $3, $5); }
    | PRINT USING expr ';' pitems { $$ = mkop(S_PRINT, 2, $3, $5); }
    | PRINT USING expr ',' pitems { $$ = mkop(S_PRINT, 2, $3, $5); }
    | WRITE witems              { $$ = mk(S_WRITE, NULL, $2); }
    | WRITE '#' expr ',' witems { $$ = mk(S_WRITE, $3, $5); }
    | LPRINT litems             { $$ = mk(S_LPRINT, NULL, $2); }
    | INPUT lvlist              { $$ = mk(S_INPUT, NULL, $2); }
    | INPUT STRING ';' lvlist   { $$ = mk(S_INPUT, NULL, $4); $$->c = $2; }
    | INPUT '#' expr ',' lvlist { $$ = mk(S_INPUT, $3, $5); $$->ival2 = 1; }
    | LINE INPUT ref            { $$ = mk(S_INPUT, NULL, $3); $$->ival = 1; }
    | LINE INPUT STRING ';' ref { $$ = mk(S_INPUT, NULL, $5); $$->ival = 1; $$->c = $3; }
    | LINE INPUT '#' expr ',' ref { $$ = mk(S_INPUT, $4, $6); $$->ival = 1; $$->ival2 = 1; }
    | DATA                      { $$ = ast_node(S_DATA); $$->s = ""; }
    | DATA DATATEXT             { $$ = ast_node(S_DATA); $$->s = $2->s; }
    | READ lvlist               { $$ = mk(S_READ, NULL, $2); }
    | FOR NAME '=' expr TO expr step_opt
        { $$ = mk(S_FOR, $4, $6); $$->c = $7; $$->d = $2; }
    | NEXT                      { $$ = mk(S_NEXT, NULL, NULL); }
    | NEXT nextlist             { $$ = mk(S_NEXT, NULL, $2); }
    | WHILE expr                { $$ = mk(S_WHILE, $2, NULL); }
    | WEND                      { $$ = ast_node(S_WEND); }
    | DIM dimlist               { $$ = mk(S_DIM, NULL, $2); }
    | REDIM preserve_opt NAME '(' args_opt ')' as_opt
        { $$ = mk(S_REDIM, $5, $7); $$->ival = $2; $$->d = $3; }
    | ERASE namelist            { $$ = mk(S_ERASE, NULL, $2); }
    | SWAP ref ',' ref          { $$ = mk(S_SWAP, $2, $4); }
    | DEF FN NAME '(' NAME ')' '=' expr
        { $$ = mk(S_DEFFN, $8, NULL); $$->d = $3; $$->c = $5; }
    | DEFTYPE ranges            { $$ = mk(S_DEFTYPE, NULL, $2); $$->ival = $1; }
    | OPTION BASE expr          { $$ = mk(S_OPTION, $3, NULL); }
    | GOTO target               { $$ = mk(S_GOTO, $2, NULL); }
    | GO TO target              { $$ = mk(S_GOTO, $3, NULL); }
    | GOSUB target              { $$ = mk(S_GOSUB, $2, NULL); }
    | ON expr GOTO targets      { $$ = mkop(S_ON, 0, $2, $4); }
    | ON expr GOSUB targets     { $$ = mkop(S_ON, 1, $2, $4); }
    | ON ERROR GOTO target      { $$ = mk(S_ONERROR, $4, NULL); }
    | RETURN                    { $$ = mk(S_RETURN, NULL, NULL); }
    | RETURN expr               { $$ = mk(S_RETURN, $2, NULL); }
    | RESUME                    { $$ = ast_node(S_RESUME); }
    | RESUME NEXT               { $$ = ast_node(S_RESUME); $$->ival = 1; }
    | RESUME target             { $$ = mk(S_RESUME, $2, NULL); $$->ival = 2; }
    | RUN                       { $$ = mk(S_RUN, NULL, NULL); }
    | RUN expr                  { $$ = mk(S_RUN, $2, NULL); }
    | RESTORE                   { $$ = mk(S_RESTORE, NULL, NULL); }
    | RESTORE target            { $$ = mk(S_RESTORE, $2, NULL); }
    | ERROR expr                { $$ = mk(S_ERROR, $2, NULL); }
    | END                       { $$ = mkop(S_SIMPLE, OP_END, NULL, NULL); }
    | STOP                      { $$ = mkop(S_SIMPLE, OP_STOP, NULL, NULL); }
    | CONT                      { $$ = mkop(S_SIMPLE, OP_CONT, NULL, NULL); }
    | TRON                      { $$ = mkop(S_SIMPLE, OP_TRON, NULL, NULL); }
    | TROFF                     { $$ = mkop(S_SIMPLE, OP_TROFF, NULL, NULL); }
    | NEW                       { $$ = mkop(S_SIMPLE, OP_NEW, NULL, NULL); }
    | LOAD expr                 { $$ = mkop(S_EXPR1, OP_LOAD, $2, NULL); }
    | SAVE expr                 { $$ = mkop(S_EXPR1, OP_SAVE, $2, NULL); }
    | NULL_ expr                { $$ = mkop(S_EXPR1, OP_NULL, $2, NULL); }
    | POKE expr ',' expr        { $$ = mkop(S_EXPR2, OP_POKE, $2, $4); }
    | WAIT expr ',' expr        { $$ = mk(S_WAIT, $2, $4); }
    | WAIT expr ',' expr ',' expr { $$ = mk(S_WAIT, $2, $4); $$->c = $6; }
    | RANDOMIZE                 { $$ = mk(S_RANDOMIZE, NULL, NULL); }
    | RANDOMIZE expr            { $$ = mk(S_RANDOMIZE, $2, NULL); }
    | LIST list_range           { $$ = $2; }
    | CLEAR clear_list          { $$ = $2; CHECK(ps); }
    | GET fileno                { $$ = mkop(S_GETPUT, OP_GET, $2, NULL); }
    | GET fileno ',' expr       { $$ = mkop(S_GETPUT, OP_GET, $2, $4); }
    | PUT fileno                { $$ = mkop(S_GETPUT, OP_PUT, $2, NULL); }
    | PUT fileno ',' expr       { $$ = mkop(S_GETPUT, OP_PUT, $2, $4); }
    | CLOSE                     { $$ = mk(S_CLOSE, NULL, NULL); }
    | CLOSE closelist           { $$ = mk(S_CLOSE, NULL, $2); }
    | OPEN expr ',' fileno ',' expr
        { $$ = mk(S_OPEN, $2, $4); $$->c = $6; }
    | OPEN expr ',' fileno ',' expr ',' expr
        { $$ = mk(S_OPEN, $2, $4); $$->c = $6; $$->d = $8; }
    | OPEN expr open_mode AS fileno
        { $$ = mk(S_OPEN, $2, $5); $$->ival = 1; $$->op = $3; }
    | OPEN expr open_mode AS fileno FUNC '=' expr
        { $$ = mk(S_OPEN, $2, $5); $$->ival = 1; $$->op = $3; $$->d = $8;
          if ($6 != BI_LEN) { ps->err = ERR_SN; YYABORT; } }
    | FIELD fileno ',' fitems   { $$ = mk(S_FIELD, $2, $4); }
    | LSET ref '=' expr         { $$ = mk(S_LSET, $2, $4); }
    | RSET ref '=' expr         { $$ = mk(S_LSET, $2, $4); $$->ival = 1; }
    | PSTMT0                    { $$ = mk(S_PSTMT, NULL, NULL); $$->ival = $1; }
    | PSTMT0 expr               { if ($1 != PLATFORM_SYSTEM) { ps->err = ERR_SN; YYABORT; }
                                  $$ = mk(S_PSTMT, $2, NULL); $$->ival = $1; }   // SYSTEM n
    | PSTMT1 expr               { $$ = mk(S_PSTMT, $2, NULL); $$->ival = $1; }
    | PSTMT2 expr ',' expr      { $$ = mk(S_PSTMT, $2, $4); $$->ival = $1; }
    | PSTMT12 expr              { $$ = mk(S_PSTMT, $2, NULL); $$->ival = $1; }
    | PSTMT12 expr ',' expr     { $$ = mk(S_PSTMT, $2, $4); $$->ival = $1; }
    | FILES                     { $$ = mk(S_PSTMT, NULL, NULL); $$->ival = PLATFORM_FILES; }
    | FILES expr                { $$ = mk(S_PSTMT, $2, NULL); $$->ival = PLATFORM_FILES; }
    | NAME_ expr AS expr        { $$ = mk(S_PSTMT, $2, $4); $$->ival = PLATFORM_NAME; }
    | PSET expr ',' expr        { $$ = mk(S_PSET, $2, $4); }
    | PSET expr ',' expr ',' expr { $$ = mk(S_PSET, $2, $4); $$->c = $6; }
    | PSET '(' expr ',' expr ')'  { $$ = mk(S_PSET, $3, $5); }
    | PSET '(' expr ',' expr ',' expr ')' { $$ = mk(S_PSET, $3, $5); $$->c = $7; }
    | COMMON commonlist         { $$ = mk(S_COMMON, NULL, $2); }
    | CHAIN expr chain_opts     { $$ = mk(S_CHAIN, $2, $3); }
    | EXIT SUB                  { $$ = ast_node(S_EXIT); }
    | EXIT FUNCTION             { $$ = ast_node(S_EXIT); }
    | EXIT FOR                  { $$ = ast_node(S_EXIT); }
    | EXIT WHILE                { $$ = ast_node(S_EXIT); }
    | EXIT NAME                 { $$ = ast_node(S_EXIT); }
    | proc_head                 { $$ = $1; }
    | ACCESS proc_head          { $$ = $2; }
    | type_head                 { $$ = $1; }
    | ACCESS type_head          { $$ = $2; }
    | ACCESS ref as_opt         { $$ = mk(S_FIELDDECL, $2, $3); }
    | ACCESS DIM dimlist        { $$ = mk(S_DIM, NULL, $3); }
    | END SUB                   { $$ = ast_node(S_ENDBLOCK); $$->ival = 1; }
    | END FUNCTION              { $$ = ast_node(S_ENDBLOCK); $$->ival = 2; }
    | END TYPE                  { $$ = ast_node(S_ENDBLOCK); $$->ival = 3; }
    | END CLASS                 { $$ = ast_node(S_ENDBLOCK); $$->ival = 4; }
    | REM                       { $$ = ast_node(S_REM); }
    ;

/* ---------------------------------------------------------------- pieces */

ref:
      NAME %prec LOW            { $$ = $1; }
    | NAME '(' args_opt ')'     { $$ = $1; $$->a = $3; $$->ival = 1; }
    | ref '.' NAME %prec LOW
        { Node *m = $3; m->kind = E_MEMBER; $$ = $1; $$->b = ast_append($$->b, m); }
    | ref '.' NAME '(' args_opt ')'
        { Node *m = $3; m->kind = E_MEMBER; m->a = $5; m->ival = 1;
          $$ = $1; $$->b = ast_append($$->b, m); }
    ;

args_opt:
      %empty                    { $$ = NULL; }
    | exprlist                  { $$ = $1; }
    ;

exprlist:
      expr                      { $$ = $1; }
    | exprlist ',' expr         { $$ = ast_append($1, $3); }
    ;

args_np:
      exprlist                  { $$ = $1; }
    ;

step_opt:
      %empty                    { $$ = NULL; }
    | STEP expr                 { $$ = $2; }
    ;

nextlist:
      NAME                      { $$ = $1; }
    | nextlist ',' NAME         { $$ = ast_append($1, $3); }
    ;

pitems:
      %empty                    { $$ = NULL; }
    | pitems pitem              { $$ = ast_append($1, $2); }
    ;

pitem:
      ','                       { $$ = mkop(S_PITEM, PRINT_COMMA, NULL, NULL); }
    | ';'                       { $$ = mkop(S_PITEM, PRINT_SEMI, NULL, NULL); }
    | expr %prec LOW            { $$ = mkop(S_PITEM, PRINT_VALUE, $1, NULL); }
    | TAB '(' expr ')'          { $$ = mkop(S_PITEM, PRINT_TAB, $3, NULL); }
    | SPC '(' expr ')'          { $$ = mkop(S_PITEM, PRINT_SPC, $3, NULL); }
    ;

sep:
      ','                       { $$ = 0; }
    | ';'                       { $$ = 1; }
    ;

witems:
      %empty                    { $$ = NULL; }
    | wlist                     { $$ = $1; }
    | wlist sep                 { $$ = $1; }
    ;

wlist:
      expr                      { $$ = $1; }
    | wlist sep expr            { $$ = ast_append($1, $3); }
    ;

litems:
      %empty                    { $$ = NULL; }
    | litems expr %prec LOW     { $$ = ast_append($1, $2); }
    | litems expr sep           { $$ = ast_append($1, $2); }
    ;

lvlist:
      ref                       { $$ = $1; }
    | lvlist ',' ref            { $$ = ast_append($1, $3); }
    ;

dimlist:
      dimitem                   { $$ = $1; }
    | dimlist ',' dimitem       { $$ = ast_append($1, $3); }
    ;

dimitem:
      NAME dims_opt as_opt
        { $$ = ast_node(S_DIMITEM); $$->d = $1; $$->b = $3;
          if ($2) { $$->ival = 1; $$->a = $2->a; } }
    ;

/* N_LIST wraps the subscripts so "DIM A()" (no subscripts) still shows the
 * parentheses */
dims_opt:
      %empty                    { $$ = NULL; }
    | '(' args_opt ')'          { $$ = mk(N_LIST, $2, NULL); }
    ;

as_opt:
      %empty                    { $$ = NULL; }
    | AS type_spec              { $$ = $2; }
    | AS NEW type_spec          { $$ = $3; $$->c = $3; }
    ;

type_spec:
      NAME                      { $$ = ast_node(S_TYPESPEC); $$->s = $1->s; }
    ;

preserve_opt:
      %empty                    { $$ = 0; }
    | PRESERVE                  { $$ = 1; }
    ;

fileno:
      '#' expr                  { $$ = $2; }
    | expr                      { $$ = $1; }
    ;

closelist:
      fileno                    { $$ = $1; }
    | closelist ',' fileno      { $$ = ast_append($1, $3); }
    ;

open_mode:
      %empty                    { $$ = 0; }
    | FOR RANDOM                { $$ = 0; }
    | FOR INPUT                 { $$ = 1; }
    | FOR OUTPUT                { $$ = 2; }
    | FOR APPEND                { $$ = 3; }
    ;

fitems:
      fitem                     { $$ = $1; }
    | fitems ',' fitem          { $$ = ast_append($1, $3); }
    ;

fitem:
      expr AS ref               { $$ = mk(S_FITEM, $1, $3); }
    ;

namelist:
      NAME                      { $$ = $1; }
    | namelist ',' NAME         { $$ = ast_append($1, $3); }
    ;

ranges:
      range                     { $$ = $1; }
    | ranges ',' range          { $$ = ast_append($1, $3); }
    ;

range:
      NAME                      { $$ = mk(S_RANGE, $1, NULL); }
    | NAME '-' NAME             { $$ = mk(S_RANGE, $1, $3); }
    ;

/* LIST [n][-[m]]: the R02 rules (LIST n is one line, LIST 0 everything) */
list_range:
      %empty
        { $$ = ast_node(S_LIST); $$->ival = 0; $$->ival2 = 65535; }
    | NUMBER
        { Node *t = line_target(ps, $1); CHECK(ps);
          $$ = ast_node(S_LIST); $$->ival = t->ival;
          $$->ival2 = t->ival == 0 ? 65535 : t->ival; }
    | NUMBER '-'
        { Node *t = line_target(ps, $1); CHECK(ps);
          $$ = ast_node(S_LIST); $$->ival = t->ival; $$->ival2 = 65535; }
    | NUMBER '-' NUMBER
        { Node *t = line_target(ps, $1); Node *u = line_target(ps, $3); CHECK(ps);
          $$ = ast_node(S_LIST); $$->ival = t->ival; $$->ival2 = u->ival; }
    | '-'
        { $$ = ast_node(S_LIST); $$->ival = 0; $$->ival2 = 65535; }
    | '-' NUMBER
        { Node *u = line_target(ps, $2); CHECK(ps);
          $$ = ast_node(S_LIST); $$->ival = 0; $$->ival2 = u->ival; }
    ;

/* CLEAR [expr] [, [expr] [, [expr]]]: at most two commas and two values */
clear_list:
      clear_elem
        { $$ = ast_node(S_CLEAR); $$->b = $1; $$->ival = 0; $$->ival2 = $1 ? 1 : 0; }
    | clear_list ',' clear_elem
        { $$ = $1; $$->b = ast_append($$->b, $3); $$->ival++;
          if ($3) $$->ival2++;
          if ($$->ival > 2 || $$->ival2 > 2) ps->err = ERR_SN; }
    ;

clear_elem:
      %empty                    { $$ = NULL; }
    | expr                      { $$ = $1; }
    ;

commonlist:
      commonitem                { $$ = $1; }
    | commonlist ',' commonitem { $$ = ast_append($1, $3); }
    ;

commonitem:
      NAME                      { $$ = $1; }
    | NAME '(' ')'              { $$ = $1; }
    ;

chain_opts:
      %empty                    { $$ = NULL; }
    | chain_opts ',' chain_opt  { $$ = ast_append($1, $3); }
    ;

chain_opt:
      %empty                    { $$ = ast_node(S_CHAINOPT); $$->ival = 0; }
    | NUMBER
        { Node *t = line_target(ps, $1); CHECK(ps);
          $$ = ast_node(S_CHAINOPT); $$->ival = 1; $$->ival2 = t->ival; }
    | NAME
        { if (strcmp($1->s, "ALL")) { ps->err = ERR_SN; YYABORT; }
          $$ = ast_node(S_CHAINOPT); $$->ival = 3; }
    | PSTMT0 NUMBER
        { Node *t = line_target(ps, $2); CHECK(ps);
          if ($1 != PLATFORM_DELETE) { ps->err = ERR_SN; YYABORT; }
          $$ = ast_node(S_CHAINOPT); $$->ival = 2; $$->ival2 = t->ival; $$->op = t->ival; }
    | PSTMT0 NUMBER '-' NUMBER
        { Node *t = line_target(ps, $2); Node *u = line_target(ps, $4); CHECK(ps);
          if ($1 != PLATFORM_DELETE) { ps->err = ERR_SN; YYABORT; }
          $$ = ast_node(S_CHAINOPT); $$->ival = 2; $$->ival2 = t->ival; $$->op = u->ival; }
    ;

proc_head:
      SUB NAME params_opt
        { $$ = ast_node(S_PROCHEAD); $$->s = $2->s; $$->a = $3 ? $3->a : NULL; }
    | FUNCTION NAME params_opt as_opt
        { $$ = ast_node(S_PROCHEAD); $$->ival = 1; $$->s = $2->s;
          $$->a = $3 ? $3->a : NULL; $$->b = $4; }
    ;

params_opt:
      %empty                    { $$ = NULL; }
    | '(' ')'                   { $$ = mk(N_LIST, NULL, NULL); }
    | '(' params ')'            { $$ = mk(N_LIST, $2, NULL); }
    ;

params:
      param                     { $$ = $1; }
    | params ',' param          { $$ = ast_append($1, $3); }
    ;

param:
      byref_opt NAME as_opt
        { $$ = ast_node(S_PARAM); $$->ival = $1; $$->d = $2; $$->b = $3; }
    | byref_opt NAME '(' ')' as_opt
        { $$ = ast_node(S_PARAM); $$->ival = $1; $$->d = $2; $$->b = $5; }
    ;

byref_opt:
      %empty                    { $$ = 0; }
    | BYVAL                     { $$ = 1; }
    | BYREF                     { $$ = 0; }
    ;

type_head:
      TYPE NAME                 { $$ = ast_node(S_TYPEHEAD); $$->s = $2->s; }
    | CLASS NAME                { $$ = ast_node(S_TYPEHEAD); $$->ival = 1; $$->s = $2->s; }
    ;

/* ------------------------------------------------------------ expressions */

expr:
      primary                   { $$ = $1; }
    | expr IMP expr             { $$ = mkop(E_BIN, OP_IMP, $1, $3); }
    | expr EQV expr             { $$ = mkop(E_BIN, OP_EQV, $1, $3); }
    | expr XOR expr             { $$ = mkop(E_BIN, OP_XOR, $1, $3); }
    | expr OR expr              { $$ = mkop(E_BIN, OP_OR, $1, $3); }
    | expr AND expr             { $$ = mkop(E_BIN, OP_AND, $1, $3); }
    | expr '=' expr             { $$ = mkop(E_BIN, OP_EQ, $1, $3); }
    | expr NE expr              { $$ = mkop(E_BIN, OP_NE, $1, $3); }
    | expr '<' expr             { $$ = mkop(E_BIN, OP_LT, $1, $3); }
    | expr LE expr              { $$ = mkop(E_BIN, OP_LE, $1, $3); }
    | expr '>' expr             { $$ = mkop(E_BIN, OP_GT, $1, $3); }
    | expr GE expr              { $$ = mkop(E_BIN, OP_GE, $1, $3); }
    | expr '+' expr             { $$ = mkop(E_BIN, OP_ADD, $1, $3); }
    | expr '-' expr             { $$ = mkop(E_BIN, OP_SUB, $1, $3); }
    | expr MOD expr             { $$ = mkop(E_BIN, OP_MOD, $1, $3); }
    | expr '\\' expr            { $$ = mkop(E_BIN, OP_IDIV, $1, $3); }
    | expr '*' expr             { $$ = mkop(E_BIN, OP_MUL, $1, $3); }
    | expr '/' expr             { $$ = mkop(E_BIN, OP_DIV, $1, $3); }
    | expr '^' expr             { $$ = mkop(E_BIN, OP_POW, $1, $3); }
    | '-' expr %prec UNARY      { $$ = mk(E_NEG, $2, NULL); }
    | '+' expr %prec UNARY      { $$ = mk(E_POS, $2, NULL); }
    | NOT expr                  { $$ = mk(E_NOT, $2, NULL); }
    ;

primary:
      NUMBER                    { $$ = $1; }
    | AMP                       { $$ = $1; }
    | STRING                    { $$ = $1; }
    | '(' expr ')'              { $$ = mk(E_PAREN, $2, NULL); }
    | ref                       { $$ = $1; }
    | FUNC '(' args_opt ')'     { $$ = mk(E_CALL, $3, NULL); $$->ival = $1; }
    | FUNC0                     { $$ = ast_node(E_CALL0); $$->ival = $1; }
    | LPOS %prec LOW            { $$ = ast_node(E_LPOS); }
    | LPOS '(' args_opt ')'     { $$ = mk(E_LPOS, $3, NULL); $$->ival = 1; }
    | FN NAME '(' expr ')'      { $$ = mk(E_FN, $4, NULL); $$->d = $2; }
    | VARPTR '(' ref ')'        { $$ = mk(E_VARPTR, $3, NULL); $$->ival = $1; }
    | BOUND '(' NAME ')'        { $$ = mk(E_BOUND, NULL, NULL); $$->ival = $1; $$->d = $3; }
    | BOUND '(' NAME ',' expr ')' { $$ = mk(E_BOUND, $5, NULL); $$->ival = $1; $$->d = $3; }
    | NEW NAME                  { $$ = ast_node(E_NEW); $$->s = $2->s; }
    | NOTHING                   { $$ = ast_node(E_NOTHING); }
    | EMPTY                     { $$ = ast_node(E_EMPTY); }
    | NULL_                     { $$ = ast_node(E_NULL); }
    ;

%%
