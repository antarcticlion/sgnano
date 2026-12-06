// 負荷試験（stress.sgx、2026-10-31、ユーザー指示: 実機の標準の試し）。mode3.sgx と同じ画面モード 3（テキスト + ローレゾ + CLUT8 の FB）で、
//   - 描画の負荷: 毎フレーム FB に塗りつぶしの矩形・三角形・線を描き、ローレゾの BG 2 面をスクロールし、64x64 のオブジェクトを飛び回らせる
//   - オブジェクトの数: 24 個から始め、0.5 秒ごとに underrun と fifo_stall の増えを見て、出ていなければ 1 つ増やし、出たら 1 つ減らす
//   - ファイル: 別のタスクで、乱数で埋めた 128KB を書いて読み返して照らし合わせる、を続ける（終わったら消す）
// を既定 60 秒続ける。最後に "STRESS RESULT: PASS ..." / "FAIL ..." を画面と UART のログへ出し、失敗なら終了コード 1。
// 引数: -d ドライブ（既定は準備のできた FAT のドライブ。S: とフロッピーは選ばない）・-t 秒・-n 最初のオブジェクトの数。実機で走らせて合否を見るのは scripts/stress_sgx.sh
#include "sgx_api.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx; // sgx_crt0.c

#define FILE_BYTES (128u * 1024u)
#define OBJ_W                                                                  \
    64u // 32x32 では 128 個（上限）まで乱れが出ず限界が見えなかった（2026-10-31）
#define OBJ_TILE 16u // オブジェクトの絵の最初のタイル（64x64 = 64 タイル）
#define BG_TILES 8u
// オブジェクトは縦に BAND_Y0〜BAND_Y0+BAND_H の帯の中だけを動く（画面全体に散らすと 64x64 を 128 個でも 1 ラインに 13 個しか重ならず、
// 限界が見えなかった。帯の中では 1 ラインの数がおおよそ「数 x 64 / (BAND_H + 64)」）
#define BAND_Y0 72
#define BAND_H 64

static void say(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, (sizeof b - 1u), fmt, ap);
    va_end(ap);
    if ((n < 0))
        return;
    if ((n > ((int)sizeof b - 2)))
        n = (((int)sizeof b - 2));
    b[(n++)] = '\n';
    sgx->term_write(b, (unsigned)n);
}
static void logf_(const char *fmt, ...) { // UART のログだけへ（毎秒の経過）
    char b
        [320]; // 【2026-11-28】200 では結果の行（約 240 字）の後ろ（errors / verify_ng）が切れた
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, (sizeof b - 1u), fmt, ap);
    va_end(ap);
    if ((n < 0))
        return;
    if ((n > ((int)sizeof b - 2)))
        n = (((int)sizeof b - 2));
    b[(n++)] = '\n';
    sgx->log(b, (unsigned)n);
}
static void text_at(int row, const char *fmt,
                    ...) { // テキスト面の 1 行を書き換える（端末を流さない）
    char b[81];
    va_list ap;
    va_start(ap, fmt);
    int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n < 0))
        n = 0;
    if ((n > 80))
        n = 80;
    for (int i = n; (i < 80); (i++))
        b[i] = ' ';
    for (int i = 0; (i < 80); (i++))
        sgx->text_put(i, row, (uint8_t)b[i],
                      ((SGX_T_FG(7) | SGX_T_BG(0)) | SGX_T_BG_TRANS));
}

static uint32_t rs = 1;
static uint32_t rnd(void) {
    rs ^= ((rs << 13));
    rs ^= ((rs >> 17));
    rs ^= ((rs << 5));
    return rs;
}

// ---- ファイルの読み書きのタスク ----
static char path[64];
static volatile bool io_stop;
static volatile uint32_t io_rounds, io_errors, io_verify_bad, io_kb_written,
    io_kb_read, io_ms;
static volatile int io_last_err;
static void io_task(void *arg) {
    (void)arg;
    uint8_t *w = sgx->psram_alloc(FILE_BYTES, 32),
            *r = sgx->psram_alloc(FILE_BYTES, 32);
    if (((!w) || (!r))) {
        io_errors++;
        io_last_err = -1;
        return;
    }
    uint32_t seed = 0x12345678u;
    while (((!io_stop) && (!sgx->stop_requested()))) {
        uint32_t x = ((seed = (((seed * 1664525u) + 1013904223u))));
        for (uint32_t i = 0; (i < (FILE_BYTES / 4u)); (i++)) {
            x ^= ((x << 13));
            x ^= ((x >> 17));
            x ^= ((x << 5));
            ((uint32_t *)w)[i] = x;
        }
        const uint32_t t0 = sgx->ms();
        int e = sgx->write_file(path, w, FILE_BYTES);
        if (e) {
            io_errors++;
            io_last_err = e;
            sgx->sleep_us(100000);
            continue;
        }
        io_kb_written += ((FILE_BYTES / 1024u));
        memset(r, 0, FILE_BYTES);
        uint32_t got = 0;
        e = sgx->read_file(path, r, FILE_BYTES, (&got));
        if ((e || (got != FILE_BYTES))) {
            io_errors++;
            io_last_err = ((e ? e : -2));
            sgx->sleep_us(100000);
            continue;
        }
        io_kb_read += ((FILE_BYTES / 1024u));
        if ((memcmp(w, r, FILE_BYTES) != 0))
            io_verify_bad++;
        io_ms += ((sgx->ms() - t0));
        io_rounds++;
    }
    sgx->remove(path);
}

// ---- ローレゾ ----
typedef struct {
    int x, y, dx, dy;
} mover_t;
static mover_t mv[SGX_LR_OBJS];
static void set_tile(uint8_t *pat, uint32_t bytes, unsigned tile,
                     const uint8_t *px) {
    if ((((tile + 1u) * 64u) <= bytes))
        memcpy((pat + (tile * 64u)), px, 64);
}
static void lowres_init(void) {
    uint32_t bytes = 0;
    uint8_t *pat = sgx->lr_pattern((&bytes));
    const int npal = sgx->lr_palettes();
    for (int p = 0; ((p < npal) && (p < 8));
         (p++)) { // パレット: 段の色（p ごとに色合いを替える）
        uint16_t *c = sgx->lr_palette(p);
        for (unsigned i = 0; (i < SGX_LR_COLORS); (i++)) {
            const unsigned v = (((i * 255u) / (SGX_LR_COLORS - 1u)));
            c[i] = sgx->rgb(((p & 1) ? v : (v / 3u)), ((p & 2) ? v : (v / 2u)),
                            ((p & 4) ? v : (255u - v)));
        }
    }
    uint8_t t[64];
    for (
        unsigned k = 0; (k < BG_TILES);
        (k++)) { // BG のタイル: 市松と斜めの縞（半分は透過で、2 面とも描く量を増やす）
        for (unsigned y = 0; (y < 8u); (y++))
            for (unsigned x = 0; (x < 8u); (x++))
                t[((y * 8u) + x)] =
                    (((((((x + y) + k) & 3u) == 0u) && (k >= (BG_TILES / 2u)))
                          ? SGX_LR_TRANSPARENT
                          : (uint8_t)((((k * 16u) + (x * 4u)) + (y * 3u)) &
                                      127u)));
        set_tile(pat, bytes, k, t);
    }
    for (unsigned ty = 0; (ty < (OBJ_W / 8u));
         (ty++)) // オブジェクト: 円（外は透過）
        for (unsigned tx = 0; (tx < (OBJ_W / 8u)); (tx++)) {
            for (unsigned y = 0; (y < 8u); (y++))
                for (unsigned x = 0; (x < 8u); (x++)) {
                    const int R = (((int)OBJ_W / 2)),
                              X = (((int)((tx * 8u) + x) - R)),
                              Y = (((int)((ty * 8u) + y) - R));
                    const int d2 = (((X * X) + (Y * Y)));
                    t[((y * 8u) + x)] = ((
                        (d2 < (R * R)) ? (uint8_t)(127 - ((d2 * 127) / (R * R)))
                                       : SGX_LR_TRANSPARENT));
                }
            set_tile(pat, bytes, ((OBJ_TILE + (ty * (OBJ_W / 8u))) + tx), t);
        }
    for (int p = 0; ((p < sgx->lr_planes()) && (p < 2)); (p++)) {
        uint16_t *m = sgx->lr_map(p); // 1 ます 16 ビット（ABI 3.0）
        for (unsigned i = 0; (i < (SGX_LR_MAP_W * SGX_LR_MAP_H)); (i++))
            m[i] = ((
                (((unsigned)p * 4u) + (((i * 7u) + (i / SGX_LR_MAP_W)) % 4u)) |
                (((i / 3u) % (unsigned)((npal < 8) ? npal : 8))
                 << SGX_LR_ME_PAL_SHIFT)));
    }
    sgx_lr_obj_t *o = sgx->lr_oam();
    for (unsigned i = 0; (i < SGX_LR_OBJS); (i++)) {
        o[i].attr = 0;
        o[i].pattern = OBJ_TILE;
        o[i].attr2 = ((i % (unsigned)((npal < 8) ? npal : 8)));
        mv[i].x = (int)(rnd() % (SGX_LR_W - OBJ_W));
        mv[i].y = ((BAND_Y0 + (int)(rnd() % BAND_H)));
        mv[i].dx = (((int)(rnd() % 5u) - 2));
        if ((!mv[i].dx))
            mv[i].dx = 1;
        mv[i].dy = (((int)(rnd() % 5u) - 2));
        if ((!mv[i].dy))
            mv[i].dy = -1;
    }
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->bg[0] = ((c->bg[1] = true));
    c->obj = true;
    sgx->lr_commit();
}
static void lowres_tick(unsigned nobj, uint32_t frame) {
    sgx_lr_obj_t *o = sgx->lr_oam();
    for (unsigned i = 0; (i < SGX_LR_OBJS); (i++)) {
        if ((i >= nobj)) {
            o[i].attr = 0;
            continue;
        }
        mover_t *m = (&mv[i]);
        m->x += m->dx;
        m->y += m->dy;
        if (((m->x < 0) || (m->x > (int)(SGX_LR_W - OBJ_W)))) {
            m->dx = (-m->dx);
            m->x += ((2 * m->dx));
        }
        if (((m->y < BAND_Y0) || (m->y > (BAND_Y0 + BAND_H)))) {
            m->dy = (-m->dy);
            m->y += ((2 * m->dy));
        }
        o[i].x = (int16_t)m->x;
        o[i].y = (int16_t)m->y;
        o[i].attr =
            (uint16_t)((((OBJ_W - 1u) |
                         (((OBJ_W == 64u)
                               ? 3u
                               : ((OBJ_W == 32u) ? 2u
                                                 : ((OBJ_W == 16u) ? 1u : 0u)))
                          << 8)) |
                        ((i % 3u) << 10)) |
                       SGX_LR_OBJ_SHOW);
    }
    sgx_lr_ctrl_t *c = sgx->lr_ctrl();
    c->sx[0] = (uint16_t)(frame & 511u);
    c->sy[0] = (uint16_t)((frame / 2u) & 511u);
    c->sx[1] = (uint16_t)((512u - (frame / 3u)) & 511u);
    c->sy[1] = (uint16_t)(frame & 511u);
    sgx->lr_commit();
}

// ---- FB（CLUT8）に毎フレーム描く ----
static void fb_tick(uint32_t frame) {
    for (int i = 0; (i < 24); (i++)) {
        const int x = (int)(rnd() % 600u), y = (int)(rnd() % 440u);
        sgx->fb_fill_rect(x, y, (8 + (int)(rnd() % 40u)),
                          (8 + (int)(rnd() % 32u)),
                          ((frame + ((uint32_t)i * 9u)) & 255u));
    }
    for (int i = 0; (i < 24); (i++))
        sgx->fb_line((int)(rnd() % 640u), (int)(rnd() % 480u),
                     (int)(rnd() % 640u), (int)(rnd() % 480u), (rnd() & 255u));
    for (int i = 0; (i < 4); (i++)) {
        const int x = (int)(rnd() % 560u), y = (int)(rnd() % 400u);
        sgx->fb_fill_triangle(x, y, (x + 80), (y + 10), (x + 30), (y + 80),
                              (rnd() & 255u));
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    const char *drive =
        NULL; // 既定: 準備のできた FAT のドライブ（S: を除く）。無ければ exFAT・NTFS
    static char dl[3] = "A:";
    unsigned
        secs = 60,
        nobj =
            24; // 2026-10-31 ユーザー指示: 24 個から、0.5 秒ごとに 1 つ増やす（限界が 60 秒の中で見える）
    for (int i = 1; ((i + 1) < argc); (i += 2)) {
        if ((!strcmp(argv[i], "-d")))
            drive = argv[(i + 1)];
        else if ((!strcmp(argv[i], "-t")))
            secs = (unsigned)atoi(argv[(i + 1)]);
        else if ((!strcmp(argv[i], "-n")))
            nobj = (unsigned)atoi(argv[(i + 1)]);
    }
    if ((secs < 5u))
        secs = 5u;
    if ((nobj > SGX_LR_OBJS))
        nobj = SGX_LR_OBJS;
    rs = ((sgx->random_seed() | 1u));
    if ((!drive)) { // 候補（FAT -> exFAT -> NTFS の順）に小さいファイルを書いて消してみて、通った最初のドライブ
        sgx_drive_t d[26];
        const unsigned nd = sgx->drives(d, 26);
        static const char probe[] = "stress.sgx probe\n";
        for (int want = 1; ((want <= 4) && (!drive)); (want++)) {
            if ((want == 2))
                continue; // フロッピーは使わない
            for (unsigned i = 0; ((i < nd) && (!drive)); (i++)) {
                if ((((!d[i].ready) || (d[i].type != want)) ||
                     (d[i].letter == 'S')))
                    continue;
                char pp[32];
                snprintf(pp, sizeof pp, "%c:/SGXSTRES.TMP", d[i].letter);
                const int pe = sgx->write_file(pp, probe, (sizeof probe - 1u));
                if ((pe == 0)) {
                    sgx->remove(pp);
                    dl[0] = d[i].letter;
                    drive = dl;
                } else
                    logf_("[stress] %c: not usable for the file test (%d %s)",
                          d[i].letter, pe, sgx->strerror(pe));
            }
        }
    }
    snprintf(path, sizeof path, "%s/SGXSTRES.BIN", (drive ? drive : "?:"));
    const char *e = sgx->set_mode(3);
    if (e) {
        say("STRESS RESULT: FAIL could not set mode 3 (%s)", e);
        logf_("STRESS RESULT: FAIL could not set mode 3 (%s)", e);
        return 1;
    }
    sgx->term_clear(((SGX_T_FG(7) | SGX_T_BG(0)) | SGX_T_BG_TRANS));
    for (int i = 0; (i < 256); (i++))
        sgx->fb_palette(i, sgx->rgb((unsigned)i, ((unsigned)(i * 7) & 255u),
                                    (255u - (unsigned)i)));
    sgx->fb_clear(0);
    lowres_init();
    const bool do_io = ((drive && sgx->writable(path)));
    sgx_task_t *io = NULL;
    if (do_io)
        io = sgx->task_create(
            io_task, NULL, 4096, 10, false,
            "stress io"); // スタックは PSRAM（SRAM はモード 3 で FAT の作業場に回す）
    logf_("[stress] start: %u s, file %s%s, objects from %u", secs, path,
          (do_io ? "" : " (not writable: no file test)"), nobj);

    sgx_video_info_t v0, vi, vlast;
    sgx->video_info((&v0));
    vlast = v0;
    const uint32_t t0 = sgx->ms();
    uint32_t frame = 0, next_check = ((t0 + 500u)), nmax_clean = 0,
             bad_steps = 0, half = 0;
    while ((((sgx->ms() - t0) < (secs * 1000u)) && (!sgx->stop_requested()))) {
        fb_tick(frame);
        lowres_tick(nobj, frame);
        sgx->wait_frames(1);
        frame++;
        if (((int32_t)(sgx->ms() - next_check) >=
             0)) { // 0.5 秒ごと: 乱れが無ければ 1 つ増やし、出たら 1 つ減らす
            next_check += 500u;
            half++;
            const uint32_t sec = ((half / 2u));
            sgx->video_info((&vi));
            const uint32_t du = ((vi.underrun - vlast.underrun)),
                           ds = ((vi.fifo_stall - vlast.fifo_stall));
            vlast = vi;
            if (((du == 0u) && (ds == 0u))) {
                if ((nobj > nmax_clean))
                    nmax_clean = nobj;
                if ((nobj < SGX_LR_OBJS))
                    nobj++;
            } else {
                bad_steps++;
                if ((nobj > 0u))
                    nobj--;
            }
            text_at(
                0,
                " STRESS (mode 3)  %3u / %u s   objects %3u (max clean %3u)   frames %lu",
                sec, secs, nobj, nmax_clean, (unsigned long)frame);
            text_at(
                1,
                " video: underrun %lu (+%lu)  fifo_stall %lu (+%lu)  recover %lu  pair %lu/%lu us",
                (unsigned long)(vi.underrun - v0.underrun), (unsigned long)du,
                (unsigned long)(vi.fifo_stall - v0.fifo_stall),
                (unsigned long)ds, (unsigned long)(vi.recover - v0.recover),
                (unsigned long)vi.pair_us[0], (unsigned long)vi.pair_us[1]);
            text_at(
                2,
                " file %s: %lu rounds  write %lu KB  read %lu KB  errors %lu  verify NG %lu",
                (do_io ? path : "(none)"), (unsigned long)io_rounds,
                (unsigned long)io_kb_written, (unsigned long)io_kb_read,
                (unsigned long)io_errors, (unsigned long)io_verify_bad);
            logf_(
                "[stress] %u.%u s: objects %u (max clean %u) underrun +%lu fifo_stall +%lu file rounds %lu errors %lu verify %lu",
                (half / 2u), ((half & 1u) * 5u), nobj, nmax_clean,
                (unsigned long)du, (unsigned long)ds, (unsigned long)io_rounds,
                (unsigned long)io_errors, (unsigned long)io_verify_bad);
        }
    }
    const bool stopped = sgx->stop_requested();
    io_stop = true;
    if (io)
        sgx->task_join(io, 10000000u);
    sgx->video_info((&vi));
    const uint32_t el = ((sgx->ms() - t0));
    const uint32_t kbps =
        ((io_ms ? (uint32_t)(((io_kb_written + io_kb_read) * 1000ull) / io_ms)
                : 0u));
    const bool pass =
        (((((((!stopped) && do_io) && (io_errors == 0u)) &&
            (io_verify_bad == 0u)) &&
           ((vi.recover - v0.recover) == 0u)) &&
          (io_rounds > 0u))); // 書き先が無ければ失敗（読み書きを試せていない）
    char line[300];
    snprintf(
        line, sizeof line,
        "STRESS RESULT: %s time %lu ms frames %lu fps %lu.%01lu objects final %u max_clean %u bad_steps %lu underrun %lu fifo_stall %lu recover %lu"
        " file %s rounds %lu written_kb %lu read_kb %lu errors %lu verify_ng %lu io_kbps %lu%s",
        (pass ? "PASS" : "FAIL"), (unsigned long)el, (unsigned long)frame,
        (unsigned long)((frame * 1000u) / (el ? el : 1u)),
        (unsigned long)(((frame * 10000u) / (el ? el : 1u)) % 10u), nobj,
        nmax_clean, (unsigned long)bad_steps,
        (unsigned long)(vi.underrun - v0.underrun),
        (unsigned long)(vi.fifo_stall - v0.fifo_stall),
        (unsigned long)(vi.recover - v0.recover), (do_io ? path : "none"),
        (unsigned long)io_rounds, (unsigned long)io_kb_written,
        (unsigned long)io_kb_read, (unsigned long)io_errors,
        (unsigned long)io_verify_bad, (unsigned long)kbps,
        (stopped ? " (stopped)" : ""));
    logf_("%s", line);
    text_at(4, " %.78s", line);
    text_at(5, " %.78s", (line + 78));
    text_at(6, " %.78s", ((strlen(line) > 156) ? (line + 156) : ""));
    if (io_last_err)
        logf_("[stress] last file error %d (%s)", io_last_err,
              ((io_last_err > 0) ? sgx->strerror(io_last_err) : "-"));
    return ((pass ? 0 : 1));
}
