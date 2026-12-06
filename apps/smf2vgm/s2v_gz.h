// gzip で書く受け手（s2v_gz.c）
#ifndef S2V_GZ_H
#define S2V_GZ_H

#include "s2v.h"

typedef struct s2v_gz s2v_gz_t;
// out が NULL なら数えるだけ。level は tdefl の探す数（0 = 128）
s2v_gz_t *s2v_gz_begin(s2v_sink_t out, void *ctx, int level);
int s2v_gz_write(void *ctx, const uint8_t *p,
                 uint32_t n); // s2v_sink_t の形（ctx は s2v_gz_t）
int s2v_gz_end(s2v_gz_t *g,
               uint32_t *total); // 閉じて返す。total = 書いた gzip のバイト数

#endif
