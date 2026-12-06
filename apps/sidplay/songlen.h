// 曲の長さの表（HVSC の Songlengths.md5、SPEC_sidplay.md §11 の P8。2026-11-22）。
// 新しい形の表は、SID のファイル全体の MD5（小文字の 16 進 32 桁）をキーに、曲ごとの長さを「m:ss」か「m:ss.mmm」で並べる:
//   [Database]
//   ; /MUSICIANS/H/Hubbard_Rob/Commando.sid
//   0123456789abcdef0123456789abcdef=3:10 0:12 0:05.120
// 表は数 MB あるので丸ごと読まず、読み手の関数で少しずつ読んで探す（ホストの試しと SGX で同じソース）。
#ifndef SIDPLAY_SONGLEN_H
#define SIDPLAY_SONGLEN_H

#include <stdbool.h>
#include <stdint.h>

// MD5（RFC 1321）。out は 16 バイト
void songlen_md5(const uint8_t *data, uint32_t n, uint8_t out[16]);

// 表の読み手: off から len バイトを dst へ。読めたバイト数（終わりなら 0、誤りなら負）
typedef int (*songlen_read_fn)(void *ctx, uint32_t off, void *dst,
                               uint32_t len);

// 表から md5 の行を探し、曲ごとの長さ（ミリ秒）を ms[0..max-1] に入れる。戻り値は曲の数（行が無ければ 0）。
// 表は数 MB あるので、1 回の読み通しで全部の曲を取る（2026-11-22: 曲ごとに読むと 5MB を何度も読んだ）
unsigned songlen_find(songlen_read_fn rd, void *ctx, uint32_t size,
                      const uint8_t md5[16], uint32_t *ms, unsigned max,
                      char *buf, uint32_t buf_n);

// 表から md5 の行を探し、曲 song（1 から）の長さをミリ秒で返す。見つからなければ 0。
// 行はあったが曲の番号の長さが無いときも 0。buf は作業場（256 バイト以上。大きいほど速い）
uint32_t songlen_lookup(songlen_read_fn rd, void *ctx, uint32_t size,
                        const uint8_t md5[16], unsigned song, char *buf,
                        uint32_t buf_n);

#endif
