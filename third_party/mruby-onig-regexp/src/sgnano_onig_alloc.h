/* sgnano: declarations for Onigmo's allocator redirection (2026-10-28).
   The firmware has no working libc malloc (src/mem/vmem.c makes _sbrk fail
   on purpose), so mrbgem.rake compiles Onigmo with malloc / realloc /
   calloc / free defined to these functions, which use mruby's allocator
   (the PSRAM TLSF heap).  This header is force-included into every Onigmo
   source; the definitions are in sgnano_onig_alloc.c. */
#ifndef SGNANO_ONIG_ALLOC_H
#define SGNANO_ONIG_ALLOC_H

#include <stddef.h>

void *sgnano_onig_malloc(size_t n);
void *sgnano_onig_realloc(void *p, size_t n);
void *sgnano_onig_calloc(size_t n, size_t size);
void  sgnano_onig_free(void *p);

#endif
