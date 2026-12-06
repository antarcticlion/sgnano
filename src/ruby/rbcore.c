// mruby/c とコンパイラの中核（2026-10-11、SPEC_mruby.md）。本体とホスト試験で共通
#include "rbcore.h"
#include <stdio.h>
#include <string.h>
#include "mrubyc.h"
#include "mrc_common.h"
#include "mrc_ccontext.h"
#include "mrc_compile.h"
#include "mrc_dump.h"
#include "mrc_irep.h"
#include "mrc_diagnostic.h"

unsigned rb_core_symtab_bytes(void) {
    return mrbc_symbol_table_bytes();
}

void rb_core_init(void *heap, uint32_t heap_bytes, void *symtab) {
    mrbc_symbol_set_table(
        symtab); // 記号の表は呼び手の場所へ（PSRAM）。mrbc_init より先に
    mrbc_init(heap, heap_bytes);
}

bool rb_is_mrb(const uint8_t *p, uint32_t len) {
    return (((len >= 22u) && (!memcmp(p, "RITE0400", 8))));
}

// 診断の一覧から最初の誤りを「行:桁: 理由」で写す（無ければ警告でもよいので最初のもの）
static void first_error(const mrc_ccontext *c, char *err, unsigned errn) {
    if (((!err) || (!errn)))
        return;
    const mrc_diagnostic_list *d = c->diagnostic_list, *pick = NULL;
    for (; d; (d = d->next))
        if (((d->code == MRC_PARSER_ERROR) ||
             (d->code == MRC_GENERATOR_ERROR))) {
            pick = d;
            break;
        }
    if ((!pick))
        pick = c->diagnostic_list;
    if (pick)
        snprintf(err, errn, "%lu:%lu: %s", (unsigned long)pick->line,
                 (unsigned long)pick->column,
                 (pick->message ? pick->message : "?"));
    else
        snprintf(err, errn, "compile error");
}

uint8_t *rb_compile(const char *src, uint32_t len, uint32_t *mrb_len, char *err,
                    unsigned errn) {
    mrc_ccontext *c = mrc_ccontext_new(NULL);
    if ((!c)) {
        if (err)
            snprintf(err, errn, "out of memory (compiler)");
        return NULL;
    }
    c->quiet_errors = 1; // 誤りはこちらで出す
    const uint8_t *s = (const uint8_t *)src;
    mrc_irep *irep = mrc_load_string_cxt(c, (&s), len);
    uint8_t *bin = NULL;
    size_t n = 0;
    if ((!irep))
        first_error(c, err, errn);
    else {
        if (((mrc_dump_irep(c, irep, 0, (&bin), (&n)) != 0) || (!bin))) {
            if (err)
                snprintf(err, errn, "could not write the bytecode");
            bin = NULL;
        }
        mrc_irep_free(c, irep);
    }
    mrc_ccontext_free(c);
    if ((bin && mrb_len))
        *mrb_len = (uint32_t)n;
    return bin;
}

bool rb_load(const uint8_t *mrb, char *err, unsigned errn) {
    mrbc_tcb *t = mrbc_create_task(mrb, NULL);
    if ((!t)) {
        if (err)
            snprintf(err, errn,
                     "could not load the bytecode (bad file or out of memory)");
        return false;
    }
    return true;
}

void rb_free(void *p) {
    if (p)
        mrbc_raw_free(p);
}

bool rb_run_now(const uint8_t *mrb, char *err, unsigned errn) {
    mrbc_vm *vm = mrbc_vm_open(NULL);
    if ((!vm)) {
        if (err)
            snprintf(err, errn, "no VM");
        return false;
    }
    if ((mrbc_load_mrb(vm, mrb) != 0)) {
        if (err)
            snprintf(err, errn, "could not load");
        mrbc_vm_close(vm);
        return false;
    }
    mrbc_vm_begin(vm);
    mrbc_vm_run(vm);
    const bool raised = mrbc_israised(vm);
    if (raised) {
        mrbc_print_exception((&vm->exception));
        if (err)
            snprintf(err, errn, "an exception was raised");
    }
    mrbc_vm_end(vm);
    mrbc_vm_close(vm);
    return (!raised);
}

void rb_heap_stat(uint32_t *total, uint32_t *used, uint32_t *free_,
                  uint32_t *frags) {
    struct MRBC_ALLOC_STATISTICS st;
    mrbc_alloc_statistics((&st));
    if (total)
        *total = st.total;
    if (used)
        *used = st.used;
    if (free_)
        *free_ = st.free;
    if (frags)
        *frags = st.fragmentation;
}
