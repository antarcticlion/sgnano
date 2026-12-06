// VGM/VGZ -> 96kHz/24bit WAV（vgm_wav.c）。music.c から呼ぶ。
#ifndef VGM_WAV_H
#define VGM_WAV_H
#include <stdbool.h>
#include <stdint.h>

int vgm_wav_render(const char *in_path, const char *out_path,
                   void *(*a)(uint32_t), void (*f)(void *),
                   void *(*af)(uint32_t), void (*ff)(void *),
                   volatile unsigned *progress, volatile bool *cancel);
const char *vgm_wav_error(void);
// PSRAM に入らない曲のための部品（2026-11-16）: .vgz を作業ファイルへ展開する（0 = できた）・作業ファイルの名前
int vgm_unpack_to_file(const char *gz_path, const char *tmp_path,
                       void *(*a)(uint32_t), void (*f)(void *),
                       const volatile bool *cancel, uint32_t *out_len);
void vgm_work_path(const char *near_path, char *out, unsigned n);
const char *vgm_unpack_error(void);
uint32_t vgm_page_cache_bytes(void);
int vgm_ra_open(
    const char *path,
    void *
        h); // rbfs_ra_open、SRAM が無ければ PSRAM の受け場で        // 書き出しのページのキャッシュの大きさ（PSRAM の空きから）         // vgm_unpack_to_file の失敗の理由
#include "ruby/rbfs.h"
rbfs_err_t vgm_create_sized(
    const char *path,
    uint32_t
        size); // 0 で埋めた size バイトのファイル（vgm_unpack.c）            // 直前の書き出しの失敗の理由（NULL = 無い）

#endif
