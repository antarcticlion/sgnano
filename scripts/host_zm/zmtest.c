// ZMODEM（src/filer/zmodem.c）のホスト試験（2026-10-16）。lrzsz の sz / rz を擬似端末につないで、こちらが受け手・送り手になる。
//   zmtest recv OUTDIR [RXBUF] [ERR]        -- 子で「sz FILES...」を走らせ（ZMT_CMD）、受け取ったものを OUTDIR に書く
//   zmtest send FILE [ERR]                  -- 子で「rz」を走らせ（ZMT_CMD・ZMT_CWD）、FILE を送る
// ERR > 0 なら、受け取るバイトの ERR バイトに 1 つを壊す（ビットを反転、ときどき落とす）。誤りからの立ち直りを見る
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include "../../src/filer/zmodem.h"

static int mfd;
static long err_every, nread, nwritten;
static bool err_out;                    // 送る向きを壊す（send のとき）
static unsigned seed = 12345;
static uint8_t *rbuf; static uint32_t rcap, rlen; static char rname[512];
static const char *outdir;
static uint8_t *sbuf; static uint32_t slen;
static unsigned long corrupted, dropped;

static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

static int io_getc(void *u, unsigned ms) {
    (void)u;
    for (;;) {
        struct pollfd p = { mfd, POLLIN, 0 };
        const int r = poll(&p, 1, (int)ms);
        if (r <= 0) return ZM_TIMEOUT;
        uint8_t c;
        const ssize_t n = read(mfd, &c, 1);
        if (n <= 0) return ZM_TIMEOUT;
        nread++;
        if (!err_out && err_every > 0 && nread > 2000 && rnd() % (unsigned)err_every == 0) {
            if (rnd() % 4 == 0) { dropped++; continue; }    // 落とす
            c ^= (uint8_t)(1u << (rnd() % 8)); corrupted++;  // 壊す
        }
        return c;
    }
}
static void raw_put(const uint8_t *p, unsigned n);
static void io_put(void *u, const uint8_t *p, unsigned n) {
    (void)u;
    if (err_out && err_every > 0) {                         // 1 バイトずつ、ときどき壊す・落とす
        for (unsigned i = 0; i < n; i++) {
            uint8_t c = p[i];
            if (++nwritten > 2000 && rnd() % (unsigned)err_every == 0) {
                if (rnd() % 4 == 0) { dropped++; continue; }
                c ^= (uint8_t)(1u << (rnd() % 8)); corrupted++;
            }
            raw_put(&c, 1);
        }
        return;
    }
    raw_put(p, n);
}
static void raw_put(const uint8_t *p, unsigned n) {
    while (n) { const ssize_t w = write(mfd, p, n); if (w < 0) { if (errno == EAGAIN || errno == EINTR) continue; return; } p += w; n -= (unsigned)w; }
}
static void io_flush(void *u) { (void)u; tcdrain(mfd); }
static bool io_ready(void *u) { (void)u; struct pollfd p = { mfd, POLLIN, 0 }; return poll(&p, 1, 0) > 0; }

static int rx_open(void *u, const char *name, uint32_t size, uint32_t mtime, const char **why) {
    (void)u; (void)mtime;
    const char *b = strrchr(name, '/');
    snprintf(rname, sizeof rname, "%s", b ? b + 1 : name);
    if (size > 64u * 1024u * 1024u) { *why = "too large"; return -1; }
    free(rbuf); rcap = size ? size : 1; rbuf = malloc(rcap); rlen = 0;
    fprintf(stderr, "[zmtest] open %s size=%u mtime=%u\n", rname, size, mtime);
    return 0;
}
static bool rx_data(void *u, uint32_t pos, const uint8_t *p, unsigned n) {
    (void)u;
    if (pos + n > rcap) return false;
    memcpy(rbuf + pos, p, n); if (pos + n > rlen) rlen = pos + n;
    return true;
}
static bool rx_close(void *u, uint32_t len, const char **why) {
    (void)u;
    char path[1024]; snprintf(path, sizeof path, "%s/%s", outdir, rname);
    FILE *f = fopen(path, "wb");
    if (!f) { *why = "open"; return false; }
    fwrite(rbuf, 1, len, f); fclose(f);
    fprintf(stderr, "[zmtest] wrote %s (%u bytes)\n", path, len);
    return true;
}
static int tx_read(void *u, uint32_t pos, uint8_t *p, unsigned n) {
    (void)u;
    if (pos > slen) return -1;
    if (n > slen - pos) n = slen - pos;
    memcpy(p, sbuf + pos, n);
    return (int)n;
}

static pid_t child(const char *cmd, const char *cwd) {
    mfd = posix_openpt(O_RDWR | O_NOCTTY);
    grantpt(mfd); unlockpt(mfd);
    const char *sn = ptsname(mfd);
    struct termios t; tcgetattr(mfd, &t); cfmakeraw(&t); tcsetattr(mfd, TCSANOW, &t);
    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        const int s = open(sn, O_RDWR);
        struct termios ts; tcgetattr(s, &ts); cfmakeraw(&ts); tcsetattr(s, TCSANOW, &ts);
        dup2(s, 0); dup2(s, 1);
        if (cwd && chdir(cwd)) _exit(126);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    return pid;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage\n"); return 2; }
    const char *cmd = getenv("ZMT_CMD");
    char msg[200] = "";
    int rc;
    zm_io_t io = { .u = NULL, .getc = io_getc, .put = io_put, .flush = io_flush, .rx_ready = io_ready,
                   .rx_open = rx_open, .rx_data = rx_data, .rx_close = rx_close, .tx_read = tx_read };
    if (!strcmp(argv[1], "recv")) {
        outdir = argv[2];
        io.rx_buf = (uint16_t)(argc > 3 ? atoi(argv[3]) : 4096);
        err_every = argc > 4 ? atol(argv[4]) : 0;
        const pid_t pid = child(cmd, NULL);
        rc = zm_receive(&io, malloc(zm_work_size()), msg, sizeof msg);
        int st; waitpid(pid, &st, 0);
        fprintf(stderr, "[zmtest] receive: %d (%s) corrupted=%lu dropped=%lu child=%d\n", rc, msg, corrupted, dropped, WEXITSTATUS(st));
        return rc < 0 ? 1 : 0;
    }
    if (!strcmp(argv[1], "send")) {
        FILE *f = fopen(argv[2], "rb");
        if (!f) return 2;
        fseek(f, 0, SEEK_END); slen = (uint32_t)ftell(f); fseek(f, 0, SEEK_SET);
        sbuf = malloc(slen ? slen : 1); if (fread(sbuf, 1, slen, f) != slen) return 2; fclose(f);
        err_every = argc > 3 ? atol(argv[3]) : 0;
        err_out = true;
        const pid_t pid = child(cmd, getenv("ZMT_CWD"));
        const char *b = strrchr(argv[2], '/');
        struct stat sst; stat(argv[2], &sst);
        rc = zm_send(&io, malloc(zm_work_size()), b ? b + 1 : argv[2], slen, (uint32_t)sst.st_mtime, msg, sizeof msg);
        int st; waitpid(pid, &st, 0);
        fprintf(stderr, "[zmtest] send: %d (%s) corrupted=%lu dropped=%lu child=%d\n", rc, msg, corrupted, dropped, WEXITSTATUS(st));
        return rc < 0 ? 1 : 0;
    }
    return 2;
}
