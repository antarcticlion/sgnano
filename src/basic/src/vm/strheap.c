/*
 * strheap.c - the string heap (sgnano, 2026-11-01)
 *
 * Values used to carry a 256-byte inline string buffer, so every copy of a
 * number moved ~280 bytes (and arrays used 280 bytes per element).  Strings
 * now live here: each is a separately allocated, immutable, NUL-terminated
 * block shared by every Value that refers to it.  The collector runs only at
 * instruction boundaries of exec_loop (no C code holds a string then): it
 * marks the strings reachable from the VM's roots and frees the rest.
 * Compiled constants are pinned and never freed until shutdown.
 */
#include "sgbasic/vm.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

typedef struct SgStr {
    struct SgStr *next; /* live list, or the free list of its class */
    unsigned char mark, pin, cls;
    char s[];
} SgStr;

const char sg_empty_str[1] = "";

#define HDR(p) ((SgStr *)(void *)((char *)(p) - offsetof(SgStr, s)))

/* Blocks come from 4 KB pages in a few size classes with free lists: the
 * general heap searches first-fit from the start, and with up to 64 KB of
 * strings waiting for the collector each allocation got slower (mandel.bas,
 * one MID$ per character, went 1.9 -> 2.7 s on the device). */
static const unsigned short cls_size[] = {16, 32, 64, 128, 272};
#define NCLS 5
#define PAGE 4096u
typedef struct Page {
    struct Page *next;
} Page;
typedef struct {
    SgStr *head;
    Page *pages;
    SgStr *free_list[NCLS];
} StrHeap;

#ifdef SGB_MULTI_INST
static StrHeap str_heaps[SGB_MAX_INST];
static size_t str_since_gc_slots[SGB_MAX_INST];
static inline StrHeap *cur_sh(void) {
    return (&str_heaps[sgb_slot()]);
}
size_t *sgb_str_since_gc_ptr(void) {
    return (&str_since_gc_slots[sgb_slot()]);
}
#else
size_t sg_str_since_gc;
static StrHeap str_heap_one;
static inline StrHeap *cur_sh(void) {
    return (&str_heap_one);
}
#endif

static int cls_of(size_t bytes) {
    for (int c = 0; (c < NCLS); (c++))
        if ((bytes <= cls_size[c]))
            return c;
    return -1;
}

static bool refill(StrHeap *sh, int c) {
    Page *pg = malloc(PAGE);
    if ((!pg))
        return false;
    pg->next = sh->pages;
    sh->pages = pg;
    size_t sz = cls_size[c];
    char *p = (((char *)pg + ((sizeof(Page) + 7u) & (~7u))));
    const char *end = (((char *)pg + PAGE));
    for (; ((p + sz) <= end); (p += sz)) {
        SgStr *h = (SgStr *)(void *)p;
        h->cls = (unsigned char)c;
        h->next = sh->free_list[c];
        sh->free_list[c] = h;
    }
    return true;
}

char *sg_str_new(int len) {
    if ((len < 0))
        len = 0;
    size_t bytes = (((sizeof(SgStr) + (size_t)len) + 1u));
    int c = cls_of(bytes);
    StrHeap *sh = cur_sh();
    if (((c < 0) || ((!sh->free_list[c]) && (!refill(sh, c)))))
        return NULL;
    SgStr *h = sh->free_list[c];
    sh->free_list[c] = h->next;
    h->next = sh->head;
    h->mark = ((h->pin = 0));
    h->s[0] = 0;
    sh->head = h;
    sg_str_since_gc += cls_size[c];
    return h->s;
}

void sg_str_pin(const char *s) {
    if ((s && (s != sg_empty_str)))
        HDR(s)->pin = 1;
}

static void mark_s(const char *s) {
    if ((s && (s != sg_empty_str)))
        HDR(s)->mark = 1;
}

static void mark_v(const Value *v) {
    if ((v->type ==
         VT_STRING)) /* other types may keep a stale pointer; never touch it */
        mark_s(v->s);
}

static void mark_n(const Value *v, size_t n) {
    for (size_t i = 0; (i < n); (i++))
        mark_v((&v[i]));
}

void sg_str_gc(VM *vm) {
    sg_str_since_gc = 0;
    mark_v((&vm->arg_tmp));
    if (vm->regs)
        mark_n(vm->regs, (size_t)vm->reg_cap);
    for (int i = 0; (i < vm->nvars); (i++))
        mark_v((&vm->vars[i].v));
    for (int i = 0; (i < vm->narrays); (i++))
        if (vm->arrays[i].v)
            mark_n(vm->arrays[i].v, (size_t)vm->arrays[i].total);
    for (int i = 0; (i < vm->sp); (i++)) {
        mark_v((&vm->frames[i].limit));
        mark_v((&vm->frames[i].step));
    }
    for (int i = 0; (i < vm->nctx); (i++)) {
        const ExecCtx *c = (&vm->ctx[i]);
        mark_v((&c->old_param));
        mark_n(c->param_old, 8);
        mark_v((&c->me_old));
        mark_v((&c->ret_value));
    }
    for (int i = 0; (i < vm->nobjs); (i++)) {
        const SgObject *o = vm->objects[i];
        if ((o && o->fields))
            mark_n(o->fields, (size_t)o->nfields);
    }
    for (int i = 0; (i < vm->nowned);
         (i++)) { /* constants are pinned too; marking is cheap insurance */
        const Code *c = vm->owned[i];
        if ((c && c->consts))
            mark_n(c->consts, (size_t)c->nconsts);
    }
    StrHeap *sh = cur_sh();
    SgStr **pp = (&sh->head);
    while ((*pp)) {
        SgStr *h = (*pp);
        if ((h->mark || h->pin)) {
            h->mark = 0;
            pp = (&h->next);
        } else {
            *pp = h->next;
            h->next = sh->free_list[h->cls];
            sh->free_list[h->cls] = h;
        }
    }
}

/* The firmware runs SG BASIC again and again in one image with a fresh heap
 * each time: forget (do not free) the pages of the last run.  Without this
 * the next run's GC walked the old list and took a HardFault (sgnano,
 * 2026-11-01: mode3.bas then mode4.bas). */
void sg_str_forget(void) {
    StrHeap *sh = cur_sh();
    sh->pages = NULL;
    sh->head = NULL;
    for (int c = 0; (c < NCLS); (c++))
        sh->free_list[c] = NULL;
    sg_str_since_gc = 0;
}

void sg_str_free_all(void) {
    StrHeap *sh = cur_sh();
    while (sh->pages) {
        Page *pg = sh->pages;
        sh->pages = pg->next;
        free(pg);
    }
    sh->head = NULL;
    for (int c = 0; (c < NCLS); (c++))
        sh->free_list[c] = NULL;
    sg_str_since_gc = 0;
}
