// オーバーレイの見本と試し（2026-11-06）。実機用（QEMU の試しは scripts/test_overlay.py）。
// 同じフォルダの ovltest.ovl（14 個・約 1MB のモジュール）を、128KB のスロット 2 つへ入れ替えながら 300 回呼ぶ。2 回走らせる:
//   1. SDK の部品（sdk/sgx/sgx_overlay.c をこのプログラムに結んだもの）。スロットは psram_alloc、パックは ra_read
//   2. ABI 4.1 の api->ovl_*（ファームが読み込む。スロットは ovl_add_slot）。ファームが 4.1 より前なら飛ばす
// 段取りは ovl_driver.c（QEMU と同じ）。UART のログを `scripts/test_overlay.py --check-log ログ` で照らし合わせる（2 回分を分けて見る）
#include "sgx_api.h"
#include "ovl_test.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;
static sgx_file_t *pack;

static int p_read(void *user, uint32_t off, void *dst, uint32_t len) {
    (void)user;
    return (((sgx->ra_read(pack, off, dst, len) == 0) ? 0 : -SGX_EIO));
}
static void line(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
    sgx->term_write("\n", 1);
}

// ABI 4.1 の口
static int a_count(void *c) {
    (void)c;
    return sgx->ovl_count();
}
static int a_find(void *c, const char *n) {
    (void)c;
    return sgx->ovl_find(n);
}
static int a_info(void *c, int m, sgx_ovl_entry_t *e) {
    (void)c;
    return sgx->ovl_info(m, e);
}
static int a_load(void *c, int s, int m) {
    (void)c;
    return sgx->ovl_load(s, m);
}
static int a_bind(void *c, int s, int m, void *f, uint32_t n) {
    (void)c;
    return sgx->ovl_bind(s, m, f, n);
}
static int a_unload(void *c, int s) {
    (void)c;
    return sgx->ovl_unload(s);
}
static int a_loaded(void *c, int s) {
    (void)c;
    return sgx->ovl_loaded(s);
}
static int a_pin(void *c, int s) {
    (void)c;
    return sgx->ovl_pin(s);
}
static int a_unpin(void *c, int s) {
    (void)c;
    return sgx->ovl_unpin(s);
}
static uint32_t a_gen(void *c, int s) {
    (void)c;
    return sgx->ovl_gen(s);
}
static int a_stats(void *c, sgx_ovl_stats_t *o) {
    (void)c;
    return sgx->ovl_stats(o);
}
static const ovl_ops_t abi_ops = {a_count, a_find,   a_info,   a_load,
                                  a_bind,  a_unload, a_loaded, a_pin,
                                  a_unpin, a_gen,    a_stats,  NULL};

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)argc;
    (void)argv;
    int err = 0, r = 0;
    char b[64];
    line("RUN sdk");
    pack = api->ra_open("ovltest.ovl", (&err));
    if ((!pack)) {
        line("E file");
        line("END fail");
        return 1;
    }
    uint8_t *s0 = api->psram_alloc((128u * 1024u), 8),
            *s1 = api->psram_alloc((128u * 1024u),
                                   8); // キャッシュを通る窓（コードを走らせる）
    // The two allocations are separate; cppcheck treats identical calls as one value.
    // cppcheck-suppress knownConditionTrueFalse
    if (((!s0) || (!s1))) {
        line("E memory");
        line("END fail");
        api->ra_close(pack);
        return 1;
    }
    ovl_test_env_t env = {p_read,           NULL, NULL, {s0, s1},
                          ((128u * 1024u)), line, 300,  NULL};
    uint32_t t0 = api->ms();
    r |= ovl_run_tests((&env));
    // The tests consume time; cppcheck treats ms() as a pure function.
    // cppcheck-suppress duplicateExpression
    snprintf(b, sizeof b, "TIME %lu ms", (unsigned long)(api->ms() - t0));
    line(b);
    api->ra_close(pack);
    api->psram_free(s1);
    api->psram_free(s0);

    if ((api->size < (offsetof(sgx_api_t, ovl_close) + sizeof(void *)))) {
        line("SKIP abi (firmware before ABI 4.1)");
        return r;
    }
    line("RUN abi");
    int e = api->ovl_open("ovltest.ovl", ovl_test_host());
    if ((!e)) {
        const int slot0 = api->ovl_add_slot((128u * 1024u));
        const int slot1 = api->ovl_add_slot((128u * 1024u));
        if ((slot0 != 0))
            e = -SGX_ENOMEM;
        else if ((slot1 != 1))
            e = -SGX_ENOMEM;
    }
    if (e) {
        snprintf(b, sizeof b, "E ovl_open %d", e);
        line(b);
        line("END fail");
        return 1;
    }
    env.ops = (&abi_ops);
    t0 = api->ms();
    r |= ovl_run_tests((&env));
    snprintf(b, sizeof b, "TIME %lu ms", (unsigned long)(api->ms() - t0));
    line(b);
    api->ovl_close();
    return r;
}
