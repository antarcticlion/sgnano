// SIDPLAY.SGX — C64 の SID の曲（.sid）のプレイヤーと WAV / MP3 の書き出し（2026-11-22、SPEC_sidplay.md）。
// ファームではなく SGX のプログラム。ファームの SRAM・オーバーレイに手を入れない。
#include "sgx_api.h"
#include "sidfile.h"
#include "c64.h"
#include "sid.h"
#include "wavout.h"
#include "songlen.h"
#include "sgx_progress.h"

#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define STREAM_RATE 44100u
#define CHUNK 1024u
#define MAX_LEN_S 3600u

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void sayf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sayf(const char *fmt, ...) {
    char b[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    say(b);
}

typedef struct {
    int mode;      // 0 = 再生, 1 = WAV, 2 = MP3, 3 = -info
    unsigned song; // 0 = ファイルの初めの曲
    unsigned length_s, fade_s;
    unsigned rate, bits, bitrate, mute;
    bool all, no_silence,
        length_set;   // length_set: -t を打った（曲の長さの表より先）
    int model, clock; // 0 = ファイルの印
    const char *in, *out;
} opts_t;

static void usage(void) {
    say("sidplay.sgx [-wav|-mp3|-info] [-s N] [-a] [-t sec] [--fade sec] [--no-silence]\n"
        "            [-m 6581|8580] [-c pal|ntsc] [--rate Hz] [--bits 16|24] [--bitrate kbps]\n"
        "            [--mute 1,2,3] <song.sid> [output]\n");
}

static int parse_args(int argc, char **argv, opts_t *o) {
    memset(o, 0, sizeof *o);
    o->length_s = 180;
    o->fade_s = 3;
    o->bitrate = 320;
    for (int i = 1; (i < argc);
         (i++)) { // argv[0] はプログラムのパス（sgx の決まり）
        const char *a = argv[i];
        if ((!strcmp(a, "-wav")))
            o->mode = 1;
        else if ((!strcmp(a, "-mp3")))
            o->mode = 2;
        else if ((!strcmp(a, "-info")))
            o->mode = 3;
        else if (((!strcmp(a, "-s")) && ((i + 1) < argc)))
            o->song = (unsigned)strtoul(argv[(++i)], NULL, 10);
        else if ((!strcmp(a, "-a")))
            o->all = true;
        else if (((!strcmp(a, "-t")) && ((i + 1) < argc))) {
            o->length_s = (unsigned)strtoul(argv[(++i)], NULL, 10);
            o->length_set = true;
        } else if (((!strcmp(a, "--fade")) && ((i + 1) < argc)))
            o->fade_s = (unsigned)strtoul(argv[(++i)], NULL, 10);
        else if ((!strcmp(a, "--no-silence")))
            o->no_silence = true;
        else if (((!strcmp(a, "-m")) && ((i + 1) < argc))) {
            const char *v = argv[(++i)];
            o->model =
                (((!strcmp(v, "8580")) ? 2 : ((!strcmp(v, "6581")) ? 1 : 0)));
            if ((!o->model)) {
                sayf("sidplay: bad -m %s\n", v);
                return 1;
            }
        } else if (((!strcmp(a, "-c")) && ((i + 1) < argc))) {
            const char *v = argv[(++i)];
            o->clock =
                (((!strcmp(v, "pal")) ? 1 : ((!strcmp(v, "ntsc")) ? 2 : 0)));
            if ((!o->clock)) {
                sayf("sidplay: bad -c %s\n", v);
                return 1;
            }
        } else if (((!strcmp(a, "--rate")) && ((i + 1) < argc)))
            o->rate = (unsigned)strtoul(argv[(++i)], NULL, 10);
        else if (((!strcmp(a, "--bits")) && ((i + 1) < argc)))
            o->bits = (unsigned)strtoul(argv[(++i)], NULL, 10);
        else if (((!strcmp(a, "--bitrate")) && ((i + 1) < argc)))
            o->bitrate = (unsigned)strtoul(argv[(++i)], NULL, 10);
        else if (((!strcmp(a, "--mute")) && ((i + 1) < argc))) {
            for (const char *p = argv[(++i)]; (*p); (p++)) {
                if ((((*p) >= '1') && ((*p) <= '3')))
                    o->mute |= ((1u << ((*p) - '1')));
            }
        } else if (((!strcmp(a, "-h")) || (!strcmp(a, "--help")))) {
            usage();
            return 1;
        } else if ((a[0] == '-')) {
            sayf("sidplay: unknown option %s\n", a);
            return 1;
        } else if ((!o->in))
            o->in = a;
        else if ((!o->out))
            o->out = a;
        else {
            sayf("sidplay: too many arguments: %s\n", a);
            return 1;
        }
    }
    if ((!o->in)) {
        usage();
        return 1;
    }
    if (((o->rate && ((o->rate < 8000) || (o->rate > 192000))) ||
         ((o->bits && (o->bits != 16)) && (o->bits != 24)))) {
        say("sidplay: bad rate or bits\n");
        return 1;
    }
    if ((((o->length_s == 0) || (o->length_s > MAX_LEN_S)) ||
         (o->fade_s > 60))) {
        say("sidplay: bad length\n");
        return 1;
    }
    return 0;
}

static uint8_t *read_file(const char *path, uint32_t *n, char *err,
                          unsigned err_n) {
    int e = 0;
    sgx_file_t *f = sgx->ra_open(path, (&e));
    if ((!f)) {
        snprintf(err, err_n, "cannot open %s (%d)", path, e);
        return NULL;
    }
    const uint32_t sz = sgx->ra_size(f);
    if ((!sz)) {
        sgx->ra_close(f);
        snprintf(err, err_n, "%s is empty", path);
        return NULL;
    }
    uint8_t *b = sgx->psram_alloc(sz, 8);
    if ((!b)) {
        sgx->ra_close(f);
        snprintf(err, err_n, "no PSRAM for %u bytes", (unsigned)sz);
        return NULL;
    }
    const int r = sgx->ra_read(f, 0, b, sz);
    sgx->ra_close(f);
    if (r) {
        sgx->psram_free(b);
        snprintf(err, err_n, "read error on %s (%d)", path, r);
        return NULL;
    }
    *n = sz;
    return b;
}

// ---- 曲の長さ（HVSC の Songlengths.md5、SPEC_sidplay.md の P8。2026-11-22）----
// 表は、曲のフォルダから上へたどった DOCUMENTS/Songlengths.md5（HVSC の C64Music/DOCUMENTS）か、S:/SystemSettings/Songlengths.md5。
// キーは SID のファイル全体の MD5。-t を打ったときは表を見ない。見つからなければ -t の既定（180 秒）
static uint8_t g_md5[16];
static bool g_md5_ok, g_table_tried;
static char g_table[260];

static int sl_read(void *ctx, uint32_t off, void *dst, uint32_t len) {
    return (((sgx->ra_read((sgx_file_t *)ctx, off, dst, len) == 0) ? (int)len
                                                                   : -1));
}

static bool exists(const char *path) {
    int e = 0;
    sgx_file_t *f = sgx->ra_open(path, (&e));
    if ((!f))
        return false;
    sgx->ra_close(f);
    return true;
}

static void find_table(const char *in) {
    if (g_table_tried)
        return;
    g_table_tried = true;
    char dir[260];
    snprintf(dir, sizeof dir, "%s", in);
    for (unsigned up = 0; (up < 8); (up++)) {
        char *slash = strrchr(dir, '/');
        if (((!slash) || (slash == dir)))
            break;
        *slash = 0;
        if ((strlen(dir) < 2))
            break;
        snprintf(g_table, sizeof g_table, "%s/DOCUMENTS/Songlengths.md5", dir);
        if (exists(g_table))
            return;
        if ((dir[(strlen(dir) - 1)] == ':'))
            break; // ドライブの頭まで来た
    }
    snprintf(g_table, sizeof g_table, "S:/SystemSettings/Songlengths.md5");
    if ((!exists(g_table)))
        g_table[0] = 0;
}

// 曲 song の長さ（ミリ秒）。表に無ければ 0。表は初めの 1 回だけ読み通し、全部の曲の長さを控える
static uint32_t g_lens[256];
static unsigned g_nlens;
static bool g_lens_tried;
static uint32_t g_lookup_ms;

static uint32_t table_ms(const char *in, unsigned song) {
    if ((!g_md5_ok))
        return 0;
    if ((!g_lens_tried)) {
        g_lens_tried = true;
        find_table(in);
        if (g_table[0]) {
            int e = 0;
            sgx_file_t *f = sgx->ra_open(g_table, (&e));
            if (f) {
                const uint32_t bn =
                    65536u; // 大きく読むほど速い（16KB で 5.2MB に 14 秒）
                char *buf = sgx->psram_alloc(bn, 8);
                if (buf) {
                    const uint32_t t0 = sgx->ms();
                    g_nlens = songlen_find(sl_read, f, sgx->ra_size(f), g_md5,
                                           g_lens, 256u, buf, bn);
                    sgx->psram_free(buf);
                    g_lookup_ms = ((sgx->ms() - t0));
                }
                sgx->ra_close(f);
            }
        }
    }
    return ((((song >= 1) && (song <= g_nlens)) ? g_lens[(song - 1)] : 0));
}

// 曲 song を鳴らす長さ（秒）。from に出所を書く
static unsigned length_for(const opts_t *o, unsigned song, const char **from) {
    if (o->length_set) {
        if (from)
            *from = "-t";
        return o->length_s;
    }
    const uint32_t ms = table_ms(o->in, song);
    if (ms) {
        if (from)
            *from = "Songlengths";
        unsigned sec = (unsigned)((ms + 999u) / 1000u);
        if ((sec < 1))
            sec = 1;
        if ((sec > MAX_LEN_S))
            sec = MAX_LEN_S;
        return sec;
    }
    if (from)
        *from = "default";
    return o->length_s;
}

static const char *base_name(const char *p) {
    const char *s = strrchr(p, '/');
    return ((s ? (s + 1) : p));
}

static void replace_ext(const char *in, const char *ext, const char *suffix,
                        char *out, unsigned n) {
    const char *slash = strrchr(in, '/');
    const char *dot = strrchr(in, '.');
    if (((dot && slash) && (dot < slash)))
        dot = NULL;
    const unsigned keep = ((dot ? (unsigned)(dot - in) : (unsigned)strlen(in)));
    snprintf(out, n, "%.*s%s%s", (int)keep, in, suffix, ext);
}

static void info(const sid_file_t *f, const char *path) {
    sayf("SIDPLAY: %s\n", path);
    sayf("  %s %s\n", (f->rsid ? "RSID" : "PSID"), f->title);
    sayf("  author:   %s\n", f->author);
    sayf("  released: %s\n", f->released);
    const unsigned nsid = sidfile_sid_count(f);
    sayf("  version %u, %s, %s, %s, %u SID\n", f->version,
         ((sidfile_model(f) == 2) ? "8580" : "6581"),
         ((sidfile_clock(f) == 2) ? "NTSC" : "PAL"),
         (sidfile_song_is_cia(f, f->start_song) ? "CIA" : "VBI"), nsid);
    sayf(
        "  songs %u, start %u, load 0x%04X init 0x%04X play 0x%04X, data %u bytes\n",
        f->songs, f->start_song, f->load_addr, f->init, f->play, f->data_len);
    for (unsigned i = 0; (i < nsid); (i++))
        sayf("  SID%u at 0x%04X (%s)\n", (i + 1), sidfile_sid_addr(f, i),
             ((sidfile_model_n(f, i) == 2) ? "8580" : "6581"));
    find_table(path);
    sayf("  length table: %s\n", (g_table[0] ? g_table : "(none)"));
    (void)table_ms(path, 1);
    if (g_table[0])
        sayf("  (%u songs found, %u ms)\n", g_nlens, (unsigned)g_lookup_ms);
    const unsigned show = (((f->songs < 12) ? f->songs : 12));
    for (unsigned s = 1; (s <= show); (s++)) {
        const uint32_t ms = table_ms(path, s);
        if (ms)
            sayf("  song %2u: %u:%02u.%03u\n", s, (unsigned)(ms / 60000u),
                 (unsigned)((ms / 1000u) % 60u), (unsigned)(ms % 1000u));
        else
            sayf("  song %2u: -\n", s);
    }
    // cppcheck-suppress knownConditionTrueFalse ; show = min(songs, 12) なので songs が 12 を越えれば真（cppcheck の読み違い。2026-11-28）
    if ((f->songs > show))
        sayf("  (%u more)\n", (f->songs - show));
}

// ---- 書き出し ----
typedef struct {
    sgx_file_t *f;
} wctx_t;
static bool w_write_at(void *ctx, uint32_t off, const void *buf, uint32_t n) {
    wctx_t *w = ctx;
    return ((sgx->ra_write(w->f, off, buf, n) == 0));
}

// ---- 書き出しの進み具合（SDK の sgx_progress.h。2026-11-22: 窓を初めに出す・経過の時間を動かす・MP3 は見込みの大きさ）----
static sgxp_t PG;
static uint64_t g_mp3_est; // MP3 の見込みの大きさ（1/2 の段の行に出す）
static char g_err[160];

// 文: 窓に出しているときは UART のログだけ（ファイラーの画面に端末の字を書かない）
static void note(const char *s) {
    if (sgxp_popup((&PG))) {
        sgx->log(s, (unsigned)strlen(s));
        return;
    }
    say(s);
}
static void notef(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void notef(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err, sizeof g_err, fmt, ap);
    va_end(ap);
    note(g_err);
}

static bool esc_pressed(void);

// 1 曲を WAV にする。rate / bits は書き出す形。戻り値は終わりの番号（0/3/4）。
static int render_song(const sid_file_t *f, uint8_t *ram, const opts_t *o,
                       unsigned song, int model, int clock_kind,
                       const char *out, unsigned rate, unsigned bits,
                       unsigned song_index, unsigned song_count, bool popup) {
    const unsigned length_s = length_for(o, song, NULL);
    const uint64_t total_frames = (((uint64_t)(length_s + o->fade_s) * rate));
    const uint32_t channels = 2;
    const uint32_t bytes_per = ((bits / 8));
    const uint64_t data_total64 = (((total_frames * channels) * bytes_per));
    if ((data_total64 > (0xFFFFFFFFu - 44u))) {
        note("sidplay: output is too large\n");
        return 3;
    }
    const uint32_t data_total = (uint32_t)data_total64;

    // 大きさの決まったファイルを作る間（0 で埋めるので長い）は何も描けないので、先に「準備中」をブリンクで出しておく（SGX ABI 5.16）
    if (sgxp_popup((&PG)))
        sgxp__box((&PG), SGX_PB_PREPARING, NULL);
    else
        note("sidplay: preparing the output file...\n");
    int e = sgx->create_file(out, (44u + data_total));
    if (e) {
        notef("sidplay: cannot create %s (%d)\n", out, e);
        return 3;
    }
    sgx_file_t *wf = sgx->ra_open(out, (&e));
    if ((!wf)) {
        notef("sidplay: cannot open %s (%d)\n", out, e);
        sgx->remove(out);
        return 3;
    }

    wctx_t ctx = {wf};
    wavout_t w;
    if ((!wavout_begin((&w), (&ctx), w_write_at, rate, (uint16_t)channels,
                       (uint16_t)bits, (uint32_t)total_frames))) {
        note("sidplay: cannot start the WAV writer\n");
        sgx->ra_close(wf);
        sgx->remove(out);
        return 3;
    }

    c64_t c64;
    char err[96];
    if ((!c64_init((&c64), ram, f, rate, model, clock_kind, song, err,
                   sizeof err))) {
        notef("sidplay: %s\n", err);
        sgx->ra_close(wf);
        sgx->remove(out);
        return 2;
    }
    c64_set_mute((&c64), (int)o->mute);

    uint64_t frame = 0;
    uint64_t silent = 0;
    const uint64_t silence_limit = ((5ull * rate));
    uint32_t last_pct = 0xFFFFFFFFu;
    while ((frame < total_frames)) {
        const c64_stereo_t v = c64_next_sample((&c64));
        if (c64.jam) {
            notef("sidplay: JAM at frame %llu\n", (unsigned long long)frame);
            break;
        }
        int32_t l = v.l, r = v.r;
        if ((o->fade_s && (frame >= ((uint64_t)length_s * rate)))) {
            const uint64_t left = ((total_frames - frame));
            const int64_t den = (int64_t)((uint64_t)o->fade_s * rate);
            l = (int32_t)(((int64_t)l * (int64_t)left) / den);
            r = (int32_t)(((int64_t)r * (int64_t)left) / den);
        }
        if (((!o->no_silence) && (frame > (2u * rate)))) {
            const int32_t al = (((l < 0) ? (-l) : l)),
                          ar = (((r < 0) ? (-r) : r));
            if (((al < 8) && (ar < 8)))
                silent++;
            else
                silent = 0;
            if ((silent >= silence_limit))
                break;
        }
        uint8_t outb[6];
        if ((bits == 16)) {
            const int16_t lo = (int16_t)l, ro = (int16_t)r;
            memcpy(outb, (&lo), 2);
            memcpy((outb + 2), (&ro), 2);
        } else {
            const int32_t lo = ((l << 8)), ro = ((r << 8));
            outb[0] = (uint8_t)lo;
            outb[1] = (uint8_t)(lo >> 8);
            outb[2] = (uint8_t)(lo >> 16);
            outb[3] = (uint8_t)ro;
            outb[4] = (uint8_t)(ro >> 8);
            outb[5] = (uint8_t)(ro >> 16);
        }
        if ((!wavout_bytes((&w), outb, (channels * bytes_per)))) {
            note("sidplay: write error\n");
            break;
        }
        frame++;
        if (((frame & 0x3FF) == 0)) {
            if ((esc_pressed() ||
                 sgx->stop_requested())) { // ESC はプログラムに来る（SGX_F_ESC_KEY）ので、書き出しの間も自分で見る
                sgx->ra_close(wf);
                sgx->remove(out);
                return 4;
            }
            (void)last_pct;
            (void)popup;
            // 出力は、いま書いている WAV の大きさ（MP3 の 1/2 の段では一時の WAV。MP3 の見込みは段の行に出す。
            // 2/2 は wav2mp3 が自分の窓で MP3 の大きさを出す。2026-11-22: 「出力 0 KB」のまま動かないと分かりにくかった）
            sgxp_update((&PG), frame, total_frames,
                        (((uint64_t)frame * channels) * bytes_per), data_total);
        }
    }
    const uint32_t actual = (uint32_t)((frame * channels) * bytes_per);
    const bool ok = wavout_end((&w), actual);
    sgx->ra_close(wf);
    if ((!ok)) {
        note("sidplay: write error at the end\n");
        sgx->remove(out);
        return 3;
    }
    notef("sidplay: wrote %s (%u bytes, %.1f s)\n", out,
          (unsigned)(44 + actual), ((double)frame / rate));
    return 0;
}

// 書き出しの間の ESC（2026-11-22: SGX_F_ESC_KEY で ESC がファームの止めにならずプログラムに来るのに、読んでいなかった）
static bool g_esc;
static bool esc_pressed(void) {
    for (int k; ((k = sgx->key(false)) >= 0);)
        if (((k & 0xFF) == 0x1B))
            g_esc = true;
    if ((g_esc && sgxp_popup((&PG))))
        sgxp__box((&PG), SGX_PB_STOPPING, NULL);
    return g_esc;
}

// MP3: 書いた一時の WAV を wav2mp3.sgx（サブタスク）で MP3 にする。ファイラーの窓（!）から走ったときは、
// サブタスクも窓に進み具合と結果を出す（ファームが run_context を POPUP にする。2026-11-22）
static int spawn_mp3(const char *wav, const char *out, unsigned bitrate) {
    char br[16];
    snprintf(br, sizeof br, "%u", bitrate);
    const char *av[4] = {wav, out, "--bitrate", br};
    const int id = sgx->spawn("S:/bin/wav2mp3.sgx", 4, av);
    if ((id < 0)) {
        notef("sidplay: wav2mp3.sgx not found (S:/bin/wav2mp3.sgx)\n");
        return 3;
    }
    for (;;) {
        int code = -1;
        const int r = sgx->program_wait(id, (250u * 1000u), (&code));
        if ((r == 0)) {
            if ((code != 0)) {
                notef("sidplay: wav2mp3 failed (code %d)\n", code);
                return 3;
            }
            return 0;
        }
        if (sgx->stop_requested()) { // 止めた（ESC は wav2mp3 が自分で受ける）: サブタスクも止めて終わりを待つ
            sgx->program_stop(id);
            (void)sgx->program_wait(id, (5u * 1000000u), (&code));
            return 4;
        }
    }
}

static bool is_s_path(const char *p) {
    return ((((p[0] == 'S') || (p[0] == 's')) && (p[1] == ':')));
}

static void temp_wav(const char *out, char *t, unsigned n) {
    const char *slash = strrchr(out, '/');
    if (slash)
        snprintf(t, n, "%.*s~sidwork.wav", (int)((slash - out) + 1), out);
    else
        snprintf(t, n, "~sidwork.wav");
}

// ---- プレイヤー ----
static void ui_static(const sid_file_t *f, unsigned song, int model,
                      int clock_kind) {
    char b[240];
    snprintf(b, sizeof b, "\x1b[2J\x1b[1;1H SIDPLAY  %-48.48s song %u / %u",
             f->title, song, f->songs);
    say(b);
    snprintf(b, sizeof b, "\x1b[2;1H author   %s\x1b[K", f->author);
    say(b);
    snprintf(b, sizeof b, "\x1b[3;1H released %s\x1b[K", f->released);
    say(b);
    snprintf(
        b, sizeof b,
        "\x1b[4;1H type     %s v%u  %s  %s  (%s)  %u SID  load 0x%04X init 0x%04X play 0x%04X\x1b[K",
        (f->rsid ? "RSID" : "PSID"), f->version,
        ((model == 2) ? "8580" : "6581"), ((clock_kind == 2) ? "NTSC" : "PAL"),
        (sidfile_song_is_cia(f, song) ? "CIA" : "VBI"), sidfile_sid_count(f),
        f->load_addr, f->init, f->play);
    say(b);
    say("\x1b[5;1H ------------------------------------------------------------------------------\x1b[K");
}

static void ui_dynamic(const c64_t *c, uint64_t frames, unsigned length_s,
                       unsigned vol, bool paused, unsigned load_pct,
                       unsigned underruns) {
    char b[240];
    for (unsigned i = 0; (i < 3); (i++)) {
        const uint8_t ctrl = c->sid[0].v[i].ctrl;
        char wname[24] = "";
        if ((ctrl & 0x10))
            strcat(wname, "TRI ");
        if ((ctrl & 0x20))
            strcat(wname, "SAW ");
        if ((ctrl & 0x40))
            strcat(wname, "PULSE ");
        if ((ctrl & 0x80))
            strcat(wname, "NOISE");
        const unsigned env = ((c->sid[0].v[i].env_q8 >> 8));
        char bar[17];
        const unsigned fill = ((env >> 4));
        for (unsigned k = 0; (k < 16); (k++))
            bar[k] = (((k < fill) ? '#' : '-'));
        bar[16] = 0;
        const double hz =
            ((((double)c->sid[0].v[i].freq * c->sid[0].clock) / 16777216.0));
        snprintf(
            b, sizeof b,
            "\x1b[%u;1H voice %u  %-10s %s  A%X D%X S%X R%X  %8.1fHz  [%s]\x1b[K",
            (6 + i), (i + 1), wname, bar, (c->sid[0].v[i].ad >> 4),
            (c->sid[0].v[i].ad & 15), (c->sid[0].v[i].sr >> 4),
            (c->sid[0].v[i].sr & 15), hz,
            ((c->sid[0].mute_mask & (1u << i)) ? "OFF" : "ON"));
        say(b);
    }
    char fm[16] = "";
    if ((c->sid[0].filt_mode & 0x10))
        strcat(fm, "LP");
    if ((c->sid[0].filt_mode & 0x20))
        strcat(fm, "+BP");
    if ((c->sid[0].filt_mode & 0x40))
        strcat(fm, "+HP");
    if ((!fm[0]))
        strcpy(fm, "off");
    snprintf(
        b, sizeof b,
        "\x1b[9;1H filter %-8s cutoff %u  res %u   vol %u   output %u%% %s\x1b[K",
        fm, c->sid[0].fc, c->sid[0].res, c->sid[0].vol, ((vol * 100u) / 8u),
        (paused ? "PAUSED" : ""));
    say(b);
    const uint64_t sec = ((frames / STREAM_RATE));
    snprintf(
        b, sizeof b,
        "\x1b[11;1H time %02u:%02u / %02u:%02u     load %u%%   underruns %u\x1b[K",
        (unsigned)(sec / 60), (unsigned)(sec % 60), (length_s / 60),
        (length_s % 60), load_pct, underruns);
    say(b);
    say("\x1b[12;1H Space pause  Left/Right song  1 2 3 voice  +/- volume  m model  ESC/q quit\x1b[K");
}

// ---- ファイラーから起動したときのスペクトログラム（モード 7、音楽 CD と同じ形。2026-11-22）----
// 1 チャンネル 128x128、左 x=16・右 x=176・上 y=48。SID はモノラルなので左右に同じ列を出す。
// FFT は 256 点（44.1kHz で 0〜22kHz の 128 bin）、窓は Hann。列は 1024 フレームごと（約 43 列/秒）。
#define VIZ_N 256u
#define VIZ_W 128u
#define VIZ_H 128u
#define VIZ_LX 16u
#define VIZ_RX 176u
#define VIZ_Y 48u
#define VIZ_STEP 1024u
#define VIZ_ATTR (SGX_T_FG(15) | SGX_T_BG_TRANS)
#define VIZ_DIM (SGX_T_FG(7) | SGX_T_BG_TRANS)
#define VIZ_ACC (SGX_T_FG(10) | SGX_T_BG_TRANS | SGX_T_BOLD)

typedef struct {
    bool on, wrap, fft_failed;
    uint8_t *bm;
    unsigned off;
    int32_t ring
        [VIZ_N]; // 音量を掛けた後・クリップ前（表示だけ +6dB まで持ち上げる）
    unsigned rpos, count;
    int gain_db;
    float hann[VIZ_N];
    float fin[VIZ_N], fout[VIZ_N / 2u + 1u];
} viz_t;

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// dBFS x 10（CD の fcdviz.c と同じ近似）
static int viz_db10(uint32_t peak) {
    if ((!peak))
        return -600;
    if ((peak > 65535u))
        peak = 65535u;
    const unsigned msb = ((31u - (unsigned)__builtin_clz(peak)));
    const int log2_q8 =
        (((int)(msb << 8) + (int)(((peak - (1u << msb)) << 8) >> msb)));
    const int d = ((((log2_q8 - (15 * 256)) * 602) / 2560));
    return (((d < -600) ? -600 : ((d > 0) ? 0 : d)));
}

// 0 = 黒、1..63 は 青 -> 水 -> 緑 -> 黄 -> 赤 -> 白
static uint16_t viz_heat(unsigned i) {
    unsigned r = 0, g = 0, b = 0;
    if ((i == 0)) {
        r = ((g = ((b = 0))));
    } else if ((i < 16)) {
        b = ((60u + (i * 13u)));
    } else if ((i < 32)) {
        b = 255;
        g = (((i - 16u) * 16u));
    } else if ((i < 48)) {
        g = 255;
        b = ((255u - ((i - 32u) * 16u)));
        r = (((i - 32u) * 16u));
    } else if ((i < 60)) {
        r = 255;
        g = ((255u - ((i - 48u) * 21u)));
    } else {
        r = 255;
        g = (((i - 60u) * 63u));
        b = (((i - 60u) * 63u));
    }
    return sgx->rgb((r >> 3), (g >> 3), (b >> 3));
}

static void viz_clear(viz_t *v) {
    uint8_t *bm = sgx->bm_vram();
    if (bm)
        memset(bm, 0, (320u * 200u));
    v->off = 0;
    v->rpos = 0;
    v->count = 0;
    if (v->wrap) {
        sgx->bm_wrap_clear();
        sgx->bm_wrap_set(VIZ_LX, VIZ_W, 0);
        sgx->bm_wrap_set(VIZ_RX, VIZ_W, 0);
    }
}

static bool viz_begin(viz_t *v) {
    memset(v, 0, sizeof *v);
    v->bm = sgx->bm_vram();
    if ((!v->bm))
        return false;
    for (unsigned i = 0; (i < VIZ_N); (i++))
        v->hann[i] = ((0.5f - (0.5f * (float)cos((((2.0 * M_PI) * (double)i) /
                                                  (double)(VIZ_N - 1u))))));
    for (unsigned i = 0; (i < 64u); (i++))
        sgx->bm_palette((int)i, viz_heat(i));
    v->wrap = ((sgx->size >=
                (offsetof(sgx_api_t, bm_wrap_set) + sizeof sgx->bm_wrap_set)));
    v->on = true;
    viz_clear(v);
    return true;
}

// 80 桁を空白で埋めて出す（前の長い行が残らないように）
static void viz_line(unsigned row, uint32_t attr, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void viz_line(unsigned row, uint32_t attr, const char *fmt, ...) {
    char t[200], line[81];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    memset(line, ' ', 80);
    line[80] = 0;
    unsigned n = (unsigned)strlen(t);
    if ((n > 80u))
        n = 80u;
    memcpy(line, t, n);
    sgx->text_puts(0, row, line, attr);
}

static void viz_text_static(const sid_file_t *f, unsigned song, int model,
                            int clock_kind) {
    sgx->text_clear(SGX_T_BG_TRANS);
    viz_line(0, VIZ_ATTR, " SIDPLAY  %s", f->title);
    viz_line(
        1, VIZ_DIM, " author %s   released %s   %s v%u  %s  %s  (%s)  %u SID",
        f->author, f->released, (f->rsid ? "RSID" : "PSID"), f->version,
        ((model == 2) ? "8580" : "6581"), ((clock_kind == 2) ? "NTSC" : "PAL"),
        (sidfile_song_is_cia(f, song) ? "CIA" : "VBI"), sidfile_sid_count(f));
    viz_line(
        22, VIZ_DIM,
        " Space pause   Left/Right song   1 2 3 voice   +/- volume   m model   ESC/q quit");
    viz_line(
        23, VIZ_DIM,
        " mono   256-point FFT (Hann)   128 x 128 x 2   new column at right");
    viz_line(24, VIZ_DIM, " spectrum 0-22 kHz");
}

static void viz_text_status(uint64_t frames, unsigned length_s, unsigned vol,
                            bool paused, unsigned load_pct, unsigned underruns,
                            unsigned song, unsigned songs) {
    const uint64_t sec = ((frames / STREAM_RATE));
    viz_line(
        2, VIZ_ACC,
        " time %02u:%02u / %02u:%02u   load %u%%   underruns %u   vol %u%%   song %u/%u%s",
        (unsigned)(sec / 60), (unsigned)(sec % 60), (length_s / 60),
        (length_s % 60), load_pct, underruns, ((vol * 100u) / 8u), song, songs,
        (paused ? "   PAUSED" : ""));
}

static void viz_column(viz_t *v) {
    for (unsigned i = 0; (i < VIZ_N); (i++))
        v->fin[i] =
            ((((float)v->ring[((v->rpos + i) & (VIZ_N - 1u))] / 32768.0f) *
              v->hann[i]));
    const int fr = sgx->fft_real(v->fin, v->fout, VIZ_N);
    if (fr) {
        if ((!v->fft_failed)) {
            v->fft_failed = true;
            sayf("sidplay: fft_real failed %d\n", fr);
        }
        return;
    }
    uint8_t col[VIZ_W];
    for (unsigned bin = 0; (bin < VIZ_W); (bin++)) {
        float mag = (((v->fout[bin] / (float)(VIZ_N / 2u)) *
                      2.0f)); // Hann のコヒーレント利得を戻す
        if ((mag > 1.0f))
            mag = 1.0f;
        if ((mag < 0.0f))
            mag = 0.0f;
        int idx = ((((viz_db10((uint32_t)(mag * 32767.0f)) / 10) + 60) +
                    v->gain_db)); // db10 は 0.1 dB 単位（-600..0）
        if ((idx < 0))
            idx = 0;
        if ((idx > 63))
            idx = 63;
        col[((VIZ_W - 1u) - bin)] = (uint8_t)idx; // 上 = 高い周波数
    }
    uint8_t *bm = sgx->bm_vram();
    if ((!bm)) {
        v->on = false;
        return;
    }
    for (unsigned y = 0; (y < VIZ_H); (y++)) {
        uint8_t *row = ((bm + ((VIZ_Y + y) * 320u)));
        row[(VIZ_LX + v->off)] = col[y];
        row[(VIZ_RX + v->off)] = col[y];
    }
    v->off = (((v->off + 1u) & (VIZ_W - 1u)));
    if (v->wrap) {
        sgx->bm_wrap_clear();
        sgx->bm_wrap_set(VIZ_LX, VIZ_W, v->off);
        sgx->bm_wrap_set(VIZ_RX, VIZ_W, v->off);
    }
}

static void viz_feed(viz_t *v, int32_t s, unsigned vol) {
    if ((!v->on))
        return;
    v->gain_db =
        (((vol > 8u) ? (int)(((vol - 8u) * 6u) / 8u)
                     : 0)); // 200% で +6 dB（音がクリップしても表示が変わる）
    v->ring[v->rpos] = s;
    v->rpos = (((v->rpos + 1u) & (VIZ_N - 1u)));
    if (((++v->count) >= VIZ_STEP)) {
        v->count = 0;
        viz_column(v);
    }
}

static void player_static(const sid_file_t *f, unsigned song, int model,
                          int clock_kind, viz_t *v, bool use_viz) {
    if (use_viz) {
        viz_clear(v);
        viz_text_static(f, song, model, clock_kind);
    } else
        ui_static(f, song, model, clock_kind);
}

static int player(const sid_file_t *f, uint8_t *ram, const opts_t *o, int model,
                  int clock_kind) {
    viz_t viz;
    memset((&viz), 0, sizeof viz);
    bool use_viz = false;
    if ((sgx->run_context() ==
         SGX_RUN_FILER)) { // ファイラーから: モード 7 のスペクトログラム
        if (((!sgx->set_mode(7)) && viz_begin((&viz))))
            use_viz = true;
        else {
            viz.on = false;
            (void)sgx->set_mode(1);
        }
    } else {
        if (sgx->set_mode(1)) {
            say("sidplay: cannot set mode 1\n");
            return 1;
        }
    }
    if ((sgx->stream_open(0, STREAM_RATE) < 0)) {
        say("sidplay: audio port 0 is busy\n");
        return 1;
    }
    c64_t c64;
    char err[96];
    unsigned song = ((o->song ? o->song : f->start_song));
    if (((song < 1) || (song > f->songs))) {
        say("sidplay: bad song number\n");
        sgx->stream_close(0);
        return 1;
    }
    if ((!c64_init((&c64), ram, f, STREAM_RATE, model, clock_kind, song, err,
                   sizeof err))) {
        sayf("sidplay: %s\n", err);
        sgx->stream_close(0);
        return 2;
    }
    c64_set_mute((&c64), (int)o->mute);
    player_static(f, song, model, clock_kind, (&viz), use_viz);

    static int16_t buf[CHUNK * 2];
    uint64_t frames = 0;
    uint64_t silent = 0;
    unsigned vol = 8;
    unsigned mute = o->mute;
    bool paused = false;
    unsigned load_pct = 0;
    uint64_t win_us = sgx->us(), win_render = 0;
    uint32_t last_ui = 0;
    unsigned length_s = length_for(o, song, NULL);
    uint64_t total_frames = (((uint64_t)(length_s + o->fade_s) * STREAM_RATE));
    bool finished = false, quit = false;
    int rc = 0;

    while ((!finished)) {
        const uint32_t now = sgx->ms();
        for (int k; ((k = sgx->key(false)) >= 0);) {
            k &= 0xFF;
            if (((k == 0x1B) || (k == 'q'))) {
                rc = 0;
                quit = true;
                finished = true;
                break;
            } // 自分で終えた: 0 で、キーを待たずに戻る（2026-11-22）
            if ((k == ' '))
                paused = (!paused);
            else if (((k == SGX_KEY_LEFT) || (k == '<'))) { // Left
                if ((song > 1))
                    song--;
                else if (o->all)
                    song = f->songs;
                if ((!c64_init((&c64), ram, f, STREAM_RATE, model, clock_kind,
                               song, err, sizeof err))) {
                    rc = 2;
                    finished = true;
                    break;
                }
                c64_set_mute((&c64), (int)mute);
                frames = 0;
                silent = 0;
                length_s = length_for(o, song, NULL);
                total_frames =
                    (((uint64_t)(length_s + o->fade_s) * STREAM_RATE));
                player_static(f, song, model, clock_kind, (&viz), use_viz);
            } else if (((k == SGX_KEY_RIGHT) || (k == '>'))) { // Right
                if ((song < f->songs))
                    song++;
                else if (o->all)
                    song = 1;
                if ((!c64_init((&c64), ram, f, STREAM_RATE, model, clock_kind,
                               song, err, sizeof err))) {
                    rc = 2;
                    finished = true;
                    break;
                }
                c64_set_mute((&c64), (int)mute);
                frames = 0;
                silent = 0;
                length_s = length_for(o, song, NULL);
                total_frames =
                    (((uint64_t)(length_s + o->fade_s) * STREAM_RATE));
                player_static(f, song, model, clock_kind, (&viz), use_viz);
            } else if ((((k == '1') || (k == '2')) || (k == '3'))) {
                mute ^= ((1u << (k - '1')));
                c64_set_mute((&c64), (int)mute);
            } else if (((k == '+') || (k == '='))) {
                if ((vol < 16))
                    vol++;
                // 0..200%
            } else if (((k == '-') || (k == '_'))) {
                if (vol)
                    vol--;
            } else if ((k == 'm')) {
                model = (((model == 1) ? 2 : 1));
                if ((!c64_init((&c64), ram, f, STREAM_RATE, model, clock_kind,
                               song, err, sizeof err))) {
                    rc = 2;
                    finished = true;
                    break;
                }
                c64_set_mute((&c64), (int)mute);
                frames = 0;
                silent = 0;
                length_s = length_for(o, song, NULL);
                total_frames =
                    (((uint64_t)(length_s + o->fade_s) * STREAM_RATE));
                player_static(f, song, model, clock_kind, (&viz), use_viz);
            }
        }
        if (finished)
            break;

        unsigned space = sgx->stream_space(0);
        if ((space > CHUNK))
            space = CHUNK;
        if ((space < 64)) {
            sgx->sleep_us(1000);
        } else {
            const uint64_t t0 = sgx->us();
            unsigned n = 0;
            for (; (n < space); (n++)) {
                int32_t l = 0, r = 0;
                if ((!paused)) {
                    const c64_stereo_t v = c64_next_sample((&c64));
                    l = v.l;
                    r = v.r;
                    if (c64.jam) {
                        sayf("\r\nsidplay: JAM at %llu\r\n",
                             (unsigned long long)frames);
                        finished = true;
                        rc = 2;
                        break;
                    }
                    if (((!o->no_silence) && (frames > (2u * STREAM_RATE)))) {
                        const int32_t al = (((l < 0) ? (-l) : l)),
                                      ar = (((r < 0) ? (-r) : r));
                        if (((al < 8) && (ar < 8)))
                            silent++;
                        else
                            silent = 0;
                        if ((silent >= (5u * STREAM_RATE))) {
                            frames = total_frames;
                            break;
                        } // 曲の終わり（-a なら下で次の曲へ）
                    }
                    frames++;
                }
                if (((((!paused) && o->fade_s) &&
                      (frames > ((uint64_t)length_s * STREAM_RATE))) &&
                     (frames <= total_frames))) { // 終わりのフェードアウト
                    const int64_t left = (int64_t)(total_frames - frames),
                                  den = (((int64_t)o->fade_s * STREAM_RATE));
                    l = (int32_t)(((int64_t)l * left) / den);
                    r = (int32_t)(((int64_t)r * left) / den);
                }
                if (use_viz)
                    viz_feed((&viz), ((((l + r) / 2) * (int32_t)vol) / 8), vol);
                l = (((l * (int32_t)vol) / 8));
                r = (((r * (int32_t)vol) / 8));
                if ((l > 32767))
                    l = 32767;
                if ((l < -32768))
                    l = -32768;
                if ((r > 32767))
                    r = 32767;
                if ((r < -32768))
                    r = -32768;
                buf[(n * 2)] = (int16_t)l;
                buf[((n * 2) + 1)] = (int16_t)r;
            }
            if (n)
                sgx->stream_write(0, buf, n);
            win_render += ((sgx->us() - t0));
        }
        if (sgx->stop_requested()) {
            rc = 4;
            finished = true;
        }
        if (((!paused) && (frames >= total_frames))) {
            if ((o->all && (song < f->songs))) {
                song++;
                if ((!c64_init((&c64), ram, f, STREAM_RATE, model, clock_kind,
                               song, err, sizeof err))) {
                    rc = 2;
                    // cppcheck-suppress unreadVariable ; break で外の輪を抜けるが、ほかの所とそろえて finished も立てておく
                    finished = true;
                    break;
                }
                c64_set_mute((&c64), (int)mute);
                frames = 0;
                silent = 0;
                length_s = length_for(o, song, NULL);
                total_frames =
                    (((uint64_t)(length_s + o->fade_s) * STREAM_RATE));
                player_static(f, song, model, clock_kind, (&viz), use_viz);
            } else {
                finished = true;
            }
        }
        if (((now - last_ui) >= 100)) {
            last_ui = now;
            const uint64_t el = ((sgx->us() - win_us));
            if ((el >= 1000000u)) {
                load_pct = (unsigned)((win_render * 100u) / el);
                win_us = sgx->us();
                win_render = 0;
            }
            if (use_viz)
                viz_text_status(frames, length_s, vol, paused, load_pct,
                                sgx->stream_underruns(0), song, f->songs);
            else
                ui_dynamic((&c64), frames, length_s, vol, paused, load_pct,
                           sgx->stream_underruns(0));
        }
    }
    sgx->stream_close(0);
    if (use_viz)
        (void)sgx->set_mode(1);
    if ((((rc == 0) && (!o->all)) && (!quit))) {
        say("\r\nsidplay: finished -- press a key\r\n");
        (void)sgx->key(true);
    }
    return rc;
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    if ((sgx->size <
         (offsetof(sgx_api_t, progress_box) + sizeof sgx->progress_box))) {
        say("sidplay: needs firmware with SGX ABI 5.11 or later\n");
        return 1;
    }
    opts_t o;
    const int pe = parse_args(argc, argv, (&o));
    if (pe)
        return pe;

    char err[96];
    uint32_t n = 0;
    uint8_t *file = read_file(o.in, (&n), err, sizeof err);
    if ((!file)) {
        sayf("sidplay: %s\n", err);
        return 2;
    }
    sid_file_t f;
    if ((!sidfile_parse(file, n, (&f), err, sizeof err))) {
        sayf("sidplay: %s: %s\n", o.in, err);
        sgx->psram_free(file);
        return 2;
    }
    songlen_md5(file, n, g_md5); // 曲の長さの表のキー
    g_md5_ok = true;
    if ((o.mode == 3)) {
        info((&f), o.in);
        sgx->psram_free(file);
        if ((sgx->run_context() ==
             SGX_RUN_FILER)) { // ファイラーのコンテキストメニューから: 読む前に消えないよう、キーを待つ（2026-11-22）
            say("\n(press any key)\n");
            (void)sgx->key(true);
        }
        return 0;
    }
    const int model = ((o.model ? o.model : sidfile_model((&f))));
    const int clock_kind = ((o.clock ? o.clock : sidfile_clock((&f))));
    unsigned song = ((o.song ? o.song : f.start_song));
    if (((song < 1) || (song > f.songs))) {
        sayf("sidplay: song %u is out of range (1..%u)\n", song, f.songs);
        sgx->psram_free(file);
        return 1;
    }

    uint8_t *ram = sgx->psram_alloc(65536, 8);
    if ((!ram)) {
        say("sidplay: no PSRAM for the C64 RAM\n");
        sgx->psram_free(file);
        return 2;
    }

    int rc = 0;
    if ((o.mode == 0)) {
        rc = player((&f), ram, (&o), model, clock_kind);
    } else {
        const unsigned rate =
            ((o.rate ? o.rate : ((o.mode == 2) ? 44100u : 96000u)));
        const unsigned bits = ((o.bits ? o.bits : ((o.mode == 2) ? 16u : 24u)));
        char outbuf[260];
        if ((o.mode == 2)) {
            char base[260];
            const char *out = o.out;
            if ((!out)) {
                replace_ext(o.in, ".mp3", "", base, sizeof base);
                out = base;
            }
            static char title[300];
            snprintf(title, sizeof title, "sidplay: %s", base_name(o.in));
            sgxp_begin(
                (&PG), title,
                out); // 窓を初めに出す（一時の WAV を作る間も見えるように）
            const unsigned len = ((length_for((&o), song, NULL) + o.fade_s));
            g_mp3_est = ((
                (((uint64_t)o.bitrate * 1000u) / 8u) *
                len)); // CBR の見込み（正しい大きさは 2/2 の段で wav2mp3 が出す）
            {
                char sz[24], st[96];
                sgxp__size(sz, sizeof sz, g_mp3_est);
                snprintf(st, sizeof st, "1/2: SID -> WAV  (MP3 about %s)", sz);
                sgxp_stage((&PG), st);
            }
            sgxp_update((&PG), 0, 100, 0, 0);
            if (is_s_path(out)) {
                snprintf(g_err, sizeof g_err, "cannot write to S:");
                rc = 3;
            } else {
                temp_wav(out, outbuf, sizeof outbuf);
                rc = render_song((&f), ram, (&o), song, model, clock_kind,
                                 outbuf, 44100, 16, 1, 1, false);
                if ((rc == 0)) {
                    sgxp_stage((&PG), "2/2: WAV -> MP3 (wav2mp3)");
                    rc = spawn_mp3(outbuf, out, o.bitrate);
                }
                sgx->remove(outbuf);
            }
            if (((rc == 0) &&
                 sgxp_popup(
                     (&PG)))) { // 結果は wav2mp3 が窓に出してキーを待った
                sgx->psram_free(ram);
                sgx->psram_free(file);
                return 0;
            }
            if ((rc == 0))
                notef("sidplay: wrote %s\n", out);
            const int e = sgxp_end(
                (&PG),
                ((rc == 0) ? SGXP_OK : ((rc == 4) ? SGXP_CANCELED : SGXP_FAIL)),
                (rc ? g_err : NULL), 0);
            sgx->psram_free(ram);
            sgx->psram_free(file);
            return ((rc ? rc : e));
        } else {
            static char title[300];
            snprintf(title, sizeof title, "sidplay: %s", base_name(o.in));
            sgxp_begin((&PG), title, (o.out ? o.out : o.in)); // 窓を初めに出す
            const unsigned count = ((o.all ? f.songs : 1));
            for (unsigned k = 0; ((k < count) && (rc == 0)); (k++)) {
                const unsigned s = ((o.all ? (k + 1) : song));
                static char out
                    [260]; // 窓が終わりまで名前を指すので、ループの外まで残す
                if ((o.out && (!o.all)))
                    snprintf(out, sizeof out, "%s", o.out);
                else {
                    char suffix[16] = "";
                    if ((o.all || o.song))
                        snprintf(suffix, sizeof suffix, "_%02u", s);
                    replace_ext(o.in, ".wav", suffix, out, sizeof out);
                }
                if (is_s_path(out)) {
                    snprintf(g_err, sizeof g_err, "cannot write to S:");
                    rc = 3;
                    break;
                }
                o.out = out;
                PG.file = out;
                char stage[40];
                snprintf(stage, sizeof stage, "song %u/%u", (o.all ? s : 1u),
                         (o.all ? f.songs : 1u));
                sgxp_stage((&PG), stage);
                rc = render_song((&f), ram, (&o), s, model, clock_kind, out,
                                 rate, bits, (o.all ? s : 1),
                                 (o.all ? f.songs : 1), o.all);
                if ((rc == 4))
                    sgx->remove(out);
            }
            const int e = sgxp_end(
                (&PG),
                ((rc == 0) ? SGXP_OK : ((rc == 4) ? SGXP_CANCELED : SGXP_FAIL)),
                (rc ? g_err : NULL), 0);
            sgx->psram_free(ram);
            sgx->psram_free(file);
            return ((rc ? rc : e));
        }
    }
    sgx->psram_free(ram);
    sgx->psram_free(file);
    return rc;
}
