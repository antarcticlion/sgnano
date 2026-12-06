// PSID / RSID の頭の読み取り（SPEC_sidplay.md §4）。
#include "sidfile.h"

#include <stdio.h>
#include <string.h>

static uint16_t be16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}
static uint32_t be32(const uint8_t *p) {
    return ((((((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)) |
              ((uint32_t)p[2] << 8)) |
             p[3]));
}

// Latin-1 の 32 バイトを UTF-8 にする。0 終端とは限らないので、0 と末尾の空白を落とす。
static void latin1_to_utf8(const uint8_t *src, unsigned n, char *dst,
                           unsigned dst_n) {
    unsigned o = 0;
    while ((n && ((src[(n - 1)] == 0) || (src[(n - 1)] == ' '))))
        n--;
    for (unsigned i = 0; ((i < n) && ((o + 2) < dst_n)); (i++)) {
        const unsigned c = src[i];
        if ((c < 0x80))
            dst[(o++)] = (char)c;
        else {
            dst[(o++)] = (char)(0xC0 | (c >> 6));
            dst[(o++)] = (char)(0x80 | (c & 0x3F));
        }
    }
    dst[o] = 0;
}

bool sidfile_parse(const uint8_t *file, uint32_t size, sid_file_t *o, char *err,
                   unsigned err_n) {
    memset(o, 0, sizeof *o);
    if (((!file) || (size < 4))) {
        snprintf(err, err_n, "file is too short");
        return false;
    }
    const bool psid = ((memcmp(file, "PSID", 4) == 0));
    const bool rsid = ((memcmp(file, "RSID", 4) == 0));
    if (((!psid) && (!rsid))) {
        snprintf(err, err_n, "not a PSID/RSID file");
        return false;
    }
    o->rsid = rsid;
    if ((size < 8)) {
        snprintf(err, err_n, "truncated header");
        return false;
    }
    o->version = be16((file + 4));
    if (((o->version < 1) || (o->version > 4))) {
        snprintf(err, err_n, "unsupported PSID version %u", o->version);
        return false;
    }
    const unsigned hdr = (((o->version == 1) ? 0x76u : 0x7Cu));
    if ((size < hdr)) {
        snprintf(err, err_n, "truncated header (v%u needs 0x%X)", o->version,
                 hdr);
        return false;
    }

    o->data_offset = be16((file + 6));
    if (((o->data_offset < hdr) || (o->data_offset >= size))) {
        snprintf(err, err_n, "bad data offset 0x%04X", o->data_offset);
        return false;
    }
    o->load = be16((file + 0x08));
    o->init = be16((file + 0x0A));
    o->play = be16((file + 0x0C));
    o->songs = be16((file + 0x0E));
    o->start_song = be16((file + 0x10));
    o->speed = be32((file + 0x12));
    latin1_to_utf8((file + 0x16), 32, o->title, sizeof o->title);
    latin1_to_utf8((file + 0x36), 32, o->author, sizeof o->author);
    latin1_to_utf8((file + 0x56), 32, o->released, sizeof o->released);
    if ((o->version >= 2)) {
        o->flags = be16((file + 0x76));
        o->start_page = file[0x78];
        o->pages = file[0x79];
    }
    if ((o->version >= 3))
        o->sid2 = file[0x7A];
    if ((o->version >= 4))
        o->sid3 = file[0x7B];
    // 2SID / 3SID の番地（2026-11-22）。頭の値は「番地 / 16」で、0xD000 からの 32 バイト単位。
    o->sid_addr[0] = 0xD400;
    if (o->sid2) {
        const uint16_t a = (uint16_t)(0xD000u + ((uint16_t)o->sid2 << 4));
        if ((((a < 0xD400u) || (a > 0xDF00u)) || (a & 0x1Fu))) {
            snprintf(err, err_n, "bad SID2 address 0x%04X", a);
            return false;
        }
        o->sid_addr[1] = a;
    }
    if (o->sid3) {
        if ((!o->sid2)) {
            snprintf(err, err_n, "SID3 without SID2");
            return false;
        }
        const uint16_t a = (uint16_t)(0xD000u + ((uint16_t)o->sid3 << 4));
        if ((((a < 0xD400u) || (a > 0xDF00u)) || (a & 0x1Fu))) {
            snprintf(err, err_n, "bad SID3 address 0x%04X", a);
            return false;
        }
        o->sid_addr[2] = a;
    }
    // 32 バイトの範囲が重ならないこと
    if ((o->sid_addr[1] && (o->sid_addr[1] < (o->sid_addr[0] + 0x20u)))) {
        snprintf(err, err_n, "SID1 and SID2 overlap");
        return false;
    }
    if ((o->sid_addr[2] &&
         ((o->sid_addr[2] < (o->sid_addr[0] + 0x20u)) ||
          (o->sid_addr[1] && (o->sid_addr[2] < (o->sid_addr[1] + 0x20u)))))) {
        snprintf(err, err_n, "SID3 overlaps another SID");
        return false;
    }

    if ((o->songs == 0))
        o->songs = 1;
    if ((o->songs > SID_MAX_SONGS)) {
        snprintf(err, err_n, "too many songs (%u)", o->songs);
        return false;
    }
    if ((o->start_song == 0))
        o->start_song = 1;
    if ((o->start_song > o->songs)) {
        snprintf(err, err_n, "bad start song %u", o->start_song);
        return false;
    }

    // MUS の形は扱わない（v2 以降の bit0）。
    if (((o->version >= 2) && (o->flags & 0x0001))) {
        snprintf(err, err_n, "MUS format is not supported");
        return false;
    }

    uint32_t off = o->data_offset;
    uint16_t load = o->load;
    if ((load == 0)) {
        if (((off + 2) > size)) {
            snprintf(err, err_n, "truncated load address");
            return false;
        }
        load = (uint16_t)(file[off] |
                          (file[(off + 1)] << 8)); // ここだけリトルエンディアン
        off += 2;
    }
    if ((load == 0)) {
        snprintf(err, err_n, "load address is 0");
        return false;
    }
    o->load_addr = load;
    o->load = load;
    const uint32_t len = ((size - off));
    if ((len == 0)) {
        snprintf(err, err_n, "no data");
        return false;
    }
    if ((len > (0x10000u - load))) {
        snprintf(err, err_n, "data does not fit in 64 KB");
        return false;
    }
    o->data = ((file + off));
    o->data_len = (uint16_t)len;
    if ((o->init == 0))
        o->init = load;
    if (((o->init < load) || ((uint32_t)o->init >= ((uint32_t)load + len)))) {
        snprintf(err, err_n, "init address is outside the data");
        return false;
    }
    if ((o->play &&
         ((o->play < load) || ((uint32_t)o->play >= ((uint32_t)load + len))))) {
        snprintf(err, err_n, "play address is outside the data");
        return false;
    }
    return true;
}

int sidfile_clock(const sid_file_t *f) {
    const unsigned c = (((f->flags >> 2) & 3)); // 1 = PAL, 2 = NTSC, 3 = either
    return (((c == 2) ? 2 : 1));
}

int sidfile_model_n(const sid_file_t *f, unsigned idx) {
    // bit4-5 = 1 台目、bit6-7 = 2 台目、bit8-9 = 3 台目（1 = 6581, 2 = 8580, 3 = either）
    const unsigned m =
        (((f->flags >> (4u + (2u * ((idx > 2) ? 2u : idx)))) & 3u));
    return (((m == 2) ? 2 : 1));
}

int sidfile_model(const sid_file_t *f) {
    return sidfile_model_n(f, 0);
}

unsigned sidfile_sid_count(const sid_file_t *f) {
    if (f->sid_addr[2])
        return 3;
    if (f->sid_addr[1])
        return 2;
    return 1;
}

uint16_t sidfile_sid_addr(const sid_file_t *f, unsigned idx) {
    return (((idx < 3) ? f->sid_addr[idx] : 0));
}

bool sidfile_song_is_cia(const sid_file_t *f, unsigned song) {
    if ((f->version < 2))
        return false;
    const unsigned bit = ((song ? (song - 1) : 0));
    const unsigned b = (((bit < 32) ? bit : 31)); // 32 曲目以降は 32 曲目の値
    return ((((f->speed >> b) & 1u) != 0));
}
