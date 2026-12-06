// ホスト試験の代わり: PSRAM の確保は malloc
#pragma once
#include <stddef.h>
#include <stdlib.h>
typedef enum { VMEM_PLANE, VMEM_PLANE_HIGH, VMEM_HEAP_LOW = VMEM_PLANE, VMEM_HEAP_HIGH = VMEM_PLANE_HIGH } vmem_life_t;
static inline void *pmem_alloc(size_t n, size_t a, vmem_life_t l, const char *nm) { (void)a; (void)l; (void)nm; return malloc(n); }
static inline void pmem_free(void *p) { free(p); }
