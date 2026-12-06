// オーバーレイの試しの段取り（2026-11-06）。QEMU（scripts/qemu_ovl/main.c）と実機（ovltest.c）で同じものを走らせる。
// 出す行（scripts/test_overlay.py が gen_modules.py の値から同じ計算をして照らし合わせる）:
//   P count                         パックのモジュールの数
//   C step module slot checksum     読み込み直したときの checksum（像が全部正しいか・.bss が 0 か）
//   S step module slot x out count  apply の結果と回数
//   E what code                     わざと起こす誤り（期待する番号は test_overlay.py が知っている）
//   H notes sum                     常駐への呼び戻しの数と累計
//   T loads hits bytes relocs failures
//   END ok / END fail（この段取りの中で分かる誤り: init の失敗・名前・magic）
#include "ovl_test.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static const ovl_test_env_t *E;
static uint32_t host_notes, host_sum;

static uint32_t h_mix(uint32_t a, uint32_t b) {
    return (((a * 2654435761u) ^ (b + (a >> 7))));
}
static void h_note(uint32_t v) {
    host_notes++;
    host_sum = (((host_sum * 31u) + v));
}
static const ovl_host_t host = {h_mix, h_note};
const void *ovl_test_host(void) {
    return (&host);
}

// SDK の道の口
static int s_count(void *c) {
    return sgx_ovl_count(c);
}
static int s_find(void *c, const char *n) {
    return sgx_ovl_find(c, n);
}
static int s_info(void *c, int m, sgx_ovl_entry_t *e) {
    return sgx_ovl_info(c, m, e);
}
static int s_load(void *c, int s, int m) {
    return sgx_ovl_load(c, s, m);
}
static int s_bind(void *c, int s, int m, void *f, uint32_t n) {
    return sgx_ovl_bind(c, s, m, f, n);
}
static int s_unload(void *c, int s) {
    return sgx_ovl_unload(c, s);
}
static int s_loaded(void *c, int s) {
    return sgx_ovl_loaded(c, s);
}
static int s_pin(void *c, int s) {
    return sgx_ovl_pin(c, s);
}
static int s_unpin(void *c, int s) {
    return sgx_ovl_unpin(c, s);
}
static uint32_t s_gen(void *c, int s) {
    return sgx_ovl_gen(c, s);
}
static int s_stats(void *c, sgx_ovl_stats_t *o) {
    *o = ((sgx_ovl_t *)c)->st;
    return 0;
}

static uint32_t rng;
static uint32_t rnd(void) {
    rng ^= ((rng << 13));
    rng ^= ((rng >> 17));
    rng ^= ((rng << 5));
    return rng;
}

static void outf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void outf(const char *fmt, ...) {
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    E->out(b);
}

// わざと壊す読み出し（壊す場所はパックの中の位置で指す）
static struct {
    uint32_t at;
    uint32_t xor_word;
    bool on;
} mut;
static int mut_read(void *user, uint32_t off, void *dst, uint32_t len) {
    const int r = E->read(user, off, dst, len);
    if ((((r || (!mut.on)) || (mut.at < off)) || ((mut.at + 4u) > (off + len))))
        return r;
    uint32_t w;
    memcpy((&w), ((uint8_t *)dst + (mut.at - off)), 4);
    w ^= mut.xor_word;
    memcpy(((uint8_t *)dst + (mut.at - off)), (&w), 4);
    return 0;
}

int ovl_run_tests(const ovl_test_env_t *env) {
    E = env;
    host_notes = ((host_sum = 0));
    rng = 0x2545F491u;
    bool ok = true;
    static sgx_ovl_t o;
    ovl_ops_t sdk = {s_count,  s_find, s_info,  s_load, s_bind,  s_unload,
                     s_loaded, s_pin,  s_unpin, s_gen,  s_stats, (&o)};
    const ovl_ops_t *X = ((env->ops ? env->ops : (&sdk)));
    void *c = X->c;
    int r;
    if ((!env->ops)) {
        const sgx_ovl_io_t io = {mut_read, env->sync, env->user};
        r = sgx_ovl_open((&o), (&io), (&host));
        if (r) {
            outf("E open %d", r);
            outf("END fail");
            return 1;
        }
        for (int s = 0; (s < 2); (s++))
            if ((sgx_ovl_add_slot((&o), env->slot_mem[s], env->slot_bytes) !=
                 s))
                ok = false;
    } else
        outf("MODE abi");
    const int n = X->count(c);
    outf("P %d", n);
    // 名前で引ける（mod0, mod1, ... huge, bigbss）
    int huge = X->find(c, "huge"), bigbss = X->find(c, "bigbss");
    int normal = 0;
    char nm[20];
    for (;;) {
        snprintf(nm, sizeof nm, "mod%d", normal);
        if ((X->find(c, nm) != normal))
            break;
        normal++;
    }
    if ((((normal < 2) || (huge < 0)) || (bigbss < 0))) {
        outf("E names %d %d %d", normal, huge, bigbss);
        ok = false;
    }

    // 入れ替えて呼ぶ
    ovl_iface_t f[2];
    uint32_t gen[2] = {0, 0};
    bool have[2] = {false, false};
    for (unsigned step = 0; ((step < env->steps) && ok); (step++)) {
        const int m = (int)(rnd() % (uint32_t)normal), s = (int)(rnd() & 1u);
        const uint32_t x = rnd();
        if ((((!have[s]) || (X->loaded(c, s) != m)) ||
             (X->gen(c, s) != gen[s]))) {
            memset((&f[s]), 0, sizeof f[s]);
            r = X->bind(c, s, m, (&f[s]), sizeof f[s]);
            if (r) {
                outf("E bind %d", r);
                ok = false;
                break;
            }
            gen[s] = X->gen(c, s);
            have[s] = true;
            snprintf(nm, sizeof nm, "mod%d", m);
            if (((f[s].magic != (0x0F100000u + (uint32_t)m)) ||
                 strcmp(f[s].name(), nm))) {
                outf("E iface %d", m);
                ok = false;
                break;
            }
            outf("C %u %d %d %08lx", step, m, s,
                 (unsigned long)f[s].checksum());
        }
        const uint32_t y = f[s].apply(x);
        outf("S %u %d %d %08lx %08lx %lu", step, m, s, (unsigned long)x,
             (unsigned long)y, (unsigned long)f[s].count());
    }

    // わざと起こす誤り
    outf("E huge %d", X->load(c, 0, huge)); // 像がスロットより大きい: -ENOMEM
    outf("E bigbss %d",
         X->load(c, 1, bigbss)); // 像 + .bss がスロットより大きい: -ENOMEM
    outf("E loaded-after-fail %d %d", X->loaded(c, 0),
         X->loaded(c, 1)); // 失敗したスロットは空（-1）
    outf("E reload %d", X->load(c, 0, 0));
    outf("E pin %d", X->pin(c, 0));
    outf("E pinned-load %d",
         X->load(c, 0, 1)); // pin のあいだは替えられない: -EBUSY
    outf("E pinned-same %d", X->load(c, 0, 0));  // 同じものなら 0
    outf("E unload-pinned %d", X->unload(c, 0)); // -EBUSY
    outf("E unpin %d", X->unpin(c, 0));
    outf("E unpin-twice %d", X->unpin(c, 0)); // -EINVAL
    if ((!env->ops)) { // 像の頭（magic）を壊す: -EINVAL、スロットは空（読み出しを差し替えられる SDK の道だけ）
        sgx_ovl_entry_t e;
        (void)X->info(c, 1, (&e));
        mut.at = e.off;
        mut.xor_word = 0x01u;
        mut.on = true;
        outf("E bad-magic %d %d", X->load(c, 0, 1), X->loaded(c, 0));
        // 再配置の表の 1 語を像の外へ: -EINVAL
        mut.at = ((e.off + e.image_size));
        mut.xor_word = 0x00F00000u;
        outf("E bad-reloc %d %d", X->load(c, 0, 1), X->loaded(c, 0));
        // 入口をスロットの外へ（再配置の前の値を壊す）: -EINVAL
        mut.at = ((e.off + (uint32_t)offsetof(sgx_ovl_module_header_t, init)));
        mut.xor_word = 0x00800000u;
        outf("E bad-entry %d %d", X->load(c, 0, 1), X->loaded(c, 0));
        mut.on = false;
    }
    outf("E good-again %d %d", X->load(c, 0, 1), X->loaded(c, 0));
    outf("E bad-slot %d", X->load(c, 2, 0));
    outf("E bad-module %d", X->load(c, 0, n));
    outf("H %lu %08lx", (unsigned long)host_notes, (unsigned long)host_sum);
    sgx_ovl_stats_t st;
    memset((&st), 0, sizeof st);
    (void)X->stats(c, (&st));
    outf("T %lu %lu %lu %lu %lu", (unsigned long)st.loads,
         (unsigned long)st.hits, (unsigned long)st.bytes_read,
         (unsigned long)st.relocs, (unsigned long)st.failures);
    outf((ok ? "END ok" : "END fail"));
    return ((ok ? 0 : 1));
}
