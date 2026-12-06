// smf2vgm の引数（s2v_args.c）
#ifndef S2V_ARGS_H
#define S2V_ARGS_H

#include "s2v.h"

typedef struct {
    s2v_opts_t o;
    const char *in,
        *out; // out が NULL なら呼び手が決める（実機は入力と同じ名前の .vgz）
    int level;
    bool help;
} s2v_args_t;

const char *s2v_usage(void);
int s2v_parse_args(int argc, char **argv, s2v_args_t *a, char *err,
                   size_t n); // 0 = よい（init + parse_more）
void s2v_args_init(s2v_args_t *a);
int s2v_parse_more(int argc, char **argv, int first, bool files, s2v_args_t *a,
                   char *err, size_t n);
bool s2v_out_is_gz(const char *path);

#endif
