// PSRAM に入らない VGM の書き出しの部品（2026-11-16、積み残し #82）: 0 で埋めたファイルを作る・.vgz を作業ファイルへ展開する。
// オーバーレイ（.music_ovl）の外に置く: MP3 の道（music_pcm_open）はオーバーレイを写す前に .vgz を展開する。フラッシュ（ld/placement.cmake）
#include "audio/music/vgm_wav.h"
#include "ruby/rbfs.h"
#include "miniz_tinfl.h"
#include "pico.h"
#ifndef SGNANO_HOST_TEST
#include "rtos/m33beatos.h"
#endif
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define WAV_GZ_IN (16u * 1024u)
static char uerr[160];
// ページのキャッシュの大きさ（2026-11-16）: PSRAM のいちばん大きい空きから 768KB を残し、256KB〜4MB（大きい ROM を 32 声が
// ばらばらに読むので、多いほど USB の読み直しが減る）
uint32_t vgm_page_cache_bytes(void) {
#ifdef SGNANO_HOST_TEST
    return ((1024u * 1024u));
#else
    extern size_t pmem_free_largest(void);
    const size_t big = pmem_free_largest();
    size_t c = (((big > (768u * 1024u)) ? (big - (768u * 1024u)) : 0u));
    if ((c > ((4u * 1024u) * 1024u)))
        c = (((4u * 1024u) * 1024u));
    if ((c < (256u * 1024u)))
        c = ((256u * 1024u));
    return (uint32_t)(c & (~(uint32_t)0xFFFFu));
#endif
}
// 開く（2026-11-16）: SRAM の受け場が取れなければ PSRAM の受け場で
int vgm_ra_open(const char *path, void *hv) {
    rbfs_ra_t *h = hv;
    rbfs_err_t r = rbfs_ra_open(path, h);
    if ((r == RBFS_ENOMEM))
        r = rbfs_ra_open_psram(path, h);
    if (r)
        printf("[render] %s: %s\n", path, rbfs_strerror(r));
    return (int)r;
}
const char *vgm_unpack_error(void) {
    return ((uerr[0] ? uerr : "cannot unpack the .vgz"));
}
static int fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(uerr, sizeof uerr, fmt, ap);
    va_end(ap);
    printf("[render] %s\n", uerr);
    return -1;
}
static void nap(void) {
#ifndef SGNANO_HOST_TEST
    (void)mb_sleep_us(2000);
#endif
}

// 0 で埋めた size バイトのファイルを作る（流し書き。ふつうの書き込みと同じ速さで、その分だけ時間がかかる）
static volatile uint32_t zf_left;
static uint32_t __not_in_flash_func(zero_pull)(uint8_t *dst, uint32_t max) {
    const uint32_t n = (((zf_left < max) ? zf_left : max));
    for (uint32_t i = 0; (i < n); (i++))
        dst[i] = 0;
    zf_left -= n;
    return n;
}
rbfs_err_t vgm_create_sized(const char *path, uint32_t size) {
    zf_left = size;
    rbfs_err_t e = rbfs_write_stream_begin(path, size, zero_pull);
    if ((!e))
        e = rbfs_write_stream_end();
    return e;
}

// .vgz を tmp_path へ展開する（展開の窓は 32KB の巡回の受け場。書き込みはその場へ 32KB ずつ）。0 = できた
#define UNZ_DICT TINFL_LZ_DICT_SIZE // 32KB（512 の倍数）
int vgm_unpack_to_file(const char *gz_path, const char *tmp_path,
                       void *(*a)(uint32_t), void (*f)(void *),
                       const volatile bool *cancel, uint32_t *out_len) {
    // rbfs_ra_t は置き場の並び（4KB）を持つので、スタックに置かない（2026-11-16: 書き出しのタスクのスタックがあふれた）
    rbfs_ra_t *pin = a(sizeof *pin), *pout = a(sizeof *pout);
    if (((!pin) || (!pout))) {
        if (pin)
            f(pin);
        if (pout)
            f(pout);
        return fail("out of memory to unpack the .vgz");
    }
#define in (*pin)
#define out (*pout)
    if (vgm_ra_open(gz_path, (&in))) {
        f(pin);
        f(pout);
        return fail("cannot open the input file");
    }
    uint8_t h[512];
    const uint32_t hn = (((in.size < sizeof h) ? in.size : (uint32_t)sizeof h));
    const char *e = NULL;
    uint32_t isize = 0, p = 10;
    if (((((rbfs_ra_read((&in), 0, h, hn) || (hn < 18u)) || (h[0] != 0x1Fu)) ||
          (h[1] != 0x8Bu)) ||
         (h[2] != 8u)))
        e = "unknown gzip method";
    if ((!e)) {
        const uint8_t flg = h[3];
        if ((flg & 4u))
            p += ((2u + (uint32_t)(h[10] | (h[11] << 8))));
        if ((flg & 8u)) {
            while (((p < hn) && h[p]))
                p++;
            p++;
        }
        if ((flg & 16u)) {
            while (((p < hn) && h[p]))
                p++;
            p++;
        }
        if ((flg & 2u))
            p += 2u;
        uint8_t t[4];
        if ((((p >= hn) || (in.size < (p + 8u))) ||
             rbfs_ra_read((&in), (in.size - 4u), t, 4)))
            e = "broken gzip header";
        else
            isize = (((((uint32_t)t[0] | ((uint32_t)t[1] << 8)) |
                       ((uint32_t)t[2] << 16)) |
                      ((uint32_t)t[3] << 24)));
        if (((!e) && ((!isize) || (isize > 0x7FFFFFFFu))))
            e = "broken gzip header";
        // 末尾の大きさが入力から伸びうる大きさ（deflate は 1032 倍まで）か、ページで引ける 256MB を
        // 越えるなら断る（2026-12-05、意地悪テスト。4KB の壊れた .vgz が 1.9GB と名乗り、作業ファイルを
        // その大きさで作りに行って戻らなかった）
        if (((!e) && (((uint64_t)isize > (((uint64_t)in.size * 1032u) + 65536u)) ||
                      (isize > (256u * 1024u * 1024u)))))
            e = "broken gzip header (impossible size)";
    }
    if (e) {
        rbfs_ra_close((&in));
        f(pin);
        f(pout);
        return fail("%s", e);
    }
    printf("[render] unpacking %s (%lu bytes) to %s\n", gz_path,
           (unsigned long)isize, tmp_path);
    rbfs_err_t we = vgm_create_sized(tmp_path, isize);
    if (we) {
        rbfs_ra_close((&in));
        f(pin);
        f(pout);
        const char *w = rbfs_last_why();
        return fail("cannot make the work file: %s",
                    (w ? w : rbfs_strerror(we)));
    }
    if (vgm_ra_open(tmp_path, (&out))) {
        rbfs_ra_close((&in));
        f(pin);
        f(pout);
        (void)rbfs_delete(tmp_path);
        return fail("cannot open the work file");
    }
    uint8_t *ib = a(WAV_GZ_IN), *dict = a(UNZ_DICT);
    tinfl_decompressor *dc = a(sizeof *dc);
    if ((((!ib) || (!dict)) || (!dc)))
        e = "out of memory to unpack the .vgz";
    if ((!e)) {
        tinfl_init(dc);
        const uint32_t in_end = ((in.size - 8u));
        uint32_t
            rpos = p,
            total = 0, dpos = 0,
            wpos =
                0; // dpos = 窓の中で次に書く所、wpos = 書き出し済みのファイルの位置
        uint32_t avail = 0; // ib の中の残り
        uint32_t ib_off = 0;
        for (;;) {
            if ((cancel && (*cancel))) {
                e = "canceled";
                break;
            }
            if (((!avail) && (rpos < in_end))) {
                const uint32_t want =
                    ((((in_end - rpos) < WAV_GZ_IN) ? (in_end - rpos)
                                                    : WAV_GZ_IN));
                if (rbfs_ra_read((&in), rpos, ib, want)) {
                    e = "cannot read the input";
                    break;
                }
                rpos += want;
                avail = want;
                ib_off = 0;
            }
            size_t in_n = avail, o_n = ((UNZ_DICT - dpos));
            const tinfl_status st = tinfl_decompress(
                dc, (ib + ib_off), (&in_n), dict, (dict + dpos), (&o_n),
                ((rpos < in_end) ? TINFL_FLAG_HAS_MORE_INPUT : 0u));
            ib_off += (uint32_t)in_n;
            avail -= (uint32_t)in_n;
            dpos += (uint32_t)o_n;
            total += (uint32_t)o_n;
            if (((dpos == UNZ_DICT) ||
                 ((st == TINFL_STATUS_DONE) &&
                  dpos))) { // 窓がいっぱい（か終わり）: 書いた所までその場へ
                const uint32_t n = ((dpos - (wpos % UNZ_DICT)));
                if ((n && rbfs_ra_write((&out), wpos,
                                        (dict + (wpos % UNZ_DICT)), n))) {
                    e = "cannot write the work file";
                    break;
                }
                wpos += n;
                if ((dpos == UNZ_DICT))
                    dpos = 0;
            }
            if ((st == TINFL_STATUS_DONE))
                break;
            if ((st < 0)) {
                e = "the .vgz could not be unpacked";
                break;
            }
            if ((((st == TINFL_STATUS_NEEDS_MORE_INPUT) && (!avail)) &&
                 (rpos >= in_end))) {
                e = "the .vgz could not be unpacked";
                break;
            }
            nap();
        }
        if (((!e) && (total != isize)))
            e = "the .vgz could not be unpacked";
    }
    if (ib)
        f(ib);
    if (dict)
        f(dict);
    if (dc)
        f(dc);
    rbfs_ra_close((&in));
    rbfs_ra_close((&out));
    f(pin);
    f(pout);
#undef in
#undef out
    if (e) {
        (void)rbfs_delete(tmp_path);
        return fail("%s", e);
    }
    if (out_len)
        *out_len = isize;
    return 0;
}

// 作業ファイルの名前: 出力と同じフォルダの "~vgmwork.vgm"
void vgm_work_path(const char *near_path, char *out, unsigned n) {
    const char *sl = strrchr(near_path, '/');
    const unsigned dir = ((sl ? (unsigned)((sl - near_path) + 1) : 0u));
    snprintf(out, n, "%.*s~vgmwork.vgm", (int)dir, near_path);
}
