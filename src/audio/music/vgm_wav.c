// VGM / VGZ を 96kHz / 24bit ステレオの WAV に書き出す（2026-11-09、ユーザー指示: 実機で任意のファイルシステムへ）。
// 音は vgm_engine.c が 44.1kHz / 16bit で作り、ここで 96kHz へ補間して 24bit にする。
// 44.1k -> 96k は 320/147。320 相の 16 タップの窓付き sinc（Q14）で、入力のナイキスト（22.05kHz）まで通す。
// 書き込みは rbfs の流し書き（rbfs_write_stream_begin）。出力は数十〜百 MB になるので、丸ごと PSRAM には置かない。
// 【2026-11-13 精査】音を作るのは書き出しのタスク（呼び手）で、PSRAM の環（RING）へ先に作っておく。流し書きの pull は
// USB のタスクから呼ばれるので、そこでは環から写すだけにする（以前は pull の中で vgm_render と補間をしていて、
// USB のタスク（優先度 7）が 1 回の引き取りで数十 ms 塞がり、ほかの機器の転送とキーボードが遅れた）。環が空なら 0 を返し、
// 書き手は待つ（w_wait）。
#include "audio/music/vgm_engine.h"
#include "audio/music/vgm_wav.h"
#include "ruby/rbfs.h"
#include "miniz_tinfl.h"
#ifndef SGNANO_HOST_TEST
#include "rtos/m33beatos.h"
#include "pico/time.h"
#endif

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define OUT_RATE 96000u
#define IN_RATE 44100u
#define TAPS 16u
#define PHASES 320u // 96000 / 44100 = 320 / 147
#define IN_CHUNK 1024u
#define WAV_HDR 44u
#define VGM_MAX (12u * 1024u * 1024u)
#define RING (64u * 1024u) // 作った音の環（2 のべき乗。96kHz/24bit で約 114ms）
#define RING_FRAMES (RING / 6u)
#define STALL_MS 60000u // 書き手が 60 秒引き取らなければ止める

typedef struct {
    // 入力（VGM の 44.1kHz / 16bit の混ぜた音）
    uint32_t total_in, total_out, out_pos;
    uint32_t in_start, in_len;
    int16_t inbuf[(IN_CHUNK + TAPS) * 2];
    int16_t h[PHASES * TAPS];
    // 出力
    uint8_t hdr[WAV_HDR];
    uint8_t hdr_pos;
    uint32_t total_bytes, left;
    // 作った音の環（書き出しのタスクが head を進め、USB のタスクの pull が tail を進める。どちらも core1）
    uint8_t *ring;
    volatile uint32_t head, tail;
    volatile unsigned *progress;
    volatile bool *cancel;
    unsigned last_pct;
} render_t;

static render_t *R;
static char err_text[192]; // 失敗の理由（画面に出す。2026-11-09）

const char *vgm_wav_error(void) {
    return ((err_text[0] ? err_text : NULL));
}

static int fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err_text, sizeof err_text, fmt, ap);
    va_end(ap);
    printf("[render] %s\n", err_text);
    return -1;
}

static void le16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

// 320 相 x 16 タップの係数。位相 p のとき、入力の base + k - 7（k = 0..15）に掛ける。
static void make_table(render_t *r) {
    for (unsigned p = 0; (p < PHASES); (p++)) {
        const double frac = (((double)p / (double)PHASES));
        int32_t sum = 0;
        for (unsigned k = 0; (k < TAPS); (k++)) {
            const double t = (((double)((int)k - 7) - frac));
            const double s =
                (((t == 0.0) ? 1.0 : (sin((M_PI * t)) / (M_PI * t))));
            const double w =
                (((0.42 - (0.5 * cos((((2.0 * M_PI) * ((double)k + 0.5)) /
                                      (double)TAPS)))) +
                  (0.08 *
                   cos((((4.0 * M_PI) * ((double)k + 0.5)) / (double)TAPS)))));
            const double v = ((s * w));
            const int32_t q =
                (int32_t)((v * 16384.0) + ((v < 0.0) ? -0.5 : 0.5));
            r->h[((p * TAPS) + k)] = (int16_t)q;
            sum += q;
        }
        // 各相の直流利得を 1（Q14 の 16384）にそろえる
        r->h[((p * TAPS) + 7)] =
            (int16_t)(r->h[((p * TAPS) + 7)] + (int32_t)(16384 - sum));
    }
}

// 入力の need 番目までを inbuf に用意する（足りなければ vgm_render で作る）
static bool fill_input(render_t *r, uint32_t need) {
    while ((((r->in_start + r->in_len) <= (need + (TAPS / 2u))) &&
            ((r->in_start + r->in_len) < r->total_in))) {
        if ((r->in_len >= (IN_CHUNK + TAPS))) {
            memmove(r->inbuf, (r->inbuf + (IN_CHUNK * 2u)),
                    ((TAPS * 2u) * sizeof(int16_t)));
            r->in_start += IN_CHUNK;
            r->in_len = TAPS;
        }
        uint32_t want = (((IN_CHUNK + TAPS) - r->in_len));
        const uint32_t left = ((r->total_in - (r->in_start + r->in_len)));
        if ((want > left))
            want = left;
        if ((want > IN_CHUNK))
            want = IN_CHUNK;
        int16_t *dst = ((r->inbuf + (r->in_len * 2u)));
        uint32_t got = vgm_render(dst, want);
        if ((got < want))
            memset((dst + (got * 2u)), 0,
                   (((want - got) * 2u) * sizeof(int16_t)));
        r->in_len += want;
    }
    return (((r->in_start + r->in_len) > need));
}

static int32_t in_sample(render_t *r, int32_t idx, unsigned ch) {
    if (((idx < 0) || (idx >= (int32_t)r->total_in)))
        return 0;
    if ((((uint32_t)idx < r->in_start) ||
         ((uint32_t)idx >= (r->in_start + r->in_len)))) {
        if ((!fill_input(r, (uint32_t)idx)))
            return 0;
    }
    const uint32_t off = (((uint32_t)idx - r->in_start));
    return (((off < r->in_len) ? r->inbuf[((off * 2u) + ch)] : 0));
}

static void resample_frame(render_t *r, uint8_t out[6]) {
    const uint64_t pos =
        (((uint64_t)r->out_pos * 147u)); // 44.1kHz の位置（147/320）
    const uint32_t base = (uint32_t)(pos / PHASES);
    const unsigned phase = (unsigned)(pos % PHASES);
    int64_t al = 0, ar = 0;
    const int16_t *h = ((r->h + (phase * TAPS)));
    for (unsigned k = 0; (k < TAPS); (k++)) {
        const int32_t idx = ((((int32_t)base + (int32_t)k) - 7));
        al += (((int64_t)in_sample(r, idx, 0) * h[k]));
        ar += (((int64_t)in_sample(r, idx, 1) * h[k]));
    }
    int32_t l = (int32_t)(al >> 6); // Q14 -> 24bit（16bit x 256）
    int32_t rr = (int32_t)(ar >> 6);
    if ((l > 8388607))
        l = 8388607;
    else if ((l < -8388608))
        l = -8388608;
    if ((rr > 8388607))
        rr = 8388607;
    else if ((rr < -8388608))
        rr = -8388608;
    out[0] = (uint8_t)l;
    out[1] = (uint8_t)((uint32_t)l >> 8);
    out[2] = (uint8_t)((uint32_t)l >> 16);
    out[3] = (uint8_t)rr;
    out[4] = (uint8_t)((uint32_t)rr >> 8);
    out[5] = (uint8_t)((uint32_t)rr >> 16);
}

// USB のタスクから: 頭（44 バイト）を出したあとは、環にあるだけを写す（作らない）
static uint32_t pull(uint8_t *dst, uint32_t max) {
    render_t *r = R;
    uint32_t n = 0;
    if ((!r))
        return 0;
    if ((r->cancel && (*r->cancel))) {
        r->left = 0;
        return 0;
    }
    if ((((r->hdr_pos < WAV_HDR) && (n < max)) && r->left)) {
        uint32_t c = ((WAV_HDR - r->hdr_pos));
        if ((c > (max - n)))
            c = ((max - n));
        if ((c > r->left))
            c = r->left;
        memcpy((dst + n), (r->hdr + r->hdr_pos), c);
        n += c;
        r->hdr_pos = (uint8_t)(r->hdr_pos + c);
        r->left -= c;
    }
    if ((r->hdr_pos < WAV_HDR))
        return n;
    const uint32_t head = r->head;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint32_t tail = r->tail;
    while ((((n < max) && r->left) && (tail != head))) {
        const uint32_t off = ((tail & (RING - 1u)));
        uint32_t c = ((head - tail));
        if ((c > (RING - off)))
            c = ((RING - off)); // 環の端まで
        if ((c > (max - n)))
            c = ((max - n));
        if ((c > r->left))
            c = r->left;
        memcpy((dst + n), (r->ring + off), c);
        n += c;
        tail += c;
        r->left -= c;
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    r->tail = tail;
    if (r->progress) {
        const unsigned pct =
            ((r->total_bytes
                  ? (unsigned)(((uint64_t)(r->total_bytes - r->left) * 100u) /
                               r->total_bytes)
                  : 100u));
        *r->progress = pct;
    }
    return n;
}

// 書き出しのタスクから: 環の空きへ最大 budget フレーム作る。作れたフレーム数を返す
static uint32_t produce(render_t *r, uint32_t budget) {
    uint32_t made = 0;
    uint32_t head = r->head;
    while (((made < budget) && (r->out_pos < r->total_out))) {
        if (((RING - (head - r->tail)) < 6u))
            break; // 空きが 1 フレームぶん無い
        uint8_t f[6];
        resample_frame(r, f);
        for (unsigned k = 0; (k < 6u); (k++))
            r->ring[((head + k) & (RING - 1u))] = f[k];
        __atomic_thread_fence(__ATOMIC_RELEASE);
        head += 6u;
        r->head = head;
        r->out_pos++;
        made++;
    }
    return made;
}

static uint32_t now_ms(void) {
#ifdef SGNANO_HOST_TEST
    return 0;
#else
    return to_ms_since_boot(get_absolute_time());
#endif
}

static void nap(void) {
#ifndef SGNANO_HOST_TEST
    (void)mb_sleep_us(2000);
#endif
}

static void wav_header(uint8_t h[WAV_HDR], uint32_t data_bytes) {
    memcpy(h, "RIFF", 4);
    le32((h + 4), (36u + data_bytes));
    memcpy((h + 8), "WAVE", 4);
    memcpy((h + 12), "fmt ", 4);
    le32((h + 16), 16u);
    le16((h + 20), 1u);
    le16((h + 22), 2u);
    le32((h + 24), OUT_RATE);
    le32((h + 28), (OUT_RATE * 6u));
    le16((h + 32), 6u);
    le16((h + 34), 24u);
    memcpy((h + 36), "data", 4);
    le32((h + 40), data_bytes);
}

// .vgz を読みながら展開する（2026-11-16、積み残し #82）。以前は圧縮した中身を丸ごと読んでから、エンジンが展開したものを
// もう 1 つ取っていた（頂きは 圧縮 + 展開 + 0.1MB）。いまは 16KB ずつ読んで展開の置き場へ直に書く（頂きは 展開 + 約 27KB）。
// 戻り: 展開した VGM（a で取った、呼び手が f で返す）。NULL なら理由は err_text
#define WAV_GZ_IN (16u * 1024u)
static uint8_t *read_vgz_stream(const char *path, uint32_t *out_len,
                                void *(*a)(uint32_t), void (*f)(void *)) {
    rbfs_ra_t *pra = a(sizeof *pra); // 4KB あるのでスタックに置かない
    if ((!pra)) {
        (void)fail("out of memory to unpack the .vgz");
        return NULL;
    }
#define ra (*pra)
    if (vgm_ra_open(path, (&ra))) {
        f(pra);
        (void)fail("cannot open the input file");
        return NULL;
    }
    uint8_t h[512];
    const uint32_t hn = (((ra.size < sizeof h) ? ra.size : (uint32_t)sizeof h));
    uint8_t *u = NULL, *in = NULL;
    tinfl_decompressor *dc = NULL;
    const char *e = NULL;
    uint32_t isize = 0;
    if (((((rbfs_ra_read((&ra), 0, h, hn) || (hn < 18u)) || (h[0] != 0x1Fu)) ||
          (h[1] != 0x8Bu)) ||
         (h[2] != 8u)))
        e = "unknown gzip method";
    uint32_t p = 10;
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
        if ((((p >= hn) || (ra.size < (p + 8u))) ||
             rbfs_ra_read((&ra), (ra.size - 4u), t, 4)))
            e = "broken gzip header";
        else {
            isize = (((((uint32_t)t[0] | ((uint32_t)t[1] << 8)) |
                       ((uint32_t)t[2] << 16)) |
                      ((uint32_t)t[3] << 24)));
            if ((!isize))
                e = "broken gzip header";
            else if ((isize > VGM_MAX))
                e = "the unpacked VGM is bigger than PSRAM"; // ページで引く道へ（2026-11-16）
        }
    }
    // 小さいものを先に取る（大きい置き場の後ろに挟まって空きを割らないように）
    if (((!e) && ((!(in = a(WAV_GZ_IN))) || (!(dc = a(sizeof *dc))))))
        e = "out of memory to unpack the .vgz";
    if (((!e) && (!(u = a(isize)))))
        e = "out of memory for the unpacked VGM";
    if ((!e)) {
        tinfl_init(dc);
        const uint32_t in_end = ((ra.size - 8u));
        uint32_t rpos = p, out_n = 0;
        tinfl_status st = TINFL_STATUS_NEEDS_MORE_INPUT;
        while (((st == TINFL_STATUS_NEEDS_MORE_INPUT) ||
                (st == TINFL_STATUS_HAS_MORE_OUTPUT))) {
            const uint32_t want =
                ((((in_end - rpos) < WAV_GZ_IN) ? (in_end - rpos) : WAV_GZ_IN));
            if ((want && rbfs_ra_read((&ra), rpos, in, want))) {
                e = "cannot read the input";
                break;
            }
            size_t in_n = want, o_n = ((isize - out_n));
            st = tinfl_decompress(
                dc, in, (&in_n), u, (u + out_n), (&o_n),
                (TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF |
                 (((rpos + want) < in_end) ? TINFL_FLAG_HAS_MORE_INPUT : 0u)));
            rpos += (uint32_t)in_n;
            out_n += (uint32_t)o_n;
            if (((!want) && (st == TINFL_STATUS_NEEDS_MORE_INPUT)))
                break;
            // 進まない（入力も出力も 0）なら抜ける（2026-12-05、意地悪テスト。末尾の大きさが中身より小さい
            // 壊れた .vgz で出力がいっぱいになり、HAS_MORE_OUTPUT のまま回り続けて読み込みが終わらなかった）
            if (((!in_n) && (!o_n)))
                break;
            nap(); // 展開は数秒かかることがある。ほかのタスクに順番を回す
        }
        if (((!e) && ((st != TINFL_STATUS_DONE) || (out_n != isize))))
            e = "the .vgz could not be unpacked";
    }
    if (in)
        f(in);
    if (dc)
        f(dc);
    rbfs_ra_close((&ra));
#undef ra
    f(pra);
    if (e) {
        if (u)
            f(u);
        (void)fail("%s", e);
        return NULL;
    }
    *out_len = isize;
    return u;
}

// ---------------- PSRAM に入らない曲（2026-11-16、積み残し #82、ユーザー指示）----------------
// 曲を丸ごと持たず、vgm_open_src で 4KB のページずつ引く。.vgz は一時ファイルへ展開してから引く。
// 流し書き（rbfs_write_stream_*）の間はほかのファイルを読めないので、出力も「大きさを決めて作り、その場へ書く」形にする

// 0 で埋めたファイルを作る口・.vgz を作業ファイルへ展開する口は vgm_unpack.c（オーバーレイの外。MP3 の道はオーバーレイを写す前に呼ぶ）
static int src_read(void *user, uint32_t off, uint8_t *dst, uint32_t n) {
    return ((rbfs_ra_read((rbfs_ra_t *)user, off, dst, n) ? -1 : 0));
}

// 書き出しの本体（ページで引く道）。出力はその場へ 32KB ずつ書く
#define OUT_CHUNK (32u * 1024u)
static int render_paged(const char *in_path, const char *out_path, bool gz,
                        void *(*a)(uint32_t), void (*f)(void *),
                        volatile unsigned *progress,
                        const volatile bool *cancel) {
    char work[260];
    const char *src_path = in_path;
    if (gz) {
        vgm_work_path(out_path, work, sizeof work);
        if (vgm_unpack_to_file(in_path, work, a, f, cancel, NULL))
            return fail("%s", vgm_unpack_error());
        src_path = work;
    }
    // rbfs_ra_t は置き場の並び（4KB）を持つので、スタックに置かない（2026-11-16: 書き出しのタスクのスタックがあふれた）
    rbfs_ra_t *psra = a(sizeof *psra), *pora = a(sizeof *pora);
#define sra (*psra)
#define ora (*pora)
    bool sra_open = false, ora_open = false;
    uint8_t *ob = NULL;
    int rc = 0;
    if (((!psra) || (!pora))) {
        rc = fail("out of memory for the renderer");
        goto out;
    }
    if (vgm_ra_open(src_path, (&sra))) {
        rc = fail("cannot open the VGM");
        goto out;
    }
    sra_open = true;
    {
        const vgm_src_t src = {sra.size, src_read, (&sra)};
        const char *e = vgm_open_src((&src), vgm_page_cache_bytes());
        if (e) {
            rc = fail("cannot read the VGM: %s", e);
            goto out;
        }
    }
    vgm_set_loops(1);
    {
        const vgm_info_t *info = vgm_info();
        R->total_in = ((info ? info->total_samples : 0u));
    }
    if ((!R->total_in)) {
        rc = fail("the VGM has no total length");
        goto out;
    }
    R->total_out = (uint32_t)((((uint64_t)R->total_in * 320u) + 73u) / 147u);
    {
        const uint64_t data_bytes = (((uint64_t)R->total_out * 6u)),
                       total = ((data_bytes + WAV_HDR));
        if ((total > 0xFFFFFFFFu)) {
            rc = fail("the WAV would be too big (%lu MB)",
                      (unsigned long)(total / (1024u * 1024u)));
            goto out;
        }
        R->total_bytes = (uint32_t)total;
        wav_header(R->hdr, (uint32_t)data_bytes);
        printf(
            "[render] %s -> %s (paged): %lu Hz, 24 bit, %lu frames, %lu MB\n",
            in_path, out_path, (unsigned long)OUT_RATE,
            (unsigned long)R->total_out,
            (unsigned long)(total / (1024u * 1024u)));
    }
    {
        const rbfs_err_t ce = vgm_create_sized(
            out_path, R->total_bytes); // 先に大きさを決めて作る（0 で埋める）
        if (ce) {
            const char *w = rbfs_last_why();
            rc = fail("cannot write the file: %s", (w ? w : rbfs_strerror(ce)));
            goto out;
        }
    }
    if (vgm_ra_open(out_path, (&ora))) {
        rc = fail("cannot open the WAV");
        goto out;
    }
    ora_open = true;
    if ((!(ob = a(OUT_CHUNK)))) {
        rc = fail("out of memory for the output");
        goto out;
    }
    memcpy(ob, R->hdr, WAV_HDR);
    {
        uint32_t fill = WAV_HDR, wpos = 0;
        R->out_pos = 0;
        R->in_start = ((R->in_len = 0));
        R->last_pct = 0;
        while ((R->out_pos < R->total_out)) {
            if ((cancel && (*cancel))) {
                rc = fail("canceled");
                goto out;
            }
            uint8_t fr[6];
            resample_frame(R, fr);
            R->out_pos++;
            for (unsigned k = 0; (k < 6u); (k++)) {
                ob[(fill++)] = fr[k];
                if ((fill == OUT_CHUNK)) {
                    if (rbfs_ra_write((&ora), wpos, ob, OUT_CHUNK)) {
                        rc = fail("write failed");
                        goto out;
                    }
                    wpos += OUT_CHUNK;
                    fill = 0;
                    if (vgm_read_error()) {
                        rc = fail("cannot read the VGM (in the middle)");
                        goto out;
                    }
                    const unsigned pct =
                        (unsigned)(((uint64_t)R->out_pos * 100u) /
                                   R->total_out);
                    if (progress)
                        *progress = pct;
                    if ((pct >= (R->last_pct + 10u))) {
                        R->last_pct = pct;
                        printf("[render] %u%%\n", pct);
                    }
                    nap();
                }
            }
        }
        if ((fill && rbfs_ra_write((&ora), wpos, ob, fill))) {
            rc = fail("write failed");
            goto out;
        } // 最後は端数でよい（ファイルの終わり）
    }
    if (progress)
        *progress = 100;
    printf("[render] done (paged)\n");
out:
    vgm_close();
    if (ob)
        f(ob);
    if (ora_open)
        rbfs_ra_close((&ora));
    if (sra_open)
        rbfs_ra_close((&sra));
    if (psra)
        f(psra);
    if (pora)
        f(pora);
#undef sra
#undef ora
    if (gz)
        (void)rbfs_delete(work);
    if ((rc && strcmp(out_path, in_path)))
        (void)rbfs_delete(out_path);
    return rc;
}

// 戻り: 0 = 終わった、負 = 失敗（理由は printf）
int vgm_wav_render(const char *in_path, const char *out_path,
                   void *(*a)(uint32_t), void (*f)(void *),
                   void *(*af)(uint32_t), void (*ff)(void *),
                   volatile unsigned *progress, volatile bool *cancel) {
    err_text[0] = 0;
    if (((((((!in_path) || (!out_path)) || (!a)) || (!f)) || (!af)) || (!ff)))
        return fail("internal error");
    if (progress)
        *progress = 0;

    bool is_dir = false;
    uint32_t size = 0;
    if ((rbfs_stat(in_path, (&is_dir), (&size)) || is_dir))
        return fail("cannot open the input file");
    if (((!size) || (size > VGM_PAGED_MAX)))
        return fail("the input file is too big (%u bytes)", (unsigned)size);
    uint8_t head[2] = {0, 0};
    {
        rbfs_ra_t *ra = a(
            sizeof *ra); // 4KB あるのでスタックに置かない（書き出しのタスクのスタックは 16KB）
        if ((!ra))
            return fail("out of memory");
        if (vgm_ra_open(in_path, ra)) {
            f(ra);
            return fail("cannot open the input file");
        }
        (void)rbfs_ra_read(ra, 0, head, ((size >= 2u) ? 2u : (uint32_t)size));
        rbfs_ra_close(ra);
        f(ra);
    }
    const bool gz = (((head[0] == 0x1Fu) && (head[1] == 0x8Bu)));
    uint8_t *data;
    bool paged = false;
    if (gz) { // .vgz: 読みながら展開する（展開したものだけを持つ）
        uint32_t ulen = 0;
        data = read_vgz_stream(in_path, (&ulen), a, f);
        if ((!data))
            paged = true; // PSRAM に入らない: ページで引く道へ（2026-11-16）
        size = ulen;
    } else {
        data = (((size <= VGM_MAX)
                     ? a(size)
                     : NULL)); // 大きいものは取りに行かずにページで引く
        if ((!data))
            paged = true;
    }
    if (paged) {
        R = a(sizeof *R);
        if ((!R))
            return fail("out of memory for the renderer");
        memset(R, 0, sizeof *R);
        R->progress = progress;
        R->cancel = cancel;
        make_table(R);
        const vgm_mem_t pm = {a, f, af, ff};
        vgm_set_mem((&pm));
        printf("[render] the VGM does not fit in PSRAM: reading it in pages\n");
        const int rc =
            render_paged(in_path, out_path, gz, a, f, progress, cancel);
        f(R);
        R = NULL;
        return rc;
    }
    if ((!gz)) {
        uint32_t got = 0;
        const rbfs_err_t re = rbfs_read(in_path, data, size, (&got));
        if ((re || (got != size))) {
            f(data);
            const char *w = rbfs_last_why();
            return fail("cannot read the input: %s",
                        (w ? w : rbfs_strerror((re ? re : RBFS_EIO))));
        }
    }

    R = a(sizeof *R);
    if ((!R)) {
        f(data);
        return fail("out of memory for the renderer");
    }
    memset(R, 0, sizeof *R);
    if ((!(R->ring = a(RING)))) {
        f(R);
        R = NULL;
        f(data);
        return fail("out of memory for the renderer");
    }
    R->progress = progress;
    R->cancel = cancel;
    make_table(R);

    const vgm_mem_t mem = {a, f, af, ff};
    vgm_set_mem((&mem));
    const char *e = vgm_open(data, size);
    if (e) {
        vgm_close();
        f(R->ring);
        f(R);
        R = NULL;
        f(data);
        return fail("cannot read the VGM: %s", e);
    }
    // .vgz も展開したもの（data）を渡すので、エンジンは写さずに使う。data は終わるまで持ち、最後に返す
    vgm_set_loops(1); // ファイルを 1 回とおす（ループの所も 1 回）
    const vgm_info_t *info = vgm_info();
    R->total_in = ((info ? info->total_samples : 0u));
    if ((!R->total_in)) {
        vgm_close();
        f(R->ring);
        f(R);
        R = NULL;
        if (data)
            f(data);
        return fail("the VGM has no total length");
    }
    R->total_out = (uint32_t)((((uint64_t)R->total_in * 320u) + 73u) / 147u);
    const uint64_t data_bytes = (((uint64_t)R->total_out * 6u));
    const uint64_t total = ((data_bytes + WAV_HDR));
    if ((total > 0xFFFFFFFFu)) {
        vgm_close();
        f(R->ring);
        f(R);
        R = NULL;
        if (data)
            f(data);
        return fail("the WAV would be too big (%lu MB)",
                    (unsigned long)(total / (1024u * 1024u)));
    }
    R->total_bytes = (uint32_t)total;
    R->left = R->total_bytes;
    wav_header(R->hdr, (uint32_t)data_bytes);
    R->out_pos = 0;
    R->in_start = ((R->in_len = 0));
    R->hdr_pos = 0;
    R->last_pct = 0;
    printf("[render] %s -> %s: %lu Hz, 24 bit, %lu frames, %lu MB\n", in_path,
           out_path, (unsigned long)OUT_RATE, (unsigned long)R->total_out,
           (unsigned long)(total / (1024u * 1024u)));

    const rbfs_err_t be =
        rbfs_write_stream_begin(out_path, R->total_bytes, pull);
    if (be) {
        const char *w = rbfs_last_why();
        vgm_close();
        f(R->ring);
        f(R);
        R = NULL;
        if (data)
            f(data);
        return fail("cannot write the file: %s", (w ? w : rbfs_strerror(be)));
    }
    // 環へ作り続ける。書き手が引き取らないまま 60 秒たったら止める（end の待ちにも時間の上限がある）
    uint32_t last_tail = R->tail, t_last = now_ms();
    while ((!rbfs_write_stream_done())) {
        if ((cancel && (*cancel))) {
            rbfs_write_stream_request_cancel();
            break;
        }
        if ((!produce(R, 512u)))
            nap();
        const uint32_t pct =
            ((R->total_out
                  ? (uint32_t)(((uint64_t)R->out_pos * 100u) / R->total_out)
                  : 100u));
        if ((pct >= (R->last_pct + 10u))) {
            R->last_pct = pct;
            printf("[render] %u%%\n", (unsigned)pct);
        }
        const uint32_t t = now_ms();
        if ((R->tail != last_tail)) {
            last_tail = R->tail;
            t_last = t;
        } else if (((t - t_last) > STALL_MS)) {
            rbfs_write_stream_request_cancel();
            break;
        }
    }
    const rbfs_err_t ee = rbfs_write_stream_end();
    const bool failed = rbfs_write_stream_failed();
    if ((ee || failed)) {
        const char *w = rbfs_last_why();
        const int rc =
            (((cancel && (*cancel))
                  ? fail("canceled")
                  : fail("write failed: %s",
                         (w ? w : rbfs_strerror((ee ? ee : RBFS_EIO))))));
        vgm_close();
        f(R->ring);
        f(R);
        R = NULL;
        if (data)
            f(data);
        if (strcmp(out_path, in_path))
            (void)rbfs_delete(
                out_path); // 途中までの WAV を残さない（2026-11-09。入力と同じ道は消さない）
        return rc;
    }
    if (progress)
        *progress = 100;
    printf("[render] done (%lu MB)\n",
           (unsigned long)(total / (1024u * 1024u)));
    vgm_close();
    f(R->ring);
    f(R);
    R = NULL;
    if (data)
        f(data);
    return 0;
}
