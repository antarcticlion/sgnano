/*
 * codegen.c - syntax tree to register bytecode (R03)
 *
 * The flex/bison front end (lexer.l, parser.y) turns each program line into
 * a tree; this file walks it in the order the R02 recursive-descent compiler
 * read the text, so the bytecode, the constant and symbol tables and the
 * register numbers come out the same (sgnano, 2026-11-01).  The table
 * helpers below are R02's, unchanged.
 */
#include "sgbasic/compiler.h"
#include "ast.h"
#include "lexer_extra.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Instr *ins;
    int n, cap;
    int next_reg, max_regs;
    int line;
} Builder;

typedef struct {
    Program *program;
    VM *vm;
    Code *code;
    Builder mainb;
    Builder *b;
    int direct;
    int line;
    int cur_type; /* type being compiled, -1 outside */
    int cur_proc; /* proc being compiled, -1 outside */
    int cur_me_sym;
    int *line_pc;
    int nline_pc;
    struct {
        int start;
        int jz;
    } whiles[64];
    int nwhiles;
    struct Fix {
        int instr;
        int list;
        int index;
        int kind; /* 0 line, 1 label, 2 restore line, 3 restore label */
        int value;
        char label[BASIC_MAX_NAME + 1];
        int errcode;
        struct Fix *next;
    } *fix;
} Compiler;

static void emit(Compiler *c, uint16_t op) {
    Builder *b = c->b;
    if ((b->n >= b->cap)) {
        int cap = ((b->cap ? (b->cap * 2) : 128));
        Instr *p = realloc(b->ins, ((size_t)cap * sizeof(*p)));
        if ((!p))
            vm_error(c->vm, ERR_OM);
        b->ins = p;
        b->cap = cap;
    }
    Instr *in = (&b->ins[b->n]);
    memset(in, 0, sizeof(*in));
    in->op = op;
    in->line = (uint16_t)c->line;
    in->dst = ((in->a = ((in->b = ((in->imm = -1))))));
    b->n++;
}

/* Grow a table by doubling (16, 32, 64, ...): it is resized only when its
 * count reaches a power of two.  R02 grew each table by one entry per
 * realloc, so a program with 1,500 DATA items (260 bytes each) copied
 * hundreds of MB and took 38 s to compile on the RP2350 (sgnano,
 * 2026-11-01).  The count is the table's own n, so nothing else changes. */
static void *grow(void *p, int n, size_t elem) {
    if (((n > 0) && ((n < 16) || ((n & (n - 1)) != 0))))
        return p; /* still room */
    size_t cap = (((n < 16) ? 16 : ((size_t)n * 2)));
    return realloc(p, (cap * elem));
}

static int alloc_reg(Compiler *c) {
    int r = (c->b->next_reg++);
    if ((c->b->next_reg > c->b->max_regs))
        c->b->max_regs = c->b->next_reg;
    return r;
}

static void free_to(Compiler *c, int mark) {
    c->b->next_reg = mark;
}

static int add_const(Compiler *c, Value v) {
    Code *code = c->code;
    int n = code->nconsts;
    Value *p = grow(code->consts, n, sizeof(Value));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->consts = p;
    code->consts[n] = v;
    if ((v.type == VT_STRING))
        sg_str_pin(v.s); /* constants are never collected */
    code->nconsts++;
    return n;
}

static int add_sym(Compiler *c, const char *name, int explicit_type,
                   bool is_array) {
    Code *code = c->code;
    if ((((!is_array) && (c->cur_proc >= 0)) && (c->cur_proc < code->nprocs))) {
        ProcDef *pr = (&code->procs[c->cur_proc]);
        for (int i = 0; (i < pr->nparams); (i++))
            if ((!strcmp(code->syms[pr->params[i].sym].name, name)))
                return pr->params[i].sym;
    }
    for (int i = 0; (i < code->nsyms); (i++)) {
        const Sym *s = (&code->syms[i]);
        if ((((s->explicit_type == explicit_type) &&
              (s->is_array == is_array)) &&
             (!strcmp(s->name, name))))
            return i;
    }
    Sym *p = grow(code->syms, code->nsyms, sizeof(Sym));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->syms = p;
    Sym *s = (&code->syms[code->nsyms]);
    memset(s, 0, sizeof(*s));
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->explicit_type = (int16_t)explicit_type;
    s->is_array = is_array;
    return (code->nsyms++);
}

static int type_find(const Compiler *c, const char *name) {
    for (int i = 0; (i < c->code->ntypes); (i++))
        if ((!strcmp(c->code->types[i].name, name)))
            return i;
    return -1;
}

static int type_append_raw(Compiler *c, const char *name, bool is_class) {
    TypeDef *p = grow(c->code->types, c->code->ntypes, sizeof(TypeDef));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    c->code->types = p;
    TypeDef *t = (&c->code->types[c->code->ntypes]);
    memset(t, 0, sizeof(*t));
    snprintf(t->name, sizeof(t->name), "%s", name);
    t->is_class = is_class;
    t->init_proc = -1;
    return (c->code->ntypes++);
}

/* Type 0 is unused.  Types 1..4 are Machine, Sound, Socket and Sheet (Sheet added 2026-11-15; types are stored in .sgb, so older files keep theirs). */
static void builtin_types_init(Compiler *c) {
    if ((c->code->ntypes > 0))
        return;
    type_append_raw(c, "OBJECT", false);
    type_append_raw(c, "MACHINE", true);
    type_append_raw(c, "SOUND", true);
    type_append_raw(c, "SOCKET", true);
    type_append_raw(c, "SHEET", true); /* 2026-11-15: spreadsheet macros */
}

static int type_add(Compiler *c, const char *name, bool is_class) {
    builtin_types_init(c);
    int old = type_find(c, name);
    if ((old >= 0)) {
        if (((((strcmp(name, "MACHINE") != 0) &&
               (strcmp(name, "SOUND") != 0)) &&
              (strcmp(name, "SOCKET") != 0)) &&
             (strcmp(name, "SHEET") != 0)))
            c->code->types[old].is_class = is_class;
        return old;
    }
    return type_append_raw(c, name, is_class);
}

static int type_field_find(Compiler *c, int type_id, const char *name) {
    if (((type_id < 0) || (type_id >= c->code->ntypes)))
        return -1;
    const TypeDef *t = (&c->code->types[type_id]);
    for (int i = 0; (i < t->nfields); (i++))
        if ((!strcmp(t->fields[i].name, name)))
            return i;
    return -1;
}

static void type_add_field(Compiler *c, int type_id, const char *name,
                           VarType type, int field_type) {
    TypeDef *t = (&c->code->types[type_id]);
    FieldDef *p = grow(t->fields, t->nfields, sizeof(FieldDef));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    t->fields = p;
    FieldDef *f = (&t->fields[(t->nfields++)]);
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->type = type;
    f->type_id = field_type;
}

static int proc_find(const Compiler *c, const char *name, int owner) {
    for (int i = 0; (i < c->code->nprocs); (i++))
        if (((!strcmp(c->code->procs[i].name, name)) &&
             (c->code->procs[i].owner_type == owner)))
            return i;
    return -1;
}

static int proc_add(Compiler *c, const char *name, int owner) {
    int old = proc_find(c, name, owner);
    if ((old >= 0))
        return old;
    ProcDef *p = grow(c->code->procs, c->code->nprocs, sizeof(ProcDef));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    c->code->procs = p;
    ProcDef *pr = (&c->code->procs[c->code->nprocs]);
    memset(pr, 0, sizeof(*pr));
    snprintf(pr->name, sizeof(pr->name), "%s", name);
    pr->owner_type = owner;
    pr->me_sym = -1;
    pr->ret_type = VT_VARIANT;
    pr->ret_type_id = 0;
    return (c->code->nprocs++);
}

static void type_add_method(Compiler *c, int type_id, const char *name,
                            int proc) {
    TypeDef *t = (&c->code->types[type_id]);
    MethodDef *p = grow(t->methods, t->nmethods, sizeof(MethodDef));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    t->methods = p;
    MethodDef *m = (&t->methods[(t->nmethods++)]);
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->proc = proc;
}

static int add_lvalue(Compiler *c, int sym, int nidx, int idxbase) {
    Code *code = c->code;
    LValue *p = grow(code->lvalues, code->nlvalues, sizeof(LValue));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->lvalues = p;
    LValue *lv = (&code->lvalues[code->nlvalues]);
    lv->sym = sym;
    lv->nidx = nidx;
    lv->idxbase = idxbase;
    lv->obj_reg = -1;
    lv->field_const = -1;
    return (code->nlvalues++);
}

static int add_input(Compiler *c, int prompt_const, int file_reg, int lv_start,
                     int nlv) {
    Code *code = c->code;
    InputSpec *p = grow(code->inputs, code->ninputs, sizeof(InputSpec));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->inputs = p;
    InputSpec *s = (&code->inputs[code->ninputs]);
    s->prompt_const = prompt_const;
    s->file_reg = file_reg;
    s->lv_start = lv_start;
    s->nlv = nlv;
    return (code->ninputs++);
}

static int add_const_str(Compiler *c, const char *s) {
    return add_const(c, value_str_cstr(s));
}

static int add_callarg(Compiler *c, int kind, int reg, int lv) {
    Code *code = c->code;
    CallArg *p = grow(code->callargs, code->ncallargs, sizeof(CallArg));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->callargs = p;
    CallArg *a = (&code->callargs[code->ncallargs]);
    a->kind = kind;
    a->reg = reg;
    a->lv = lv;
    return (code->ncallargs++);
}

static int add_callspec(Compiler *c, int proc, int nargs, int arg_start,
                        int obj_reg, int name_const) {
    Code *code = c->code;
    CallSpec *p = grow(code->callspecs, code->ncallspecs, sizeof(CallSpec));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->callspecs = p;
    CallSpec *s = (&code->callspecs[code->ncallspecs]);
    s->nargs = nargs;
    s->arg_start = arg_start;
    s->obj_reg = obj_reg;
    s->name_const = name_const;
    s->proc = proc;
    return (code->ncallspecs++);
}

static int add_target(Compiler *c) {
    Code *code = c->code;
    TargetList *p = grow(code->targets, code->ntargets, sizeof(TargetList));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->targets = p;
    TargetList *t = (&code->targets[code->ntargets]);
    t->pc = NULL;
    t->n = 0;
    return (code->ntargets++);
}

static void target_append(Code *code, int list, int pc) {
    TargetList *t = (&code->targets[list]);
    int32_t *p = grow(t->pc, t->n, sizeof(int32_t));
    if ((!p))
        return;
    t->pc = p;
    t->pc[(t->n++)] = pc;
}

static int current_field(Compiler *c, const char *name) {
    if (((c->cur_type < 0) || (c->cur_type >= c->code->ntypes)))
        return -1;
    return type_field_find(c, c->cur_type, name);
}

static int machine_type_id(Compiler *c) {
    builtin_types_init(c);
    return type_find(c, "MACHINE");
}

static int sound_type_id(Compiler *c) {
    builtin_types_init(c);
    return type_find(c, "SOUND");
}

static int socket_type_id(Compiler *c) {
    builtin_types_init(c);
    return type_find(c, "SOCKET");
}

static int sheet_type_id(Compiler *c) {
    builtin_types_init(c);
    return type_find(c, "SHEET");
}

static int builtin_kind(const char *name) {
    if ((!strcmp(name, "SHEET")))
        return 4;
    if ((!strcmp(name, "MACHINE")))
        return 1;
    if ((!strcmp(name, "SOUND")))
        return 2;
    if ((!strcmp(name, "SOCKET")))
        return 3;
    return 0;
}

static int builtin_op(int kind) {
    return (((kind == 1)
                 ? OP_MACHINE
                 : ((kind == 2) ? OP_SOUNDOBJ
                                : ((kind == 4) ? OP_SHEETOBJ : OP_SOCKETOBJ))));
}

static int builtin_type(Compiler *c, int kind) {
    return (((kind == 1) ? machine_type_id(c)
                         : ((kind == 2) ? sound_type_id(c)
                                        : ((kind == 4) ? sheet_type_id(c)
                                                       : socket_type_id(c)))));
}

static int emit_builtin_base(Compiler *c, int op, int type_id) {
    int reg = alloc_reg(c);
    emit(c, (uint16_t)op);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->dst = reg;
    in->imm = type_id;
    return reg;
}

/* STOREVAR sym <- r, or fold it into the binary operation that just made r
 * (BOP_D_VAR; sgnano, 2026-11-01). */
static void emit_storevar(Compiler *c, int sym, int r) {
    Builder *b = c->b;
    if ((b->n >= 1)) {
        Instr *p = (&b->ins[(b->n - 1)]);
        bool binop = ((((p->op >= OP_ADD) && (p->op <= OP_IMP)) ||
                       ((p->op >= OP_EQ) && (p->op <= OP_GE))));
        if ((binop && (p->dst == r))) {
            p->imm = ((((p->imm > 0) ? p->imm : 0) | BOP_D_VAR));
            p->dst = sym;
            return;
        }
    }
    emit(c, OP_STOREVAR);
    Instr *in = (&b->ins[(b->n - 1)]);
    in->a = sym;
    in->b = r;
}

static int fn_lookup(Compiler *c, const char *name) {
    Code *code = c->code;
    for (int i = 0; (i < code->nfns); (i++))
        if ((!strcmp(code->fns[i].name, name)))
            return i;
    FnDef *p = grow(code->fns, code->nfns, sizeof(FnDef));
    if ((!p))
        vm_error(c->vm, ERR_OM);
    code->fns = p;
    FnDef *f = (&code->fns[code->nfns]);
    memset(f, 0, sizeof(*f));
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->param_sym = -1;
    return (code->nfns++);
}

/* ------------------------------------------------------------ AST helpers */

static void gen_stmts(Compiler *c, Node *list);
static int gen_expr(Compiler *c, Node *e);
static int gen_lvalue(Compiler *c, Node *r);

static bool is_builtin_name(const Node *r) {
    return (((((r->kind == E_REF) && (r->op < 0)) && (!r->ival)) &&
             builtin_kind(r->s)));
}

/* a bare name: no suffix, no parentheses, no members */
static bool is_bare_name(const Node *r) {
    return (((((r && (r->kind == E_REF)) && (r->op < 0)) && (!r->ival)) &&
             (!r->b)));
}

static void emit_mov_to(Compiler *c, int dst, int r) {
    if ((r != dst)) {
        emit(c, OP_MOV);
        c->b->ins[(c->b->n - 1)].dst = dst;
        c->b->ins[(c->b->n - 1)].a = r;
    }
}

static void parse_type_spec(Compiler *c, const char *word, VarType *type,
                            int *type_id) {
    *type_id = 0;
    if (((((!strcmp(word, "INTEGER")) || (!strcmp(word, "INT"))) ||
          (!strcmp(word, "LONG"))) ||
         (!strcmp(word, "BOOLEAN"))))
        *type = VT_INT;
    else if (((!strcmp(word, "SINGLE")) || (!strcmp(word, "SNG"))))
        *type = VT_FLOAT;
    else if (((((!strcmp(word, "DOUBLE")) || (!strcmp(word, "DBL"))) ||
               (!strcmp(word, "CURRENCY"))) ||
              (!strcmp(word, "DATE"))))
        *type = VT_DOUBLE;
    else if (((!strcmp(word, "STRING")) || (!strcmp(word, "STR"))))
        *type = VT_STRING;
    else if (((!strcmp(word, "VARIANT")) || (!strcmp(word, "VAR"))))
        *type = VT_VARIANT;
    else if ((!strcmp(word, "OBJECT")))
        *type = VT_OBJECT;
    else {
        int tid = type_find(c, word);
        if ((tid < 0))
            tid = type_add(c, word, false);
        *type = VT_OBJECT;
        *type_id = tid;
    }
}

/* ------------------------------------------------------------- constants */

static int number_const(Compiler *c, const char *text) {
    char buf[320];
    size_t n = 0;
    VarType type = VT_FLOAT;
    const char *p = text;
    while (((isdigit((unsigned char)(*p)) || ((*p) == '.')) &&
            (n < (sizeof(buf) - 8))))
        buf[(n++)] = (*(p++));
    if ((((((*p) == 'E') || ((*p) == 'e')) || ((*p) == 'D')) ||
         ((*p) == 'd'))) {
        if ((((*p) == 'D') || ((*p) == 'd')))
            type = VT_DOUBLE;
        p++;
        buf[(n++)] = 'E';
        if ((((*p) == '+') || ((*p) == '-')))
            buf[(n++)] = (*(p++));
        while ((isdigit((unsigned char)(*p)) && (n < (sizeof(buf) - 2))))
            buf[(n++)] = (*(p++));
    }
    if (((*p) == '%'))
        type = VT_INT;
    else if (((*p) == '!'))
        type = VT_FLOAT;
    else if (((*p) == '#'))
        type = VT_DOUBLE;
    buf[n] = 0;
    double x = strtod(buf, NULL);
    if (((!isfinite(x)) || (fabs(x) > 1.7014118346046923e38)))
        vm_error(c->vm, ERR_OV);
    Value v;
    if ((type == VT_INT)) {
        double r = round(x);
        if (((r < -32768.0) || (r > 32767.0)))
            vm_error(c->vm, ERR_FC);
        v = value_int((int)r);
    } else if ((type == VT_DOUBLE)) {
        v = value_double(x);
    } else {
        v = value_num(x);
    }
    return add_const(c, v);
}

static int amp_const(Compiler *c, const char *text) {
    int base = ((((text[1] == 'H') || (text[1] == 'h')) ? 16 : 8));
    unsigned long v = 0;
    int digits = 0;
    for (const char *p = (text + 2); (*p); (p++)) {
        int d = ((isdigit((unsigned char)(*p))
                      ? ((*p) - '0')
                      : ((toupper((unsigned char)(*p)) - 'A') + 10)));
        if ((d >= base))
            vm_error(c->vm, ERR_SN);
        v = (((v * (unsigned)base) + (unsigned)d));
        if ((((++digits) > 4) || (v > 0xFFFFu)))
            vm_error(c->vm, ERR_OV);
    }
    if ((digits == 0))
        vm_error(c->vm, ERR_SN);
    return add_const(c, value_int((int16_t)(uint16_t)v));
}

static int string_const(Compiler *c, const Node *s) {
    if ((s->slen > BASIC_MAX_STR))
        vm_error(c->vm, ERR_LS);
    return add_const(c, value_str(s->s, s->slen));
}

static int emit_loadk(Compiler *c, int k) {
    int r = alloc_reg(c);
    emit(c, OP_LOADK);
    c->b->ins[(c->b->n - 1)].dst = r;
    c->b->ins[(c->b->n - 1)].imm = k;
    return r;
}

/* ----------------------------------------------------------- references */

/* subscripts in consecutive registers from the current one */
static int gen_index_list(Compiler *c, Node *args, int *out_n) {
    int base = c->b->next_reg;
    int n = 0;
    if ((!args))
        vm_error(c->vm, ERR_SN);
    for (Node *a = args; a; (a = a->next)) {
        if ((n >= BASIC_MAX_DIMS))
            vm_error(c->vm, ERR_BS);
        c->b->next_reg = ((base + n));
        emit_mov_to(c, (base + n), gen_expr(c, a));
        c->b->next_reg = (((base + n) + 1));
        n++;
    }
    *out_n = n;
    return base;
}

/* A variable or array element; the subscripts stay in registers at
 * *idxbase.  The symbol is added after the subscripts, as R02 did. */
static int gen_ref(Compiler *c, Node *r, int *nidx, int *idxbase,
                   bool array_ok) {
    *nidx = 0;
    *idxbase = -1;
    if (r->ival) {
        if ((!array_ok))
            vm_error(c->vm, ERR_SN);
        int n;
        int base = gen_index_list(c, r->a, (&n));
        *nidx = n;
        *idxbase = base;
        return add_sym(c, r->s, r->op, true);
    }
    return add_sym(c, r->s, r->op, false);
}

static int gen_method_call(Compiler *c, Node *args, int objreg, int name_const,
                           bool want_value) {
    int base = c->b->next_reg;
    int argc = 0;
    for (Node *a = args; a; (a = a->next)) {
        if ((argc >= 8))
            vm_error(c->vm, ERR_SN);
        c->b->next_reg = ((base + argc));
        emit_mov_to(c, (base + argc), gen_expr(c, a));
        c->b->next_reg = (((base + argc) + 1));
        argc++;
    }
    int arg_start = c->code->ncallargs;
    for (int i = 0; (i < argc); (i++))
        add_callarg(c, 0, (base + i), -1);
    int spec = add_callspec(c, -1, argc, arg_start, objreg, name_const);
    emit(c, OP_CALL_METHOD);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->dst = ((want_value ? base : -1));
    in->a = objreg;
    in->imm = spec;
    c->b->next_reg = ((base + 1));
    return base;
}

static int gen_member_chain(Compiler *c, Node *m, int objreg) {
    for (; m; (m = m->next)) {
        int fc = add_const_str(c, m->s);
        if (m->ival) {
            objreg = gen_method_call(c, m->a, objreg, fc, true);
        } else {
            emit(c, OP_GETFIELD);
            Instr *in = (&c->b->ins[(c->b->n - 1)]);
            in->dst = objreg;
            in->a = objreg;
            in->imm = fc;
        }
    }
    return objreg;
}

/* An argument is passed by reference when it is a name (with fields)
 * alone, as R02's look-ahead decided. */
static bool simple_arg(const Node *a) {
    if (((a->kind != E_REF) || a->ival))
        return false;
    for (const Node *m = a->b; m; (m = m->next))
        if (m->ival)
            return false;
    return true;
}

static int gen_proc_call(Compiler *c, int proc, Node *args, bool want_value) {
    int base = c->b->next_reg;
    int argc = 0;
    int kind[8], reg[8], lvs[8];
    for (Node *a = args; a; (a = a->next)) {
        if ((argc >= 8))
            vm_error(c->vm, ERR_SN);
        const ProcDef *pr = (&c->code->procs[proc]);
        if ((((argc < pr->nparams) && pr->params[argc].byref) &&
             simple_arg(a))) {
            kind[argc] = 1;
            reg[argc] = -1;
            lvs[argc] = gen_lvalue(c, a);
        } else {
            c->b->next_reg = ((base + argc));
            emit_mov_to(c, (base + argc), gen_expr(c, a));
            kind[argc] = 0;
            reg[argc] = ((base + argc));
            lvs[argc] = -1;
        }
        c->b->next_reg = (((base + argc) + 1));
        argc++;
    }
    /* the argument entries go in after all the arguments are compiled: a
     * call inside an argument (T "p" + F(K)) adds its own entries first.
     * R02 took the start before and the outer call read the inner one's
     * arguments (sgnano, 2026-11-01) */
    int arg_start = c->code->ncallargs;
    for (int i = 0; (i < argc); (i++))
        add_callarg(c, kind[i], reg[i], lvs[i]);
    int spec = add_callspec(c, proc, argc, arg_start, -1, -1);
    emit(c, OP_CALL_PROC);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->dst = ((want_value ? base : -1));
    in->a = spec;
    in->imm = proc;
    c->b->next_reg = ((base + 1));
    return base;
}

/* name, name(...), name.field..., Machine.x, Proc(args).field */
static int gen_ref_expr(Compiler *c, Node *r) {
    int left;
    if ((is_builtin_name(r) && r->b)) {
        int kind = builtin_kind(r->s);
        left = emit_builtin_base(c, builtin_op(kind), builtin_type(c, kind));
        return gen_member_chain(c, r->b, left);
    }
    if (is_builtin_name(r)) {
        int kind = builtin_kind(r->s);
        return emit_builtin_base(c, builtin_op(kind), builtin_type(c, kind));
    }
    int proc;
    if ((((r->op < 0) && r->ival) && ((proc = proc_find(c, r->s, -1)) >= 0))) {
        left = gen_proc_call(c, proc, r->a, true);
        return gen_member_chain(c, r->b, left);
    }
    int nidx, idxbase;
    int sym = gen_ref(c, r, (&nidx), (&idxbase), true);
    if ((nidx > 0)) {
        left = idxbase;
        emit(c, OP_ARRAY_GET);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->dst = left;
        in->a = sym;
        in->b = idxbase;
        in->imm = nidx;
        c->b->next_reg = ((left + 1));
    } else if (((c->cur_type >= 0) &&
                (current_field(c, c->code->syms[sym].name) >= 0))) {
        char fname[BASIC_MAX_NAME + 1];
        snprintf(fname, sizeof(fname), "%s", c->code->syms[sym].name);
        left = alloc_reg(c);
        emit(c, OP_LOADVAR);
        c->b->ins[(c->b->n - 1)].dst = left;
        c->b->ins[(c->b->n - 1)].a = c->cur_me_sym;
        emit(c, OP_GETFIELD);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->dst = left;
        in->a = left;
        in->imm = add_const_str(c, fname);
    } else {
        left = alloc_reg(c);
        emit(c, OP_LOADVAR);
        c->b->ins[(c->b->n - 1)].dst = left;
        c->b->ins[(c->b->n - 1)].a = sym;
    }
    return gen_member_chain(c, r->b, left);
}

/* The left side of an assignment, INPUT, READ, SWAP...: an LValue entry.
 * Fields of an object leave the object in a register (obj_reg). */
static int gen_lvalue(Compiler *c, Node *r) {
    if ((r->kind != E_REF))
        vm_error(c->vm, ERR_SN);
    for (Node *m = r->b; m; (m = m->next))
        if (m->ival)
            vm_error(c->vm, ERR_SN);

    if ((is_builtin_name(r) && r->b)) {
        int kind = builtin_kind(r->s);
        int objreg =
            emit_builtin_base(c, builtin_op(kind), builtin_type(c, kind));
        int lv = add_lvalue(c, -1, 0, -1);
        for (Node *m = r->b; m; (m = m->next)) {
            int fc = add_const_str(c, m->s);
            if (m->next) {
                emit(c, OP_GETFIELD);
                Instr *in = (&c->b->ins[(c->b->n - 1)]);
                in->dst = objreg;
                in->a = objreg;
                in->imm = fc;
                continue;
            }
            LValue *l = (&c->code->lvalues[lv]);
            l->obj_reg = objreg;
            l->field_const = fc;
        }
        return lv;
    }

    int nidx, idxbase;
    int sym = gen_ref(c, r, (&nidx), (&idxbase), true);
    int lv = add_lvalue(c, sym, nidx, idxbase);
    if ((((nidx == 0) && (c->cur_type >= 0)) &&
         (current_field(c, c->code->syms[sym].name) >= 0))) {
        char fname[BASIC_MAX_NAME + 1];
        snprintf(fname, sizeof(fname), "%s", c->code->syms[sym].name);
        int objreg = alloc_reg(c);
        emit(c, OP_LOADVAR);
        c->b->ins[(c->b->n - 1)].dst = objreg;
        c->b->ins[(c->b->n - 1)].a = c->cur_me_sym;
        LValue *l = (&c->code->lvalues[lv]);
        l->obj_reg = objreg;
        l->field_const = add_const_str(c, fname);
        if ((!r->b))
            return lv;
        /* R02 went on with the members of the variable itself */
    } else if ((!r->b)) {
        return lv;
    }

    int objreg;
    if ((nidx > 0)) {
        emit(c, OP_ARRAY_GET);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->dst = idxbase;
        in->a = sym;
        in->b = idxbase;
        in->imm = nidx;
        objreg = idxbase;
        c->b->next_reg = ((idxbase + 1));
    } else {
        objreg = alloc_reg(c);
        emit(c, OP_LOADVAR);
        c->b->ins[(c->b->n - 1)].dst = objreg;
        c->b->ins[(c->b->n - 1)].a = sym;
    }
    for (Node *m = r->b; m; (m = m->next)) {
        int fc = add_const_str(c, m->s);
        if (m->next) {
            emit(c, OP_GETFIELD);
            Instr *in = (&c->b->ins[(c->b->n - 1)]);
            in->dst = objreg;
            in->a = objreg;
            in->imm = fc;
            continue;
        }
        LValue *l = (&c->code->lvalues[lv]);
        l->obj_reg = objreg;
        l->field_const = fc;
    }
    return lv;
}

/* ----------------------------------------------------------- expressions */

static int gen_call(Compiler *c, int id, Node *args) {
    int base = c->b->next_reg;
    int argc = 0;
    for (Node *a = args; a; (a = a->next)) {
        if ((argc >= 8))
            vm_error(c->vm, ERR_SN);
        c->b->next_reg = ((base + argc));
        emit_mov_to(c, (base + argc), gen_expr(c, a));
        c->b->next_reg = (((base + argc) + 1));
        argc++;
    }
    emit(c, OP_CALL);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->dst = base;
    in->a = id;
    in->b = base;
    in->imm = argc;
    c->b->next_reg = ((base + 1));
    return base;
}

static int gen_call0(Compiler *c, int id) {
    int r = alloc_reg(c);
    emit(c, OP_CALL);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->dst = r;
    in->a = id;
    in->b = r;
    in->imm = 0;
    return r;
}

/* binary operation; the loads of simple operands are folded into it
 * (BOP_* flags, sgnano 2026-11-01).  Only the instructions at the very end
 * of the code are folded, so no recorded position or jump moves. */
static int gen_binary(Compiler *c, Node *e) {
    int left = gen_expr(c, e->a);
    int right = gen_expr(c, e->b);
    int A = left, B = right, fl = 0;
    Instr *ins = c->b->ins;
    int n = c->b->n;
    if ((((n >= 1) &&
          ((ins[(n - 1)].op == OP_LOADVAR) || (ins[(n - 1)].op == OP_LOADK))) &&
         (ins[(n - 1)].dst == right))) {
        bool v = ((ins[(n - 1)].op == OP_LOADVAR));
        B = ((v ? ins[(n - 1)].a : ins[(n - 1)].imm));
        fl |= ((v ? BOP_B_VAR : BOP_B_CONST));
        n--;
        if ((((n >= 1) && ((ins[(n - 1)].op == OP_LOADVAR) ||
                           (ins[(n - 1)].op == OP_LOADK))) &&
             (ins[(n - 1)].dst == left))) {
            v = ((ins[(n - 1)].op == OP_LOADVAR));
            A = ((v ? ins[(n - 1)].a : ins[(n - 1)].imm));
            fl |= ((v ? BOP_A_VAR : BOP_A_CONST));
            n--;
        }
        c->b->n = n;
    }
    emit(c, (uint16_t)e->op);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->dst = left;
    in->a = A;
    in->b = B;
    in->imm = ((fl ? fl : -1));
    free_to(c, (left + 1));
    return left;
}

static int gen_expr(Compiler *c, Node *e) {
    if (((++c->vm->expr_depth) > 200)) {
        c->vm->expr_depth--;
        vm_error(c->vm, ERR_ST);
    }
    int left = -1;
    switch (e->kind) {
    case E_NUM:
        left = emit_loadk(c, number_const(c, e->s));
        break;
    case E_AMP:
        left = emit_loadk(c, amp_const(c, e->s));
        break;
    case E_STR:
        left = emit_loadk(c, string_const(c, e));
        break;
    case E_PAREN:
    case E_POS:
        left = gen_expr(c, e->a);
        break;
    case E_NEG:
    case E_NOT:
        left = gen_expr(c, e->a);
        emit(c, ((e->kind == E_NEG) ? OP_NEG : OP_NOT));
        c->b->ins[(c->b->n - 1)].dst = left;
        c->b->ins[(c->b->n - 1)].a = left;
        break;
    case E_BIN:
        left = gen_binary(c, e);
        break;
    case E_REF:
        left = gen_ref_expr(c, e);
        break;
    case E_CALL:
        left = gen_call(c, e->ival, e->a);
        break;
    case E_CALL0:
        left = gen_call0(c, e->ival);
        break;
    case E_LPOS:
        left = ((e->ival ? gen_call(c, BI_LPOS, e->a) : gen_call0(c, BI_LPOS)));
        break;
    case E_NULL: {
        /* R02 emitted a CALL and turned it into the load of Null */
        left = gen_call0(c, 0);
        int k = add_const(c, value_null());
        c->b->ins[(c->b->n - 1)].op = OP_LOADK;
        c->b->ins[(c->b->n - 1)].imm = k;
        break;
    }
    case E_EMPTY:
        left = emit_loadk(c, add_const(c, value_empty()));
        break;
    case E_NOTHING:
        left = emit_loadk(c, add_const(c, value_object(0)));
        break;
    case E_NEW: {
        int tid = type_find(c, e->s);
        if ((tid < 0))
            tid = type_add(c, e->s, true);
        left = alloc_reg(c);
        emit(c, OP_NEWOBJ);
        c->b->ins[(c->b->n - 1)].dst = left;
        c->b->ins[(c->b->n - 1)].imm = tid;
        break;
    }
    case E_FN: {
        if ((e->d->op == VT_STRING))
            vm_error(c->vm, ERR_TM);
        int arg = gen_expr(c, e->a);
        int fn = fn_lookup(c, e->d->s);
        emit(c, OP_CALL_USER);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->dst = arg;
        in->a = arg;
        in->b = 1;
        in->imm = fn;
        left = arg;
        break;
    }
    case E_VARPTR: {
        Node *r = e->a;
        if (r->b)
            vm_error(c->vm, ERR_SN);
        int nidx, idxbase;
        int sym = gen_ref(c, r, (&nidx), (&idxbase), true);
        int dst = (((nidx == 0) ? alloc_reg(c) : idxbase));
        emit(c, OP_VARPTR);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->dst = dst;
        in->a = sym;
        in->b = ((nidx ? idxbase : -1));
        in->imm = nidx;
        if (nidx)
            in->imm |= 0x10000;
        if (e->ival)
            in->imm |= 0x20000;
        c->b->next_reg = ((dst + 1));
        left = dst;
        break;
    }
    case E_BOUND: {
        int sym = add_sym(c, e->d->s, e->d->op, true);
        int dimreg = ((e->a ? gen_expr(c, e->a) : -1));
        left = alloc_reg(c);
        emit(c, (e->ival ? OP_LBOUND : OP_UBOUND));
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->dst = left;
        in->a = sym;
        in->imm = dimreg;
        break;
    }
    default:
        vm_error(c->vm, ERR_SN);
    }
    c->vm->expr_depth--;
    return left;
}

/* ------------------------------------------------------------ statements */

static void add_fixup(Compiler *c, int instr, int list, int index, int kind,
                      int value, const char *label, int errcode) {
    struct Fix *f = calloc(1, sizeof(*f));
    if ((!f))
        vm_error(c->vm, ERR_OM);
    f->instr = instr;
    f->list = list;
    f->index = index;
    f->kind = kind;
    f->value = value;
    if (label)
        snprintf(f->label, sizeof(f->label), "%s", label);
    f->errcode = errcode;
    f->next = c->fix;
    c->fix = f;
}

/* kind 0/1 = line/label (2/3 for RESTORE) */
static void target_kind(const Node *t, int base_kind, int *kind, int *value,
                        const char **label) {
    if (t->s) {
        *kind = ((base_kind + 1));
        *value = 0;
        *label = t->s;
    } else {
        *kind = base_kind;
        *value = t->ival;
        *label = "";
    }
}

static int emit_target_jump(Compiler *c, const Node *t, uint16_t op,
                            int errcode) {
    int kind, value;
    const char *label;
    target_kind(t, 0, (&kind), (&value), (&label));
    emit(c, op);
    int instr = ((c->b->n - 1));
    add_fixup(c, instr, -1, 0, kind, value, label, errcode);
    return instr;
}

/* A label used as a statement after THEN / ELSE is a jump (R02 checked the
 * program's labels the same way). */
static Node *label_stmt_target(Compiler *c, Node *s) {
    if (((((((!s) || (s->kind != S_CALLSTMT)) || s->ival) ||
           (!is_bare_name(s->a))) ||
          (!c->program)) ||
         (label_find(c->program, s->a->s) < 0)))
        return NULL;
    Node *t = ast_node(S_TARGET);
    t->ival = -1;
    t->s = s->a->s;
    return t;
}

/* THEN / ELSE part: a target, or statements that may start with a label */
static void gen_branch(Compiler *c, Node *part) {
    if ((part->kind == S_TARGET)) {
        emit_target_jump(c, part, OP_JMP, ERR_US);
        return;
    }
    const Node *t = label_stmt_target(c, part);
    if (t) {
        emit_target_jump(c, t, OP_JMP, ERR_US);
        gen_stmts(c, part->next);
        return;
    }
    gen_stmts(c, part);
}

static void gen_if(Compiler *c, Node *s) {
    int cond = gen_expr(c, s->a);
    emit(c, OP_JZ);
    int jz = ((c->b->n - 1));
    c->b->ins[jz].a = cond;
    c->b->next_reg = 0;

    if ((s->ival == 2)) { /* IF cond GOTO target */
        emit_target_jump(c, s->b, OP_JMP, ERR_US);
        c->b->ins[jz].imm = c->b->n;
        return;
    }
    Node *then = s->b;
    const Node *label = (((s->ival == 1) ? then : label_stmt_target(c, then)));
    if (label) {
        emit_target_jump(c, label, OP_JMP, ERR_US);
        /* the ELSE belongs to the jump only when it follows it directly */
        if ((s->c && ((s->ival == 1) || (!then->next)))) {
            emit(c, OP_JMP);
            int jend = ((c->b->n - 1));
            c->b->ins[jz].imm = c->b->n;
            gen_branch(c, s->c);
            c->b->ins[jend].imm = c->b->n;
        } else {
            c->b->ins[jz].imm = c->b->n;
            if ((s->ival != 1))
                gen_stmts(c, then->next); /* R02: run whatever the condition */
        }
        return;
    }
    gen_stmts(c, then);
    if (s->c) {
        emit(c, OP_JMP);
        int jend = ((c->b->n - 1));
        c->b->ins[jz].imm = c->b->n;
        if ((s->c->kind == S_TARGET)) {
            emit_target_jump(c, s->c, OP_JMP, ERR_US);
            c->b->ins[jend].imm = c->b->n;
        } else {
            const Node *t = label_stmt_target(c, s->c);
            if (t) {
                emit_target_jump(c, t, OP_JMP, ERR_US);
                c->b->ins[jend].imm = c->b->n;
                gen_stmts(c, s->c->next);
            } else {
                gen_stmts(c, s->c);
                c->b->ins[jend].imm = c->b->n;
            }
        }
    } else {
        c->b->ins[jz].imm = c->b->n;
    }
}

static void gen_print_items(Compiler *c, Node *items) {
    for (Node *it = items; it; (it = it->next)) {
        if (((it->op == PRINT_COMMA) || (it->op == PRINT_SEMI))) {
            emit(c, OP_PRINT_ITEM);
            c->b->ins[(c->b->n - 1)].imm = it->op;
            continue;
        }
        int r = gen_expr(c, it->a);
        emit(c, OP_PRINT_ITEM);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = r;
        in->imm = it->op;
        c->b->next_reg = r;
    }
}

static void gen_print(Compiler *c, Node *s) {
    int file_reg = -1, fmt_reg = -1;
    int mode = PRINT_MODE_NORMAL;
    if ((s->op == 1))
        file_reg = gen_expr(c, s->a);
    else if ((s->op == 2)) {
        fmt_reg = gen_expr(c, s->a);
        mode = PRINT_MODE_USING;
    }
    emit(c, OP_PRINT_BEGIN);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->a = file_reg;
    in->imm = mode;
    in->b = fmt_reg;
    c->b->next_reg = 0;
    gen_print_items(c, s->b);
    emit(c, OP_PRINT_END);
    c->b->next_reg = 0;
}

/* WRITE and LPRINT: values only */
static void gen_value_list_print(Compiler *c, int file_reg, int mode,
                                 Node *list) {
    emit(c, OP_PRINT_BEGIN);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->a = file_reg;
    in->b = -1;
    in->imm = mode;
    c->b->next_reg = 0;
    for (Node *e = list; e; (e = e->next)) {
        int r = gen_expr(c, e);
        emit(c, OP_PRINT_ITEM);
        in = (&c->b->ins[(c->b->n - 1)]);
        in->a = r;
        in->imm = PRINT_VALUE;
        c->b->next_reg = r;
    }
    emit(c, OP_PRINT_END);
    c->b->next_reg = 0;
}

static void gen_input(Compiler *c, Node *s) {
    bool line_mode = s->ival;
    bool file_mode = s->ival2;
    int file_reg = -1;
    if (file_mode)
        file_reg = gen_expr(c, s->a);
    else if (c->direct)
        vm_error(c->vm, ERR_ID);
    int prompt_const = -1;
    if (((!file_mode) && s->c))
        prompt_const = string_const(c, s->c);
    int lv_start = c->code->nlvalues;
    int nlv = 0;
    for (Node *r = s->b; r; (r = r->next)) {
        gen_lvalue(c, r);
        nlv++;
    }
    int spec = add_input(c, prompt_const, file_reg, lv_start, nlv);
    emit(c, OP_INPUT);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->imm = spec;
    in->dst = ((file_mode ? (line_mode ? INPUT_MODE_FILE_LINE : INPUT_MODE_FILE)
                          : (line_mode ? INPUT_MODE_LINE : INPUT_MODE_NORMAL)));
    in->a = prompt_const;
    in->b = file_reg;
    c->b->next_reg = 0;
}

/* DATA keeps its text as written; split it here as R02 did */
static void gen_data(Compiler *c, const char *text) {
    Code *code = c->code;
    const char *p = text;
    for (;;) {
        while (((*p) == ' '))
            p++;
        if ((((*p) == 0) || ((*p) == ':')))
            break;
        DataEntry d;
        memset((&d), 0, sizeof(d));
        d.line = (uint16_t)c->line;
        size_t n = 0;
        if (((*p) == '"')) {
            p++;
            while (((*p) && ((*p) != '"'))) {
                if ((n < BASIC_MAX_STR))
                    d.text[(n++)] = (*p);
                p++;
            }
            d.quoted = true;
            if (((*p) == '"'))
                p++;
        } else {
            while ((((*p) && ((*p) != ',')) && ((*p) != ':'))) {
                if ((n < BASIC_MAX_STR))
                    d.text[(n++)] = (*p);
                p++;
            }
            d.quoted = false;
        }
        d.text[n] = 0;
        DataEntry *dp = grow(code->data, code->ndata, sizeof(DataEntry));
        if ((!dp))
            vm_error(c->vm, ERR_OM);
        code->data = dp;
        code->data[(code->ndata++)] = d;
        while (((*p) == ' '))
            p++;
        if (((*p) == ',')) {
            p++;
            continue;
        }
        break;
    }
}

static void gen_assign(Compiler *c, Node *s, int kind) {
    const Node *lhs = s->a;
    if ((((((kind == 0) && (c->cur_proc >= 0)) && is_bare_name(lhs)) &&
          (!strcmp(lhs->s, c->code->procs[c->cur_proc].name))) &&
         lex_is_keyword(lhs->s))) {
        int v = gen_expr(c, s->b);
        emit(c, OP_SETRET);
        c->b->ins[(c->b->n - 1)].a = v;
        c->b->next_reg = 0;
        return;
    }
    int lv = gen_lvalue(c, s->a);
    int r = gen_expr(c, s->b);
    const LValue *l = (&c->code->lvalues[lv]);
    if (((kind != 1) && (l->field_const >= 0))) {
        emit(c, OP_SETFIELD);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = l->obj_reg;
        in->b = r;
        in->imm = l->field_const;
    } else if (((((kind == 0) && (c->cur_proc >= 0)) && (l->nidx == 0)) &&
                (!strcmp(c->code->syms[l->sym].name,
                         c->code->procs[c->cur_proc].name)))) {
        emit(c, OP_SETRET);
        c->b->ins[(c->b->n - 1)].a = r;
    } else if ((l->nidx == 0)) {
        emit_storevar(c, l->sym, r);
    } else {
        emit(c, OP_ARRAY_SET);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = l->sym;
        in->b = l->idxbase;
        in->imm = l->nidx;
        in->dst = r;
    }
    c->b->next_reg = 0;
}

/* obj.Method args  /  Machine.VSync 1 */
static bool gen_method_stmt(Compiler *c, Node *r, Node *args_np, bool have_np) {
    if (((((r->kind != E_REF) || (r->op >= 0)) || r->ival) || (!r->b)))
        return false;
    Node *m = r->b;
    if ((m->next || (m->ival && have_np)))
        vm_error(c->vm, ERR_SN);
    int objreg;
    if (builtin_kind(r->s)) {
        int kind = builtin_kind(r->s);
        objreg = emit_builtin_base(c, builtin_op(kind), builtin_type(c, kind));
    } else {
        int sym = add_sym(c, r->s, -1, false);
        objreg = alloc_reg(c);
        emit(c, OP_LOADVAR);
        c->b->ins[(c->b->n - 1)].dst = objreg;
        c->b->ins[(c->b->n - 1)].a = sym;
    }
    int name_const = add_const_str(c, m->s);
    int base_reg = c->b->next_reg;
    int argc = 0;
    /* R02 did not reset the next register after each argument here */
    for (Node *a = (m->ival ? m->a : args_np); a; (a = a->next)) {
        c->b->next_reg = ((base_reg + argc));
        emit_mov_to(c, (base_reg + argc), gen_expr(c, a));
        argc++;
    }
    int arg_start = c->code->ncallargs;
    for (int i = 0; (i < argc); (i++))
        add_callarg(c, 0, (base_reg + i), -1);
    int spec = add_callspec(c, -1, argc, arg_start, objreg, name_const);
    emit(c, OP_CALL_METHOD);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->dst = -1;
    in->a = objreg;
    in->imm = spec;
    c->b->next_reg = 0;
    return true;
}

static int find_callable(const Compiler *c, const char *name) {
    int proc = proc_find(c, name, -1);
    if (((proc < 0) && (c->cur_type >= 0)))
        proc = proc_find(c, name, c->cur_type);
    return proc;
}

static void gen_callstmt(Compiler *c, Node *s) {
    Node *r = s->a;
    if (gen_method_stmt(c, r, s->b, s->ival))
        return;
    int proc;
    if ((((r->op < 0) && (!r->b)) && ((proc = find_callable(c, r->s)) >= 0))) {
        if ((r->ival && s->ival))
            vm_error(c->vm, ERR_SN);
        gen_proc_call(c, proc, (r->ival ? r->a : s->b), false);
        return;
    }
    vm_error(c->vm, ERR_SN);
}

static void gen_call_stmt(Compiler *c, Node *s) {
    Node *r = s->a;
    if (gen_method_stmt(c, r, s->b, s->ival))
        return;
    if (r->b)
        vm_error(c->vm, ERR_SN);
    int proc = find_callable(c, r->s);
    if ((proc < 0))
        vm_error(c->vm, ERR_UF);
    if (((!r->ival) || s->ival))
        vm_error(c->vm, ERR_SN);
    gen_proc_call(c, proc, r->a, false);
}

static void gen_for(Compiler *c, Node *s) {
    int sym = add_sym(c, s->d->s, s->d->op, false);
    int start = gen_expr(c, s->a);
    int limit = gen_expr(c, s->b);
    int step;
    if (s->c)
        step = gen_expr(c, s->c);
    else
        step = emit_loadk(c, add_const(c, value_num(1.0)));
    emit(c, OP_FOR);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->a = sym;
    in->b = start;
    in->dst = limit;
    in->imm = step;
    c->b->next_reg = 0;
}

static void gen_dim(Compiler *c, Node *s) {
    for (Node *it = s->b; it; (it = it->next)) {
        const char *name = it->d->s;
        int type = it->d->op;
        int n = 0, base = -1;
        if ((it->ival && it->a))
            base = gen_index_list(c, it->a, (&n));
        int explicit_type = -1;
        int type_id = 0;
        bool as_new = false;
        if (it->b) {
            VarType vt;
            as_new = ((it->b->c != NULL));
            parse_type_spec(c, it->b->s, (&vt), (&type_id));
            explicit_type = (int)vt;
        }
        if (it->ival) {
            if ((explicit_type >= 0))
                type = explicit_type;
            int sym = add_sym(c, name, type, true);
            c->code->syms[sym].type_id = (int16_t)type_id;
            if ((n > 0)) {
                emit(c, OP_DIM);
                Instr *in = (&c->b->ins[(c->b->n - 1)]);
                in->a = sym;
                in->b = base;
                in->imm = n;
                in->dst = explicit_type;
            }
            c->b->next_reg = 0;
        } else {
            int sym = add_sym(c, name, type, false);
            c->code->syms[sym].type_id = (int16_t)type_id;
            if ((explicit_type >= 0)) {
                emit(c, OP_DECLARE);
                Instr *in = (&c->b->ins[(c->b->n - 1)]);
                in->a = sym;
                in->imm = explicit_type;
                in->dst = type_id;
            }
            if ((((explicit_type == VT_OBJECT) && (type_id > 0)) &&
                 ((((as_new || (type_id == machine_type_id(c))) ||
                    (type_id == sound_type_id(c))) ||
                   (type_id == socket_type_id(c))) ||
                  ((type_id < c->code->ntypes) &&
                   (!c->code->types[type_id].is_class))))) {
                int r = alloc_reg(c);
                emit(c, OP_NEWOBJ);
                Instr *in = (&c->b->ins[(c->b->n - 1)]);
                in->dst = r;
                in->imm = type_id;
                emit(c, OP_STOREVAR);
                in = (&c->b->ins[(c->b->n - 1)]);
                in->a = sym;
                in->b = r;
                c->b->next_reg = 0;
            }
        }
    }
}

static void gen_redim(Compiler *c, Node *s) {
    int type = s->d->op;
    int n = 0, base = -1;
    if (s->a)
        base = gen_index_list(c, s->a, (&n));
    int tid = 0;
    if (s->b) {
        VarType vt;
        parse_type_spec(c, s->b->s, (&vt), (&tid));
        type = (int)vt;
    }
    int sym = add_sym(c, s->d->s, type, true);
    c->code->syms[sym].type_id = (int16_t)tid;
    emit(c, OP_REDIM);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->a = sym;
    in->b = base;
    in->imm = ((n | (s->ival ? 0x100 : 0)));
    in->dst = type;
    c->b->next_reg = 0;
}

static void gen_open(Compiler *c, Node *s) {
    int path = gen_expr(c, s->a);
    if ((s->ival == 0)) {
        /* OPEN "R",#1,"file",128 */
        int filereg = gen_expr(c, s->b);
        int name = gen_expr(c, s->c);
        int lenreg = ((s->d ? gen_expr(c, s->d) : -1));
        emit(c, OP_OPEN);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = name;
        in->b = filereg;
        in->dst = lenreg;
        in->imm = 0;
        /* the mode comes from the literal first argument, found the way
         * R02 did by looking back for the load of its register */
        if ((c->code->nconsts > 0)) {
            for (int i = (c->b->n - 2); (i >= 0); (i--)) {
                if (((c->b->ins[i].op == OP_LOADK) &&
                     (c->b->ins[i].dst == path))) {
                    const Value *v = (&c->code->consts[c->b->ins[i].imm]);
                    if (((v->type == VT_STRING) && (v->len == 1))) {
                        char ch = (char)toupper((unsigned char)v->s[0]);
                        in->imm =
                            (((ch == 'I')
                                  ? 1
                                  : ((ch == 'O') ? 2 : ((ch == 'A') ? 3 : 0))));
                    }
                    break;
                }
            }
        }
        c->b->next_reg = 0;
        return;
    }
    int filereg = gen_expr(c, s->b);
    int lenreg = ((s->d ? gen_expr(c, s->d) : -1));
    emit(c, OP_OPEN);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->a = path;
    in->b = filereg;
    in->dst = lenreg;
    in->imm = s->op;
    c->b->next_reg = 0;
}

static void gen_deftype(Compiler *c, Node *s) {
    uint32_t mask = 0;
    for (Node *r = s->b; r; (r = r->next)) {
        const Node *a = r->a, *b = r->b;
        if ((((a->op >= 0) || (strlen(a->s) != 1)) ||
             (b && ((b->op >= 0) || (strlen(b->s) != 1)))))
            vm_error(c->vm, ERR_SN);
        int first = ((a->s[0] - 'A'));
        int last = ((b ? (b->s[0] - 'A') : first));
        for (int i = first; (i <= last); (i++))
            mask |= ((1u << i));
    }
    emit(c, OP_DEF_TYPE);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->a = (int32_t)mask;
    in->imm = s->ival;
}

static void gen_def_fn(Compiler *c, Node *s) {
    if (c->direct)
        vm_error(c->vm, ERR_ID);
    if (((s->d->op == VT_STRING) || (s->c->op == VT_STRING)))
        vm_error(c->vm, ERR_TM);
    int fn = fn_lookup(c, s->d->s);
    int psym = add_sym(c, s->c->s, -1, false);

    Builder *outer = c->b;
    Builder fb;
    memset((&fb), 0, sizeof(fb));
    fb.line = c->line;
    c->b = (&fb);
    fb.next_reg = 0;
    int r = gen_expr(c, s->a);
    emit(c, OP_RET_VALUE);
    c->b->ins[(c->b->n - 1)].a = r;

    FnDef *f = (&c->code->fns[fn]);
    free(f->code);
    f->code = fb.ins;
    f->ncode = fb.n;
    f->max_regs = fb.max_regs;
    f->param_sym = psym;

    c->b = outer;
    emit(c, OP_DEF_FN);
    c->b->ins[(c->b->n - 1)].a = fn;
}

/* RUN 100 / RUN label / RUN "file" (a value that starts with a string) */
static const Node *leftmost(const Node *e) {
    while ((e->kind == E_BIN))
        e = e->a;
    return e;
}

static Node *expr_as_target(Compiler *c, const Node *e) {
    Node *t = ast_node(S_TARGET);
    if ((e->kind == E_NUM)) {
        unsigned long v = 0;
        for (const char *p = e->s; (*p); (p++)) {
            if ((!isdigit((unsigned char)(*p))))
                vm_error(c->vm, ERR_SN);
            v = (((v * 10) + (unsigned long)((*p) - '0')));
            if ((v > BASIC_MAX_LINENO))
                vm_error(c->vm, ERR_SN);
        }
        t->ival = (int)v;
        return t;
    }
    if ((((e->kind == E_REF) && (!e->ival)) && (!e->b))) {
        t->ival = -1;
        t->s = e->s;
        return t;
    }
    vm_error(c->vm, ERR_SN);
    return NULL;
}

static void emit_fixup_op(Compiler *c, uint16_t op, int field_dst,
                          int dst_value, const Node *t, int errcode) {
    emit(c, op);
    int instr = ((c->b->n - 1));
    if (field_dst)
        c->b->ins[instr].dst = dst_value;
    int kind, value;
    const char *label;
    target_kind(t, 0, (&kind), (&value), (&label));
    add_fixup(c, instr, -1, 0, kind, value, label, errcode);
}

static void gen_platform(Compiler *c, Node *s) {
    int code = s->ival;
    switch (code) {
    case PLATFORM_AUTO:
    case PLATFORM_RENUM:
    case PLATFORM_DELETE:
    case PLATFORM_EDIT:
    case PLATFORM_MERGE:
        emit(c, OP_ERROR);
        c->b->ins[(c->b->n - 1)].imm = ERR_ID;
        return;
    case PLATFORM_SYSTEM: {
        int r = ((s->a ? gen_expr(c, s->a) : -1)); // SYSTEM n（無ければ 0）
        emit(c, OP_SYSTEM);
        c->b->ins[(c->b->n - 1)].a = r;
        c->b->next_reg = 0;
        return;
    }
    case PLATFORM_CLS:
        emit(c, OP_CLS);
        return;
    case PLATFORM_BEEP:
        emit(c, OP_BEEP);
        return;
    case PLATFORM_LLIST:
        emit(c, OP_LLIST);
        return;
    case PLATFORM_FILES: {
        int r = ((s->a ? gen_expr(c, s->a) : -1));
        emit(c, OP_FILES);
        c->b->ins[(c->b->n - 1)].a = r;
        c->b->next_reg = 0;
        return;
    }
    case PLATFORM_KILL:
    case PLATFORM_MKDIR:
    case PLATFORM_RMDIR:
    case PLATFORM_CHDIR:
    case PLATFORM_SHELL:
    case PLATFORM_WIDTH:
    case PLATFORM_PLAY:
    case PLATFORM_ENVIRON:
    case PLATFORM_ATTR: {
        int r = gen_expr(c, s->a);
        emit(
            c,
            ((code == PLATFORM_KILL)
                 ? OP_KILL
                 : ((code == PLATFORM_MKDIR)
                        ? OP_MKDIR
                        : ((code == PLATFORM_RMDIR)
                               ? OP_RMDIR
                               : ((code == PLATFORM_CHDIR)
                                      ? OP_CHDIR
                                      : ((code == PLATFORM_SHELL)
                                             ? OP_SHELL
                                             : ((code == PLATFORM_WIDTH)
                                                    ? OP_WIDTH
                                                    : ((code == PLATFORM_PLAY)
                                                           ? OP_PLAY
                                                           : ((code ==
                                                               PLATFORM_ENVIRON)
                                                                  ? OP_ENVIRON
                                                                  : OP_TEXTATTR)))))))));
        c->b->ins[(c->b->n - 1)].a = r;
        c->b->next_reg = 0;
        return;
    }
    case PLATFORM_NAME:
    case PLATFORM_SOUND:
    case PLATFORM_OUT:
    case PLATFORM_LOCATE:
    case PLATFORM_COLOR:
    case PLATFORM_SCREEN: {
        int a = gen_expr(c, s->a);
        int b = ((s->b ? gen_expr(c, s->b) : -1));
        emit(c, ((code == PLATFORM_NAME)
                     ? OP_NAME
                     : ((code == PLATFORM_SOUND)
                            ? OP_SOUND
                            : ((code == PLATFORM_OUT)
                                   ? OP_OUT
                                   : ((code == PLATFORM_LOCATE)
                                          ? OP_LOCATE
                                          : ((code == PLATFORM_COLOR)
                                                 ? OP_COLOR
                                                 : OP_SCREEN))))));
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = a;
        in->b = b;
        c->b->next_reg = 0;
        return;
    }
    default:
        vm_error(c->vm, ERR_SN);
    }
}

static void gen_chain(Compiler *c, Node *s) {
    int path = gen_expr(c, s->a);
    int line = -1;
    bool all = false, has_delete = false;
    int del_start = 0, del_end = 0;
    for (Node *o = s->b; o; (o = o->next)) {
        if ((o->ival == 1)) {
            line = o->ival2;
        } else if ((o->ival == 2)) {
            has_delete = true;
            del_start = o->ival2;
            del_end = o->op;
        } else if ((o->ival == 3)) {
            all = true;
        }
    }
    emit(c, OP_CHAIN);
    Instr *in = (&c->b->ins[(c->b->n - 1)]);
    in->a = path;
    in->dst = line;
    in->imm = (((all ? 1 : 0) | (has_delete ? 2 : 0)));
    in->b = ((has_delete ? (int32_t)(((uint32_t)del_start << 16) |
                                     ((uint32_t)del_end & 0xFFFF))
                         : 0));
    c->b->next_reg = 0;
}

static void gen_stmt(Compiler *c, Node *s) {
    switch (s->kind) {
    case S_EMPTY:
    case S_REM:
        return;
    case S_ASSIGN:
        gen_assign(c, s, (s->ival ? 1 : 0));
        return;
    case S_SET:
        gen_assign(c, s, 2);
        return;
    case S_CALLSTMT:
        gen_callstmt(c, s);
        return;
    case S_CALL:
        gen_call_stmt(c, s);
        return;
    case S_PRINT:
        gen_print(c, s);
        return;
    case S_WRITE:
        gen_value_list_print(c, (s->a ? gen_expr(c, s->a) : -1),
                             PRINT_MODE_WRITE, s->b);
        return;
    case S_LPRINT:
        gen_value_list_print(c, -1, PRINT_MODE_LPRINT, s->b);
        return;
    case S_INPUT:
        gen_input(c, s);
        return;
    case S_DATA:
        gen_data(c, s->s);
        return;
    case S_READ: {
        int lv_start = c->code->nlvalues;
        int n = 0;
        for (Node *r = s->b; r; (r = r->next)) {
            gen_lvalue(c, r);
            n++;
        }
        emit(c, OP_READ);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->imm = lv_start;
        in->a = n;
        c->b->next_reg = 0;
        return;
    }
    case S_IF:
        gen_if(c, s);
        return;
    case S_FOR:
        gen_for(c, s);
        return;
    case S_NEXT:
        if ((!s->b)) {
            emit(c, OP_NEXT);
            c->b->ins[(c->b->n - 1)].a = -1;
            return;
        }
        for (Node *v = s->b; v; (v = v->next)) {
            int sym = add_sym(c, v->s, v->op, false);
            emit(c, OP_NEXT);
            c->b->ins[(c->b->n - 1)].a = sym;
        }
        return;
    case S_WHILE: {
        if ((c->nwhiles >= 64))
            vm_error(c->vm, ERR_ST);
        int start = c->b->n;
        int cond = gen_expr(c, s->a);
        emit(c, OP_JZ);
        int jz = ((c->b->n - 1));
        c->b->ins[jz].a = cond;
        c->whiles[c->nwhiles].start = start;
        c->whiles[c->nwhiles].jz = jz;
        c->nwhiles++;
        c->b->next_reg = 0;
        return;
    }
    case S_WEND:
        if ((c->nwhiles <= 0))
            vm_error(c->vm, ERR_WE);
        c->nwhiles--;
        emit(c, OP_JMP);
        c->b->ins[(c->b->n - 1)].imm = c->whiles[c->nwhiles].start;
        c->b->ins[c->whiles[c->nwhiles].jz].imm = c->b->n;
        return;
    case S_DIM:
        gen_dim(c, s);
        return;
    case S_REDIM:
        gen_redim(c, s);
        return;
    case S_ERASE:
        for (Node *v = s->b; v; (v = v->next)) {
            int sym = add_sym(c, v->s, v->op, true);
            emit(c, OP_ERASE);
            c->b->ins[(c->b->n - 1)].a = sym;
        }
        return;
    case S_SWAP: {
        int a = gen_lvalue(c, s->a);
        int b = gen_lvalue(c, s->b);
        emit(c, OP_SWAP);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = a;
        in->b = b;
        c->b->next_reg = 0;
        return;
    }
    case S_DEFFN:
        gen_def_fn(c, s);
        return;
    case S_DEFTYPE:
        gen_deftype(c, s);
        return;
    case S_OPTION: {
        int r = gen_expr(c, s->a);
        emit(c, OP_OPTION);
        c->b->ins[(c->b->n - 1)].a = r;
        c->b->next_reg = 0;
        return;
    }
    case S_GOTO:
        emit_target_jump(c, s->a, OP_JMP, ERR_US);
        return;
    case S_GOSUB:
        emit_target_jump(c, s->a, OP_GOSUB, ERR_US);
        return;
    case S_ON: {
        int idx = gen_expr(c, s->a);
        int list = add_target(c);
        for (Node *t = s->b; t; (t = t->next)) {
            int kind, value;
            const char *label;
            target_kind(t, 0, (&kind), (&value), (&label));
            target_append(c->code, list, -1);
            int index = ((c->code->targets[list].n - 1));
            add_fixup(c, -1, list, index, kind, value, label, ERR_US);
        }
        emit(c, OP_ON);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = idx;
        in->b = s->op;
        in->imm = list;
        c->b->next_reg = 0;
        return;
    }
    case S_ONERROR: {
        const Node *t = s->a;
        emit(c, OP_ON_ERROR);
        int instr = ((c->b->n - 1));
        if (((!t->s) && (t->ival == 0))) {
            c->b->ins[instr].imm = -1; /* ON ERROR GOTO 0 */
            return;
        }
        int kind, value;
        const char *label;
        target_kind(t, 0, (&kind), (&value), (&label));
        add_fixup(c, instr, -1, 0, kind, value, label, ERR_UL);
        return;
    }
    case S_RETURN:
        if ((c->cur_proc >= 0)) {
            if (s->a) {
                int r = gen_expr(c, s->a);
                emit(c, OP_SETRET);
                c->b->ins[(c->b->n - 1)].a = r;
            }
            emit(c, OP_PROC_EXIT);
            c->b->ins[(c->b->n - 1)].a = -1;
            return;
        }
        if ((!s->a)) {
            emit(c, OP_RETURN);
            c->b->ins[(c->b->n - 1)].imm = -1;
        } else {
            emit_target_jump(c, expr_as_target(c, s->a), OP_RETURN, ERR_US);
        }
        return;
    case S_RESUME:
        if ((s->ival == 2)) {
            emit_fixup_op(c, OP_RESUME, 1, 2, s->a, ERR_US);
        } else {
            emit(c, OP_RESUME);
            c->b->ins[(c->b->n - 1)].dst = s->ival;
        }
        return;
    case S_RUN:
        if ((!s->a)) {
            emit(c, OP_RUN_LINE);
            c->b->ins[(c->b->n - 1)].imm = 0;
        } else if ((leftmost(s->a)->kind == E_STR)) {
            int r = gen_expr(c, s->a);
            emit(c, OP_RUN_FILE);
            c->b->ins[(c->b->n - 1)].a = r;
            c->b->next_reg = 0;
        } else {
            emit_fixup_op(c, OP_RUN_LINE, 0, 0, expr_as_target(c, s->a),
                          ERR_US);
        }
        return;
    case S_RESTORE:
        if ((!s->a)) {
            emit(c, OP_RESTORE);
            c->b->ins[(c->b->n - 1)].imm = 0;
        } else {
            int kind, value;
            const char *label;
            target_kind(s->a, 2, (&kind), (&value), (&label));
            emit(c, OP_RESTORE);
            int instr = ((c->b->n - 1));
            c->b->ins[instr].imm = 0;
            add_fixup(c, instr, -1, 0, kind, value, label, ERR_US);
        }
        return;
    case S_ERROR: {
        int r = gen_expr(c, s->a);
        emit(c, OP_ERROR);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = r;
        in->imm = 0;
        c->b->next_reg = 0;
        return;
    }
    case S_SIMPLE:
        emit(c, (uint16_t)s->op);
        return;
    case S_EXPR1: {
        int r = gen_expr(c, s->a);
        emit(c, (uint16_t)s->op);
        c->b->ins[(c->b->n - 1)].a = r;
        c->b->next_reg = 0;
        return;
    }
    case S_EXPR2: {
        int a = gen_expr(c, s->a);
        int b = gen_expr(c, s->b);
        emit(c, (uint16_t)s->op);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = a;
        in->b = b;
        c->b->next_reg = 0;
        return;
    }
    case S_WAIT: {
        int a = gen_expr(c, s->a);
        int b = gen_expr(c, s->b);
        int x = ((s->c ? gen_expr(c, s->c) : -1));
        emit(c, OP_WAIT);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = a;
        in->b = b;
        in->imm = x;
        c->b->next_reg = 0;
        return;
    }
    case S_RANDOMIZE: {
        int r = ((s->a ? gen_expr(c, s->a) : -1));
        emit(c, OP_RANDOMIZE);
        c->b->ins[(c->b->n - 1)].a = r;
        c->b->next_reg = 0;
        return;
    }
    case S_LIST: {
        emit(c, OP_LIST);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = s->ival;
        in->b = s->ival2;
        return;
    }
    case S_CLEAR:
        for (Node *e = s->b; e; (e = e->next)) {
            gen_expr(c, e);
            c->b->next_reg = 0;
        }
        emit(c, OP_CLEAR);
        return;
    case S_GETPUT: {
        int f = gen_expr(c, s->a);
        int r = ((s->b ? gen_expr(c, s->b) : -1));
        emit(c, (uint16_t)s->op);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = f;
        in->b = r;
        c->b->next_reg = 0;
        return;
    }
    case S_CLOSE:
        if ((!s->b)) {
            emit(c, OP_CLOSE_ALL);
            return;
        }
        for (Node *f = s->b; f; (f = f->next)) {
            int r = gen_expr(c, f);
            emit(c, OP_CLOSE);
            c->b->ins[(c->b->n - 1)].a = r;
            c->b->next_reg = 0;
        }
        return;
    case S_OPEN:
        gen_open(c, s);
        return;
    case S_FIELD: {
        int filereg = gen_expr(c, s->a);
        emit(c, OP_FIELD_BEGIN);
        c->b->ins[(c->b->n - 1)].a = filereg;
        for (Node *it = s->b; it; (it = it->next)) {
            int lenreg = gen_expr(c, it->a);
            int lv = gen_lvalue(c, it->b);
            emit(c, OP_FIELD_ADD);
            Instr *in = (&c->b->ins[(c->b->n - 1)]);
            in->a = lenreg;
            in->imm = lv;
        }
        emit(c, OP_FIELD_END);
        c->b->next_reg = 0;
        return;
    }
    case S_LSET: {
        int lv = gen_lvalue(c, s->a);
        int r = gen_expr(c, s->b);
        emit(c, OP_LSET);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->imm = lv;
        in->a = r;
        in->b = s->ival;
        c->b->next_reg = 0;
        return;
    }
    case S_PSTMT:
        gen_platform(c, s);
        return;
    case S_PSET: {
        int x = gen_expr(c, s->a);
        int y = gen_expr(c, s->b);
        int color = ((s->c ? gen_expr(c, s->c) : -1));
        emit(c, OP_PSET);
        Instr *in = (&c->b->ins[(c->b->n - 1)]);
        in->a = x;
        in->b = y;
        in->imm = color;
        c->b->next_reg = 0;
        return;
    }
    case S_COMMON:
        for (Node *v = s->b; v; (v = v->next)) {
            int sym = add_sym(c, v->s, v->op, false);
            emit(c, OP_COMMON);
            c->b->ins[(c->b->n - 1)].a = sym;
        }
        return;
    case S_CHAIN:
        gen_chain(c, s);
        return;
    case S_EXIT:
        if ((c->cur_proc < 0))
            vm_error(c->vm, ERR_ID);
        emit(c, OP_PROC_EXIT);
        c->b->ins[(c->b->n - 1)].a = -1;
        return;
    default:
        /* block headers and field declarations outside their place */
        vm_error(c->vm, ERR_SN);
    }
}

static void gen_stmts(Compiler *c, Node *list) {
    for (Node *s = list; s; (s = s->next))
        gen_stmt(c, s);
}

/* ---------------------------------------------------------------- blocks */

static bool is_end_block(const Node *stmts, int what) {
    return (((stmts && (stmts->kind == S_ENDBLOCK)) && (stmts->ival == what)));
}

/* the first statement of a line, ignoring nothing: blocks must start a line */
static Node *parse_line(Compiler *c, const BLine *ln, int ctx) {
    const char *pname =
        (((c->cur_proc >= 0) ? c->code->procs[c->cur_proc].name : NULL));
    c->vm->stmt_line = ln->number; /* a syntax error names this line */
    return ast_parse_line_ctx(c->vm, (const char *)ln->text, ln->len, pname,
                              ctx);
}

static int compile_proc_block(Compiler *c, Program *p, int *index,
                              int owner_type, Node *head) {
    const BLine *hl = (&p->lines[(*index)]);
    bool is_function = ((head->ival == 1));
    int proc = proc_add(c, head->s, owner_type);
    ProcDef *pr = (&c->code->procs[proc]);
    pr->is_function = is_function;
    pr->owner_type = owner_type;
    pr->ret_type = VT_VARIANT;
    pr->ret_type_id = 0;
    pr->me_sym = -1;

    if ((owner_type >= 0)) {
        int me = add_sym(c, "ME", -1, false);
        c->code->syms[me].type_id = (int16_t)owner_type;
        pr->me_sym = me;
    }
    pr->nparams = 0;
    for (Node *pa = head->a; pa; (pa = pa->next)) {
        int type = pa->d->op;
        int tid = 0;
        if (pa->b) {
            VarType vt;
            parse_type_spec(c, pa->b->s, (&vt), (&tid));
            type = (int)vt;
        }
        int sym = add_sym(c, pa->d->s, type, false);
        c->code->syms[sym].type_id = (int16_t)tid;
        pr = (&c->code->procs[proc]);
        if ((pr->nparams >= 8))
            vm_error(c->vm, ERR_SN);
        int pi = (pr->nparams++);
        pr->params[pi].sym = sym;
        pr->params[pi].byref = ((pa->ival == 0));
    }
    if (head->b) {
        VarType vt;
        int tid;
        parse_type_spec(c, head->b->s, (&vt), (&tid));
        pr = (&c->code->procs[proc]);
        pr->ret_type = vt;
        pr->ret_type_id = tid;
    }

    Builder main = (*c->b);
    Builder fb;
    memset((&fb), 0, sizeof(fb));
    fb.line = hl->number;
    /* put back (c->b = &c->mainb) before this function returns */
    // cppcheck-suppress autoVariables
    c->b = (&fb);
    fb.next_reg = 0;
    int save_proc = c->cur_proc;
    int save_type = c->cur_type;
    int save_me = c->cur_me_sym;
    c->cur_proc = proc;
    c->cur_type = owner_type;
    c->cur_me_sym = c->code->procs[proc].me_sym;

    int i = (((*index) + 1));
    for (; (i < p->nlines); (i++)) {
        Node *body = parse_line(c, (&p->lines[i]), 0);
        if (is_end_block(body, (is_function ? 2 : 1)))
            break; /* PROC_EXIT keeps the last body line */
        c->line = p->lines[i].number;
        c->b->line = p->lines[i].number;
        c->vm->stmt_line = p->lines[i].number;
        gen_stmts(c, body);
        c->b->next_reg = 0;
    }
    if ((i >= p->nlines))
        vm_error(c->vm, ERR_SN);
    emit(c, OP_PROC_EXIT);
    c->b->ins[(c->b->n - 1)].a = -1;

    pr = (&c->code->procs[proc]);
    free(pr->code);
    pr->code = fb.ins;
    pr->ncode = fb.n;
    pr->max_regs = fb.max_regs;

    c->mainb = main;
    c->b = (&c->mainb);
    c->cur_proc = save_proc;
    c->cur_type = save_type;
    c->cur_me_sym = save_me;
    *index = i;
    return proc;
}

/* a field line of a TYPE or CLASS: "Name As String", "Public X", "Dim A()" */
static void add_field_decl(Compiler *c, int tid, Node *s) {
    const char *fname = NULL;
    const char *type = NULL;
    if ((s->kind == S_FIELDDECL)) {
        if (s->a->b)
            vm_error(c->vm, ERR_SN);
        fname = s->a->s;
        type = ((s->b ? s->b->s : NULL));
    } else if ((((s->kind == S_CALLSTMT) && (!s->ival)) && (!s->a->b))) {
        fname = s->a->s;
    } else if ((s->kind == S_DIM)) {
        fname = s->b->d->s; /* R02 took the first name only */
        type = ((s->b->b ? s->b->b->s : NULL));
    } else if (((s->kind == S_EMPTY) || (s->kind == S_REM))) {
        return;
    } else {
        vm_error(c->vm, ERR_SN);
    }
    VarType vt = VT_VARIANT;
    int ftid = 0;
    if (type)
        parse_type_spec(c, type, (&vt), (&ftid));
    if ((type_field_find(c, tid, fname) < 0))
        type_add_field(c, tid, fname, vt, ftid);
}

static void compile_type_block(Compiler *c, Program *p, int *index,
                               const Node *head) {
    bool is_class = ((head->ival == 1));
    char name[BASIC_MAX_NAME + 1];
    snprintf(name, sizeof(name), "%s", head->s);
    if ((((!strcmp(name, "MACHINE")) || (!strcmp(name, "SOCKET"))) ||
         (!strcmp(name, "SHEET"))))
        vm_error(c->vm, ERR_ID);
    int tid = type_add(c, name, is_class);
    c->code->types[tid].is_class = is_class;
    int i = (((*index) + 1));
    while ((i < p->nlines)) {
        Node *s = parse_line(c, (&p->lines[i]), 1);
        if (is_end_block(s, (is_class ? 4 : 3)))
            break;
        if (((is_class && s) && (s->kind == S_PROCHEAD))) {
            int proc = compile_proc_block(c, p, (&i), tid, s);
            const ProcDef *pd = (&c->code->procs[proc]);
            type_add_method(c, tid, pd->name, proc);
            if ((!strcmp(pd->name, "CLASS_INITIALIZE")))
                c->code->types[tid].init_proc = proc;
            i++;
            continue;
        }
        for (; s; (s = s->next))
            add_field_decl(c, tid, s);
        i++;
    }
    if ((i >= p->nlines))
        vm_error(c->vm, ERR_SN);
    *index = i;
}

/* ------------------------------------------------------------- fixups */

static void resolve_fixups(Compiler *c) {
    Code *code = c->code;
    for (struct Fix *f = c->fix; f; (f = f->next)) {
        int pc = -1;
        int internal = -1;
        if ((!c->program)) {
            /* Direct code cannot jump into a program line. */
        } else if (((f->kind == 0) || (f->kind == 2))) {
            int idx = prog_line_index_exact(c->program, (uint16_t)f->value);
            if ((idx >= 0)) {
                internal = c->program->lines[idx].number;
                pc = c->line_pc[idx];
            }
        } else {
            int n = label_find(c->program, f->label);
            if ((n >= 0)) {
                internal = n;
                int idx = prog_line_index_internal(c->program, (uint16_t)n);
                if ((idx >= 0))
                    pc = c->line_pc[idx];
            }
        }
        if (((f->kind == 2) || (f->kind == 3))) {
            if ((internal < 0)) {
                code->ins[f->instr].op = OP_ERROR;
                code->ins[f->instr].a = -1;
                code->ins[f->instr].imm = f->errcode;
            } else {
                int di = 0;
                while (((di < code->ndata) && (code->data[di].line < internal)))
                    di++;
                code->ins[f->instr].imm = di;
            }
            continue;
        }
        if ((f->list >= 0)) {
            code->targets[f->list].pc[f->index] = pc;
        } else if ((pc < 0)) {
            code->ins[f->instr].op = OP_ERROR;
            code->ins[f->instr].a = -1;
            code->ins[f->instr].imm = f->errcode;
        } else {
            code->ins[f->instr].imm = pc;
        }
    }
}

static void free_fixups(Compiler *c) {
    while (c->fix) {
        struct Fix *n = c->fix->next;
        free(c->fix);
        c->fix = n;
    }
}

static Code *finish(Compiler *c) {
    c->code->ins = c->mainb.ins;
    c->code->nins = c->mainb.n;
    if ((c->mainb.max_regs > c->code->max_regs))
        c->code->max_regs = c->mainb.max_regs;
    resolve_fixups(c);
    free_fixups(c);
    free(c->line_pc);
    return c->code;
}

static void compiler_init(Compiler *c, Program *p, VM *vm, Code *code) {
    memset(c, 0, sizeof(*c));
    c->program = p;
    c->vm = vm;
    c->code = code;
    c->b = (&c->mainb);
    builtin_types_init(c);
    c->cur_type = -1;
    c->cur_proc = -1;
    c->cur_me_sym = -1;
}

Code *compiler_compile(Program *p, VM *vm) {
    Code *code = sg_code_new();
    if ((!code))
        vm_error(vm, ERR_OM);
    Compiler c;
    compiler_init((&c), p, vm, code);
    c.mainb.line = 0;
    c.line_pc = calloc((size_t)(p->nlines ? p->nlines : 1), sizeof(int));
    if ((!c.line_pc))
        vm_error(vm, ERR_OM);
    c.nline_pc = p->nlines;

    for (int i = 0; (i < p->nlines); (i++)) {
        const BLine *ln = (&p->lines[i]);
        c.line_pc[i] = c.mainb.n;
        c.mainb.line = ln->number;
        c.line = ln->number;
        vm->stmt_line = ln->number;
        LineMap *lm = grow(code->lines, code->nlines, sizeof(LineMap));
        if ((!lm))
            vm_error(vm, ERR_OM);
        code->lines = lm;
        code->lines[code->nlines].source = ln->source_number;
        code->lines[code->nlines].internal = ln->number;
        code->lines[code->nlines].pc = c.mainb.n;
        code->nlines++;
        Node *stmts = parse_line((&c), ln, 0);
        if ((stmts && (stmts->kind == S_TYPEHEAD))) {
            compile_type_block((&c), p, (&i), stmts);
            continue;
        }
        if ((stmts && (stmts->kind == S_PROCHEAD))) {
            compile_proc_block((&c), p, (&i), -1, stmts);
            continue;
        }
        gen_stmts((&c), stmts);
        c.mainb.next_reg = 0;
    }
    c.mainb.line = 0xffff;
    c.line = 0xffff;
    emit((&c), OP_HALT);
    c.mainb.ins[(c.mainb.n - 1)].imm = 1;
    if ((c.nwhiles > 0))
        vm_error(vm, ERR_WH);
    return finish((&c));
}

Code *compiler_compile_line(const byte *text, size_t len, uint16_t line,
                            VM *vm) {
    Code *code = sg_code_new();
    if ((!code))
        vm_error(vm, ERR_OM);
    Compiler c;
    compiler_init((&c), NULL, vm, code);
    c.direct = 1;
    c.line = line;
    c.mainb.line = line;
    vm->stmt_line = line;
    Node *stmts = ast_parse_line_ctx(vm, (const char *)text, len, NULL, 0);
    gen_stmts((&c), stmts);
    c.mainb.line = 0xffff;
    emit((&c), OP_HALT);
    c.mainb.ins[(c.mainb.n - 1)].imm = 1;
    c.line_pc = calloc(1, sizeof(int));
    c.nline_pc = 0;
    if ((!c.line_pc))
        vm_error(vm, ERR_OM);
    return finish((&c));
}

Code *compiler_compile_direct(const byte *text, size_t len, VM *vm) {
    return compiler_compile_line(text, len, 0xffff, vm);
}
