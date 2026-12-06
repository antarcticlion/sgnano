// WAV の書き出し（SPEC_sidplay.md §8）。
#include "wavout.h"

#include <string.h>

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void header(uint8_t *h, uint32_t data, uint32_t rate, uint16_t ch,
                   uint16_t bits) {
    memcpy(h, "RIFF", 4);
    put32((h + 4), (36u + data));
    memcpy((h + 8), "WAVEfmt ", 8);
    put32((h + 16), 16);
    put16((h + 20), 1); // PCM
    put16((h + 22), ch);
    put32((h + 24), rate);
    put32((h + 28), ((rate * ch) * (bits / 8)));
    put16((h + 32), (uint16_t)(ch * (bits / 8)));
    put16((h + 34), bits);
    memcpy((h + 36), "data", 4);
    put32((h + 40), data);
}

bool wavout_begin(wavout_t *w, void *ctx,
                  bool (*write_at)(void *ctx, uint32_t, const void *, uint32_t),
                  uint32_t rate, uint16_t channels, uint16_t bits,
                  uint32_t frames) {
    memset(w, 0, sizeof *w);
    w->ctx = ctx;
    w->write_at = write_at;
    w->rate = rate;
    w->channels = channels;
    w->bits = bits;
    w->total_data = (((frames * channels) * (bits / 8)));
    header(w->block, w->total_data, rate, channels, bits);
    w->block_len = 44;
    w->block_off = 0;
    w->ok = ((write_at != NULL));
    return w->ok;
}

static void flush_block(wavout_t *w) {
    if (((!w->ok) || (w->block_len == 0)))
        return;
    if ((w->block_off == 0)) {
        memcpy(w->first, w->block, sizeof w->first);
        w->first_len = w->block_len;
        w->have_first = true;
    }
    if ((!w->write_at(w->ctx, w->block_off, w->block, w->block_len)))
        w->ok = false;
    w->block_off += w->block_len;
    w->block_len = 0;
}

bool wavout_bytes(wavout_t *w, const void *src, uint32_t n) {
    const uint8_t *p = src;
    w->data_written += n;
    while (n) {
        const uint32_t room = ((512u - w->block_len));
        const uint32_t take = (((n < room) ? n : room));
        memcpy((w->block + w->block_len), p, take);
        w->block_len += take;
        p += take;
        n -= take;
        if ((w->block_len == 512))
            flush_block(w);
    }
    return w->ok;
}

bool wavout_end(wavout_t *w, uint32_t actual_data) {
    if ((!w->ok))
        return false;
    if (((w->block_len > 0) && (w->block_len < 512u))) {
        // ra_write は 512B セクタ単位を要求するため、無音打ち切り等で端数が出たらファイル末尾まで 0 で埋めて揃える
        const uint32_t file_end = ((44u + w->total_data));
        uint32_t pad_len = 512u;
        if (((w->block_off + pad_len) > file_end))
            pad_len = ((file_end - w->block_off));
        if ((pad_len > w->block_len)) {
            memset((w->block + w->block_len), 0, (pad_len - w->block_len));
            w->block_len = pad_len;
        }
    }
    flush_block(w);
    if ((!w->ok))
        return false;
    if ((actual_data != w->total_data)) {
        // 途中で終わった: 先頭の塊の頭の大きさを書き直す（ファイルの残りは 0 のまま）
        if ((!w->have_first))
            return false;
        header(w->first, actual_data, w->rate, w->channels, w->bits);
        uint32_t n = 512;
        if ((w->first_len < 512))
            n = w->first_len;
        if ((!w->write_at(w->ctx, 0, w->first, n)))
            return false;
    }
    return true;
}
