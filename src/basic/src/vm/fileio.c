/*
 * fileio.c - random and sequential files over the target file API
 */
#include "sgbasic/vm.h"

#include <stdlib.h>
#include <string.h>

static SgFile *open_file(VM *vm, const char *path, const char *mode) {
    return vm->target->file_open(vm->target->ctx, path, mode);
}

void file_close(VM *vm, int n) {
    if (((n < 1) || (n > BASIC_MAX_FILES)))
        return;
    BasicFile *f = (&vm->files[(n - 1)]);
    if ((f->open && f->fp))
        vm->target->file_close(vm->target->ctx, f->fp);
    f->open = false;
    f->fp = NULL;
    f->mode = 0;
    f->record = 1;
    f->nfields = 0;
    f->partial = false;
    f->col = 0;
}

void files_close_all(VM *vm) {
    for (int i = 0; (i < BASIC_MAX_FILES); (i++))
        file_close(vm, (i + 1));
}

bool file_open_random(VM *vm, int n, const char *path, int record_len) {
    if (((record_len < 1) || (record_len > BASIC_MAX_RECORD)))
        return false;
    BasicFile *f = (&vm->files[(n - 1)]);
    file_close(vm, n);
    f->fp = open_file(vm, path, "r+b");
    if ((!f->fp))
        f->fp = open_file(vm, path, "w+b");
    if ((!f->fp))
        return false;
    f->open = true;
    f->mode = 0;
    f->record_len = record_len;
    f->record = 1;
    f->nfields = 0;
    memset(f->buf, ' ', sizeof(f->buf));
    return true;
}

bool file_open_sequential(VM *vm, int n, const char *path, int mode) {
    BasicFile *f = (&vm->files[(n - 1)]);
    file_close(vm, n);
    const char *m = (((mode == 1) ? "r" : ((mode == 2) ? "w" : "a")));
    f->fp = open_file(vm, path, m);
    if ((!f->fp))
        return false;
    f->open = true;
    f->mode = mode;
    f->record_len = 1;
    f->record = 1;
    f->partial = false;
    f->col = 0;
    return true;
}

int file_read_line(VM *vm, int n, char *buf, size_t cap) {
    BasicFile *f = (&vm->files[(n - 1)]);
    if (((!f->open) || (f->mode != 1)))
        return -1;
    size_t o = 0;
    while (((o + 1) < cap)) {
        int c = vm->target->file_getc(vm->target->ctx, f->fp);
        if ((c < 0))
            break;
        if ((c == '\n'))
            break;
        if ((c == '\r')) {
            int d = vm->target->file_getc(vm->target->ctx, f->fp);
            if (((d >= 0) && (d != '\n')))
                vm->target->file_seek(vm->target->ctx, f->fp, -1, SEEK_CUR);
            break;
        }
        buf[(o++)] = (char)c;
    }
    buf[o] = 0;
    if (((o == 0) && vm->target->file_eof(vm->target->ctx, f->fp)))
        return -1;
    return (int)o;
}

bool file_write_text(VM *vm, int n, const char *s, bool newline) {
    BasicFile *f = (&vm->files[(n - 1)]);
    if (((!f->open) || ((f->mode != 2) && (f->mode != 3))))
        return false;
    size_t len = strlen(s);
    if ((len &&
         (vm->target->file_write(vm->target->ctx, f->fp, s, len) != len)))
        return false;
    if (newline) {
        if ((vm->target->file_putc(vm->target->ctx, f->fp, '\n') < 0))
            return false;
        f->partial = false;
        f->col = 0;
    } else {
        f->partial = true;
        f->col += (int)len;
    }
    return true;
}

static void file_read_fields(VM *vm, int n) {
    BasicFile *f = (&vm->files[(n - 1)]);
    for (int i = 0; (i < f->nfields); (i++)) {
        const BasicField *field = (&f->fields[i]);
        Var *v = var_find_or_create(vm, field->name, VT_STRING);
        v->v = value_str(((const char *)f->buf + field->offset), field->length);
        v->v.type = VT_STRING;
    }
}

static void file_write_fields(VM *vm, int n) {
    BasicFile *f = (&vm->files[(n - 1)]);
    for (int i = 0; (i < f->nfields); (i++)) {
        BasicField *field = (&f->fields[i]);
        Var *v = var_find(vm, field->name, VT_STRING);
        memset((f->buf + field->offset), ' ', (size_t)field->length);
        if ((v && (v->v.type == VT_STRING))) {
            int len = (((v->v.len < field->length) ? v->v.len : field->length));
            memcpy((f->buf + field->offset), v->v.s, (size_t)len);
        }
    }
}

bool file_get_record(VM *vm, int n, long record) {
    BasicFile *f = (&vm->files[(n - 1)]);
    if (((!f->open) || (f->mode != 0)))
        return false;
    if ((record < 1))
        record = f->record;
    if ((record < 1))
        record = 1;
    if ((vm->target->file_seek(vm->target->ctx, f->fp,
                               ((record - 1) * f->record_len), SEEK_SET) != 0))
        return false;
    size_t got = vm->target->file_read(vm->target->ctx, f->fp, f->buf,
                                       (size_t)f->record_len);
    if ((got < (size_t)f->record_len))
        memset((f->buf + got), 0, ((size_t)f->record_len - got));
    f->record = record;
    file_read_fields(vm, n);
    return true;
}

bool file_put_record(VM *vm, int n, long record) {
    BasicFile *f = (&vm->files[(n - 1)]);
    if (((!f->open) || (f->mode != 0)))
        return false;
    if ((record < 1))
        record = f->record;
    if ((record < 1))
        record = 1;
    file_write_fields(vm, n);
    if ((vm->target->file_seek(vm->target->ctx, f->fp,
                               ((record - 1) * f->record_len), SEEK_SET) != 0))
        return false;
    size_t put = vm->target->file_write(vm->target->ctx, f->fp, f->buf,
                                        (size_t)f->record_len);
    if ((put != (size_t)f->record_len))
        return false;
    f->record = record;
    return true;
}

void file_add_field(VM *vm, int n, const char *name, int offset, int len) {
    BasicFile *f = (&vm->files[(n - 1)]);
    if (((((!f->open) || (offset < 0)) || (len < 0)) ||
         ((offset + len) > f->record_len))) {
        vm_error(vm, ERR_FC);
        return;
    }
    if ((f->nfields >= BASIC_MAX_FIELDS))
        vm_error(vm, ERR_OM);
    BasicField *fd = (&f->fields[(f->nfields++)]);
    snprintf(fd->name, sizeof(fd->name), "%s", name);
    fd->offset = offset;
    fd->length = len;
}

BasicField *file_find_field(VM *vm, int n, const char *name) {
    BasicFile *f = (&vm->files[(n - 1)]);
    for (int i = 0; (i < f->nfields); (i++))
        if ((!strcmp(f->fields[i].name, name)))
            return (&f->fields[i]);
    return NULL;
}
