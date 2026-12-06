// 圧縮の層の中だけで使う口（2026-11-17）
#ifndef SGNANO_ARC_INT_H
#define SGNANO_ARC_INT_H
#include "arc.h"
#include "7zTypes.h"
#include "LzmaEnc.h"

void *arc_alloc(const arc_env_t *env, size_t n);
void arc_free(const arc_env_t *env, void *p);
bool arc_tick(const arc_env_t *env, uint64_t in, uint64_t out);
long arc_read_full(arc_in_t in, void *dst, size_t n);

typedef struct {
    ISzAlloc vt;
    const arc_env_t *env;
    size_t used, peak;
} szalloc_t; // LZMA SDK の割り当て口（mem_limit を見る）
void arc_szalloc_init(szalloc_t *a, const arc_env_t *env);

size_t arc_lzma_enc_mem(int level, uint32_t dict, bool xz);
int arc_lzma_choose(
    int level, size_t lim, bool xz,
    uint32_t *dict); // 作業場に入る段（と辞書）。入らなければ -1
void arc_lzma_props(CLzmaEncProps *pr, int level, uint32_t dict);
int arc_lzma_raw_enc(const arc_env_t *env, int level, arc_in_t in,
                     arc_out_t out, uint8_t props[5], bool eos, uint64_t *in_n,
                     int (*props_cb)(void *u, const uint8_t props[5]),
                     void *pu); // props_cb: 中身より前に性質を書くとき
int arc_lzma_raw_dec(const arc_env_t *env, const uint8_t props[5],
                     uint64_t total, arc_in_t in, arc_out_t out,
                     uint32_t *crc_out);

// 読み手を n バイトに区切る（書庫の中の 1 項目の圧縮された中身など）
typedef struct {
    arc_ra_t ra;
    uint64_t off, left;
} arc_slice_t;
long arc_slice_read(void *u, void *dst, size_t n);
// 書き手に数える・CRC を重ねる
typedef struct {
    arc_out_t out;
    uint64_t n;
    uint32_t crc;
} arc_count_t;
int arc_count_write(void *u, const void *src, size_t n);
// 読み手に数える・CRC を重ねる
typedef struct {
    arc_in_t in;
    uint64_t n;
    uint32_t crc;
} arc_incount_t;
long arc_incount_read(void *u, void *dst, size_t n);
// xz の辞書を縮める読み手（arc_xz.c）。plan が作れなければ NULL
struct arc_xz_plan;
struct arc_xz_plan *arc_xz_plan_new(const arc_env_t *env, arc_ra_t ra);
void arc_xz_plan_free(struct arc_xz_plan *pl);
long arc_xz_plan_read(void *u, void *dst, size_t n);
// 日時（UTC の秒 <-> 年月日）
void arc_civil(uint32_t t, int *y, int *mo, int *d, int *h, int *mi, int *s);
uint32_t arc_mktime(int y, int mo, int d, int h, int mi, int s);
#endif
