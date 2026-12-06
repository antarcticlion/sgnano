/*
 * serialize.c - .sgb bytecode container and raw code serialization
 *
 * The first 32 bytes are the container header.  Bytes 0..7 are the ASCII
 * signature "SGBxxyyy", where xx/yyy are the language major/minor revision.
 * The remaining header fields are little-endian.
 */
#include "sgbasic/compiler.h"
#include "sgbasic/version.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    SgTarget *t;
    SgFile *f;
    uint32_t count;
} Writer;

typedef struct {
    SgTarget *t;
    SgFile *f;
    uint32_t left;
    bool ok;
} Reader;

static void w8(Writer *w, uint8_t v) {
    w->t->file_putc(w->t->ctx, w->f, v);
    w->count++;
}

static void w16(Writer *w, uint16_t v) {
    w8(w, (uint8_t)(v & 0xFF));
    w8(w, (uint8_t)(v >> 8));
}

static void w32(Writer *w, uint32_t v) {
    w8(w, (uint8_t)(v & 0xFF));
    w8(w, (uint8_t)((v >> 8) & 0xFF));
    w8(w, (uint8_t)((v >> 16) & 0xFF));
    w8(w, (uint8_t)(v >> 24));
}

static void w64(Writer *w, uint64_t v) {
    for (int i = 0; (i < 8); (i++))
        w8(w, (uint8_t)(v >> (i * 8)));
}

static void wmem(Writer *w, const void *p, size_t n) {
    w->t->file_write(w->t->ctx, w->f, p, n);
    w->count += (uint32_t)n;
}

static void wname(Writer *w, const char *s, size_t cap) {
    char buf[64];
    memset(buf, 0, sizeof(buf));
    snprintf(buf, sizeof(buf), "%s", s);
    wmem(w, buf, cap);
}

static uint8_t r8(Reader *r) {
    if ((r->left == 0)) {
        r->ok = false;
        return 0;
    }
    int c = r->t->file_getc(r->t->ctx, r->f);
    if ((c < 0)) {
        r->ok = false;
        return 0;
    }
    r->left--;
    return (uint8_t)c;
}

static uint16_t r16(Reader *r) {
    uint16_t a = r8(r);
    return (uint16_t)(a | ((uint16_t)r8(r) << 8));
}

static uint32_t r32(Reader *r) {
    uint32_t a = r8(r);
    a |= (((uint32_t)r8(r) << 8));
    a |= (((uint32_t)r8(r) << 16));
    a |= (((uint32_t)r8(r) << 24));
    return a;
}

static uint64_t r64(Reader *r) {
    uint64_t v = 0;
    for (int i = 0; (i < 8); (i++))
        v |= (((uint64_t)r8(r) << (i * 8)));
    return v;
}

static void rmem(Reader *r, void *p, size_t n) {
    if (((r->left < n) || (r->t->file_read(r->t->ctx, r->f, p, n) != n))) {
        r->ok = false;
        memset(p, 0, n);
        return;
    }
    r->left -= (uint32_t)n;
}

static void rname(Reader *r, char *s, size_t cap) {
    char buf[64];
    memset(buf, 0, sizeof(buf));
    rmem(r, buf, cap);
    buf[(cap - 1)] = 0;
    snprintf(s, cap, "%.*s", (int)(cap - 1), buf);
}

static void write_instr(Writer *w, const Instr *in) {
    w16(w, in->op);
    w16(w, in->line);
    w32(w, (uint32_t)in->dst);
    w32(w, (uint32_t)in->a);
    w32(w, (uint32_t)in->b);
    w32(w, (uint32_t)in->imm);
}

static void read_instr(Reader *r, Instr *in) {
    in->op = r16(r);
    in->line = r16(r);
    in->dst = (int32_t)r32(r);
    in->a = (int32_t)r32(r);
    in->b = (int32_t)r32(r);
    in->imm = (int32_t)r32(r);
}

static void write_value(Writer *w, const Value *v) {
    w32(w, (uint32_t)v->type);
    uint64_t bits;
    memcpy((&bits), (&v->num), sizeof(bits));
    w64(w, bits);
    w32(w, (uint32_t)v->len);
    w32(w, (uint32_t)v->obj);
    char buf[BASIC_MAX_STR +
             1]; /* the file keeps the old fixed 256-byte field */
    memset(buf, 0, sizeof(buf));
    if ((((v->type == VT_STRING) && v->s) && (v->len > 0)))
        memcpy(buf, v->s,
               (size_t)((v->len > BASIC_MAX_STR) ? BASIC_MAX_STR : v->len));
    wmem(w, buf, (BASIC_MAX_STR + 1));
}

static void read_value(Reader *r, Value *v) {
    memset(v, 0, sizeof(*v));
    v->type = (VarType)r32(r);
    uint64_t bits = r64(r);
    memcpy((&v->num), (&bits), sizeof(bits));
    v->len = (int)r32(r);
    v->obj = (int32_t)r32(r);
    if (((v->len < 0) || (v->len > BASIC_MAX_STR)))
        r->ok = false;
    char buf[BASIC_MAX_STR + 1];
    rmem(r, buf, (BASIC_MAX_STR + 1));
    buf[BASIC_MAX_STR] = 0;
    v->s = sg_empty_str;
    if ((((v->type == VT_STRING) && (v->len > 0)) && r->ok)) {
        Value t = value_str(buf, v->len);
        v->s = t.s;
        v->len = t.len;
        sg_str_pin(v->s); /* a constant of loaded code */
    }
}

static void put16le(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)(v >> 8);
}

static void put32le(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)(v >> 24);
}

static uint16_t get16le(const unsigned char *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get32le(const unsigned char *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

static void make_magic(char out[8]) {
    const char *v = SG_BASIC_VERSION;
    out[0] = 'S';
    out[1] = 'G';
    out[2] = 'B';
    out[3] = v[0];
    out[4] = v[1];
    out[5] = v[3];
    out[6] = v[4];
    out[7] = v[5];
}

bool code_write_file(const Code *code, SgTarget *target, const char *path,
                     char *err, size_t errcap) {
    SgFile *f = target->file_open(target->ctx, path, "wb");
    if ((!f)) {
        snprintf(err, errcap, "cannot create %s", path);
        return false;
    }
    unsigned char zero[32] = {0};
    target->file_write(target->ctx, f, zero, sizeof(zero));

    Writer w = {target, f, 0};
    w32((&w), (uint32_t)code->nins);
    for (int i = 0; (i < code->nins); (i++))
        write_instr((&w), (&code->ins[i]));
    w32((&w), (uint32_t)code->nconsts);
    for (int i = 0; (i < code->nconsts); (i++))
        write_value((&w), (&code->consts[i]));
    w32((&w), (uint32_t)code->nsyms);
    for (int i = 0; (i < code->nsyms); (i++)) {
        wname((&w), code->syms[i].name, (BASIC_MAX_NAME + 1));
        w16((&w), (uint16_t)code->syms[i].explicit_type);
        w16((&w), (uint16_t)code->syms[i].type_id);
        w8((&w), (code->syms[i].is_array ? 1 : 0));
    }
    w32((&w), (uint32_t)code->ntypes);
    for (int i = 0; (i < code->ntypes); (i++)) {
        TypeDef *t = (&code->types[i]);
        wname((&w), t->name, (BASIC_MAX_NAME + 1));
        w8((&w), (t->is_class ? 1 : 0));
        w32((&w), (uint32_t)t->nfields);
        for (int j = 0; (j < t->nfields); (j++)) {
            wname((&w), t->fields[j].name, (BASIC_MAX_NAME + 1));
            w32((&w), (uint32_t)t->fields[j].type);
            w32((&w), (uint32_t)t->fields[j].type_id);
        }
        w32((&w), (uint32_t)t->nmethods);
        for (int j = 0; (j < t->nmethods); (j++)) {
            wname((&w), t->methods[j].name, (BASIC_MAX_NAME + 1));
            w32((&w), (uint32_t)t->methods[j].proc);
        }
        w32((&w), (uint32_t)t->init_proc);
    }
    w32((&w), (uint32_t)code->nprocs);
    for (int i = 0; (i < code->nprocs); (i++)) {
        ProcDef *p = (&code->procs[i]);
        wname((&w), p->name, (BASIC_MAX_NAME + 1));
        w8((&w), (p->is_function ? 1 : 0));
        w32((&w), (uint32_t)p->owner_type);
        w32((&w), (uint32_t)p->me_sym);
        w32((&w), (uint32_t)p->nparams);
        for (int j = 0; (j < p->nparams); (j++)) {
            w32((&w), (uint32_t)p->params[j].sym);
            w8((&w), (p->params[j].byref ? 1 : 0));
        }
        w32((&w), (uint32_t)p->ret_type);
        w32((&w), (uint32_t)p->ret_type_id);
        w32((&w), (uint32_t)p->max_regs);
        w32((&w), (uint32_t)p->ncode);
        for (int j = 0; (j < p->ncode); (j++))
            write_instr((&w), (&p->code[j]));
    }
    w32((&w), (uint32_t)code->ncallargs);
    for (int i = 0; (i < code->ncallargs); (i++)) {
        w32((&w), (uint32_t)code->callargs[i].kind);
        w32((&w), (uint32_t)code->callargs[i].reg);
        w32((&w), (uint32_t)code->callargs[i].lv);
    }
    w32((&w), (uint32_t)code->ncallspecs);
    for (int i = 0; (i < code->ncallspecs); (i++)) {
        const CallSpec *c = (&code->callspecs[i]);
        w32((&w), (uint32_t)c->nargs);
        w32((&w), (uint32_t)c->arg_start);
        w32((&w), (uint32_t)c->obj_reg);
        w32((&w), (uint32_t)c->name_const);
        w32((&w), (uint32_t)c->proc);
    }
    w32((&w), (uint32_t)code->nfns);
    for (int i = 0; (i < code->nfns); (i++)) {
        wname((&w), code->fns[i].name, (BASIC_MAX_NAME + 1));
        w32((&w), (uint32_t)code->fns[i].param_sym);
        w32((&w), (uint32_t)code->fns[i].ncode);
        w32((&w), (uint32_t)code->fns[i].max_regs);
        for (int j = 0; (j < code->fns[i].ncode); (j++))
            write_instr((&w), (&code->fns[i].code[j]));
    }
    w32((&w), (uint32_t)code->max_regs);
    w32((&w), (uint32_t)code->nlines);
    for (int i = 0; (i < code->nlines); (i++)) {
        w16((&w), code->lines[i].source);
        w16((&w), code->lines[i].internal);
        w32((&w), (uint32_t)code->lines[i].pc);
    }
    w32((&w), (uint32_t)code->ndata);
    for (int i = 0; (i < code->ndata); (i++)) {
        wmem((&w), code->data[i].text, (BASIC_MAX_STR + 1));
        w8((&w), (code->data[i].quoted ? 1 : 0));
        w16((&w), code->data[i].line);
    }
    w32((&w), (uint32_t)code->nlvalues);
    for (int i = 0; (i < code->nlvalues); (i++)) {
        w32((&w), (uint32_t)code->lvalues[i].sym);
        w32((&w), (uint32_t)code->lvalues[i].nidx);
        w32((&w), (uint32_t)code->lvalues[i].idxbase);
        w32((&w), (uint32_t)code->lvalues[i].obj_reg);
        w32((&w), (uint32_t)code->lvalues[i].field_const);
    }
    w32((&w), (uint32_t)code->ninputs);
    for (int i = 0; (i < code->ninputs); (i++)) {
        w32((&w), (uint32_t)code->inputs[i].prompt_const);
        w32((&w), (uint32_t)code->inputs[i].file_reg);
        w32((&w), (uint32_t)code->inputs[i].lv_start);
        w32((&w), (uint32_t)code->inputs[i].nlv);
    }
    w32((&w), (uint32_t)code->ntargets);
    for (int i = 0; (i < code->ntargets); (i++)) {
        w32((&w), (uint32_t)code->targets[i].n);
        for (int j = 0; (j < code->targets[i].n); (j++))
            w32((&w), (uint32_t)code->targets[i].pc[j]);
    }
    w32((&w), (uint32_t)code->entry);
    wmem((&w), code->title, (BASIC_MAX_STR + 1));

    long end = target->file_tell(target->ctx, f);
    uint32_t payload = w.count;
    unsigned char hdr[32];
    memset(hdr, 0, sizeof(hdr));
    char magic[8];
    make_magic(magic);
    memcpy(hdr, magic, 8);
    put16le((hdr + 8), BASIC_HEADER_SIZE);
    put16le((hdr + 10), BASIC_BC_VERSION);
    put32le((hdr + 12), 0);
    put32le((hdr + 16), payload);
    put32le((hdr + 20), (uint32_t)code->nins);
    put32le((hdr + 24), (uint32_t)code->nconsts);
    put32le((hdr + 28), (uint32_t)code->nsyms);
    target->file_seek(target->ctx, f, 0, SEEK_SET);
    target->file_write(target->ctx, f, hdr, sizeof(hdr));
    target->file_seek(target->ctx, f, end, SEEK_SET);
    bool ok = true;
    if ((target->file_close(target->ctx, f) != 0))
        ok = false;
    if ((!ok))
        snprintf(err, errcap, "write failed");
    return ok;
}

bool code_file_magic(SgTarget *target, const char *path) {
    SgFile *f = target->file_open(target->ctx, path, "rb");
    if ((!f))
        return false;
    unsigned char b[8];
    bool ok =
        (((((target->file_read(target->ctx, f, b, 8) == 8) && (b[0] == 'S')) &&
           (b[1] == 'G')) &&
          (b[2] == 'B')));
    target->file_close(target->ctx, f);
    return ok;
}

Code *code_read_file(SgTarget *target, const char *path, char *err,
                     size_t errcap) {
    SgFile *f = target->file_open(target->ctx, path, "rb");
    if ((!f)) {
        snprintf(err, errcap, "cannot open %s", path);
        return NULL;
    }
    unsigned char hdr[32];
    if ((target->file_read(target->ctx, f, hdr, sizeof(hdr)) != sizeof(hdr))) {
        snprintf(err, errcap, "short bytecode header");
        target->file_close(target->ctx, f);
        return NULL;
    }
    char magic[8];
    make_magic(magic);
    if ((memcmp(hdr, magic, 8) != 0)) {
        snprintf(err, errcap, "bytecode revision mismatch");
        target->file_close(target->ctx, f);
        return NULL;
    }
    uint16_t hsize, fmt;
    hsize = get16le((hdr + 8));
    fmt = get16le((hdr + 10));
    uint32_t payload = get32le((hdr + 16));
    if (((hsize != BASIC_HEADER_SIZE) || (fmt != BASIC_BC_VERSION))) {
        snprintf(err, errcap, "unsupported bytecode format");
        target->file_close(target->ctx, f);
        return NULL;
    }
    Reader r = {target, f, payload, true};
    Code *code = sg_code_new();
    if ((!code)) {
        target->file_close(target->ctx, f);
        snprintf(err, errcap, "out of memory");
        return NULL;
    }
    uint32_t nins = r32((&r));
    if (((!r.ok) || (nins > 10000000u))) {
        snprintf(err, errcap, "bad instruction count");
        goto fail;
    }
    code->ins = calloc((nins ? nins : 1), sizeof(Instr));
    if ((!code->ins))
        goto oom;
    code->nins = (int)nins;
    for (uint32_t i = 0; (i < nins); (i++))
        read_instr((&r), (&code->ins[i]));
    uint32_t nconsts = r32((&r));
    if (((!r.ok) || (nconsts > 1000000u)))
        goto bad;
    code->consts = calloc((nconsts ? nconsts : 1), sizeof(Value));
    if ((!code->consts))
        goto oom;
    code->nconsts = (int)nconsts;
    for (uint32_t i = 0; (i < nconsts); (i++))
        read_value((&r), (&code->consts[i]));
    uint32_t nsyms = r32((&r));
    if (((!r.ok) || (nsyms > 1000000u)))
        goto bad;
    code->syms = calloc((nsyms ? nsyms : 1), sizeof(Sym));
    if ((!code->syms))
        goto oom;
    code->nsyms = (int)nsyms;
    for (uint32_t i = 0; (i < nsyms); (i++)) {
        rname((&r), code->syms[i].name, (BASIC_MAX_NAME + 1));
        code->syms[i].explicit_type = (int16_t)r16((&r));
        code->syms[i].type_id = (int16_t)r16((&r));
        code->syms[i].is_array = ((r8((&r)) != 0));
    }
    uint32_t ntypes = r32((&r));
    if (((!r.ok) || (ntypes > 100000u)))
        goto bad;
    code->types = calloc((ntypes ? ntypes : 1), sizeof(TypeDef));
    if ((!code->types))
        goto oom;
    code->ntypes = (int)ntypes;
    for (uint32_t i = 0; (i < ntypes); (i++)) {
        TypeDef *t = (&code->types[i]);
        rname((&r), t->name, (BASIC_MAX_NAME + 1));
        t->is_class = ((r8((&r)) != 0));
        uint32_t nf = r32((&r));
        if (((!r.ok) || (nf > 100000u)))
            goto bad;
        t->nfields = (int)nf;
        t->fields = calloc((nf ? nf : 1), sizeof(FieldDef));
        if ((!t->fields))
            goto oom;
        for (uint32_t j = 0; (j < nf); (j++)) {
            rname((&r), t->fields[j].name, (BASIC_MAX_NAME + 1));
            t->fields[j].type = (VarType)r32(&r);
            t->fields[j].type_id = (int)r32((&r));
        }
        uint32_t nm = r32((&r));
        if (((!r.ok) || (nm > 100000u)))
            goto bad;
        t->nmethods = (int)nm;
        t->methods = calloc((nm ? nm : 1), sizeof(MethodDef));
        if ((!t->methods))
            goto oom;
        for (uint32_t j = 0; (j < nm); (j++)) {
            rname((&r), t->methods[j].name, (BASIC_MAX_NAME + 1));
            t->methods[j].proc = (int)r32((&r));
        }
        t->init_proc = (int)r32((&r));
    }
    uint32_t nprocs = r32((&r));
    if (((!r.ok) || (nprocs > 100000u)))
        goto bad;
    code->procs = calloc((nprocs ? nprocs : 1), sizeof(ProcDef));
    if ((!code->procs))
        goto oom;
    code->nprocs = (int)nprocs;
    for (uint32_t i = 0; (i < nprocs); (i++)) {
        ProcDef *p = (&code->procs[i]);
        rname((&r), p->name, (BASIC_MAX_NAME + 1));
        p->is_function = ((r8((&r)) != 0));
        p->owner_type = (int)r32((&r));
        p->me_sym = (int)r32((&r));
        uint32_t np = r32((&r));
        if (((!r.ok) || (np > 8u)))
            goto bad;
        p->nparams = (int)np;
        for (uint32_t j = 0; (j < np); (j++)) {
            p->params[j].sym = (int)r32((&r));
            p->params[j].byref = ((r8((&r)) != 0));
        }
        p->ret_type = (VarType)r32(&r);
        p->ret_type_id = (int)r32((&r));
        p->max_regs = (int)r32((&r));
        uint32_t ncode = r32((&r));
        if (((!r.ok) || (ncode > 1000000u)))
            goto bad;
        p->ncode = (int)ncode;
        p->code = calloc((ncode ? ncode : 1), sizeof(Instr));
        if ((!p->code))
            goto oom;
        for (uint32_t j = 0; (j < ncode); (j++))
            read_instr((&r), (&p->code[j]));
    }
    uint32_t nca = r32((&r));
    if (((!r.ok) || (nca > 1000000u)))
        goto bad;
    code->callargs = calloc((nca ? nca : 1), sizeof(CallArg));
    if ((!code->callargs))
        goto oom;
    code->ncallargs = (int)nca;
    for (uint32_t i = 0; (i < nca); (i++)) {
        code->callargs[i].kind = (int)r32((&r));
        code->callargs[i].reg = (int)r32((&r));
        code->callargs[i].lv = (int)r32((&r));
    }
    uint32_t ncs = r32((&r));
    if (((!r.ok) || (ncs > 1000000u)))
        goto bad;
    code->callspecs = calloc((ncs ? ncs : 1), sizeof(CallSpec));
    if ((!code->callspecs))
        goto oom;
    code->ncallspecs = (int)ncs;
    for (uint32_t i = 0; (i < ncs); (i++)) {
        code->callspecs[i].nargs = (int)r32((&r));
        code->callspecs[i].arg_start = (int)r32((&r));
        code->callspecs[i].obj_reg = (int)r32((&r));
        code->callspecs[i].name_const = (int)r32((&r));
        code->callspecs[i].proc = (int)r32((&r));
    }
    uint32_t nfns = r32((&r));
    if (((!r.ok) || (nfns > 100000u)))
        goto bad;
    code->fns = calloc((nfns ? nfns : 1), sizeof(FnDef));
    if ((!code->fns))
        goto oom;
    code->nfns = (int)nfns;
    for (uint32_t i = 0; (i < nfns); (i++)) {
        rname((&r), code->fns[i].name, (BASIC_MAX_NAME + 1));
        code->fns[i].param_sym = (int)r32((&r));
        uint32_t ncode = r32((&r));
        code->fns[i].max_regs = (int)r32((&r));
        if (((!r.ok) || (ncode > 1000000u)))
            goto bad;
        code->fns[i].code = calloc((ncode ? ncode : 1), sizeof(Instr));
        if ((!code->fns[i].code))
            goto oom;
        code->fns[i].ncode = (int)ncode;
        for (uint32_t j = 0; (j < ncode); (j++))
            read_instr((&r), (&code->fns[i].code[j]));
    }
    code->max_regs = (int)r32((&r));
    uint32_t nlines = r32((&r));
    if (((!r.ok) || (nlines > 1000000u)))
        goto bad;
    code->lines = calloc((nlines ? nlines : 1), sizeof(LineMap));
    if ((!code->lines))
        goto oom;
    code->nlines = (int)nlines;
    for (uint32_t i = 0; (i < nlines); (i++)) {
        code->lines[i].source = r16((&r));
        code->lines[i].internal = r16((&r));
        code->lines[i].pc = (int32_t)r32((&r));
    }
    uint32_t ndata = r32((&r));
    if (((!r.ok) || (ndata > 1000000u)))
        goto bad;
    code->data = calloc((ndata ? ndata : 1), sizeof(DataEntry));
    if ((!code->data))
        goto oom;
    code->ndata = (int)ndata;
    for (uint32_t i = 0; (i < ndata); (i++)) {
        rmem((&r), code->data[i].text, (BASIC_MAX_STR + 1));
        code->data[i].text[BASIC_MAX_STR] = 0;
        code->data[i].quoted = ((r8((&r)) != 0));
        code->data[i].line = r16((&r));
    }
    uint32_t nlv = r32((&r));
    if (((!r.ok) || (nlv > 1000000u)))
        goto bad;
    code->lvalues = calloc((nlv ? nlv : 1), sizeof(LValue));
    if ((!code->lvalues))
        goto oom;
    code->nlvalues = (int)nlv;
    for (uint32_t i = 0; (i < nlv); (i++)) {
        code->lvalues[i].sym = (int32_t)r32((&r));
        code->lvalues[i].nidx = (int32_t)r32((&r));
        code->lvalues[i].idxbase = (int32_t)r32((&r));
        code->lvalues[i].obj_reg = (int32_t)r32((&r));
        code->lvalues[i].field_const = (int32_t)r32((&r));
    }
    uint32_t ninp = r32((&r));
    if (((!r.ok) || (ninp > 1000000u)))
        goto bad;
    code->inputs = calloc((ninp ? ninp : 1), sizeof(InputSpec));
    if ((!code->inputs))
        goto oom;
    code->ninputs = (int)ninp;
    for (uint32_t i = 0; (i < ninp); (i++)) {
        code->inputs[i].prompt_const = (int32_t)r32((&r));
        code->inputs[i].file_reg = (int32_t)r32((&r));
        code->inputs[i].lv_start = (int32_t)r32((&r));
        code->inputs[i].nlv = (int32_t)r32((&r));
    }
    uint32_t nt = r32((&r));
    if (((!r.ok) || (nt > 1000000u)))
        goto bad;
    code->targets = calloc((nt ? nt : 1), sizeof(TargetList));
    if ((!code->targets))
        goto oom;
    code->ntargets = (int)nt;
    for (uint32_t i = 0; (i < nt); (i++)) {
        uint32_t n = r32((&r));
        if (((!r.ok) || (n > 1000000u)))
            goto bad;
        code->targets[i].n = (int)n;
        code->targets[i].pc = calloc((n ? n : 1), sizeof(int32_t));
        if ((!code->targets[i].pc))
            goto oom;
        for (uint32_t j = 0; (j < n); (j++))
            code->targets[i].pc[j] = (int32_t)r32((&r));
    }
    code->entry = (int32_t)r32((&r));
    rmem((&r), code->title, (BASIC_MAX_STR + 1));
    code->title[BASIC_MAX_STR] = 0;
    if (((!r.ok) || (r.left != 0)))
        goto bad;
    target->file_close(target->ctx, f);
    return code;

oom:
    snprintf(err, errcap, "out of memory");
    goto fail;
bad:
    snprintf(err, errcap, "corrupt bytecode");
fail:
    target->file_close(target->ctx, f);
    sg_code_free(code);
    return NULL;
}
