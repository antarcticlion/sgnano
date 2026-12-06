#!/usr/bin/env python3
"""オーバーレイの試しのモジュールを作る（2026-11-06）。大きな定数の表を持つモジュールを C のソースに書き出す。

  使い方: gen_modules.py <out_dir>         -> out_dir/mod0.c ... mod<N-1>.c, huge.c, bigbss.c, modules.txt
  ほかからは import して MODULES・expected_*() を使う（scripts/test_overlay.py が実機・QEMU の出力と照らし合わせる）

モジュールの中身（どれも同じ形、数だけ違う）:
- table[n]: 定数の表（n 語。像の大部分。数十〜200KB）
- ops[8]: 関数ポインタの表（再配置）・tabp: 表を指すポインタ（再配置）・data_ctr: .data（呼ぶたびに増える）・calls と big_bss[b]: .bss
- apply(x): calls++、ops[x & 7](x)、常駐の mix(x, table[x % n]) を呼び戻し、note(y) で知らせ、data_ctr と xor して data_ctr を 1 増やす
"""
import os, sys

M32 = 0xFFFFFFFF
SLOT_BYTES = 128 * 1024

# (名前, 表の語数, .bss の語数)。普通のモジュールは 14 個で合わせて約 1.1MB、スロット 2 つ（各 128KB）に入れ替える
NORMAL = [(6000, 64), (30000, 512), (12000, 2048), (24000, 16), (8000, 4096), (29000, 128), (16000, 1024),
          (20000, 256), (9000, 8), (27000, 300), (14000, 5000), (31000, 64), (10000, 2000), (22000, 700)]
MODULES = [("mod%d" % i, n, b) for i, (n, b) in enumerate(NORMAL)] + [
    ("huge", 52000, 16),        # 像だけで 208KB: スロットに入らない
    ("bigbss", 15000, 20000),   # 像 60KB + .bss 80KB: 合わせると入らない
]


def rotl(x, r): return ((x << r) | (x >> (32 - r))) & M32
def rotr(x, r): return ((x >> r) | (x << (32 - r))) & M32


def table(k, n):
    v = (0x9E3779B9 * (k + 1)) & M32
    out = []
    for _ in range(n):
        v = (v * 1664525 + 1013904223) & M32
        out.append(v)
    return out


def seed_data(k): return (0xA5A50000 + k * 0x1234567) & M32


def op(j, x, k):
    if j == 0: return (x * 0x01000193 + k) & M32
    if j == 1: return rotl(x, 5) ^ k
    if j == 2: return ((x + (x >> 3)) & M32) ^ ((k * 7) & M32)
    if j == 3: return ((~x & M32) + k) & M32
    if j == 4: return (x * x + k) & M32
    if j == 5: return rotr(x, 11) ^ ((k << 3) & M32)
    if j == 6: return (x - k * 0x9E37) & M32
    return ((x ^ (x >> 16)) * 0x45D9F3B) & M32


def mix(a, b): return ((a * 2654435761) & M32) ^ ((b + (a >> 7)) & M32)


def expected_checksum(k, tab):
    h = k
    for v in tab:
        h = rotl(h, 5) ^ v
    return h


def expected_apply(k, tab, x, nth):
    """nth は読み込んでから何回目の apply か（0 から）。.data の数えが初めの値から増える"""
    y = op(x & 7, x, k)
    y = mix(y, tab[y % len(tab)])
    return y, y ^ ((seed_data(k) + nth) & M32)          # (note に渡す値, 返す値)


def source(k, name, n, b):
    vals = table(k, n)
    rows = []
    for i in range(0, n, 8):
        rows.append("    " + ", ".join("0x%08xu" % v for v in vals[i:i + 8]) + ",")
    return """// オーバーレイの試しのモジュール %(name)s（gen_modules.py が作る。手で直さない）
#include "sgx_overlay.h"
#include "ovl_test.h"

#define K %(k)du
#define N %(n)du
#define B %(b)du
static const uint32_t table[N] = {
%(rows)s
};
static const uint32_t *const tabp = table;           // 定数を指すポインタ（再配置）
static volatile uint32_t data_ctr = 0x%(seed)08xu;   // .data（呼ぶたびに増える。読み込み直すと初めの値に戻るか）
static uint32_t calls;                               // .bss
static uint32_t big_bss[B];                          // .bss（読み込むたびに 0 か）
static const ovl_host_t *H;
static const char mod_name[] = "%(name)s";

static uint32_t rotl(uint32_t x, unsigned r) { return (x << r) | (x >> (32u - r)); }
static uint32_t rotr(uint32_t x, unsigned r) { return (x >> r) | (x << (32u - r)); }
static uint32_t f0(uint32_t x) { return x * 0x01000193u + K; }
static uint32_t f1(uint32_t x) { return rotl(x, 5) ^ K; }
static uint32_t f2(uint32_t x) { return (x + (x >> 3)) ^ (K * 7u); }
static uint32_t f3(uint32_t x) { return ~x + K; }
static uint32_t f4(uint32_t x) { return x * x + K; }
static uint32_t f5(uint32_t x) { return rotr(x, 11) ^ (K << 3); }
static uint32_t f6(uint32_t x) { return x - K * 0x9E37u; }
static uint32_t f7(uint32_t x) { return (x ^ (x >> 16)) * 0x45D9F3Bu; }
static uint32_t (*const ops[8])(uint32_t) = { f0, f1, f2, f3, f4, f5, f6, f7 };   // 関数ポインタの表（再配置）

static uint32_t checksum(void) {
    uint32_t h = K;
    for (uint32_t i = 0; i < N; i++) h = rotl(h, 5) ^ tabp[i];
    for (uint32_t i = 0; i < B; i++) if (big_bss[i]) h ^= 0xDEADu;   // .bss が 0 でなければ値が変わる
    return h;
}
static uint32_t apply(uint32_t x) {
    calls++;
    big_bss[calls %% B] += x;
    uint32_t y = ops[x & 7u](x);
    y = H->mix(y, tabp[y %% N]);
    H->note(y);
    return y ^ data_ctr++;
}
static uint32_t count(void) { return calls; }
static const char *name(void) { return mod_name; }
static int init(const sgx_ovl_ctx_t *c, void *iface, uint32_t size) {
    if (size < sizeof(ovl_iface_t) || calls) return -1;
    H = (const ovl_host_t *)c->host;
    ovl_iface_t *f = (ovl_iface_t *)iface;
    f->checksum = checksum; f->apply = apply; f->count = count; f->name = name;
    f->magic = 0x0F100000u + K;
    return 0;
}
SGX_OVL_MODULE(init);
""" % dict(name=name, k=k, n=n, b=b, rows="\n".join(rows), seed=seed_data(k))


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    for k, (name, n, b) in enumerate(MODULES):
        p = os.path.join(out, name + ".c")
        src = source(k, name, n, b)
        if not os.path.exists(p) or open(p).read() != src:   # 同じなら書かない（組み直しを起こさない）
            with open(p, "w") as f:
                f.write(src)
    with open(os.path.join(out, "modules.txt"), "w") as f:
        for name, n, b in MODULES:
            f.write("%s %d %d\n" % (name, n, b))


if __name__ == "__main__":
    main()
