// 既定の malloc / free。ホストと、libc のある環境だけ。
#include "sgime_internal.h"

#if SGIME_HAVE_MALLOC
#include <stdlib.h>

static void *def_alloc(void *ctx, size_t size) {
    (void)ctx;
    return malloc(size);
}

static void def_free(void *ctx, void *ptr) {
    (void)ctx;
    free(ptr);
}

bool sgime_default_allocator(sgime_alloc_t *a) {
    a->alloc = def_alloc;
    a->free = def_free;
    a->ctx = NULL;
    return true;
}
#else
bool sgime_default_allocator(sgime_alloc_t *a) {
    (void)a;
    return false;
}
#endif
