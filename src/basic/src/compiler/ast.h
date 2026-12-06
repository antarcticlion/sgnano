/*
 * ast.h - syntax tree of one program line (flex/bison front end)
 *
 * parser.y builds the tree for one physical line; codegen.c walks it and
 * emits register bytecode.  Nodes live in an arena that is emptied before
 * the next line is parsed, so nothing is freed one by one (sgnano,
 * 2026-11-01; until R02 the line was crunched to tokens and compiled by a
 * hand-written recursive-descent parser).
 */
#ifndef SGBASIC_AST_H
#define SGBASIC_AST_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    /* expressions */
    E_NUM, /* s = digits as written (spaces removed), op = suffix */
    E_AMP, /* ival = value of &H / &O */
    E_STR, /* s / slen = text between the quotes */
    E_BIN, /* op = OP_ADD..., a, b */
    E_NEG,
    E_POS,
    E_NOT,    /* a */
    E_PAREN,  /* a: "(expr)" kept so a ByRef argument is not "simple" */
    E_REF,    /* s = name, op = suffix, a = args, ival = has parens,
                     * b = member chain (E_MEMBER list) */
    E_MEMBER, /* s = name, a = args, ival = has parens */
    E_CALL,   /* ival = BI_*, a = args (built-in function) */
    E_CALL0,  /* ival = BI_* with no argument list (ERR, INKEY$...) */
    E_LPOS,   /* a = args, ival = has parens */
    E_FN,     /* s = name, op = suffix, a = argument */
    E_VARPTR, /* ival = 1 for VARPTR$, a = E_REF */
    E_BOUND,  /* ival = 1 for LBOUND, s / op = array, a = dim or NULL */
    E_NEW,    /* s = type name */
    E_NOTHING,
    E_EMPTY,
    E_NULL,

    /* statements */
    S_ASSIGN,    /* a = lvalue (E_REF), b = expr, ival = 1 for LET */
    S_SET,       /* a = lvalue, b = expr */
    S_CALLSTMT,  /* a = E_REF, b = args without parens, ival = 1 if b given */
    S_CALL,      /* CALL a [b] */
    S_FIELDDECL, /* a = E_REF, b = type (S_TYPESPEC) or NULL */
    S_PRINT,     /* op = 0 normal / 1 file / 2 using, a = file or format,
                     * b = items (S_PITEM list) */
    S_PITEM,     /* op = PRINT_COMMA / SEMI / TAB / SPC / VALUE, a */
    S_WRITE,     /* a = file or NULL, b = expr list */
    S_LPRINT,    /* b = expr list */
    S_INPUT,     /* ival = 1 LINE INPUT, a = file, s = prompt, b = lvalues */
    S_DATA,      /* s = raw text */
    S_READ,      /* b = lvalues */
    S_IF,        /* a = cond, b = then list, c = else list, ival flags */
    S_TARGET,    /* jump target: ival = number or s = label */
    S_ON,        /* op = 0 GOTO / 1 GOSUB, a = expr, b = targets */
    S_ONERROR,   /* a = target (NULL for GOTO 0) */
    S_FOR,       /* s / op = variable, a = start, b = limit, c = step */
    S_NEXT,      /* b = E_REF list */
    S_WHILE,
    S_WEND,
    S_DIM,      /* b = S_DIMITEM list */
    S_DIMITEM,  /* s / op = name, ival = has parens, a = dims,
                     * b = type spec, c = non-NULL for AS NEW */
    S_REDIM,    /* ival = PRESERVE, s / op = name, a = dims, b = type */
    S_TYPESPEC, /* s = type name */
    S_OPEN,     /* ival = 0 OPEN "R",#1,"f" form / 1 FOR form,
                     * a = path, b = file, c = name or len, d = len, op = mode */
    S_FIELD,    /* a = file, b = S_FITEM list */
    S_FITEM,    /* a = length, b = lvalue */
    S_LSET,     /* ival = 1 for RSET, a = lvalue, b = expr */
    S_SWAP,     /* a, b */
    S_ERASE,    /* b = E_REF list */
    S_DEFFN,    /* s / op = name, c = param (E_REF), a = expr */
    S_DEFTYPE,  /* ival = VT_*, b = S_RANGE list */
    S_RANGE,    /* s = first letter name, a = E_REF last or NULL */
    S_GOTO,
    S_GOSUB,     /* a = target */
    S_RETURN,    /* a = expr or NULL */
    S_RESUME,    /* ival = 0 plain / 1 NEXT / 2 target, a */
    S_RUN,       /* a = expr or NULL */
    S_RESTORE,   /* a = target or NULL */
    S_ERROR,     /* a */
    S_SIMPLE,    /* op = opcode with no operand (END, STOP, CLS...) */
    S_EXPR1,     /* op = opcode, a = expr (POKE x,y uses b) */
    S_EXPR2,     /* op = opcode, a, b */
    S_RANDOMIZE, /* a or NULL */
    S_WAIT,      /* a, b, c */
    S_GETPUT,    /* op = OP_GET / OP_PUT, a = file, b = record or NULL */
    S_CLOSE,     /* b = file list (NULL = all) */
    S_LIST,      /* ival = start, op = end, flags in c... see parser.y */
    S_CLEAR,     /* b = elements (an empty element is E_EMPTY... count) */
    S_OPTION,    /* a */
    S_PSTMT,     /* ival = PLATFORM_*, a, b (LOCATE, COLOR, ...) */
    S_PSET,      /* a, b, c */
    S_COMMON,    /* b = E_REF list */
    S_CHAIN,     /* a = path, b = S_CHAINOPT list */
    S_CHAINOPT,  /* ival = 0 empty / 1 line / 2 delete / 3 ALL */
    S_EXIT,
    S_PROCHEAD, /* ival = 1 FUNCTION, s = name, a = params, b = return
                     * type, c = non-NULL when "()" or params were given */
    S_PARAM,    /* ival = 1 BYVAL, s / op = name, b = type */
    S_TYPEHEAD, /* ival = 1 CLASS, s = name */
    S_ENDBLOCK, /* ival = 1 SUB, 2 FUNCTION, 3 TYPE, 4 CLASS */
    S_ACCESS,   /* a = the statement after PUBLIC / PRIVATE / STATIC */
    S_REM,
    S_EMPTY,
    N_LIST /* a = first, used where a list must be one node */
} NodeKind;

typedef struct Node Node;
struct Node {
    NodeKind kind;
    int op;
    int ival;
    int ival2;
    const char *s;
    int slen;
    Node *a, *b, *c, *d;
    Node *next;
};

/* line arena */
void ast_reset(void);
void ast_forget(void);
Node *ast_node(NodeKind kind);
char *ast_strdup(const char *s, size_t n);
Node *ast_append(Node *list, Node *item);
int ast_count(const Node *list);

/* parse one line of normalized source text; returns the statement list or
 * calls vm_error(ERR_SN).  proc_name is the procedure being compiled (its
 * name stays a name even when it is a keyword, FUNCTION Get / Get = 1). */
struct VM;
Node *ast_parse_line(struct VM *vm, const char *text, size_t len,
                     const char *proc_name);
/* ctx 1: a line of a TYPE / CLASS body (the first word may be a field) */
Node *ast_parse_line_ctx(struct VM *vm, const char *text, size_t len,
                         const char *proc_name, int ctx);

#endif
