// WAV の書き出し（SPEC_sidplay.md §8）。512 バイトの塊で書く（ra_write の決まり）。
// ホストの道具でも使えるよう、書き込みは関数を渡す。
#ifndef SIDPLAY_WAVOUT_H
#define SIDPLAY_WAVOUT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    void *ctx;
    bool (*write_at)(void *ctx, uint32_t off, const void *buf, uint32_t n);

    uint32_t rate;
    uint16_t channels, bits;
    uint32_t total_data; // 予定のデータのバイト数
    uint32_t data_written;

    uint8_t block[512];
    uint32_t block_len, block_off;
    uint8_t first[512];
    uint32_t first_len;
    bool have_first;
    bool ok;
} wavout_t;

bool wavout_begin(wavout_t *w, void *ctx,
                  bool (*write_at)(void *ctx, uint32_t off, const void *buf,
                                   uint32_t n),
                  uint32_t rate, uint16_t channels, uint16_t bits,
                  uint32_t frames);
bool wavout_bytes(wavout_t *w, const void *src, uint32_t n);
bool wavout_end(wavout_t *w, uint32_t actual_data);

#endif
