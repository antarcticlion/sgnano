// オーバーレイの試し（2026-11-06）の常駐とモジュールの取り決め。QEMU の試し（scripts/test_overlay.py）と実機の見本（ovltest.sgx）で共通
#ifndef OVL_TEST_H
#define OVL_TEST_H

#include <stdint.h>
#include "sgx_overlay.h"

// 常駐がモジュールへ渡す表（ctx->host）
typedef struct {
    uint32_t (*mix)(uint32_t a, uint32_t b); // モジュールから常駐を呼び戻す
    void (*note)(
        uint32_t
            v); // 常駐の数え（呼び戻しが全部届いたかを最後に照らし合わせる）
} ovl_host_t;

// モジュールが埋める表（iface）
typedef struct {
    uint32_t (*checksum)(
        void); // 大きな定数の表を全部なめる（像が全部正しく読めたか・.bss が 0 か）
    uint32_t (*apply)(
        uint32_t
            x); // 関数ポインタの表・定数・.data・.bss・常駐への呼び戻しを全部通る
    uint32_t (*count)(void);   // 読み込んでからの apply の回数（.bss）
    const char *(*name)(void); // モジュールの中の文字列
    uint32_t magic;            // 0x0F100000 + モジュールの番号
} ovl_iface_t;

// オーバーレイの口（SDK の sgx_ovl_* か、ABI 4.1 の api->ovl_*）。c は SDK のときの sgx_ovl_t
typedef struct {
    int (*count)(void *c);
    int (*find)(void *c, const char *name);
    int (*info)(void *c, int m, sgx_ovl_entry_t *out);
    int (*load)(void *c, int s, int m);
    int (*bind)(void *c, int s, int m, void *iface, uint32_t n);
    int (*unload)(void *c, int s);
    int (*loaded)(void *c, int s);
    int (*pin)(void *c, int s);
    int (*unpin)(void *c, int s);
    uint32_t (*gen)(void *c, int s);
    int (*stats)(void *c, sgx_ovl_stats_t *out);
    void *c;
} ovl_ops_t;

// 試しの段取り（ovl_driver.c）。out に 1 行ずつ渡す。終わりは "END ok" か "END fail"。0 = 全部 ok
// ops が NULL なら SDK の道（read・slot_mem でパックを開き、わざと壊した読み出しの試しもする）。
// ops があれば、呼び手が ovl_test_host() を host に渡して開き、スロットを 2 つ足しておく（わざと壊す試しはしない。"MODE abi" を出す）
typedef struct {
    int (*read)(void *user, uint32_t off, void *dst, uint32_t len);
    void (*sync)(void *user, void *p, uint32_t n);
    void *user;
    uint8_t *slot_mem[2]; // スロット 2 つ（各 slot_bytes、8 バイト整列）
    uint32_t slot_bytes;
    void (*out)(const char *line);
    unsigned steps; // 入れ替えて呼ぶ回数
    const ovl_ops_t *ops;
} ovl_test_env_t;
int ovl_run_tests(const ovl_test_env_t *env);
const void *ovl_test_host(void);

#endif
