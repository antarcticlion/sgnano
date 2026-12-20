// SGX のブロックストア（ABI 4.0、2026-11-06）の試し。シェルから `storetest.sgx フォルダ [段]` で走らせる（フォルダは書いてよい所、例 A:/_s4）。
// 段: all（既定）= 下の 1〜6 を順に / m2 = モード 2（FB を出したまま）で開く・作る / keep = 書いたまま閉じずに終わる（ファームが終わりに書き戻す）/ check = keep の中身を確かめる / clean = 試しのファイルを消す
//  1. 作る（4KB x 64、キャッシュ 8）: 全部のブロックに模様を書く（追い出しと書き戻しが起きる）-> flush -> close
//  2. 読むだけで開き直す（キャッシュ 4）: 模様を確かめる。数（hits / misses / evictions）も見る
//  3. 64KB x 32（2MB）を作り、乱数の位置へ 200 回読み書きして、ブロックごとの印と照らし合わせる。閉じて開き直して全部確かめる
//  4. 先読み（prefetch）のあとの get がキャッシュに当たる
//  5. 誤りの返し方（大きさ・範囲・取り出し中・読み出し専用・無いファイル・S: へ書く・足りないファイル・知らない番地）
//  6. FB の余りのページを借りる（fb_lend_spare）
//  7. 後片づけ（試しのファイルを消す）
// 結果の行は `STORETEST RESULT: PASS n/m` か `FAIL`。終わるとキーを待たない（シェルの子）
#include "sgx_api.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

static unsigned n_ok, n_all;
static char dir[200];

static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
}
static void sayf(const char *fmt, ...) {
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        say(b);
}
static bool check(bool c, const char *what) {
    n_all++;
    if (c)
        n_ok++;
    sayf("%s %s\n", (c ? "  ok  " : "  NG  "), what);
    return c;
}
static void path(char *out, unsigned n, const char *name) {
    snprintf(out, n, "%s/%s", dir, name);
}

static uint32_t rng = 12345u;
static uint32_t rnd(void) {
    rng ^= ((rng << 13));
    rng ^= ((rng >> 17));
    rng ^= ((rng << 5));
    return rng;
}
// ブロック b の i 語目の模様（seed で書くたびに変える）
static uint32_t pat(uint32_t b, uint32_t i, uint32_t seed) {
    return ((((b * 0x9E3779B1u) ^ (i * 0x85EBCA77u)) ^ seed));
}

static int open_store(const char *name, uint32_t bs, uint32_t count,
                      uint32_t cache, uint32_t flags) {
    char p[260];
    path(p, sizeof p, name);
    sgx_store_config_t c;
    memset((&c), 0, sizeof c);
    c.path = p;
    c.block_size = bs;
    c.block_count = count;
    c.cache_blocks = cache;
    c.flags = flags;
    return sgx->store_open((&c));
}
static bool fill(int id, uint32_t b, uint32_t bs, uint32_t seed) {
    uint32_t *w = sgx->store_get(id, b);
    if ((!w))
        return false;
    for (uint32_t i = 0; (i < (bs / 4u)); (i++))
        w[i] = pat(b, i, seed);
    return ((sgx->store_release(w, 1) == 0));
}
static bool verify(int id, uint32_t b, uint32_t bs, uint32_t seed) {
    const uint32_t *w = sgx->store_get(id, b);
    if ((!w))
        return false;
    bool good = true;
    for (uint32_t i = 0; ((i < (bs / 4u)) && good); (i++))
        good = ((w[i] == pat(b, i, seed)));
    (void)sgx->store_release((void *)w, 0);
    return good;
}

static void t1_t2(void) {
    say("[1] create 4KB x 64, cache 8, write all\n");
    char p[260];
    path(p, sizeof p, "st4k.bin");
    (void)sgx->remove(p);
    const uint32_t t0 = sgx->ms();
    int id = open_store("st4k.bin", 4096, 64, 8,
                        (SGX_STORE_WRITEBACK | SGX_STORE_CREATE));
    if ((!check((id >= 0), "open with CREATE"))) {
        sayf("    (%d)\n", id);
        return;
    }
    sayf("    created in %lu ms\n", (unsigned long)(sgx->ms() - t0));
    bool all = true;
    for (uint32_t b = 0; (b < 64); (b++))
        all &= fill(id, b, 4096, 0x1111u);
    check(all, "write 64 blocks");
    sgx_store_stats_t st;
    check((((sgx->store_stats(id, (&st)) == 0) && (st.evictions >= 56u)) &&
           (st.writebacks >= 56u)),
          "evictions write back");
    sayf("    misses %lu evictions %lu writebacks %lu dirty %lu\n",
         (unsigned long)st.misses, (unsigned long)st.evictions,
         (unsigned long)st.writebacks, (unsigned long)st.dirty_blocks);
    check((sgx->store_flush(id) == 0), "flush");
    check(((sgx->store_stats(id, (&st)) == 0) && (st.dirty_blocks == 0)),
          "no dirty blocks after flush");
    check((sgx->store_close(id) == 0), "close");

    say("[2] reopen read-only, cache 4, verify\n");
    id = open_store("st4k.bin", 4096, 0, 4, SGX_STORE_READONLY);
    if ((!check((id >= 0), "open READONLY (count from the file size)"))) {
        sayf("    (%d)\n", id);
        return;
    }
    check(((sgx->store_stats(id, (&st)) == 0) && (st.block_count == 64)),
          "block_count = 64");
    all = true;
    for (uint32_t b = 0; (b < 64); (b++))
        all &= verify(id, b, 4096, 0x1111u);
    check(all, "all 64 blocks match");
    for (uint32_t r = 0; (r < 3); (r++))
        (void)verify(id, 63, 4096, 0x1111u);
    check(((sgx->store_stats(id, (&st)) == 0) && (st.hits >= 3u)),
          "repeated get hits the cache");
    sayf("    hits %lu misses %lu evictions %lu read %lu B max wait %lu us\n",
         (unsigned long)st.hits, (unsigned long)st.misses,
         (unsigned long)st.evictions, (unsigned long)st.bytes_read,
         (unsigned long)st.max_wait_us);
    void *w = sgx->store_get(id, 5);
    check((w && (sgx->store_release(w, 1) == -SGX_EROFS)),
          "dirty release on READONLY = EROFS");
    check((sgx->store_close(id) == 0), "close");
}

static void t3(void) {
    say("[3] 64KB x 32 (2MB), cache 4, 200 random reads/writes\n");
    char p[260];
    path(p, sizeof p, "st64k.bin");
    (void)sgx->remove(p);
    uint32_t t0 = sgx->ms();
    int id = open_store("st64k.bin", 65536, 32, 4, SGX_STORE_CREATE);
    if ((!check((id >= 0), "open with CREATE (2MB)"))) {
        sayf("    (%d)\n", id);
        return;
    }
    sayf("    created in %lu ms\n", (unsigned long)(sgx->ms() - t0));
    static uint32_t seed[32];
    for (unsigned b = 0; (b < 32); (b++))
        seed[b] = 0; // 作った直後は 0
    bool zero = true;
    {
        const uint32_t *z = sgx->store_get(id, 7);
        for (unsigned i = 0; (z && (i < 16384u)); (i++))
            zero &= ((z[i] == 0));
        if (z)
            (void)sgx->store_release((void *)z, 0);
        else
            zero = false;
    }
    check(zero, "a new block reads as zeros");
    // seed 0 の模様は pat(..,0) で 0 ではないので、0 で作ったブロックは別に扱う
    static bool written[32];
    memset(written, 0, sizeof written);
    bool good = true;
    t0 = sgx->ms();
    for (unsigned k = 0; ((k < 200) && good); (k++)) {
        const uint32_t b = ((rnd() % 32u));
        if ((rnd() & 1u)) {
            seed[b] = ((rnd() | 1u));
            written[b] = true;
            good = fill(id, b, 65536, seed[b]);
        } else if (written[b])
            good = verify(id, b, 65536, seed[b]);
        if (sgx->stop_requested())
            break;
    }
    check(good, "random reads and writes match");
    sgx_store_stats_t st;
    (void)sgx->store_stats(id, (&st));
    sayf(
        "    %lu ms: hits %lu misses %lu evictions %lu read %lu KB written %lu KB max wait %lu ms\n",
        (unsigned long)(sgx->ms() - t0), (unsigned long)st.hits,
        (unsigned long)st.misses, (unsigned long)st.evictions,
        (unsigned long)(st.bytes_read / 1024u),
        (unsigned long)(st.bytes_written / 1024u),
        (unsigned long)(st.max_wait_us / 1000u));
    check((sgx->store_close(id) == 0), "close (writes back)");
    id = open_store("st64k.bin", 65536, 32, 2, SGX_STORE_READONLY);
    good = ((id >= 0));
    for (uint32_t b = 0; ((b < 32) && good); (b++))
        good = ((written[b] ? verify(id, b, 65536, seed[b]) : true));
    check(good, "reopen: every written block matches");
    if ((id >= 0))
        (void)sgx->store_close(id);
    (void)sgx->remove(p);
}

static void t4(void) {
    say("[4] prefetch\n");
    const int id = open_store("st4k.bin", 4096, 64, 8, SGX_STORE_READONLY);
    if ((!check((id >= 0), "open")))
        return;
    check((sgx->store_prefetch(id, 10, 4) == 4), "prefetch 4 blocks");
    sgx_store_stats_t a, b;
    (void)sgx->store_stats(id, (&a));
    bool good = true;
    for (uint32_t k = 10; (k < 14); (k++))
        good &= verify(id, k, 4096, 0x1111u);
    (void)sgx->store_stats(id, (&b));
    check(((good && (b.misses == a.misses)) && (b.hits == (a.hits + 4u))),
          "gets after prefetch all hit");
    (void)sgx->store_close(id);
}

static void t5(void) {
    say("[5] errors\n");
    check(
        (open_store("st4k.bin", 3000, 1, 1, SGX_STORE_READONLY) == -SGX_EINVAL),
        "block size not a power of two = EINVAL");
    check(
        (open_store("st4k.bin", 4096, 1, 0, SGX_STORE_READONLY) == -SGX_EINVAL),
        "no cache = EINVAL");
    check((open_store("st4k.bin", 4096, 999, 2, SGX_STORE_READONLY) ==
           -SGX_EINVAL),
          "file too small = EINVAL");
    check((open_store("nofile.bin", 4096, 4, 2, SGX_STORE_READONLY) ==
           -SGX_ENOENT),
          "no file = ENOENT");
    check((open_store("st4k.bin", 4096, 4, 2, SGX_STORE_RAW) == -SGX_ENOTSUP),
          "RAW = ENOTSUP");
    check((open_store("st4k.bin", 4096, 4, 2,
                      (SGX_STORE_READONLY | SGX_STORE_CREATE)) == -SGX_EINVAL),
          "READONLY + CREATE = EINVAL");
    {
        sgx_store_config_t c;
        memset((&c), 0, sizeof c);
        c.path = "S:/SystemFiles/st.bin";
        c.block_size = 4096;
        c.block_count = 1;
        c.cache_blocks = 1;
        c.flags = SGX_STORE_CREATE;
        check((sgx->store_open((&c)) == -SGX_EROFS),
              "writable store on S: = EROFS");
    }
    const int id = open_store("st4k.bin", 4096, 64, 2, SGX_STORE_WRITEBACK);
    if ((!check((id >= 0), "open (cache 2)")))
        return;
    check(((sgx->store_get(id, 64) == NULL) &&
           (sgx->store_error(id) == -SGX_EINVAL)),
          "block out of range = NULL / EINVAL");
    void *a = sgx->store_get(id, 0), *b = sgx->store_get(id, 1);
    check((((a && b) && (sgx->store_get(id, 2) == NULL)) &&
           (sgx->store_error(id) == -SGX_EBUSY)),
          "all cache blocks taken = NULL / EBUSY");
    void *a2 = sgx->store_get(id, 0);
    check((a2 == a), "the same block twice gives the same address");
    check((sgx->store_close(id) == -SGX_EBUSY), "close while taken = EBUSY");
    static uint32_t other;
    check((sgx->store_release((&other), 0) == -SGX_EINVAL),
          "release of an unknown address = EINVAL");
    check((sgx->store_release(((uint8_t *)a + 100), 0) == 0),
          "release by an address inside the block");
    (void)sgx->store_release(a2, 0);
    (void)sgx->store_release(b, 0);
    check((sgx->store_release(b, 0) == -SGX_EINVAL), "release twice = EINVAL");
    check((sgx->store_close(id) == 0), "close");
    check(((sgx->store_get(id, 0) == NULL) &&
           (sgx->store_error(id) == -SGX_EINVAL)),
          "closed store = NULL / EINVAL");
}

// FB の余りのページ（ABI 4.0 の fb_lend_spare）: モード 2 で 0 ページを残して借り、全部に書いて読み返す。借りている間の断りも見る
static void t6(void) {
    say("[6] fb_lend_spare\n");
    if ((!check((sgx->set_mode(SGX_MODE_TEXT_FB) == NULL), "set_mode 2")))
        return;
    void *pg[4] = {0};
    uint32_t pb = 0;
    const unsigned n = sgx->fb_lend_spare(0, pg, 4, (&pb));
    check(((n == ((unsigned)sgx->fb_pages() - 1u)) &&
           (pb == ((640u * 480u) * 2u))),
          "lent all pages but the kept one");
    sayf("    %u pages x %lu B\n", n, (unsigned long)pb);
    bool good = ((n > 0));
    for (unsigned k = 0; (k < n); (k++)) {
        uint32_t *w = pg[k];
        for (uint32_t i = 0; (i < (pb / 4u)); (i++))
            w[i] = pat(k, i, 0x3333u);
    }
    for (unsigned k = 0; ((k < n) && good); (k++)) {
        const uint32_t *w = pg[k];
        for (uint32_t i = 0; ((i < (pb / 4u)) && good); (i++))
            good = ((w[i] == pat(k, i, 0x3333u)));
    }
    check(good, "the lent pages keep what was written");
    check(((sgx->disp_page() == 0) && (sgx->write_page() == 0)),
          "display and write page are the kept page");
    sgx->set_disp_page(1);
    sgx->set_write_page(2);
    check(((sgx->disp_page() == 0) && (sgx->write_page() == 0)),
          "switching to a lent page is ignored");
    check(((sgx->fb_page(1) == NULL) && (sgx->fb_page(0) != NULL)),
          "fb_page of a lent page is NULL");
    // ABI 4.3 から、断るのは FB が CLUT に変わるモード 3・4 だけ（2026-12-19 に試しを合わせた）
    check((sgx->set_mode(SGX_MODE_TEXT_LR_C8) != NULL),
          "set_mode 3 is refused while lent");
    check((sgx->fb_lend_spare(0, pg, 4, (&pb)) == 0), "lending twice gives 0");
    sgx->fb_return();
    check((sgx->fb_page(1) != NULL), "fb_page works again after fb_return");
    check((sgx->set_mode(SGX_MODE_TEXT) == NULL), "set_mode 1 after fb_return");
}

// 別のタスクから書いて flush する（2026-11-06、povray の描画の受け手のタスクが flush すると EIO だった）
static volatile int tk_id, tk_done, tk_fail, tk_first_rc;
static volatile uint32_t tk_flushes, tk_max_ms;
static void tk_worker(void *arg) {
    (void)arg;
    for (uint32_t b = 0; ((b < 32) && (!tk_fail)); (b++)) {
        if ((!fill(tk_id, b, 4096, 0x6666u))) {
            tk_fail = 1;
            break;
        }
        const uint32_t t0 = sgx->ms();
        const int r = sgx->store_flush(tk_id);
        const uint32_t dt = ((sgx->ms() - t0));
        if ((dt > tk_max_ms))
            tk_max_ms = dt;
        if (r) {
            tk_fail = 2;
            tk_first_rc = r;
            break;
        }
        tk_flushes++;
    }
    tk_done = 1;
}
static void clean(void) {
    char p[260];
    path(p, sizeof p, "st4k.bin");
    (void)sgx->remove(p);
    path(p, sizeof p, "stkeep.bin");
    (void)sgx->remove(p);
    path(p, sizeof p, "st64k.bin");
    (void)sgx->remove(p);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    if ((argc < 2)) {
        say("usage: storetest.sgx DIR [all|keep|check|clean]\n");
        return 2;
    }
    snprintf(dir, sizeof dir, "%s", argv[1]);
    const char *step = (((argc > 2) ? argv[2] : "all"));
    if ((sgx->size < (offsetof(sgx_api_t, store_error) + sizeof(void *)))) {
        say("the firmware has no block store (ABI 4.0)\n");
        return 1;
    }
    if ((!strcmp(step, "keep"))) {
        char p[260];
        path(p, sizeof p, "stkeep.bin");
        (void)sgx->remove(p);
        const int id = open_store("stkeep.bin", 4096, 16, 4, SGX_STORE_CREATE);
        bool all = ((id >= 0));
        for (uint32_t b = 0; ((b < 16) && all); (b++))
            all = fill(id, b, 4096, 0x2222u);
        check(all, "keep: wrote 16 blocks, exit without flush or close");
    } else if ((!strcmp(step, "check"))) {
        const int id =
            open_store("stkeep.bin", 4096, 16, 4, SGX_STORE_READONLY);
        bool all = ((id >= 0));
        for (uint32_t b = 0; ((b < 16) && all); (b++))
            all = verify(id, b, 4096, 0x2222u);
        check(all,
              "check: the blocks written by keep were written back at exit");
        if ((id >= 0))
            (void)sgx->store_close(id);
    } else if (
        (!strcmp(
            step,
            "m2"))) { // FB を出したまま（モード 2）開く・作る・読み書きする（2026-11-06、povray が実機で止まると知らせた）
        check((sgx->set_mode(SGX_MODE_TEXT_FB) == NULL), "set_mode 2");
        sgx->set_fb_visible(true);
        uint32_t t0 = sgx->ms();
        int id = open_store("st4k.bin", 4096, 64, 8,
                            (SGX_STORE_WRITEBACK | SGX_STORE_CREATE));
        sayf("    open existing/create 4KB x 64 in mode 2: %d in %lu ms\n", id,
             (unsigned long)(sgx->ms() - t0));
        bool all = ((id >= 0));
        for (uint32_t b = 0; ((b < 64) && all); (b++))
            all = fill(id, b, 4096, 0x4444u);
        for (uint32_t b = 0; ((b < 64) && all); (b++))
            all = verify(id, b, 4096, 0x4444u);
        check(all, "mode 2: write and read back 64 blocks");
        check(((id >= 0) && (sgx->store_close(id) == 0)), "mode 2: close");
        char p[260];
        path(p, sizeof p, "stm2.bin");
        (void)sgx->remove(p);
        t0 = sgx->ms();
        id = open_store("stm2.bin", 65536, 8, 2, SGX_STORE_CREATE);
        sayf("    create 64KB x 8 in mode 2: %d in %lu ms\n", id,
             (unsigned long)(sgx->ms() - t0));
        check(((((id >= 0) && fill(id, 7, 65536, 0x5555u)) &&
                verify(id, 7, 65536, 0x5555u)) &&
               (sgx->store_close(id) == 0)),
              "mode 2: new store");
        (void)sgx->remove(p);
        check((sgx->set_mode(SGX_MODE_TEXT) == NULL), "set_mode 1");
    } else if (
        ((!strcmp(step, "task")) ||
         (!strcmp(
             step,
             "task1")))) { // 別のタスクから書いて flush する。task はモード 2、task1 はモード 1
        const bool m2 = (!strcmp(step, "task"));
        if (m2) {
            check((sgx->set_mode(SGX_MODE_TEXT_FB) == NULL), "set_mode 2");
            sgx->set_fb_visible(true);
        }
        char p[260];
        path(p, sizeof p, "sttask.bin");
        (void)sgx->remove(p);
        tk_id = open_store("sttask.bin", 4096, 32, 8, SGX_STORE_CREATE);
        check((tk_id >= 0), "open a store for the worker task");
        if ((tk_id >= 0)) {
            const sgx_task_t *t =
                sgx->task_create(tk_worker, NULL, 16384, 0, false, "stw");
            check((t != NULL), "create the worker task");
            const uint32_t t0 = sgx->ms();
            while (((t && (!tk_done)) && ((sgx->ms() - t0) < 60000u)))
                sgx->sleep_us(20000); // 主のタスクは眠って待つ（povray と同じ）
            sayf(
                "    worker: %lu flushes, fail %d (rc %d), longest flush %lu ms, %lu ms in all\n",
                (unsigned long)tk_flushes, tk_fail, tk_first_rc,
                (unsigned long)tk_max_ms, (unsigned long)(sgx->ms() - t0));
            check(((tk_done && (!tk_fail)) && (tk_flushes == 32)),
                  "the worker wrote and flushed 32 blocks");
            bool all = true;
            for (uint32_t b = 0; ((b < 32) && all); (b++))
                all = verify(tk_id, b, 4096, 0x6666u);
            check(all, "the main task reads them back");
            check((sgx->store_close(tk_id) == 0), "close");
        }
        (void)sgx->remove(p);
        if (m2)
            check((sgx->set_mode(SGX_MODE_TEXT) == NULL), "set_mode 1");
    } else if ((!strcmp(step, "clean"))) {
        clean();
        say("cleaned\n");
        return 0;
    } else {
        t1_t2();
        t3();
        t4();
        t5();
        t6();
        clean();
    }
    sayf("STORETEST RESULT: %s %u/%u\n", ((n_ok == n_all) ? "PASS" : "FAIL"),
         n_ok, n_all);
    return (((n_ok == n_all) ? 0 : 1));
}
