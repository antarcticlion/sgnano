// ABI 4.3 の試し（2026-11-07）: fb_lend_spare をモード 7 でも貸す・貸している間のモードの切り替え（0・1・2・7 は通る、3・4 は断る）。
// 残したページ（keep）と貸したページの中身が、切り替えのあとも残っていることを確かめる。結果は LENDTEST RESULT: PASS/FAIL n/m
#include "sgx_api.h"
#include <stdio.h>
#include <string.h>
extern const sgx_api_t *sgx; // sgx_crt0.c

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
static uint32_t pat(uint32_t i, uint32_t seed) {
    return (((i * 0x9E3779B1u) ^ seed));
}
static void fill(void *p, uint32_t bytes, uint32_t seed) {
    uint32_t *w = p;
    for (uint32_t i = 0; (i < (bytes / 4u)); (i++))
        w[i] = pat(i, seed);
}
static int same(const void *p, uint32_t bytes, uint32_t seed) {
    const uint32_t *w = p;
    for (uint32_t i = 0; (i < (bytes / 4u)); (i++))
        if ((w[i] != pat(i, seed)))
            return 0;
    return 1;
}

static void round_trip(int start_mode, const char *name) {
    char b[120];
    check((sgx->set_mode(start_mode) == NULL), name);
    uint16_t *keep = sgx->fb_page(0);
    check((keep != NULL), "fb_page(0)");
    if (keep)
        fill(keep, ((640u * 480u) * 2u), 0x1111u);
    void *pages[4] = {0};
    uint32_t pb = 0;
    const unsigned n = sgx->fb_lend_spare(0, pages, 4, (&pb));
    snprintf(b, sizeof b, "    lent %u pages of %lu B\n", n, (unsigned long)pb);
    say(b);
    check(((n > 0) && (pb > 0)), "fb_lend_spare lends pages");
    for (unsigned i = 0; (i < n); (i++))
        fill(pages[i], pb, (0x2222u + i));
    check((sgx->set_mode(SGX_MODE_TEXT_LR_C8) != NULL),
          "lent: set_mode 3 is refused");
    check((sgx->set_mode(SGX_MODE_TEXT_LR_C4) != NULL),
          "lent: set_mode 4 is refused");
    check((sgx->set_mode(SGX_MODE_TEXT_BM8) == NULL), "lent: set_mode 7");
    check((sgx->set_mode(SGX_MODE_TEXT_FB) == NULL), "lent: set_mode 2");
    check((sgx->set_mode(SGX_MODE_TEXT) == NULL), "lent: set_mode 1");
    check((sgx->set_mode(SGX_MODE_TEXT_FB) == NULL), "lent: set_mode 2 again");
    check((keep && same(keep, ((640u * 480u) * 2u), 0x1111u)),
          "the kept page 0 still holds its image");
    int all = 1;
    for (unsigned i = 0; (i < n); (i++))
        all &= same(pages[i], pb, (0x2222u + i));
    check(all, "the lent pages still hold their data");
    sgx->fb_return();
    check((sgx->set_mode(SGX_MODE_TEXT_LR_C8) == NULL),
          "after fb_return: set_mode 3");
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    char b[80];
    snprintf(b, sizeof b, "lendtest (firmware ABI %u.%u)\n", api->abi_major,
             api->abi_minor);
    say(b);
    round_trip(SGX_MODE_TEXT_FB, "start in mode 2");
    round_trip(SGX_MODE_TEXT_BM8, "start in mode 7 (ABI 4.3)");
    (void)sgx->set_mode(SGX_MODE_TEXT);
    snprintf(b, sizeof b, "LENDTEST RESULT: %s %u/%u\n",
             ((n_ok == n_all) ? "PASS" : "FAIL"), n_ok, n_all);
    say(b);
    return (((n_ok == n_all) ? 0 : 1));
}
