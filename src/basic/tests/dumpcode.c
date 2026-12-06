/*
 * dumpcode.c - print everything the compiler produced for a program, one
 * table after another, so two compilers can be compared with diff.
 *
 *   dumpcode FILE.bas        compile the program and dump the Code
 *   dumpcode -d FILE.txt     compile each line as a direct-mode line
 *
 * Used by tests/diff_frontend.sh to check that the flex/bison front end
 * emits the same bytecode as the hand-written one it replaced (sgnano,
 * 2026-11-01).
 */
#include "sgbasic/compiler.h"
#include "sgbasic/vm.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dump_ins(const char *what, const Instr *ins, int n) {
    printf("[%s] %d\n", what, n);
    for (int i = 0; (i < n); (i++))
        printf("  %4d L%-5u op=%-3u d=%d a=%d b=%d imm=%d\n", i,
               (unsigned)ins[i].line, (unsigned)ins[i].op, (int)ins[i].dst,
               (int)ins[i].a, (int)ins[i].b, (int)ins[i].imm);
}

static void dump_value(const Value *v) {
    if ((v->type == VT_STRING))
        printf("str \"%.*s\"", v->len, (v->s ? v->s : ""));
    else
        printf("t%d %.17g obj=%d", (int)v->type, v->num, v->obj);
}

static void dump_code(const Code *c) {
    dump_ins("main", c->ins, c->nins);
    printf("max_regs %d\n", c->max_regs);
    printf("[consts] %d\n", c->nconsts);
    for (int i = 0; (i < c->nconsts); (i++)) {
        printf("  %d ", i);
        dump_value((&c->consts[i]));
        printf("\n");
    }
    printf("[syms] %d\n", c->nsyms);
    for (int i = 0; (i < c->nsyms); (i++))
        printf("  %d %s t=%d tid=%d arr=%d\n", i, c->syms[i].name,
               c->syms[i].explicit_type, c->syms[i].type_id,
               c->syms[i].is_array);
    printf("[fns] %d\n", c->nfns);
    for (int i = 0; (i < c->nfns); (i++)) {
        printf("  %d %s param=%d regs=%d\n", i, c->fns[i].name,
               c->fns[i].param_sym, c->fns[i].max_regs);
        dump_ins("fn", c->fns[i].code, c->fns[i].ncode);
    }
    printf("[types] %d\n", c->ntypes);
    for (int i = 0; (i < c->ntypes); (i++)) {
        const TypeDef *t = (&c->types[i]);
        printf("  %d %s class=%d init=%d\n", i, t->name, t->is_class,
               t->init_proc);
        for (int k = 0; (k < t->nfields); (k++))
            printf("    field %s t=%d tid=%d\n", t->fields[k].name,
                   (int)t->fields[k].type, t->fields[k].type_id);
        for (int k = 0; (k < t->nmethods); (k++))
            printf("    method %s proc=%d\n", t->methods[k].name,
                   t->methods[k].proc);
    }
    printf("[procs] %d\n", c->nprocs);
    for (int i = 0; (i < c->nprocs); (i++)) {
        const ProcDef *p = (&c->procs[i]);
        printf("  %d %s fn=%d owner=%d me=%d ret=%d/%d regs=%d params", i,
               p->name, p->is_function, p->owner_type, p->me_sym,
               (int)p->ret_type, p->ret_type_id, p->max_regs);
        for (int k = 0; (k < p->nparams); (k++))
            printf(" %d%s", p->params[k].sym, (p->params[k].byref ? "&" : ""));
        printf("\n");
        dump_ins("proc", p->code, p->ncode);
    }
    printf("[callargs] %d\n", c->ncallargs);
    for (int i = 0; (i < c->ncallargs); (i++))
        printf("  %d k=%d r=%d lv=%d\n", i, c->callargs[i].kind,
               c->callargs[i].reg, c->callargs[i].lv);
    printf("[callspecs] %d\n", c->ncallspecs);
    for (int i = 0; (i < c->ncallspecs); (i++))
        printf("  %d n=%d start=%d obj=%d name=%d proc=%d\n", i,
               c->callspecs[i].nargs, c->callspecs[i].arg_start,
               c->callspecs[i].obj_reg, c->callspecs[i].name_const,
               c->callspecs[i].proc);
    printf("[targets] %d\n", c->ntargets);
    for (int i = 0; (i < c->ntargets); (i++)) {
        printf("  %d", i);
        for (int k = 0; (k < c->targets[i].n); (k++))
            printf(" %d", (int)c->targets[i].pc[k]);
        printf("\n");
    }
    printf("[lines] %d\n", c->nlines);
    for (int i = 0; (i < c->nlines); (i++))
        printf("  %u %u %d\n", (unsigned)c->lines[i].source,
               (unsigned)c->lines[i].internal, (int)c->lines[i].pc);
    printf("[data] %d\n", c->ndata);
    for (int i = 0; (i < c->ndata); (i++))
        printf("  L%u q=%d \"%s\"\n", (unsigned)c->data[i].line,
               c->data[i].quoted, c->data[i].text);
    printf("[lvalues] %d\n", c->nlvalues);
    for (int i = 0; (i < c->nlvalues); (i++))
        printf("  %d sym=%d n=%d base=%d obj=%d field=%d\n", i,
               (int)c->lvalues[i].sym, (int)c->lvalues[i].nidx,
               (int)c->lvalues[i].idxbase, (int)c->lvalues[i].obj_reg,
               (int)c->lvalues[i].field_const);
    printf("[inputs] %d\n", c->ninputs);
    for (int i = 0; (i < c->ninputs); (i++))
        printf("  %d prompt=%d file=%d lv=%d n=%d\n", i,
               (int)c->inputs[i].prompt_const, (int)c->inputs[i].file_reg,
               (int)c->inputs[i].lv_start, (int)c->inputs[i].nlv);
}

static VM vm;

int main(int argc, char **argv) {
    bool direct = (((argc > 2) && (!strcmp(argv[1], "-d"))));
    const char *path = argv[(direct ? 2 : 1)];
    if ((argc < 2)) {
        fprintf(stderr, "usage: dumpcode [-d] FILE\n");
        return 2;
    }
    SgTarget *t = sg_target_posix();
    vm_init((&vm), t);
    if ((!direct)) {
        Program *p = program_new();
        if ((!prog_load_ascii(p, t, path))) {
            printf("load failed\n");
            return 1;
        }
        if (setjmp(vm.error_jmp)) {
            printf("compile error %d at line %u\n", (int)vm.errcode,
                   (unsigned)vm.stmt_line);
            return 0;
        }
        dump_code(compiler_compile(p, (&vm)));
        return 0;
    }
    FILE *f = fopen(path, "r");
    if ((!f))
        return 1;
    static char line[1024];
    int no = 0;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        no++;
        printf("==== %d: %s\n", no, line);
        byte *tok = NULL;
        size_t len = 0;
#ifdef SGB_SOURCE_LINES
        line_normalize(line, strlen(line), (&tok), (&len));
#else
        crunch_line(line, strlen(line), (&tok), (&len));
#endif
        if (setjmp(vm.error_jmp)) {
            printf("compile error %d\n", (int)vm.errcode);
            continue;
        }
        dump_code(compiler_compile_direct(tok, len, (&vm)));
    }
    fclose(f);
    return 0;
}
