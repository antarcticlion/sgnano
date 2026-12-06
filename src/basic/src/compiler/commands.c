/*
 * commands.c - direct-mode program commands
 */
#include "sgbasic/compiler.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void skip_ws(const char **p) {
    while ((((*(*p)) == ' ') || ((*(*p)) == '\t')))
        (*p)++;
}

static int parse_uint(const char **p, int *out) {
    skip_ws(p);
    if ((!isdigit((unsigned char)(*(*p)))))
        return 0;
    long n = 0;
    while (isdigit((unsigned char)(*(*p)))) {
        n = (((n * 10) + ((*(*p)) - '0')));
        if ((n > BASIC_MAX_LINENO))
            return -1;
        (*p)++;
    }
    *out = (int)n;
    return 1;
}

static int parse_path(const char **p, char *out, size_t cap) {
    skip_ws(p);
    if (((*(*p)) != '"'))
        return 0;
    (*p)++;
    size_t n = 0;
    while (((*(*p)) && ((*(*p)) != '"'))) {
        if (((n + 1) < cap))
            out[(n++)] = (*(*p));
        (*p)++;
    }
    if (((*(*p)) != '"'))
        return 0;
    (*p)++;
    out[n] = 0;
    return 1;
}

static void set_direct(VM *vm) {
    vm->stmt_line = 0xffff;
    vm->err_has_line = false;
}

static int command_run(Program *p, VM *vm, const char *args) {
    skip_ws((&args));
    if (((*args) == '"')) {
        char path[BASIC_MAX_STR + 1];
        if ((!parse_path((&args), path, sizeof(path))))
            return 1;
        CompilerHost *h = vm->host.ctx;
        if ((!compiler_load_and_set(h, path))) {
            vm_puts(vm, "?FILE ERROR");
            vm_newline(vm);
            return 1;
        }
        vm_run(vm, true);
        return 1;
    }
    const CompilerHost *h = vm->host.ctx;
    Code *code;
    if (((h && h->from_bytecode) && vm->code)) {
        code = vm->code;
    } else {
        code = compiler_compile(p, vm);
        vm_set_code(vm, code);
    }
    int target = 0;
    skip_ws((&args));
    if ((*args)) {
        int line;
        if ((parse_uint((&args), (&line)) <= 0))
            vm_error(vm, ERR_SN);
        target = code_find_pc(code, (uint16_t)line);
        if ((target < 0))
            vm_error(vm, ERR_US);
    }
    code->entry = target;
    vm_run(vm, true);
    return 1;
}

static int command_list(Program *p, VM *vm, const char *args) {
    int start = 0, end = 65535;
    bool have_start = false, have_end = false;
    skip_ws((&args));
    if (((*args) == '-')) {
        args++;
        if ((parse_uint((&args), (&end)) < 0))
            vm_error(vm, ERR_FC);
        have_end = true;
    } else if (isdigit((unsigned char)(*args))) {
        if ((parse_uint((&args), (&start)) < 0))
            vm_error(vm, ERR_FC);
        have_start = true;
    }
    skip_ws((&args));
    if (((*args) == '-')) {
        args++;
        skip_ws((&args));
        if (isdigit((unsigned char)(*args))) {
            if ((parse_uint((&args), (&end)) < 0))
                vm_error(vm, ERR_FC);
        }
        have_end = true;
    } else if (have_start) {
        end = start;
    }
    if (((have_start && (start == 0)) && (!have_end)))
        end = 65535;
    prog_list(p, vm, start, end);
    return 1;
}

static int command_load(Program *p, VM *vm, const char *args) {
    char path[BASIC_MAX_STR + 1];
    if ((!parse_path((&args), path, sizeof(path))))
        vm_error(vm, ERR_SN);
    CompilerHost *h = vm->host.ctx;
    if ((!compiler_load_program(h, path))) {
        vm_puts(vm, "?FILE ERROR");
        vm_newline(vm);
        return 1;
    }
    vm_reset_runtime(vm);
    vm->normal_end = false;
    return 1;
}

static int command_save(Program *p, VM *vm, const char *args) {
    char path[BASIC_MAX_STR + 1];
    if ((!parse_path((&args), path, sizeof(path))))
        vm_error(vm, ERR_SN);
    if ((!prog_save_ascii(p, vm->target, path))) {
        vm_puts(vm, "?FILE ERROR");
        vm_newline(vm);
    }
    return 1;
}

static int command_merge(Program *p, VM *vm, const char *args) {
    if (vm->host.ctx)
        ((CompilerHost *)vm->host.ctx)->from_bytecode = false;
    char path[BASIC_MAX_STR + 1];
    if ((!parse_path((&args), path, sizeof(path))))
        vm_error(vm, ERR_SN);
    if ((!prog_merge_ascii(p, vm->target, path))) {
        vm_puts(vm, "?FILE ERROR");
        vm_newline(vm);
    }
    return 1;
}

static int command_delete(Program *p, VM *vm, const char *args) {
    if (vm->host.ctx)
        ((CompilerHost *)vm->host.ctx)->from_bytecode = false;
    skip_ws((&args));
    if ((!(*args))) {
        prog_delete_range(p, 0, BASIC_MAX_LINENO);
        return 1;
    }
    int start, end;
    if (((*args) == '-')) {
        args++;
        start = 0;
        if ((parse_uint((&args), (&end)) < 0))
            vm_error(vm, ERR_FC);
    } else {
        if ((parse_uint((&args), (&start)) < 0))
            vm_error(vm, ERR_FC);
        end = start;
        skip_ws((&args));
        if (((*args) == '-')) {
            args++;
            skip_ws((&args));
            end = ((isdigit((unsigned char)(*args)) ? 0 : BASIC_MAX_LINENO));
            if ((isdigit((unsigned char)(*args)) &&
                 (parse_uint((&args), (&end)) < 0)))
                vm_error(vm, ERR_FC);
        }
    }
    prog_delete_range(p, start, end);
    return 1;
}

static int command_renum(Program *p, VM *vm, const char *args) {
    if (vm->host.ctx)
        ((CompilerHost *)vm->host.ctx)->from_bytecode = false;
    int new_start = 10, old_start = 0, inc = 10;
    skip_ws((&args));
    if (((*args) && ((*args) != ','))) {
        if ((parse_uint((&args), (&new_start)) < 0))
            vm_error(vm, ERR_FC);
    }
    skip_ws((&args));
    if (((*args) == ',')) {
        args++;
        if ((parse_uint((&args), (&old_start)) < 0))
            vm_error(vm, ERR_FC);
        skip_ws((&args));
        if (((*args) == ',')) {
            args++;
            if ((parse_uint((&args), (&inc)) < 0))
                vm_error(vm, ERR_FC);
        }
    }
    if ((inc <= 0))
        vm_error(vm, ERR_FC);
    int count = 0;
    for (int i = 0; (i < p->nlines); (i++))
        if (((p->lines[i].source_number > 0) &&
             ((int)p->lines[i].source_number >= old_start)))
            count++;
    if (((count > 0) && ((new_start + ((count - 1) * inc)) > BASIC_MAX_LINENO)))
        vm_error(vm, ERR_FC);
    prog_renumber(p, new_start, old_start, inc);
    return 1;
}

static int command_auto(Program *p, VM *vm, const char *args) {
    if (vm->host.ctx)
        ((CompilerHost *)vm->host.ctx)->from_bytecode = false;
    int start = 10, inc = 10;
    skip_ws((&args));
    if (((*args) && ((*args) != ','))) {
        if ((parse_uint((&args), (&start)) < 0))
            vm_error(vm, ERR_FC);
    }
    skip_ws((&args));
    if (((*args) == ',')) {
        args++;
        if ((parse_uint((&args), (&inc)) < 0))
            vm_error(vm, ERR_FC);
    }
    if ((inc <= 0))
        vm_error(vm, ERR_FC);
    int next = start;
    char *line = NULL;
    size_t cap = 0;
    for (;;) {
        vm_printf(vm, "%d ", next);
        int n = vm_getline(vm, (&line), (&cap));
        if ((n < 0))
            break;
        if ((!vm->interactive)) {
            vm_write(vm, line, (size_t)n);
            vm_newline(vm);
        }
        char *s = line;
        while ((((*s) == ' ') || ((*s) == '\t')))
            s++;
        size_t len = strlen(s);
        while (((len > 0) && ((s[(len - 1)] == ' ') || (s[(len - 1)] == '\t'))))
            s[(--len)] = 0;
        if ((len == 0))
            break;
        int number = next;
        if (isdigit((unsigned char)(*s))) {
            char *q = s;
            unsigned long num = strtoul(s, (&q), 10);
            if ((num > BASIC_MAX_LINENO))
                vm_error(vm, ERR_FC);
            number = (int)num;
            s = q;
            while ((((*s) == ' ') || ((*s) == '\t')))
                s++;
        }
        if (((*s) == 0)) {
            prog_delete(p, (uint16_t)number);
        } else {
            byte *tok = NULL;
            size_t tlen = 0;
            line_normalize(s, strlen(s), (&tok), (&tlen));
            if ((!tok))
                vm_error(vm, ERR_OM);
            prog_insert(p, (uint16_t)number, tok, tlen);
            free(tok);
        }
        next = ((number + inc));
        if ((next > BASIC_MAX_LINENO))
            next = BASIC_MAX_LINENO;
    }
    free(line);
    return 1;
}

static int command_edit(Program *p, VM *vm, const char *args) {
    if (vm->host.ctx)
        ((CompilerHost *)vm->host.ctx)->from_bytecode = false;
    int number;
    if ((parse_uint((&args), (&number)) <= 0))
        vm_error(vm, ERR_SN);
    int idx = prog_line_index_exact(p, (uint16_t)number);
    if ((idx < 0))
        vm_error(vm, ERR_UL);
    char *src = strndup((const char *)p->lines[idx].text, p->lines[idx].len);
    if ((!src))
        vm_error(vm, ERR_OM);
    vm_printf(vm, "%d ", number);
    if (p->lines[idx].label[0])
        vm_printf(vm, "%s: ", p->lines[idx].label);
    vm_printf(vm, "%s\n", src);
    free(src);

    char *line = NULL;
    size_t cap = 0;
    int n = vm_getline(vm, (&line), (&cap));
    if ((n < 0)) {
        free(line);
        return 1;
    }
    char *s = line;
    while ((((*s) == ' ') || ((*s) == '\t')))
        s++;
    size_t len = strlen(s);
    while (((len > 0) && ((s[(len - 1)] == ' ') || (s[(len - 1)] == '\t'))))
        s[(--len)] = 0;
    if ((len > 0)) {
        byte *tok = NULL;
        size_t tlen = 0;
        line_normalize(s, len, (&tok), (&tlen));
        if ((!tok)) {
            free(line);
            vm_error(vm, ERR_OM);
        }
        prog_replace_text(p, idx, tok, tlen);
        free(tok);
    }
    free(line);
    return 1;
}

int compiler_try_command(Program *p, VM *vm, const char *rawline) {
    const char *s = rawline;
    while ((((*s) == ' ') || ((*s) == '\t')))
        s++;
    char word[32];
    size_t n = 0;
    while ((isalpha((unsigned char)(*s)) && ((n + 1) < sizeof(word)))) {
        word[(n++)] = (char)toupper((unsigned char)(*s));
        s++;
    }
    word[n] = 0;
    if ((!n))
        return 0;

    set_direct(vm);
    if ((!strcmp(word, "RUN")))
        return command_run(p, vm, s);
    if ((!strcmp(word, "LIST")))
        return command_list(p, vm, s);
    if ((!strcmp(word, "LOAD")))
        return command_load(p, vm, s);
    if ((!strcmp(word, "SAVE")))
        return command_save(p, vm, s);
    if ((!strcmp(word, "MERGE")))
        return command_merge(p, vm, s);
    if ((!strcmp(word, "DELETE")))
        return command_delete(p, vm, s);
    if ((!strcmp(word, "RENUM")))
        return command_renum(p, vm, s);
    if ((!strcmp(word, "AUTO")))
        return command_auto(p, vm, s);
    if ((!strcmp(word, "EDIT")))
        return command_edit(p, vm, s);
    if ((!strcmp(word, "NEW"))) {
        prog_clear(p);
        if (vm->host.ctx) {
            CompilerHost *h = vm->host.ctx;
            h->from_bytecode = false;
        }
        vm_reset_runtime(vm);
        return 1;
    }
    return 0;
}
