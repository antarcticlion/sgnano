/*
 * print.c - PRINT / WRITE / PRINT USING / INPUT / DATA runtime helpers
 */
#include "vm_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void pputc(VM *vm, int c) {
    PrintState *ps = (&vm->print);
    if (ps->own_fp) {
        vm->target->file_putc(vm->target->ctx, ps->fp, c);
        if ((c == '\n'))
            ps->col = 0;
        else
            ps->col++;
        return;
    }
    if ((ps->file >= 0)) {
        BasicFile *f = (&vm->files[ps->file]);
        vm->target->file_putc(vm->target->ctx, f->fp, c);
        if ((c == '\n'))
            ps->col = 0;
        else
            ps->col++;
        return;
    }
    vm_putc(vm, c);
    ps->col = vm->out_col;
}

static void pwrite(VM *vm, const char *s, size_t len) {
    for (size_t i = 0; (i < len); (i++))
        pputc(vm, (unsigned char)s[i]);
}

static void pputs(VM *vm, const char *s) {
    pwrite(vm, s, strlen(s));
}

static void print_comma(VM *vm) {
    const PrintState *ps = (&vm->print);
    int zone = 14;
    if (((ps->file < 0) && (!ps->own_fp))) {
        int last = ((((vm->width / zone) - 1) * zone));
        if ((last < 0))
            last = 0;
        if ((ps->col >= last)) {
            pputc(vm, '\n');
            return;
        }
        int target = ((((ps->col / zone) + 1) * zone));
        while ((ps->col < target))
            pputc(vm, ' ');
    } else {
        int target = ((((ps->col / zone) + 1) * zone));
        while ((ps->col < target))
            pputc(vm, ' ');
    }
}

void vm_print_spaces(VM *vm, int n) {
    for (int i = 0; (i < n); (i++))
        pputc(vm, ' ');
}

void vm_print_zone(VM *vm) {
    print_comma(vm);
}

static bool using_numeric_char(byte ch) {
    return (
        ((((((((ch == '#') || (ch == '.')) || (ch == ',')) || (ch == '$')) ||
            (ch == '*')) ||
           (ch == '+')) ||
          (ch == '-')) ||
         (ch == '^')));
}

static void print_using_one(VM *vm, const char *fmt, int len, const Value *v) {
    for (int i = 0; (i < len); (i++)) {
        byte ch = (byte)fmt[i];
        if (using_numeric_char(ch)) {
            int start = i;
            int before = 0, after = 0, dollars = 0, stars = 0;
            bool dot = false;
            while (i < len && using_numeric_char((byte)fmt[i])) {
                byte f = (byte)fmt[i];
                if ((f == '#')) {
                    if (dot)
                        after++;
                    else
                        before++;
                } else if ((f == '.')) {
                    dot = true;
                } else if ((f == '$')) {
                    dollars++;
                } else if ((f == '*')) {
                    stars++;
                }
                i++;
            }
            int field = ((i - start));
            int num_width = (((before + (dot ? 1 : 0)) + after));
            if ((num_width < 1))
                num_width = 1;
            char num[128];
            snprintf(num, sizeof(num), "%*.*f", num_width, after, v->num);
            char out[256];
            int o = 0;
            if ((dollars > 0)) {
                int first = 0;
                while ((num[first] == ' '))
                    first++;
                int used = (((int)strlen((num + first)) + 1));
                for (int k = used; (k < field); (k++))
                    out[(o++)] = ((stars ? '*' : ' '));
                if ((num[first] == '-')) {
                    out[(o++)] = '-';
                    first++;
                }
                out[(o++)] = '$';
                while ((num[first] && (o < field)))
                    out[(o++)] = num[(first++)];
            } else {
                int base = 0;
                if (stars) {
                    while ((num[base] == ' '))
                        base++;
                    for (int k = (int)strlen((num + base)); (k < field); (k++))
                        out[(o++)] = '*';
                } else {
                    int pad = ((field - num_width));
                    for (int k = 0; (k < pad); (k++))
                        out[(o++)] = ' ';
                }
                while ((num[base] && (o < field)))
                    out[(o++)] = num[(base++)];
            }
            while ((o < field))
                out[(o++)] = ' ';
            pwrite(vm, out, (size_t)o);
            continue;
        }
        if ((ch == '!')) {
            if (((v->type == VT_STRING) && (v->len > 0)))
                pputc(vm, (unsigned char)v->s[0]);
            else
                pputc(vm, ' ');
            continue;
        }
        if ((ch == '&')) {
            if (((v->type == VT_STRING) && (v->len > 0)))
                pwrite(vm, v->s, (size_t)v->len);
            continue;
        }
        if ((ch == '\\')) {
            int close = ((i + 1));
            while (((close < len) && (fmt[close] != '\\')))
                close++;
            int width = (((close - i) + 1));
            int n = 0;
            if (((v->type == VT_STRING) && (v->len > 0))) {
                n = (((v->len < width) ? v->len : width));
                pwrite(vm, v->s, (size_t)n);
            }
            for (; (n < width); (n++))
                pputc(vm, ' ');
            i = (((close < len) ? close : len));
            continue;
        }
        pputc(vm, ch);
    }
}

void vm_print_begin(VM *vm, int file_reg, int mode, int fmt_reg, int base) {
    PrintState *ps = (&vm->print);
    memset(ps, 0, sizeof(*ps));
    ps->active = true;
    ps->mode = mode;
    ps->file = -1;
    ps->own_fp = false;
    ps->first = true;
    ps->trailing_sep = false;

    if ((mode == PRINT_MODE_LPRINT)) {
        ps->fp = vm->target->file_open(vm->target->ctx, "LPT1.TXT", "a");
        if ((!ps->fp))
            vm_error(vm, ERR_FC);
        ps->own_fp = true;
    } else if ((file_reg >= 0)) {
        Value fv = vm->regs[(base + file_reg)];
        if (((fv.type == VT_STRING) || (fv.type == VT_NULL)))
            vm_error(vm, ERR_TM);
        int n = (int)trunc(fv.num);
        if (((n < 1) || (n > BASIC_MAX_FILES)))
            vm_error(vm, ERR_FC);
        const BasicFile *f = (&vm->files[(n - 1)]);
        if (((!f->open) || ((f->mode != 2) && (f->mode != 3))))
            vm_error(vm, ERR_FC);
        ps->file = ((n - 1));
        ps->col = f->col;
    } else {
        ps->col = vm->out_col;
    }

    if (((mode == PRINT_MODE_USING) && (fmt_reg >= 0))) {
        Value *v = (&vm->regs[(base + fmt_reg)]);
        if ((v->type != VT_STRING))
            vm_error(vm, ERR_TM);
        int n = (((v->len < BASIC_MAX_STR) ? v->len : BASIC_MAX_STR));
        memcpy(ps->using_fmt, v->s, (size_t)n);
        ps->using_fmt[n] = 0;
        ps->using_len = n;
    }
}

void vm_print_item(VM *vm, int kind, int reg, int base) {
    PrintState *ps = (&vm->print);
    const Value *v = (((reg >= 0) ? (&vm->regs[(base + reg)]) : NULL));

    if ((kind == PRINT_COMMA)) {
        if ((ps->mode == PRINT_MODE_NORMAL))
            print_comma(vm);
        ps->trailing_sep = true;
        return;
    }
    if ((kind == PRINT_SEMI)) {
        ps->trailing_sep = true;
        return;
    }
    if ((kind == PRINT_TAB)) {
        int target = (int)trunc(v->num);
        if ((target < 0))
            target = 0;
        while ((ps->col < target))
            pputc(vm, ' ');
        ps->trailing_sep = true;
        return;
    }
    if ((kind == PRINT_SPC)) {
        int n = (int)trunc(v->num);
        if ((n < 0))
            n = 0;
        for (int i = 0; (i < n); (i++))
            pputc(vm, ' ');
        ps->trailing_sep = true;
        return;
    }

    if ((ps->mode == PRINT_MODE_USING)) {
        if ((!ps->first))
            pputc(vm, ' ');
        print_using_one(vm, ps->using_fmt, ps->using_len, v);
        ps->first = false;
        ps->trailing_sep = false;
        return;
    }

    if ((ps->mode == PRINT_MODE_WRITE)) {
        if ((!ps->first))
            pputc(vm, ',');
        if ((v->type == VT_STRING)) {
            pputc(vm, '"');
            pwrite(vm, v->s, (size_t)v->len);
            pputc(vm, '"');
        } else {
            char buf[64];
            num_format_value(v, buf);
            pputs(vm, buf);
            if (((ps->file < 0) && (!ps->own_fp)))
                pputc(vm, ' ');
        }
        ps->first = false;
        ps->trailing_sep = false;
        return;
    }

    if ((v->type == VT_STRING)) {
        pwrite(vm, v->s, (size_t)v->len);
    } else {
        char buf[64];
        num_format_value(v, buf);
        int len = (int)strlen(buf);
        if (((((ps->file < 0) && (!ps->own_fp)) && (vm->width > 0)) &&
             ((ps->col + len) >= vm->width)))
            pputc(vm, '\n');
        pputs(vm, buf);
        pputc(vm, ' ');
    }
    ps->first = false;
    ps->trailing_sep = false;
}

void vm_print_end(VM *vm) {
    PrintState *ps = (&vm->print);
    if ((!ps->active))
        return;
    bool newline = (((ps->mode == PRINT_MODE_WRITE) || (!ps->trailing_sep)));
    if (newline)
        pputc(vm, '\n');

    if (ps->own_fp) {
        vm->target->file_close(vm->target->ctx, ps->fp);
    } else if ((ps->file >= 0)) {
        BasicFile *f = (&vm->files[ps->file]);
        f->col = ps->col;
        f->partial = (!newline);
    } else {
        vm->out_col = ps->col;
    }
    ps->active = false;
}

/* -------------------------------------------------------------- INPUT */

static int parse_number_field(char **pp, double *out) {
    char *p = (*pp);
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    const char *start = p;
    if ((((*p) == '+') || ((*p) == '-')))
        p++;
    bool any = false;
    while ((((*p) >= '0') && ((*p) <= '9'))) {
        p++;
        any = true;
    }
    if (((*p) == '.')) {
        p++;
        any = true;
        while ((((*p) >= '0') && ((*p) <= '9')))
            p++;
    }
    if ((any && (((*p) == 'E') || ((*p) == 'e')))) {
        char *save = (p++);
        if ((((*p) == '+') || ((*p) == '-')))
            p++;
        if ((((*p) >= '0') && ((*p) <= '9'))) {
            while ((((*p) >= '0') && ((*p) <= '9')))
                p++;
        } else {
            p = save;
        }
    }
    if ((!any))
        return -1;
    /* parse_number_text equivalent: use strtod on a copy */
    char buf[320];
    int len = (int)(p - start);
    if ((len >= (int)sizeof(buf)))
        return -1;
    memcpy(buf, start, (size_t)len);
    buf[len] = 0;
    char *end = NULL;
    double x = strtod(buf, (&end));
    if (((((!end) || (*end)) || (!isfinite(x))) ||
         (fabs(x) > 1.7014118346046923e38)))
        return -1;
    *out = num_round(x);
    while ((((*p) == ' ') || ((*p) == '\t')))
        p++;
    if (((*p) == ','))
        p++;
    *pp = p;
    return 0;
}

static int split_fields(char *line, char **fields, int max) {
    int n = 0;
    char *p = line;
    while ((n < max)) {
        while ((((*p) == ' ') || ((*p) == '\t')))
            p++;
        if (((*p) == 0)) {
            fields[(n++)] = p;
            break;
        }
        char *start;
        if (((*p) == '"')) {
            start = (++p);
            while (((*p) && ((*p) != '"')))
                p++;
            if (((*p) == '"'))
                *p++ = 0;
            fields[(n++)] = start;
            while ((((*p) == ' ') || ((*p) == '\t')))
                p++;
            if (((*p) == ','))
                p++;
            else if (((*p) == 0))
                break;
            continue;
        }
        start = p;
        while (((*p) && ((*p) != ',')))
            p++;
        char *end = p;
        while (((end > start) && ((end[-1] == ' ') || (end[-1] == '\t'))))
            *--end = 0;
        fields[(n++)] = start;
        if (((*p) == ','))
            p++;
        else if (((*p) == 0))
            break;
    }
    return n;
}

static void input_console(VM *vm, const InputSpec *spec, int base,
                          bool line_mode) {
    if ((spec->prompt_const >= 0)) {
        const Value *p = (&vm->code->consts[spec->prompt_const]);
        vm_write(vm, p->s, (size_t)p->len);
    }
    if ((!line_mode))
        vm_puts(vm, "? ");
    vm->target->flush(vm->target->ctx);

    char *line = NULL;
    size_t cap = 0;
    int got = vm_getline(vm, (&line), (&cap));
    if ((got < 0)) {
        free(line);
        vm->normal_end = false;
        longjmp(vm->run_jmp, 2);
    }
    if (((!vm->interactive) && (!line_mode))) {
        vm_write(vm, line, (size_t)got);
        vm_newline(vm);
    }

    if (line_mode) {
        const LValue *lv = (&vm->code->lvalues[spec->lv_start]);
        Value v = value_str_cstr(line);
        vm_lvalue_write(vm, lv, base, (&v));
        free(line);
        return;
    }

    char *fields[64];
    int nf = split_fields(line, fields, 64);
    for (int i = 0; ((i < spec->nlv) && (i < nf)); (i++)) {
        LValue *lv = (&vm->code->lvalues[(spec->lv_start + i)]);
        VarType t = vm_symbol_type(vm, (&vm->code->syms[lv->sym]));
        Value v;
        if (((t == VT_STRING) || (t == VT_VARIANT))) {
            if ((((t == VT_VARIANT) && fields[i][0]) &&
                 (isdigit((unsigned char)fields[i][0]) ||
                  (((fields[i][0] == '-') || (fields[i][0] == '+')) &&
                   isdigit((unsigned char)fields[i][1]))))) {
                char *end = NULL;
                double d = strtod(fields[i], (&end));
                if ((end && ((*end) == 0)))
                    v = value_num(d);
                else
                    v = value_str_cstr(fields[i]);
            } else {
                v = value_str_cstr(fields[i]);
            }
        } else {
            char *pp = fields[i];
            double d;
            if ((parse_number_field((&pp), (&d)) != 0))
                vm_error(vm, ERR_SN);
            v = value_num(d);
        }
        vm_lvalue_write(vm, lv, base, (&v));
    }
    free(line);
}

static void input_file(VM *vm, const InputSpec *spec, int base,
                       bool line_mode) {
    const Value *fv = (&vm->regs[(base + spec->file_reg)]);
    int n = (int)trunc(fv->num);
    if (((n < 1) || (n > BASIC_MAX_FILES)))
        vm_error(vm, ERR_FC);
    char *line = (char *)malloc(4096u);
    if ((!line))
        vm_error(vm, ERR_OM);
    if ((file_read_line(vm, n, line, 4096u) < 0)) {
        free(line);
        vm_error(vm, ERR_OD);
    }

    if (line_mode) {
        const LValue *lv = (&vm->code->lvalues[spec->lv_start]);
        Value v = value_str_cstr(line);
        free(line);
        vm_lvalue_write(vm, lv, base, (&v));
        return;
    }

    char *fields[64];
    int nf = split_fields(line, fields, 64);
    for (int i = 0; (i < spec->nlv); (i++)) {
        LValue *lv = (&vm->code->lvalues[(spec->lv_start + i)]);
        VarType t = vm_symbol_type(vm, (&vm->code->syms[lv->sym]));
        if ((i >= nf)) {
            Value v = (((t == VT_STRING) ? value_str("", 0)
                                         : ((t == VT_VARIANT) ? value_empty()
                                                              : value_num(0))));
            vm_lvalue_write(vm, lv, base, (&v));
            continue;
        }
        if (((t == VT_STRING) || (t == VT_VARIANT))) {
            Value v = value_str_cstr(fields[i]);
            vm_lvalue_write(vm, lv, base, (&v));
        } else {
            char *pp = fields[i];
            double d;
            if ((parse_number_field((&pp), (&d)) != 0)) {
                free(line);
                vm_error(vm, ERR_SN);
            }
            Value v = value_num(d);
            vm_lvalue_write(vm, lv, base, (&v));
        }
    }
    free(line);
}

void vm_input_exec(VM *vm, int spec_index, int mode, int base) {
    if (((spec_index < 0) || (spec_index >= vm->code->ninputs)))
        vm_error(vm, ERR_SN);
    const InputSpec *spec = (&vm->code->inputs[spec_index]);
    bool line_mode =
        (((mode == INPUT_MODE_LINE) || (mode == INPUT_MODE_FILE_LINE)));
    if ((spec->file_reg >= 0))
        input_file(vm, spec, base, line_mode);
    else
        input_console(vm, spec, base, line_mode);
}

/* --------------------------------------------------------------- READ */

static int parse_data_number(const char *s, double *out) {
    char *p = (char *)s;
    double d;
    if ((parse_number_field((&p), (&d)) != 0))
        return -1;
    if (((*p) != 0))
        return -1;
    *out = d;
    return 0;
}

void vm_read_exec(VM *vm, int lv_start, int count, int base) {
    for (int i = 0; (i < count); (i++)) {
        if ((vm->data_cursor >= vm->code->ndata))
            vm_error(vm, ERR_OD);
        const DataEntry *d = (&vm->code->data[(vm->data_cursor++)]);
        vm->data_line = d->line;
        LValue *lv = (&vm->code->lvalues[(lv_start + i)]);
        VarType t = vm_symbol_type(vm, (&vm->code->syms[lv->sym]));
        Value v;
        if (((t == VT_STRING) || (t == VT_VARIANT))) {
            if (((t != VT_VARIANT) && d->quoted))
                v = value_str_cstr(d->text);
            else if (((t == VT_VARIANT) && (!d->quoted))) {
                double x;
                if ((parse_data_number(d->text, (&x)) == 0))
                    v = value_num(x);
                else
                    v = value_str_cstr(d->text);
            } else
                v = value_str_cstr(d->text);
        } else {
            if (d->quoted)
                vm_error_at(vm, ERR_SN, d->line);
            double x = 0.0;
            if ((parse_data_number(d->text, (&x)) != 0))
                vm_error_at(vm, ERR_SN, d->line);
            v = value_num(x);
        }
        vm_lvalue_write(vm, lv, base, (&v));
    }
}

/* --------------------------------------------------------- FIELD/LSET */

void vm_field_add(VM *vm, int filenum, int len_reg, int lv_index, int base) {
    int n = filenum;
    if (((n < 1) || (n > BASIC_MAX_FILES)))
        vm_error(vm, ERR_FC);
    const Value *lv = (&vm->regs[(base + len_reg)]);
    if (((lv->type == VT_STRING) || (lv->type == VT_NULL)))
        vm_error(vm, ERR_TM);
    int len = (int)trunc(lv->num);
    if (((len < 0) || (len > BASIC_MAX_RECORD)))
        vm_error(vm, ERR_FC);
    const LValue *l = (&vm->code->lvalues[lv_index]);
    const Sym *sym = (&vm->code->syms[l->sym]);
    BasicFile *f = (&vm->files[(n - 1)]);
    int offset = 0;
    for (int i = 0; (i < f->nfields); (i++))
        offset += f->fields[i].length;
    file_add_field(vm, n, sym->name, offset, len);
}

void vm_lset(VM *vm, int lv_index, int val_reg, bool right, int base) {
    const LValue *lv = (&vm->code->lvalues[lv_index]);
    const Sym *sym = (&vm->code->syms[lv->sym]);
    Value *v = (&vm->regs[(base + val_reg)]);
    if ((v->type != VT_STRING))
        vm_error(vm, ERR_TM);
    int found = -1;
    for (int i = 0; (i < BASIC_MAX_FILES); (i++)) {
        BasicFile *f = (&vm->files[i]);
        if ((!f->open))
            continue;
        BasicField *fd = file_find_field(vm, (i + 1), sym->name);
        if (fd) {
            found = i;
            char buf[BASIC_MAX_RECORD + 1];
            memset(buf, ' ', (size_t)fd->length);
            int n = (((v->len < fd->length) ? v->len : fd->length));
            if (right)
                memcpy((buf + (fd->length - n)), v->s, (size_t)n);
            else
                memcpy(buf, v->s, (size_t)n);
            memcpy((f->buf + fd->offset), buf, (size_t)fd->length);
            Value sv =
                value_str(((const char *)f->buf + fd->offset), fd->length);
            vm_lvalue_write(vm, lv, base, (&sv));
            break;
        }
    }
    if ((found < 0))
        vm_error(vm, ERR_FC);
}
