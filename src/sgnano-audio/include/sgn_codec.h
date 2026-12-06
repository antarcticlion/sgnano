#ifndef SGN_CODEC_H
#define SGN_CODEC_H

#include "sgn_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Streaming audio decoder for MP3, Ogg Vorbis, and WAV (PCM 8/16).
 *
 * The caller owns the state. The decoder reads from either a memory buffer or
 * a read callback (for ra_* / store_* streaming). Output is always interleaved
 * signed 16-bit stereo at either the source rate or a requested rate.
 *
 * P2b: memory input for all three formats; read callback for MP3 and OGG.
 * WAV read-callback input is not implemented yet (use memory input).
 *
 * The 256KB state contains a 128KB MP3 input buffer or a 16KB OGG input buffer
 * plus the stb_vorbis arena (~190KB required for 44.1kHz stereo).
 */

#define SGN_CODEC_STATE_BYTES (256u * 1024u)
#define SGN_CODEC_INPUT_BYTES (16u * 1024u)

typedef union sgn_codec {
    uint64_t align;
    uint8_t opaque[SGN_CODEC_STATE_BYTES];
} sgn_codec_t;

typedef enum sgn_codec_format {
    SGN_CODEC_FORMAT_UNKNOWN = 0,
    SGN_CODEC_FORMAT_MP3,
    SGN_CODEC_FORMAT_OGG,
    SGN_CODEC_FORMAT_WAV,
    SGN_CODEC_FORMAT_FLAC, /* future */
    SGN_CODEC_FORMAT_OPUS  /* future */
} sgn_codec_format_t;

typedef struct sgn_codec_info {
    sgn_codec_format_t format;
    uint32_t sample_rate; /* native source rate */
    uint32_t channels;    /* native source channels (1 or 2) */
    uint64_t frames;      /* total frames, 0 if unknown */
} sgn_codec_info_t;

/*
 * Read callback.
 *   returns > 0: number of bytes read (at most 'bytes')
 *   returns 0:   end of stream
 *   returns < 0: a negative sgn_result_t
 */
typedef int (*sgn_read_fn)(void *user, void *buffer, uint32_t bytes);

typedef struct sgn_codec_config {
    uint32_t output_rate_hz; /* 0 = native source rate */
    uint32_t reserved;
} sgn_codec_config_t;

/* Fills config with defaults: output_rate_hz = 0 (native). */
void sgn_codec_config_default(sgn_codec_config_t *config);

/* Detects the container/codec from a small header. Never reads beyond 'size'. */
sgn_codec_format_t sgn_codec_probe(const void *data, uint32_t size);

/* Opens a decoder on a memory buffer. The buffer must stay valid until close. */
int sgn_codec_open_memory(sgn_codec_t *codec, const void *data, uint32_t size,
                          const sgn_codec_config_t *config);

/* Opens a decoder on a read callback. 'size' may be 0 if unknown.
 * MP3 and OGG are supported; WAV returns SGN_EUNSUP. */
int sgn_codec_open_read(sgn_codec_t *codec, sgn_read_fn read, void *user,
                        uint64_t size, const sgn_codec_config_t *config);

/* Returns stream information. */
int sgn_codec_info(const sgn_codec_t *codec, sgn_codec_info_t *info);

/*
 * Decodes up to 'frames' frames into interleaved stereo.
 * Returns the number of frames written (> 0), 0 at end of stream, or a
 * negative sgn_result_t.
 */
int sgn_codec_decode(sgn_codec_t *codec, int16_t *stereo, uint32_t frames);

/* Seeks to an absolute frame. Returns SGN_OK, SGN_EUNSUP, or another error. */
int sgn_codec_seek(sgn_codec_t *codec, uint64_t frame);

/* Releases the decoder. Safe to call more than once. */
void sgn_codec_close(sgn_codec_t *codec);

#ifdef __cplusplus
}
#endif

#endif /* SGN_CODEC_H */
