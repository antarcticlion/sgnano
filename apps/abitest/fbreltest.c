// ABI 5.18 の試し（2026-11-24）: モード 2 フレームバッファの動的解放（fb_release）・再確保（fb_acquire）・自動確保。
// 結果は FBRELTEST RESULT: PASS/FAIL n/m
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>
extern const sgx_api_t *sgx;

static unsigned n_ok, n_all;
static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
    sgx->log(s, (unsigned)strlen(s));
}
static void check(int c, const char *w) {
    char b[160];
    n_all++;
    if (c)
        n_ok++;
    snprintf(b, sizeof b, "%s %s\n", (c ? "  ok  " : "  NG  "), w);
    say(b);
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    char b[160];
    snprintf(
        b, sizeof b,
        "fbreltest (ABI %u.%u, run_ctx=%u, init fb_pages=%d, psram_largest=%lu KB)\n",
        api->abi_major, api->abi_minor, api->run_context(), api->fb_pages(),
        (unsigned long)(api->psram_largest() / 1024u));
    say(b);

    check(((api->abi_major > 5) ||
           ((api->abi_major == 5) && (api->abi_minor >= 18))),
          "ABI >= 5.18");
    check(((api->fb_release != NULL) && (api->fb_acquire != NULL)),
          "fb_release / fb_acquire present");
    if (((!api->fb_release) || (!api->fb_acquire))) {
        snprintf(b, sizeof b, "FBRELTEST RESULT: FAIL %u/%u\n", n_ok, n_all);
        say(b);
        return 1;
    }

    // 1. モード 2 にして FB 確保状態を作る
    check((api->set_mode(SGX_MODE_TEXT_FB) == NULL),
          "set_mode(2) auto-acquires FB");
    const int pages_m2 = api->fb_pages();
    const uint32_t largest_with_fb = api->psram_largest();
    snprintf(b, sizeof b,
             "  with FB: pages=%d, page0=%p, psram_largest=%lu KB\n", pages_m2,
             (void *)api->fb_page(0), (unsigned long)(largest_with_fb / 1024u));
    say(b);
    check(((pages_m2 >= 1) && (api->fb_page(0) != NULL)),
          "FB allocated in mode 2");

    // 2. モード 2 使用中の解放は -SGX_EBUSY で拒否される
    check((api->fb_release() == -SGX_EBUSY),
          "fb_release refused while mode 2 is active");

    // 3. モード 1 に切り替えて解放すると PSRAM 空きが大幅に増える
    check((api->set_mode(SGX_MODE_TEXT) == NULL), "set_mode(1)");
    check((api->fb_release() == 0), "fb_release succeeds in mode 1");
    check(((api->fb_pages() == 0) && (api->fb_page(0) == NULL)),
          "fb_pages()==0 after release");
    const volatile uint32_t largest_no_fb = api->psram_largest();
    const long grew_kb =
        (((long)(largest_no_fb / 1024u) - (long)(largest_with_fb / 1024u)));
    snprintf(b, sizeof b, "  without FB: psram_largest=%lu KB (%+ld KB)\n",
             (unsigned long)(largest_no_fb / 1024u), grew_kb);
    say(b);
    check((largest_no_fb >= (largest_with_fb + (2000u * 1024u))),
          "psram_largest grew by >= 2000 KB");

    // 4. 解放した巨大な連続領域を psram_alloc で確保して読み書きテスト
    const uint32_t big_sz =
        (((largest_no_fb > (128u * 1024u)) ? (largest_no_fb - (128u * 1024u))
                                           : (512u * 1024u)));
    volatile uint32_t *big = (volatile uint32_t *)api->psram_alloc(big_sz, 32);
    snprintf(b, sizeof b, "  big psram_alloc(%lu KB) = %p\n",
             (unsigned long)(big_sz / 1024u), (const void *)big);
    say(b);
    check((big != NULL), "big contiguous psram_alloc succeeded");
    if (big) {
        big[0] = 0x12345678u;
        big[((big_sz / 4u) - 1u)] = 0xCAFEBABEu;
        check(((big[0] == 0x12345678u) &&
               (big[((big_sz / 4u) - 1u)] == 0xCAFEBABEu)),
              "big block read/write OK");
        api->psram_free((void *)(uintptr_t)big);
    }

    // 5. 明示的 fb_acquire で再確保できる
    const int acq = api->fb_acquire(0);
    snprintf(b, sizeof b, "  fb_acquire(0) -> %d pages, page0=%p\n", acq,
             (void *)api->fb_page(0));
    say(b);
    check(((acq >= 1) && (api->fb_page(0) != NULL)), "fb_acquire(0) succeeded");

    // 6. 最後に解放したまま終了（ファイラー復帰時に自動再取得＆壁紙描画されることを確認するため）
    check((api->fb_release() == 0), "final fb_release before exit");

    snprintf(b, sizeof b, "FBRELTEST RESULT: %s %u/%u\n",
             ((n_ok == n_all) ? "PASS" : "FAIL"), n_ok, n_all);
    say(b);
    return (((n_ok == n_all) ? 0 : 1));
}
