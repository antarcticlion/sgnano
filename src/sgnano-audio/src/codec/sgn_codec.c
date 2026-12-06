// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 sgnano-audio contributors
//
// P2a codec: memory input for MP3, Ogg Vorbis, and WAV (PCM 8/16).
// Callback input (read_fn) is intentionally not implemented yet; P2b will add
// it using the same source/resampler path.

#include "sgn_codec.h"

#include "minimp3.h"

#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY

#include <stdbool.h>
#include <string.h>

#define CODEC_MAGIC 0x53474E43u /* "SGNC" */
#define SRC_BLOCK_FRAMES 1024u
#define OGG_PCM_FRAMES 2048u
#define MP3_INPUT_BYTES (128u * 1024u)
#define OGG_INPUT_BYTES (16u * 1024u)
#define OGG_ARENA_BYTES (208u * 1024u)
#define MP3_MIN_LOOKAHEAD (4u * 1024u)
#define MP3_REFILL_TARGET (8u * 1024u)
#define CODEC_MIN_RATE_HZ 8000u
#define CODEC_MAX_RATE_HZ 96000u

typedef struct {
    uint32_t magic;
    sgn_codec_format_t format;
    sgn_codec_config_t config;
    const uint8_t *data;
    uint32_t size;

    bool streaming;
    sgn_read_fn read;
    void *user;
    uint8_t *inbuf;
    uint32_t in_capacity;
    uint32_t in_pos;
    uint32_t in_len;
    bool in_eof;

    uint32_t src_rate;
    uint32_t src_channels;
    uint32_t out_rate;
    uint64_t src_frames;

    bool src_eof;
    bool primed;
    uint32_t phase_q16;
    uint32_t step_q16;
    int16_t s0[2];
    int16_t s1[2];

    int16_t src[SRC_BLOCK_FRAMES * 2];
    uint32_t src_pos; /* frames */
    uint32_t src_len; /* frames */

    union {
        struct {
            uint8_t inbuf[MP3_INPUT_BYTES];
            mp3dec_t dec;
            uint32_t pos;
            int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
            uint32_t pcm_pos; /* int16 index */
            uint32_t pcm_len; /* int16 count */
        } mp3;
        struct {
            uint8_t inbuf[OGG_INPUT_BYTES];
            stb_vorbis *v;
            _Alignas(8) uint8_t arena[OGG_ARENA_BYTES];
            int16_t pcm[OGG_PCM_FRAMES * 2];
            uint32_t pcm_pos;
            uint32_t pcm_len;
        } ogg;
        struct {
            uint32_t data_offset;
            uint32_t data_size;
            uint32_t pos;
            uint16_t block_align;
            uint8_t bits;
        } wav;
    } u;
} codec_state_t;

_Static_assert((sizeof(codec_state_t) <= SGN_CODEC_STATE_BYTES),
               "codec_state_t does not fit in sgn_codec_t");

static codec_state_t *state_of(sgn_codec_t *codec) {
    if ((codec == NULL))
        return NULL;
    codec_state_t *st = (codec_state_t *)(void *)codec->opaque;
    return (((st->magic == CODEC_MAGIC) ? st : NULL));
}

static const codec_state_t *state_of_const(const sgn_codec_t *codec) {
    if ((codec == NULL))
        return NULL;
    const codec_state_t *st =
        (const codec_state_t *)(const void *)codec->opaque;
    return (((st->magic == CODEC_MAGIC) ? st : NULL));
}

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

sgn_codec_format_t sgn_codec_probe(const void *data, uint32_t size) {
    if (((data == NULL) || (size < 4u)))
        return SGN_CODEC_FORMAT_UNKNOWN;

    const uint8_t *p = (const uint8_t *)data;

    if ((memcmp(p, "OggS", 4) == 0))
        return SGN_CODEC_FORMAT_OGG;
    if ((((size >= 12u) && (memcmp(p, "RIFF", 4) == 0)) &&
         (memcmp((p + 8), "WAVE", 4) == 0)))
        return SGN_CODEC_FORMAT_WAV;
    if ((memcmp(p, "fLaC", 4) == 0))
        return SGN_CODEC_FORMAT_FLAC;
    if (((size >= 3u) && (memcmp(p, "ID3", 3) == 0)))
        return SGN_CODEC_FORMAT_MP3;
    if ((((size >= 2u) && (p[0] == 0xFFu)) && ((p[1] & 0xE0u) == 0xE0u)))
        return SGN_CODEC_FORMAT_MP3;

    return SGN_CODEC_FORMAT_UNKNOWN;
}

void sgn_codec_config_default(sgn_codec_config_t *config) {
    if ((config == NULL))
        return;
    memset(config, 0, sizeof(*config));
    config->output_rate_hz = 0;
}

static void input_compact(codec_state_t *st) {
    if ((st->in_pos == 0))
        return;
    uint32_t n = ((st->in_len - st->in_pos));
    if ((n != 0))
        memmove(st->inbuf, (st->inbuf + st->in_pos), n);
    st->in_len = n;
    st->in_pos = 0;
}

/* Fills the streaming input buffer up to 'want' bytes (or EOF).
 * Returns the number of buffered bytes, or a negative error. */
static int input_fill(codec_state_t *st, uint32_t want) {
    input_compact(st);
    if ((want > st->in_capacity))
        want = st->in_capacity;
    while (((st->in_len < want) && (!st->in_eof))) {
        uint32_t space = ((
            want -
            st->in_len)); // 輪の条件から 1 以上（0 の確かめは決して真にならないので外した。2026-11-28、cppcheck）
        int n = st->read(st->user, (st->inbuf + st->in_len), space);
        if ((n < 0))
            return n;
        if ((n == 0)) {
            st->in_eof = true;
            break;
        }
        st->in_len += (uint32_t)n;
    }
    return (int)st->in_len;
}

static uint32_t input_available(const codec_state_t *st) {
    return ((st->in_len - st->in_pos));
}

static const uint8_t *input_ptr(const codec_state_t *st) {
    return ((st->inbuf + st->in_pos));
}

static void input_consume(codec_state_t *st, uint32_t n) {
    st->in_pos += n;
}

static void backend_close(codec_state_t *st) {
    if (((st->format == SGN_CODEC_FORMAT_OGG) && (st->u.ogg.v != NULL))) {
        stb_vorbis_close(st->u.ogg.v);
        st->u.ogg.v = NULL;
    }
}

void sgn_codec_close(sgn_codec_t *codec) {
    codec_state_t *st = state_of(codec);
    if ((st == NULL))
        return;
    backend_close(st);
    memset(codec, 0, sizeof(*codec));
}

static int mp3_open(codec_state_t *st);

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
static mp3dec_t *mp3_sram_dec;
static int16_t *mp3_sram_pcm;
static uint8_t *mp3_sram_in;
static uint32_t mp3_sram_in_cap;

void sgn_codec_mp3_set_sram(void *dec, int16_t *pcm, uint8_t *in,
                            uint32_t in_cap) {
    mp3_sram_dec = (mp3dec_t *)dec;
    mp3_sram_pcm = pcm;
    mp3_sram_in = in;
    mp3_sram_in_cap = in_cap;
}

static inline mp3dec_t *mp3_dec_of(codec_state_t *st) {
    return ((mp3_sram_dec ? mp3_sram_dec : (&st->u.mp3.dec)));
}

static int mp3_decode_wrap(codec_state_t *st, const uint8_t *in, int in_bytes,
                           int16_t *pcm_out, mp3dec_frame_info_t *info) {
    mp3dec_t *dec = mp3_dec_of(st);
    // すでにフレーム同期済み（dec->header[0] == 0xff）かつ入力が先頭から 0xff で始まる通常フレームだけ
    // SRAM 入力バッファ経由で 100% SRAM 完結デコードを行う（非同期・ID3 スキップ時は元のバッファ全体を渡して誤リセットを防ぐ）
    if ((((((((mp3_sram_dec && mp3_sram_pcm) && mp3_sram_in) &&
             (mp3_sram_in_cap >= 1536u)) &&
            (in_bytes > 4)) &&
           (dec->header[0] == 0xffu)) &&
          (in[0] == 0xffu)) &&
         (((dec->header[1] ^ in[1]) & 0xfeu) == 0u))) {
        const int n =
            (((in_bytes < (int)mp3_sram_in_cap) ? in_bytes
                                                : (int)mp3_sram_in_cap));
        memcpy(mp3_sram_in, in, (size_t)n);
        const int samples =
            mp3dec_decode_frame(dec, mp3_sram_in, n, mp3_sram_pcm, info);
        if ((samples > 0)) {
            memcpy(
                pcm_out, mp3_sram_pcm,
                (((size_t)samples * (size_t)info->channels) * sizeof(int16_t)));
            return samples;
        }
        if (((info->frame_bytes > 0) || (in_bytes <= (int)mp3_sram_in_cap)))
            return samples;
    }
    return mp3dec_decode_frame(dec, in, in_bytes, pcm_out, info);
}
#else
static inline mp3dec_t *mp3_dec_of(codec_state_t *st) {
    return (&st->u.mp3.dec);
}
static inline int mp3_decode_wrap(codec_state_t *st, const uint8_t *in,
                                  int in_bytes, int16_t *pcm_out,
                                  mp3dec_frame_info_t *info) {
    return mp3dec_decode_frame((&st->u.mp3.dec), in, in_bytes, pcm_out, info);
}
#endif

static int mp3_open(codec_state_t *st) {
    mp3dec_init(mp3_dec_of(st));
    st->u.mp3.pos = 0;
    st->u.mp3.pcm_pos = 0;
    st->u.mp3.pcm_len = 0;

    uint32_t pos = 0;
    while ((pos < st->size)) {
        mp3dec_frame_info_t info;
        int samples =
            mp3_decode_wrap(st, (st->data + pos), (int)(st->size - pos),
                            st->u.mp3.pcm, (&info));
        if ((info.frame_bytes <= 0))
            break;
        pos += (uint32_t)info.frame_bytes;
        if ((samples <= 0))
            continue;
        if (((info.channels != 1) && (info.channels != 2)))
            return SGN_EUNSUP;
        if ((info.hz <= 0))
            return SGN_EIO;
        st->src_rate = (uint32_t)info.hz;
        st->src_channels = (uint32_t)info.channels;
        st->src_frames = 0;
        st->u.mp3.pos = pos;
        st->u.mp3.pcm_pos = 0;
        st->u.mp3.pcm_len = (((uint32_t)samples * (uint32_t)info.channels));
        return SGN_OK;
    }
    return SGN_EIO;
}

static int mp3_open_stream(codec_state_t *st) {
    mp3dec_init(mp3_dec_of(st));
    st->u.mp3.pos = 0;
    st->u.mp3.pcm_pos = 0;
    st->u.mp3.pcm_len = 0;

    for (;;) {
        uint32_t avail = input_available(st);
        if ((avail == 0)) {
            if (st->in_eof)
                return SGN_EIO;
            int n = input_fill(st, (uint32_t)st->in_capacity);
            if ((n < 0))
                return n;
            continue;
        }

        mp3dec_frame_info_t info;
        int samples = mp3_decode_wrap(st, input_ptr(st), (int)avail,
                                      st->u.mp3.pcm, (&info));
        if ((info.frame_bytes > 0)) {
            input_consume(st, (uint32_t)info.frame_bytes);
            if ((samples <= 0))
                continue;
            if (((info.channels != 1) && (info.channels != 2)))
                return SGN_EUNSUP;
            if ((info.hz <= 0))
                return SGN_EIO;
            st->src_rate = (uint32_t)info.hz;
            st->src_channels = (uint32_t)info.channels;
            st->src_frames = 0;
            st->u.mp3.pcm_pos = 0;
            st->u.mp3.pcm_len = (((uint32_t)samples * (uint32_t)info.channels));
            return SGN_OK;
        }

        if ((st->in_eof || (avail == (uint32_t)st->in_capacity)))
            return SGN_EIO;
        int n = input_fill(st, (uint32_t)st->in_capacity);
        if ((n < 0))
            return n;
    }
}

static int ogg_open(codec_state_t *st) {
    stb_vorbis_alloc alloc;
    alloc.alloc_buffer = (char *)st->u.ogg.arena;
    alloc.alloc_buffer_length_in_bytes = (int)OGG_ARENA_BYTES;

    int err = 0;
    st->u.ogg.v =
        stb_vorbis_open_memory(st->data, (int)st->size, (&err), (&alloc));
    if ((st->u.ogg.v == NULL))
        return (((err == VORBIS_outofmem) ? SGN_ENOMEM : SGN_EIO));

    stb_vorbis_info info = stb_vorbis_get_info(st->u.ogg.v);
    if (((info.channels != 1) && (info.channels != 2))) {
        stb_vorbis_close(st->u.ogg.v);
        st->u.ogg.v = NULL;
        return SGN_EUNSUP;
    }
    if ((info.sample_rate == 0u)) {
        stb_vorbis_close(st->u.ogg.v);
        st->u.ogg.v = NULL;
        return SGN_EIO;
    }
    if ((((uint64_t)info.setup_memory_required + info.temp_memory_required) >
         OGG_ARENA_BYTES)) {
        stb_vorbis_close(st->u.ogg.v);
        st->u.ogg.v = NULL;
        return SGN_ENOMEM;
    }

    st->src_rate = info.sample_rate;
    st->src_channels = info.channels;
    st->src_frames = stb_vorbis_stream_length_in_samples(st->u.ogg.v);
    st->u.ogg.pcm_pos = 0;
    st->u.ogg.pcm_len = 0;
    return SGN_OK;
}

static int ogg_open_stream(codec_state_t *st) {
    stb_vorbis_alloc alloc;
    alloc.alloc_buffer = (char *)st->u.ogg.arena;
    alloc.alloc_buffer_length_in_bytes = (int)OGG_ARENA_BYTES;

    for (;;) {
        int used = 0;
        int err = 0;
        memset(st->u.ogg.arena, 0, sizeof(st->u.ogg.arena));
        st->u.ogg.v = stb_vorbis_open_pushdata(
            input_ptr(st), (int)input_available(st), (&used), (&err), (&alloc));
        if ((st->u.ogg.v != NULL)) {
            if ((used > 0))
                input_consume(st, (uint32_t)used);

            stb_vorbis_info info = stb_vorbis_get_info(st->u.ogg.v);
            if (((info.channels != 1) && (info.channels != 2))) {
                stb_vorbis_close(st->u.ogg.v);
                st->u.ogg.v = NULL;
                return SGN_EUNSUP;
            }
            if ((info.sample_rate == 0u)) {
                stb_vorbis_close(st->u.ogg.v);
                st->u.ogg.v = NULL;
                return SGN_EIO;
            }
            if (((info.max_frame_size <= 0) ||
                 ((uint32_t)info.max_frame_size > OGG_PCM_FRAMES))) {
                stb_vorbis_close(st->u.ogg.v);
                st->u.ogg.v = NULL;
                return SGN_EUNSUP;
            }
            st->src_rate = info.sample_rate;
            st->src_channels = info.channels;
            st->src_frames = 0;
            st->u.ogg.pcm_pos = 0;
            st->u.ogg.pcm_len = 0;
            return SGN_OK;
        }

        if ((err != VORBIS_need_more_data))
            return SGN_EIO;
        if ((st->in_eof || (input_available(st) == (uint32_t)st->in_capacity)))
            return SGN_ENOMEM;
        int n = input_fill(st, (uint32_t)st->in_capacity);
        if ((n < 0))
            return n;
    }
}

static int wav_open(codec_state_t *st) {
    if ((((st->size < 12u) || (memcmp(st->data, "RIFF", 4) != 0)) ||
         (memcmp((st->data + 8), "WAVE", 4) != 0)))
        return SGN_EINVAL;

    bool have_fmt = false;
    bool have_data = false;
    uint32_t pos = 12;

    while (((pos + 8u) <= st->size)) {
        const uint8_t *chunk = ((st->data + pos));
        uint32_t chunk_size = rd32((chunk + 4));
        uint32_t data_pos = ((pos + 8u));
        if (((data_pos > st->size) || (chunk_size > (st->size - data_pos))))
            break;

        if ((memcmp(chunk, "fmt ", 4) == 0)) {
            if ((chunk_size < 16u))
                return SGN_EINVAL;
            uint16_t format = rd16((st->data + data_pos));
            uint16_t channels = rd16(((st->data + data_pos) + 2));
            uint32_t rate = rd32(((st->data + data_pos) + 4));
            uint16_t block_align = rd16(((st->data + data_pos) + 12));
            uint16_t bits = rd16(((st->data + data_pos) + 14));

            if ((format != 1u)) /* WAVE_FORMAT_PCM */
                return SGN_EUNSUP;
            if (((channels != 1u) && (channels != 2u)))
                return SGN_EUNSUP;
            if (((bits != 8u) && (bits != 16u)))
                return SGN_EUNSUP;
            if ((rate == 0u))
                return SGN_EINVAL;
            if ((block_align != (uint16_t)(channels * (bits / 8u))))
                return SGN_EINVAL;

            st->src_rate = rate;
            st->src_channels = channels;
            st->u.wav.block_align = block_align;
            st->u.wav.bits = (uint8_t)bits;
            have_fmt = true;
        } else if ((memcmp(chunk, "data", 4) == 0)) {
            st->u.wav.data_offset = data_pos;
            st->u.wav.data_size = chunk_size;
            st->u.wav.pos = 0;
            have_data = true;
        }

        pos = (((data_pos + chunk_size) + (chunk_size & 1u)));
    }

    if (((!have_fmt) || (!have_data)))
        return SGN_EINVAL;
    if ((st->u.wav.block_align == 0u))
        return SGN_EINVAL;
    st->src_frames = ((st->u.wav.data_size / st->u.wav.block_align));
    return SGN_OK;
}

int sgn_codec_open_memory(sgn_codec_t *codec, const void *data, uint32_t size,
                          const sgn_codec_config_t *config) {
    if ((((codec == NULL) || (data == NULL)) || (size == 0u)))
        return SGN_EINVAL;

    sgn_codec_format_t format = sgn_codec_probe(data, size);
    if ((format == SGN_CODEC_FORMAT_UNKNOWN))
        return SGN_EINVAL;
    if (((format == SGN_CODEC_FORMAT_FLAC) ||
         (format == SGN_CODEC_FORMAT_OPUS)))
        return SGN_EUNSUP;

    memset(codec, 0, sizeof(*codec));

    codec_state_t *st = (codec_state_t *)(void *)codec->opaque;
    st->format = format;
    st->data = (const uint8_t *)data;
    st->size = size;
    if ((config != NULL))
        st->config = (*config);
    else
        sgn_codec_config_default((&st->config));

    int err;
    switch (format) {
    case SGN_CODEC_FORMAT_MP3:
        err = mp3_open(st);
        break;
    case SGN_CODEC_FORMAT_OGG:
        err = ogg_open(st);
        break;
    case SGN_CODEC_FORMAT_WAV:
        err = wav_open(st);
        break;
    default:
        err = SGN_EUNSUP;
        break;
    }
    if ((err != SGN_OK)) {
        backend_close(st);
        memset(codec, 0, sizeof(*codec));
        return err;
    }

    uint32_t out_rate = st->config.output_rate_hz;
    if ((out_rate == 0u))
        out_rate = st->src_rate;
    if (((out_rate < CODEC_MIN_RATE_HZ) || (out_rate > CODEC_MAX_RATE_HZ))) {
        backend_close(st);
        memset(codec, 0, sizeof(*codec));
        return SGN_EINVAL;
    }
    st->out_rate = out_rate;
    st->step_q16 = (uint32_t)(((uint64_t)st->src_rate << 16) / out_rate);
    st->src_pos = 0;
    st->src_len = 0;
    st->src_eof = false;
    st->primed = false;
    st->phase_q16 = 0;
    st->s0[0] = ((st->s0[1] = 0));
    st->s1[0] = ((st->s1[1] = 0));
    st->magic = CODEC_MAGIC;
    return SGN_OK;
}

int sgn_codec_open_read(sgn_codec_t *codec, sgn_read_fn read, void *user,
                        uint64_t size, const sgn_codec_config_t *config) {
    (void)size;
    if (((codec == NULL) || (read == NULL)))
        return SGN_EINVAL;

    memset(codec, 0, sizeof(*codec));
    codec_state_t *st = (codec_state_t *)(void *)codec->opaque;
    st->streaming = true;
    st->read = read;
    st->user = user;
    st->inbuf = st->u.mp3.inbuf;
    st->in_capacity = OGG_INPUT_BYTES; /* enough to probe either format */

    int n = input_fill(st, st->in_capacity);
    if ((n < 0))
        return n;
    if ((input_available(st) < 4u)) {
        memset(codec, 0, sizeof(*codec));
        return SGN_EIO;
    }

    sgn_codec_format_t format =
        sgn_codec_probe(input_ptr(st), input_available(st));
    if ((format == SGN_CODEC_FORMAT_UNKNOWN)) {
        memset(codec, 0, sizeof(*codec));
        return SGN_EINVAL;
    }
    if (((format == SGN_CODEC_FORMAT_FLAC) ||
         (format == SGN_CODEC_FORMAT_OPUS))) {
        memset(codec, 0, sizeof(*codec));
        return SGN_EUNSUP;
    }

    st->format = format;
    if ((config != NULL))
        st->config = (*config);
    else
        sgn_codec_config_default((&st->config));

    int err;
    switch (format) {
    case SGN_CODEC_FORMAT_MP3:
        st->in_capacity = MP3_INPUT_BYTES;
        if ((input_fill(st, st->in_capacity) < 0)) {
            memset(codec, 0, sizeof(*codec));
            return SGN_EIO;
        }
        err = mp3_open_stream(st);
        break;
    case SGN_CODEC_FORMAT_OGG:
        st->inbuf = st->u.ogg.inbuf;
        st->in_capacity = OGG_INPUT_BYTES;
        err = ogg_open_stream(st);
        break;
    case SGN_CODEC_FORMAT_WAV:
        err = SGN_EUNSUP;
        break; /* P2b: memory only */
    default:
        err = SGN_EUNSUP;
        break;
    }
    if ((err != SGN_OK)) {
        backend_close(st);
        memset(codec, 0, sizeof(*codec));
        return err;
    }

    uint32_t out_rate = st->config.output_rate_hz;
    if ((out_rate == 0u))
        out_rate = st->src_rate;
    if (((out_rate < CODEC_MIN_RATE_HZ) || (out_rate > CODEC_MAX_RATE_HZ))) {
        backend_close(st);
        memset(codec, 0, sizeof(*codec));
        return SGN_EINVAL;
    }
    st->out_rate = out_rate;
    st->step_q16 = (uint32_t)(((uint64_t)st->src_rate << 16) / out_rate);
    st->src_pos = 0;
    st->src_len = 0;
    st->src_eof = false;
    st->primed = false;
    st->phase_q16 = 0;
    st->s0[0] = ((st->s0[1] = 0));
    st->s1[0] = ((st->s1[1] = 0));
    st->magic = CODEC_MAGIC;
    return SGN_OK;
}

int sgn_codec_info(const sgn_codec_t *codec, sgn_codec_info_t *info) {
    const codec_state_t *st = state_of_const(codec);
    if (((st == NULL) || (info == NULL)))
        return SGN_EINVAL;
    info->format = st->format;
    info->sample_rate = st->src_rate;
    info->channels = st->src_channels;
    info->frames = st->src_frames;
    return SGN_OK;
}

static uint32_t fill_mp3(codec_state_t *st) {
    uint32_t out_frames = 0;
    const uint32_t ch = st->src_channels;

    while ((out_frames < SRC_BLOCK_FRAMES)) {
        if ((((st->streaming && (st->u.mp3.pcm_pos >= st->u.mp3.pcm_len)) &&
              (!st->in_eof)) &&
             (input_available(st) < MP3_MIN_LOOKAHEAD))) {
            if ((input_fill(st, MP3_REFILL_TARGET) < 0)) {
                st->src_eof = true;
                break;
            }
        }
        if ((st->u.mp3.pcm_pos >= st->u.mp3.pcm_len)) {
            if ((!st->streaming)) {
                if ((st->u.mp3.pos >= st->size)) {
                    st->src_eof = true;
                    break;
                }
                mp3dec_frame_info_t info;
                int samples = mp3_decode_wrap(st, (st->data + st->u.mp3.pos),
                                              (int)(st->size - st->u.mp3.pos),
                                              st->u.mp3.pcm, (&info));
                if ((info.frame_bytes <= 0)) {
                    st->u.mp3.pos = st->size;
                    st->src_eof = true;
                    break;
                }
                st->u.mp3.pos += (uint32_t)info.frame_bytes;
                if ((samples <= 0))
                    continue;
                st->u.mp3.pcm_pos = 0;
                st->u.mp3.pcm_len =
                    (((uint32_t)samples * (uint32_t)info.channels));
            } else {
                uint32_t avail = input_available(st);
                if ((avail == 0)) {
                    if (st->in_eof) {
                        st->src_eof = true;
                        break;
                    }
                    int n = input_fill(st, (uint32_t)st->in_capacity);
                    if ((n < 0)) {
                        st->src_eof = true;
                        break;
                    }
                    continue;
                }

                mp3dec_frame_info_t info;
                int samples = mp3_decode_wrap(st, input_ptr(st), (int)avail,
                                              st->u.mp3.pcm, (&info));
                if ((info.frame_bytes > 0)) {
                    input_consume(st, (uint32_t)info.frame_bytes);
                    if ((samples <= 0))
                        continue;
                    st->u.mp3.pcm_pos = 0;
                    st->u.mp3.pcm_len =
                        (((uint32_t)samples * (uint32_t)info.channels));
                } else {
                    if ((st->in_eof || (avail == (uint32_t)st->in_capacity))) {
                        st->src_eof = true;
                        break;
                    }
                    int n = input_fill(st, (uint32_t)st->in_capacity);
                    if ((n < 0)) {
                        st->src_eof = true;
                        break;
                    }
                    continue;
                }
            }
        }

        uint32_t avail_frames =
            (((st->u.mp3.pcm_len - st->u.mp3.pcm_pos) / ch));
        if ((avail_frames == 0)) {
            st->u.mp3.pcm_pos = st->u.mp3.pcm_len;
            continue;
        }
        uint32_t n = ((SRC_BLOCK_FRAMES - out_frames));
        if ((n > avail_frames))
            n = avail_frames;
        for (uint32_t i = 0; (i < n); (i++)) {
            int16_t l, r;
            if ((ch == 1u)) {
                l = ((r = st->u.mp3.pcm[(st->u.mp3.pcm_pos++)]));
            } else {
                l = st->u.mp3.pcm[(st->u.mp3.pcm_pos++)];
                r = st->u.mp3.pcm[(st->u.mp3.pcm_pos++)];
            }
            st->src[(out_frames * 2u)] = l;
            st->src[((out_frames * 2u) + 1u)] = r;
            out_frames++;
        }
    }
    st->src_pos = 0;
    st->src_len = out_frames;
    return out_frames;
}

static int16_t float_to_s16(float v) {
    int32_t x = (int32_t)(v * 32767.0f);
    if ((x > 32767))
        return 32767;
    if ((x < -32768))
        return -32768;
    return (int16_t)x;
}

static uint32_t fill_ogg(codec_state_t *st) {
    if (st->streaming) {
        for (;;) {
            if ((st->u.ogg.pcm_pos < st->u.ogg.pcm_len)) {
                uint32_t n = ((st->u.ogg.pcm_len - st->u.ogg.pcm_pos));
                if ((n > SRC_BLOCK_FRAMES))
                    n = SRC_BLOCK_FRAMES;
                memcpy(st->src,
                       (st->u.ogg.pcm + ((size_t)st->u.ogg.pcm_pos * 2u)),
                       (((size_t)n * 2u) * sizeof(int16_t)));
                st->u.ogg.pcm_pos += n;
                st->src_pos = 0;
                st->src_len = n;
                return n;
            }

            uint32_t avail = input_available(st);
            int channels = 0;
            int samples = 0;
            float **outputs = NULL;
            int used = stb_vorbis_decode_frame_pushdata(
                st->u.ogg.v, input_ptr(st), (int)avail, (&channels), (&outputs),
                (&samples));
            if ((used > 0))
                input_consume(st, (uint32_t)used);

            if ((samples > 0)) {
                if ((((channels != 1) && (channels != 2)) ||
                     ((uint32_t)samples > OGG_PCM_FRAMES))) {
                    st->src_eof = true;
                    return 0;
                }
                for (int i = 0; (i < samples); (i++)) {
                    int16_t l, r;
                    if ((channels == 1)) {
                        l = ((r = float_to_s16(outputs[0][i])));
                    } else {
                        l = float_to_s16(outputs[0][i]);
                        r = float_to_s16(outputs[1][i]);
                    }
                    st->u.ogg.pcm[((size_t)i * 2u)] = l;
                    st->u.ogg.pcm[(((size_t)i * 2u) + 1u)] = r;
                }
                st->u.ogg.pcm_pos = 0;
                st->u.ogg.pcm_len = (uint32_t)samples;
                continue;
            }

            int err = stb_vorbis_get_error(st->u.ogg.v);
            if (((err != VORBIS_need_more_data) && (err != 0))) {
                st->src_eof = true;
                return 0;
            }
            if ((used > 0))
                continue;
            if ((st->in_eof || (avail == (uint32_t)st->in_capacity))) {
                st->src_eof = true;
                return 0;
            }
            int n = input_fill(st, (uint32_t)st->in_capacity);
            if ((n < 0)) {
                st->src_eof = true;
                return 0;
            }
        }
    }

    int n = stb_vorbis_get_samples_short_interleaved(
        st->u.ogg.v, (int)st->src_channels, st->u.ogg.pcm,
        (int)(SRC_BLOCK_FRAMES * st->src_channels));
    if ((n <= 0)) {
        st->src_eof = true;
        st->src_pos = 0;
        st->src_len = 0;
        return 0;
    }

    const uint32_t ch = st->src_channels;
    for (int i = 0; (i < n); (i++)) {
        int16_t l, r;
        if ((ch == 1u)) {
            l = ((r = st->u.ogg.pcm[i]));
        } else {
            l = st->u.ogg.pcm[(i * 2)];
            r = st->u.ogg.pcm[((i * 2) + 1)];
        }
        st->src[((uint32_t)i * 2u)] = l;
        st->src[(((uint32_t)i * 2u) + 1u)] = r;
    }
    st->src_pos = 0;
    st->src_len = (uint32_t)n;
    return (uint32_t)n;
}

static uint32_t fill_wav(codec_state_t *st) {
    const uint32_t bytes_per_frame = st->u.wav.block_align;
    uint32_t remaining = ((st->u.wav.data_size - st->u.wav.pos));
    uint32_t frames = ((remaining / bytes_per_frame));
    if ((frames > SRC_BLOCK_FRAMES))
        frames = SRC_BLOCK_FRAMES;

    const uint8_t *p = (((st->data + st->u.wav.data_offset) + st->u.wav.pos));
    const uint32_t ch = st->src_channels;
    const bool bits16 = ((st->u.wav.bits == 16u));

    for (uint32_t i = 0; (i < frames); (i++)) {
        int16_t l, r;
        if (bits16) {
            l = (int16_t)rd16(p);
            p += 2;
            if ((ch == 1u)) {
                r = l;
            } else {
                r = (int16_t)rd16(p);
                p += 2;
            }
        } else {
            l = (int16_t)(((int32_t)(*(p++)) - 128) << 8);
            if ((ch == 1u)) {
                r = l;
            } else {
                r = (int16_t)(((int32_t)(*(p++)) - 128) << 8);
            }
        }
        st->src[(i * 2u)] = l;
        st->src[((i * 2u) + 1u)] = r;
    }

    st->u.wav.pos += ((frames * bytes_per_frame));
    st->src_pos = 0;
    st->src_len = frames;
    if ((frames == 0))
        st->src_eof = true;
    return frames;
}

static uint32_t fill_source(codec_state_t *st) {
    switch (st->format) {
    case SGN_CODEC_FORMAT_MP3:
        return fill_mp3(st);
    case SGN_CODEC_FORMAT_OGG:
        return fill_ogg(st);
    case SGN_CODEC_FORMAT_WAV:
        return fill_wav(st);
    default:
        return 0;
    }
}

static int next_source(codec_state_t *st, int16_t out[2]) {
    if ((st->src_pos >= st->src_len)) {
        if (st->src_eof)
            return 0;
        if ((fill_source(st) == 0)) {
            st->src_eof = true;
            return 0;
        }
    }
    out[0] = st->src[(st->src_pos * 2u)];
    out[1] = st->src[((st->src_pos * 2u) + 1u)];
    st->src_pos++;
    return 1;
}

static int16_t clamp16(int32_t v) {
    if ((v > 32767))
        return 32767;
    if ((v < -32768))
        return -32768;
    return (int16_t)v;
}

int sgn_codec_decode(sgn_codec_t *codec, int16_t *stereo, uint32_t frames) {
    if ((((codec == NULL) || (stereo == NULL)) || (frames == 0u)))
        return SGN_EINVAL;
    codec_state_t *st = state_of(codec);
    if ((st == NULL))
        return SGN_ESTATE;

    if ((st->out_rate == st->src_rate)) {
        uint32_t done = 0;
        while ((done < frames)) {
            if ((st->src_pos >= st->src_len)) {
                if (st->src_eof)
                    break;
                if ((fill_source(st) == 0)) {
                    st->src_eof = true;
                    break;
                }
            }
            uint32_t n = ((st->src_len - st->src_pos));
            if ((n > (frames - done)))
                n = ((frames - done));
            memcpy((stereo + ((size_t)done * 2u)),
                   (st->src + ((size_t)st->src_pos * 2u)),
                   (((size_t)n * 2u) * sizeof(int16_t)));
            st->src_pos += n;
            done += n;
        }
        return (int)done;
    }

    // リサンプルの経路: 入力が尽きたあとは、位相が 1 フレーム未満しか進まないため
    // 1〜2 フレームを返し続けてしまう（2026-11-07 に MP3 32kHz -> 44.1kHz で発見）。
    // src_eof でも、まだ src に残っているフレームは吐き切る。残りが無くなったら 0。
    if ((st->src_eof && (st->src_pos >= st->src_len)))
        return 0;

    if ((!st->primed)) {
        int16_t a[2], b[2];
        if ((!next_source(st, a)))
            return 0;
        if ((!next_source(st, b))) {
            st->s0[0] = a[0];
            st->s0[1] = a[1];
            st->s1[0] = a[0];
            st->s1[1] = a[1];
            st->src_eof = true;
        } else {
            st->s0[0] = a[0];
            st->s0[1] = a[1];
            st->s1[0] = b[0];
            st->s1[1] = b[1];
        }
        st->phase_q16 = 0;
        st->primed = true;
    }

    uint32_t done = 0;
    while ((done < frames)) {
        while ((st->phase_q16 >= 65536u)) {
            st->phase_q16 -= 65536u;
            st->s0[0] = st->s1[0];
            st->s0[1] = st->s1[1];
            if ((!next_source(st, st->s1))) {
                st->src_eof = true;
                return (int)done;
            }
        }

        const int32_t frac = (int32_t)(st->phase_q16 >> 8);
        const int32_t dl = (((int32_t)st->s1[0] - st->s0[0]));
        const int32_t dr = (((int32_t)st->s1[1] - st->s0[1]));
        stereo[((size_t)done * 2u)] =
            clamp16(((int32_t)st->s0[0] + ((dl * frac) >> 8)));
        stereo[(((size_t)done * 2u) + 1u)] =
            clamp16(((int32_t)st->s0[1] + ((dr * frac) >> 8)));
        st->phase_q16 += st->step_q16;
        done++;
    }
    return (int)done;
}

int sgn_codec_seek(sgn_codec_t *codec, uint64_t frame) {
    codec_state_t *st = state_of(codec);
    if ((st == NULL))
        return SGN_EINVAL;
    if ((st->format != SGN_CODEC_FORMAT_WAV))
        return SGN_EUNSUP;
    if ((frame > st->src_frames))
        return SGN_EINVAL;

    st->u.wav.pos = (uint32_t)(frame * st->u.wav.block_align);
    st->src_pos = 0;
    st->src_len = 0;
    st->src_eof = false;
    st->primed = false;
    st->phase_q16 = 0;
    st->s0[0] = ((st->s0[1] = 0));
    st->s1[0] = ((st->s1[1] = 0));
    return SGN_OK;
}
