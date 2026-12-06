/* sgnano: Onigmo's allocation through mruby's allocator (2026-10-28).
   Onigmo normally calls libc malloc, but the firmware makes _sbrk fail
   (src/mem/vmem.c), so malloc would always return NULL there.  The gem's
   mrbgem.rake renames Onigmo's malloc / realloc / calloc / free to these
   functions at compile time; they use mrb_basic_alloc_func, i.e. the same
   PSRAM TLSF heap as mruby (src/ruby/mrb/rbcore_mrb.c on the device, and
   mruby's default allocator in the host tests). */
#include <string.h>
#include <mruby.h>
#include "sgnano_onig_alloc.h"

void *sgnano_onig_malloc(size_t n) {
    if (n == 0) n = 1;                  /* Onigmo must not see NULL for malloc(0) */
    return mrb_basic_alloc_func(NULL, n);
}

void *sgnano_onig_realloc(void *p, size_t n) {
    if (n == 0) n = 1;
    return mrb_basic_alloc_func(p, n);
}

void *sgnano_onig_calloc(size_t n, size_t size) {
    if (size != 0 && n > (size_t)-1 / size) return NULL;
    size_t bytes = n * size;
    if (bytes == 0) bytes = 1;
    void *p = mrb_basic_alloc_func(NULL, bytes);
    if (p) memset(p, 0, bytes);
    return p;
}

void sgnano_onig_free(void *p) {
    if (p) mrb_basic_alloc_func(p, 0);
}
