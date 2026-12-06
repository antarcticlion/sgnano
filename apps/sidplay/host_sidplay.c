// PC の上で SID を WAV にする道具（試し用。SPEC_sidplay.md §10 の P5）。
//   host_sidplay <in.sid> <out.wav> [song] [seconds] [rate] [bits] [model] [clock]
#include "sidfile.h"
#include "c64.h"
#include "wavout.h"
#include "songlen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    FILE *f;
} hctx_t;
static bool h_write_at(void *ctx, uint32_t off, const void *buf, uint32_t n) {
    hctx_t *h = ctx;
    if (fseek(h->f, off, SEEK_SET))
        return false;
    return ((fwrite(buf, 1, n, h->f) == n));
}

static int h_read(void *ctx, uint32_t off, void *dst,
                  uint32_t len) { // 曲の長さの表の読み手（メモリの写しから）
    memcpy(dst, ((const uint8_t *)ctx + off), len);
    return (int)len;
}

static uint8_t *slurp(const char *path, long *n) {
    FILE *f = fopen(path, "rb");
    if ((!f))
        return NULL;
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)(*n));
    if (((!b) || (fread(b, 1, (size_t)(*n), f) != (size_t)(*n)))) {
        free(b);
        fclose(f);
        return NULL;
    }
    fclose(f);
    return b;
}

int main(int argc, char **argv) {
    if ((argc < 3)) {
        fprintf(
            stderr,
            "usage: host_sidplay <in.sid> <out.wav> [song] [seconds] [rate] [bits] [model] [clock]\n"
            "       host_sidplay -info <in.sid>\n");
        return 1;
    }
    if (((argc >= 5) &&
         (!strcmp(argv[1],
                  "-peek")))) { // 試し用: N 秒走らせて RAM の 1 バイトを出す
        long n = 0;
        uint8_t *file = slurp(argv[2], (&n));
        if ((!file)) {
            perror(argv[2]);
            return 1;
        }
        sid_file_t f;
        char err[96];
        if ((!sidfile_parse(file, (uint32_t)n, (&f), err, sizeof err))) {
            fprintf(stderr, "%s\n", err);
            return 1;
        }
        uint8_t *ram = malloc(65536);
        const unsigned addr = (unsigned)strtoul(argv[3], NULL, 16);
        const unsigned seconds = (unsigned)strtoul(argv[4], NULL, 10);
        c64_t c64;
        if ((!c64_init((&c64), ram, (&f), 44100, 1, 1, 1, err, sizeof err))) {
            fprintf(stderr, "%s\n", err);
            return 1;
        }
        for (unsigned i = 0; (i < (seconds * 44100u)); (i++))
            (void)c64_next_sample((&c64));
        printf("peek %04X = %u (%02X)\n", addr, ram[(addr & 0xFFFFu)],
               ram[(addr & 0xFFFFu)]);
        free(ram);
        free(file);
        return 0;
    }
    if (((argc >= 5) &&
         (!strcmp(
             argv[1],
             "-songlen")))) { // 試し用: -songlen <表> <曲.sid> <曲の番号> -> md5 と長さ（ミリ秒）
        long tn = 0, sn = 0;
        uint8_t *tab = slurp(argv[2], (&tn)), *sid = slurp(argv[3], (&sn));
        if (((!tab) || (!sid))) {
            fprintf(stderr, "cannot read\n");
            return 1;
        }
        uint8_t md5[16];
        songlen_md5(sid, (uint32_t)sn, md5);
        for (int i = 0; (i < 16); (i++))
            printf("%02x", md5[i]);
        static char buf[300]; // 小さい作業場で、行の持ち越しも試す
        const uint32_t ms = songlen_lookup(h_read, tab, (uint32_t)tn, md5,
                                           (unsigned)strtoul(argv[4], NULL, 10),
                                           buf, sizeof buf);
        printf(" %u\n", (unsigned)ms);
        free(tab);
        free(sid);
        return 0;
    }
    if ((!strcmp(argv[1], "-info"))) {
        long n = 0;
        uint8_t *file = slurp(argv[2], (&n));
        if ((!file)) {
            perror(argv[2]);
            return 1;
        }
        sid_file_t f;
        char err[96];
        const bool ok = sidfile_parse(file, (uint32_t)n, (&f), err, sizeof err);
        if ((!ok)) {
            printf("error=%s\n", err);
            free(file);
            return 1;
        }
        printf(
            "title=%s\nauthor=%s\nreleased=%s\nversion=%u\nsongs=%u\nstart=%u\nload=%u\ninit=%u\nplay=%u\nmodel=%d\nclock=%d\ndata=%u\nload_addr=%u\nrsid=%d\nsids=%u\nsid1=%u\nsid2=%u\nsid3=%u\n",
            f.title, f.author, f.released, f.version, f.songs, f.start_song,
            f.load, f.init, f.play, sidfile_model((&f)), sidfile_clock((&f)),
            f.data_len, f.load_addr, (f.rsid ? 1 : 0), sidfile_sid_count((&f)),
            sidfile_sid_addr((&f), 0), sidfile_sid_addr((&f), 1),
            sidfile_sid_addr((&f), 2));
        free(file);
        return 0;
    }
    const char *in = argv[1], *out = argv[2];
    const unsigned song =
        (((argc > 3) ? (unsigned)strtoul(argv[3], NULL, 10) : 1));
    const unsigned seconds =
        (((argc > 4) ? (unsigned)strtoul(argv[4], NULL, 10) : 5));
    const unsigned rate =
        (((argc > 5) ? (unsigned)strtoul(argv[5], NULL, 10) : 44100));
    const unsigned bits =
        (((argc > 6) ? (unsigned)strtoul(argv[6], NULL, 10) : 16));
    const int model = (((argc > 7) ? atoi(argv[7]) : 1));
    const int clock_kind = (((argc > 8) ? atoi(argv[8]) : 1));

    long n = 0;
    uint8_t *file = slurp(in, (&n));
    if ((!file)) {
        perror(in);
        return 1;
    }

    sid_file_t f;
    char err[96];
    if ((!sidfile_parse(file, (uint32_t)n, (&f), err, sizeof err))) {
        fprintf(stderr, "%s: %s\n", in, err);
        return 1;
    }

    uint8_t *ram = malloc(65536);
    FILE *fo = fopen(out, "wb+");
    if ((!fo)) {
        perror(out);
        return 1;
    }
    hctx_t ctx = {fo};
    wavout_t w;
    const uint32_t frames = ((seconds * rate));
    if ((!wavout_begin((&w), (&ctx), h_write_at, rate, 2, (uint16_t)bits,
                       frames))) {
        fprintf(stderr, "wav begin failed\n");
        return 1;
    }

    c64_t c64;
    if ((!c64_init((&c64), ram, (&f), rate, model, clock_kind, song, err,
                   sizeof err))) {
        fprintf(stderr, "%s\n", err);
        return 1;
    }
    uint32_t done = 0;
    while ((done < frames)) {
        const c64_stereo_t v = c64_next_sample((&c64));
        uint8_t b[6];
        if ((bits == 16)) {
            const int16_t l = (int16_t)v.l, r = (int16_t)v.r;
            memcpy(b, (&l), 2);
            memcpy((b + 2), (&r), 2);
        } else {
            const int32_t l = ((v.l << 8)), r = ((v.r << 8));
            b[0] = (uint8_t)l;
            b[1] = (uint8_t)(l >> 8);
            b[2] = (uint8_t)(l >> 16);
            b[3] = (uint8_t)r;
            b[4] = (uint8_t)(r >> 8);
            b[5] = (uint8_t)(r >> 16);
        }
        if ((!wavout_bytes((&w), b, (2u * (bits / 8)))))
            break;
        done++;
    }
    wavout_end((&w), ((done * 2u) * (bits / 8)));
    fclose(fo);
    printf("host_sidplay: %s -> %s, %u frames, %u Hz, %u bit\n", in, out, done,
           rate, bits);
    free(ram);
    free(file);
    return 0;
}
