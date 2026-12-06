// 音楽ファイルの頭と尻の読み取り（説明は music_meta.h）
#include "audio/music/music_meta.h"

#include <string.h>

#define MP3_MAX_FRAME_BYTES                                                    \
    8192u // 自由ビットレートなど、おかしな値で走査を止める

static uint32_t rd32le(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}
static uint64_t rd64le(const uint8_t *p) {
    return (((uint64_t)rd32le(p) | ((uint64_t)rd32le((p + 4)) << 32)));
}

// ID3v2 のタグの大きさ（ヘッダとフッターを含む）。タグでなければ 0。
static uint32_t id3v2_skip(const uint8_t *b, uint32_t n) {
    if (((n < 10u) || memcmp(b, "ID3", 3)))
        return 0;
    const uint32_t size = ((
        ((((uint32_t)(b[6] & 0x7fu) << 21) | ((uint32_t)(b[7] & 0x7fu) << 14)) |
         ((uint32_t)(b[8] & 0x7fu) << 7)) |
        (uint32_t)(b[9] & 0x7fu)));
    uint32_t total = ((10u + size));
    if ((b[5] & 0x10u))
        total += 10u; // footer
    return total;
}

bool music_mp3_parse_header(const uint8_t *h, uint32_t *frame_bytes,
                            uint32_t *frame_samples, uint32_t *sample_rate,
                            uint32_t *bitrate_kbps, uint32_t *channels) {
    if ((((!h) || (h[0] != 0xFFu)) || ((h[1] & 0xE0u) != 0xE0u)))
        return false;
    const uint32_t version =
        (((h[1] >> 3) & 3u)); // 3 = MPEG1、2 = MPEG2、0 = MPEG2.5、1 = 予約
    const uint32_t layer = (((h[1] >> 1) & 3u)); // 1 = Layer III
    if (((version == 1u) || (layer != 1u)))
        return false;
    const uint32_t br_i = ((h[2] >> 4));
    const uint32_t sr_i = (((h[2] >> 2) & 3u));
    const uint32_t pad = (((h[2] >> 1) & 1u));
    if ((((br_i == 0u) || (br_i == 15u)) || (sr_i == 3u)))
        return false;

    static const uint16_t br_mpeg1[16] = {0,   32,  40,  48,  56,  64,  80,  96,
                                          112, 128, 160, 192, 224, 256, 320, 0};
    static const uint16_t br_mpeg2[16] = {0,  8,  16, 24,  32,  40,  48,  56,
                                          64, 80, 96, 112, 128, 144, 160, 0};
    static const uint16_t sr_mpeg1[4] = {44100, 48000, 32000, 0};
    static const uint16_t sr_mpeg2[4] = {22050, 24000, 16000, 0};
    static const uint16_t sr_mpeg25[4] = {11025, 12000, 8000, 0};

    const uint32_t br = (((version == 3u) ? br_mpeg1[br_i] : br_mpeg2[br_i]));
    const uint32_t sr =
        (((version == 3u)
              ? sr_mpeg1[sr_i]
              : ((version == 2u) ? sr_mpeg2[sr_i] : sr_mpeg25[sr_i])));
    if (((!br) || (!sr)))
        return false;
    const uint32_t samples = (((version == 3u) ? 1152u : 576u));
    const uint32_t fb =
        (((((((version == 3u) ? 144u : 72u) * br) * 1000u) / sr) + pad));
    if (((fb < 4u) || (fb > MP3_MAX_FRAME_BYTES)))
        return false;

    if (frame_bytes)
        *frame_bytes = fb;
    if (frame_samples)
        *frame_samples = samples;
    if (sample_rate)
        *sample_rate = sr;
    if (bitrate_kbps)
        *bitrate_kbps = br;
    if (channels)
        *channels = (((((h[3] >> 6) & 3u) == 3u) ? 1u : 2u));
    return true;
}

// pos のフレームの次のフレームもヘッダで、標本の速さが同じか（ニセの同期を除く）。
static bool next_frame_ok(const uint8_t *b, uint32_t n, uint32_t pos,
                          uint32_t fb, uint32_t rate, uint64_t file_size) {
    const uint32_t next = ((pos + fb));
    if (((uint64_t)next >= file_size))
        return true; // 最後のフレーム
    if (((next + 4u) > n))
        return false;
    uint32_t fb2, fs2, rate2, br2, ch2;
    return ((music_mp3_parse_header((b + next), (&fb2), (&fs2), (&rate2),
                                    (&br2), (&ch2)) &&
             (rate2 == rate)));
}

static uint32_t find_first_frame(const uint8_t *b, uint32_t n, uint32_t from,
                                 uint64_t file_size) {
    for (uint32_t p = from; ((p + 4u) <= n); (p++)) {
        uint32_t fb, fs, rate, br, ch;
        if ((!music_mp3_parse_header((b + p), (&fb), (&fs), (&rate), (&br),
                                     (&ch))))
            continue;
        if (next_frame_ok(b, n, p, fb, rate, file_size))
            return p;
    }
    for (uint32_t p = from; ((p + 4u) <= n);
         (p++)) { // 1 フレームしか無い（切れた）とき
        uint32_t fb, fs, rate, br, ch;
        if (music_mp3_parse_header((b + p), (&fb), (&fs), (&rate), (&br),
                                   (&ch)))
            return p;
    }
    return UINT32_MAX;
}

// Xing / Info / VBRI の頭。最初のフレームの中にある。
static void parse_vbr_header(const uint8_t *b, uint32_t n, uint32_t start,
                             uint32_t version, uint32_t channels,
                             music_mp3_meta_t *m) {
    const bool mpeg1 = ((version == 3u));
    const uint32_t side = ((mpeg1 ? ((channels == 1u) ? 17u : 32u)
                                  : ((channels == 1u) ? 9u : 17u)));
    uint32_t p = (((start + 4u) + side));
    if ((((p + 8u) <= n) &&
         ((!memcmp((b + p), "Xing", 4)) || (!memcmp((b + p), "Info", 4))))) {
        const uint32_t flags = rd32le(((b + p) + 4));
        p += 8u;
        if (((flags & 1u) && ((p + 4u) <= n))) {
            m->xing_frames = rd32le((b + p));
            p += 4u;
        }
        if (((flags & 2u) && ((p + 4u) <= n))) {
            m->xing_bytes = rd32le((b + p));
            p += 4u;
        }
        if (((flags & 4u) && ((p + 100u) <= n))) {
            memcpy(m->toc, (b + p), 100);
            m->has_toc = true;
        } // 後ろはもう読まない（2026-11-28、cppcheck）
    }
    p = ((start + 36u)); // VBRI はヘッダの 32 バイト後ろ
    if ((((p + 18u) <= n) && (!memcmp((b + p), "VBRI", 4)))) {
        const uint32_t bytes = rd32le(((b + p) + 10));
        const uint32_t frames = rd32le(((b + p) + 14));
        if (frames) {
            m->xing_frames = frames;
            m->xing_bytes = bytes;
            m->has_toc = false;
        }
    }
}

bool music_mp3_meta_scan(const uint8_t *buf, uint32_t len, uint64_t file_size,
                         music_mp3_meta_t *out) {
    if (((((!buf) || (!out)) || (!len)) || (!file_size)))
        return false;
    memset(out, 0, sizeof *out);
    out->audio_end =
        (((file_size > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)file_size));
    if (((uint64_t)len > file_size))
        len = (uint32_t)file_size;

    const uint32_t from = id3v2_skip(buf, len);
    if ((from >= len))
        return false;
    const uint32_t start = find_first_frame(buf, len, from, file_size);
    if ((start == UINT32_MAX))
        return false;

    uint32_t fb, fs, rate, br, ch;
    if ((!music_mp3_parse_header((buf + start), (&fb), (&fs), (&rate), (&br),
                                 (&ch))))
        return false;
    out->sample_rate = rate;
    out->frame_samples = fs;
    out->frame_bytes = fb;
    out->bitrate_kbps = br;
    out->channels = ch;
    out->audio_start = start;

    // Xing / VBRI を先に読む（最初のフレームが情報フレームなら走査から除く）
    parse_vbr_header(buf, len, start, ((buf[(start + 1)] >> 3) & 3u), ch, out);

    uint32_t p = start;
    uint32_t first_br = 0;
    bool first = true;
    while (((p + 4u) <= len)) {
        uint32_t f, s, r, bitrate, c;
        if ((!music_mp3_parse_header((buf + p), (&f), (&s), (&r), (&bitrate),
                                     (&c))))
            break;
        if ((((uint64_t)p + f) > file_size))
            break;
        if (((p + f) > len))
            break; // 窓の切れ目: 次の走査で数え直さない
        if ((!(first && out->xing_frames))) { // Xing の情報フレームは音ではない
            if ((!out->scan_frames))
                first_br = bitrate;
            else if ((bitrate != first_br))
                out->vbr = true;
            out->scan_frames++;
            out->scan_bytes += f;
        }
        first = false;
        p += f;
        if (((uint64_t)p >= file_size)) {
            out->complete = true;
            out->audio_end = (uint32_t)p;
            break;
        }
    }
    if ((((!out->complete) && ((uint64_t)len >= file_size)) &&
         (((uint64_t)p + 128u) >= file_size))) {
        out->complete = true; // ID3v1（ファイル全体を読めたときだけ）
        out->audio_end = p;   // タグの手前までを音として数える
    }
    return true;
}

static uint64_t audio_bytes(const music_mp3_meta_t *m, uint64_t file_size) {
    uint64_t end = ((m->audio_end ? m->audio_end : file_size));
    if ((end > file_size))
        end = file_size;
    return (((end > m->audio_start) ? (end - m->audio_start) : 0));
}

static uint64_t total_frames(const music_mp3_meta_t *m, uint64_t file_size) {
    if (m->xing_frames)
        return m->xing_frames;
    if ((m->complete && m->scan_frames))
        return m->scan_frames;
    if ((((!m->sample_rate) || (!m->scan_frames)) || (!m->scan_bytes)))
        return 0;
    const uint64_t bytes = audio_bytes(m, file_size);
    return (
        (((bytes * m->scan_frames) + (m->scan_bytes / 2u)) / m->scan_bytes));
}

uint32_t music_mp3_length_ms(const music_mp3_meta_t *m, uint64_t file_size,
                             bool *exact) {
    if (exact)
        *exact = false;
    if (((((!m) || (!m->sample_rate)) || (!m->frame_samples)) ||
         (file_size <= m->audio_start)))
        return 0;
    const uint64_t bytes = audio_bytes(m, file_size);
    uint64_t frames;
    bool ex = false;
    if (m->xing_frames) {
        frames = m->xing_frames;
        ex = true;
    } else if ((m->complete && m->scan_frames)) {
        frames = m->scan_frames;
        ex = true;
    } else if (((!m->vbr) && m->bitrate_kbps)) {
        const uint64_t ms = (((bytes * 8u) / m->bitrate_kbps));
        if (exact)
            *exact = true;
        return (((ms > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)ms));
    } else {
        frames = total_frames(m, file_size);
        ex = false;
    }
    if ((!frames))
        return 0;
    const uint64_t ms =
        ((((frames * m->frame_samples) * 1000u) / m->sample_rate));
    if (exact)
        *exact = ex;
    return (((ms > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)ms));
}

uint32_t music_mp3_seek_offset(const music_mp3_meta_t *m, uint64_t file_size,
                               uint32_t target_ms, uint64_t *frame_at) {
    if (frame_at)
        *frame_at = 0;
    if ((((!m) || (!m->sample_rate)) || (!m->frame_samples)))
        return 0;
    if ((file_size <= m->audio_start))
        return m->audio_start;

    const uint64_t target =
        ((((uint64_t)((target_ms > 0xFFFFFFFFu) ? 0xFFFFFFFFu : target_ms) *
           m->sample_rate) /
          1000u));
    const uint64_t target_frame = ((target / m->frame_samples));
    uint64_t bytes = audio_bytes(m, file_size);
    if ((m->xing_bytes && (m->xing_bytes < bytes)))
        bytes = m->xing_bytes;
    const uint64_t total = total_frames(m, file_size);

    uint64_t pos;
    uint64_t frame = 0;
    if ((m->has_toc && total)) {
        uint64_t idx = (((target_frame * 100u) / total));
        if ((idx > 99u))
            idx = 99u;
        pos = ((m->audio_start + (((uint64_t)m->toc[idx] * bytes) / 256u)));
        frame = ((((idx * total) / 100u) * m->frame_samples));
    } else if (((!m->vbr) && m->bitrate_kbps)) {
        // CBR: 時間とバイト数が比例する。フレームのパディングの分だけずれるが、
        // 呼び手が次のフレームヘッダへそろえて、1 フレーム余分に捨てる。
        pos =
            ((m->audio_start + (((uint64_t)target_ms * m->bitrate_kbps) / 8u)));
        frame = ((target_frame * m->frame_samples));
        if ((frame > m->frame_samples))
            frame -= m->frame_samples;
    } else {
        // VBR で Xing / VBRI が無い: 頭からデコードして捨てるしかない
        pos = m->audio_start;
        frame = 0;
    }
    if ((pos < m->audio_start))
        pos = m->audio_start;
    if ((pos >= file_size)) {
        pos = m->audio_start;
        frame = 0;
    }
    if (frame_at)
        *frame_at = frame;
    return (uint32_t)pos;
}

bool music_ogg_length(music_meta_read_fn read, void *user, uint32_t size,
                      uint8_t *tail, uint32_t tail_cap, uint64_t *samples) {
    if (((((!read) || (!tail)) || (!tail_cap)) || (size < 27u)))
        return false;
    uint32_t n = (((size < tail_cap) ? size : tail_cap));
    const uint32_t base = ((size - n));
    if (read(user, base, tail, n))
        return false;

    // 最後のページを後ろから探す。ページは「OggS」+ 27 バイトのヘッダ + セグメント表 + 中身。
    for (uint32_t i = (n - 27u);; (i--)) {
        if (((!memcmp((tail + i), "OggS", 4)) && (tail[(i + 4)] == 0u))) {
            const uint32_t segs = tail[(i + 26)];
            const uint32_t hdr = ((27u + segs));
            if (((i + hdr) <= n)) {
                uint32_t body = 0;
                for (uint32_t k = 0; (k < segs); (k++))
                    body += tail[((i + 27u) + k)];
                if ((((i + hdr) + body) <= n)) {
                    const uint64_t gran = rd64le(((tail + i) + 6));
                    if ((gran != UINT64_MAX)) {
                        if (samples)
                            *samples = gran;
                        return true;
                    }
                }
            }
        }
        if ((i == 0u))
            break;
    }
    return false;
}
