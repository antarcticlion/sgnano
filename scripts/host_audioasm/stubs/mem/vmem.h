#ifndef SGNANO_HOST_AUDIOASM_MEM_VMEM_H
#define SGNANO_HOST_AUDIOASM_MEM_VMEM_H
#include <stdbool.h>
#include <stddef.h>
typedef enum { VMEM_FIXED = 0, VMEM_PLANE, VMEM_PLANE_HIGH } vmem_life_t;
void *vmem_alloc(size_t bytes, size_t align, vmem_life_t life, const char *name);
bool vmem_free(void *p);
#endif
