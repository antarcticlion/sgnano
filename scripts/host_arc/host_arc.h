#include <stdio.h>
#include "archive/arc.h"
arc_env_t host_env(size_t lim);
size_t    host_peak(void);
arc_in_t  host_in(FILE *f);
arc_out_t host_out(FILE *f);
arc_ra_t  host_ra(FILE *f);
int       host_patch(void *u, uint64_t off, const void *s, size_t n);
