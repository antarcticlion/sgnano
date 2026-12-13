// isofs.c（ISO9660 の一覧・ストリーム読み出し）をホストで動かす（2026-10-05）。光学ドライブの読み出しはイメージのファイルへ。
// 完了の知らせは実機と同じく非同期（読み出しを預かり、主ループで行ってからコールバックを呼ぶ）。
//   iso <image> [L PATH | S PATH | E PATH]...
//   L = 一覧（"ENT <D|F> 大きさ 名前"、PATH が "/" ならルート）、S = ストリーム読み出し（2回に1回止めて再開、"STREAM 大きさ CRC32"）、
//   E = 同じく、止めたら次の読み出しの前に再開する（止める予約の段階での再開）
#include "../../src/input/isofs.c"
#include <stdlib.h>

bool usbfat_quiet;
static FILE *img;
static int outstanding;
void *app_alloc(size_t bytes, size_t align, const char *name) { (void)align; (void)name; outstanding++; return malloc(bytes); }
bool app_free(void *p) { if (p) outstanding--; free(p); return true; }
void *app_alloc_psram(size_t bytes, size_t align, const char *name) { return app_alloc(bytes, align, name); }
bool app_free_psram(void *p) { return app_free(p); }

static struct { bool on; uint32_t lba, n; uint8_t *buf; void (*done)(bool); } op;
bool usbufi_cd_ready(void) { return !op.on; }
bool usbufi_cd_io(uint32_t lba, uint32_t n, uint8_t *buf, void (*done)(bool ok)) {
    if (op.on) { fprintf(stderr, "BUG: a second read while busy\n"); exit(3); }
    op.on = true; op.lba = lba; op.n = n; op.buf = buf; op.done = done;
    return true;
}
static void (*between_ops)(void);
static void run(void) {
    while (op.on) {
        if (between_ops) between_ops();
        op.on = false;
        memset(op.buf, 0, op.n * 2048u);
        fseek(img, (long)op.lba * 2048L, SEEK_SET);
        const size_t r = fread(op.buf, 1, op.n * 2048u, img);
        op.done(r > 0);
    }
}

static uint32_t crc32_of(uint32_t c, const uint8_t *p, uint32_t n) {
    c = ~c;
    while (n--) { c ^= *p++; for (unsigned k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}
static bool done_flag, done_ok, st_paused, st_early;
static uint32_t st_crc, st_n, st_size, st_calls;
static void ldone(bool ok, const char *why) { (void)why; done_flag = true; done_ok = ok; }
static void st_start(uint32_t size) { st_size = size; st_crc = 0; st_n = 0; st_calls = 0; }
static int st_data(const uint8_t *p, uint32_t n) {
    st_crc = crc32_of(st_crc, p, n); st_n += n;
    if (++st_calls & 1u) { st_paused = true; return 2; }
    return 1;
}
static void st_end(bool ok) { done_flag = true; done_ok = ok; }
static void early_resume(void) { if (st_paused) { st_paused = false; isofs_stream_resume(); } }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    img = fopen(argv[1], "rb");
    if (!img) return 2;
    int rc = 0;
    for (int i = 2; i + 1 < argc; i += 2) {
        done_flag = false;
        if (!strcmp(argv[i], "L")) {
            static usbfat_dirent_t ents[1024];
            static char pool[65536];
            usbfat_list_t lst = { .ents = ents, .max = 1024, .pool = pool, .pool_size = sizeof pool };
            if (!isofs_list(!strcmp(argv[i + 1], "/") ? "" : argv[i + 1], &lst, ldone)) { done_flag = true; done_ok = false; }
            run();
            if (!done_flag || !done_ok) { printf("LIST %s failed\n", argv[i + 1]); rc = 1; }
            else for (unsigned k = 0; k < lst.n; k++)
                printf("ENT %c%s %u %s\n", (ents[k].attr & USBFAT_ATTR_DIR) ? 'D' : 'F',
                       (ents[k].attr & USBFAT_ATTR_HIDDEN) ? "H" : "",
                       ents[k].size, pool + ents[k].name_off);
        } else if (!strcmp(argv[i], "S") || !strcmp(argv[i], "E")) {
            st_early = argv[i][0] == 'E';
            between_ops = st_early ? early_resume : NULL;
            const usbfat_stream_t st = { st_start, st_data, st_end };
            if (!isofs_stream(argv[i + 1], &st)) { done_flag = true; done_ok = false; }
            for (unsigned guard = 0; guard < 1000000u && !done_flag; guard++) {
                run();
                if (st_paused && !done_flag) { st_paused = false; isofs_stream_resume(); }
            }
            between_ops = NULL;
            if (!done_flag || !done_ok || st_n != st_size) { printf("STREAM %s failed\n", argv[i + 1]); rc = 1; }
            else printf("STREAM %u %08x\n", st_n, st_crc);
        } else return 2;
        if (isofs_busy()) { fprintf(stderr, "still busy\n"); return 1; }
        if (outstanding) { fprintf(stderr, "LEAK: %d allocations were not returned\n", outstanding); return 1; }
    }
    fclose(img);
    return rc;
}
