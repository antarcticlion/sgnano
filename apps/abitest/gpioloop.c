// GPIO のジャンパーの試し（2026-11-13、ユーザー指示: C ボードの A0-A1・A2-A3・A4-A5・A6-A7 をジャンパーでつないで試す）。
// A0〜A7 = GP34〜41。組は (34,35) (36,37) (38,39) (40,41)。ファイラーから `gpioloop.sgx` で走らせ、結果は画面と UART のログへ。
//   1. SIO: 片方を出力にして High / Low を出し、相方の入力で読む（両向き）
//   2. プル: 両方を入力にし、片方だけプルアップ / プルダウンにすると、相方もそのレベルになる
//   3. 混線: 1 本を High にしても、組でないほかの 6 本（プルダウンの入力）は Low のまま
//   4. 連続の切り替え: 1 万回の High / Low を相方で読み、食い違いを数える（速さも出す）
//   5. PIO2: 1 つの SM で out pins,1 -> 待ち -> in pins,1 を回し、32 ビットの模様が相方から戻る（遅い分周と速い分周）
//   6. ADC: GP40 / 41 の片方をデジタルで High / Low にし、相方を ADC で読む（約 4095 / 約 0）
//   7. ファームのピン（GP0 = PSRAM の CS・GP20 = 音・GP44 = コンソール）は gpio_init が -EINVAL で断る
// 終わると全ピンを入力（プル無し）へ戻す。
#include "sgx_api.h"
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define HAS(field)                                                             \
    (sgx->size >= offsetof(sgx_api_t, field) + sizeof(sgx->field))
#define PIN_FIRST 34u
#define PIN_LAST 41u

static unsigned fails, checks;

static void out(const char *s) {
    const unsigned n = (unsigned)strlen(s);
    sgx->term_write(s, n);
    if (HAS(log))
        sgx->log(s, n);
}
static void outf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void outf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = sgx->vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if ((n > 0))
        out(b);
}
static void check(const char *name, bool ok, const char *detail) {
    checks++;
    if ((!ok))
        fails++;
    outf("  %-34s %s%s%s\n", name, (ok ? "ok" : "FAIL"),
         ((detail && (*detail)) ? "  " : ""), (detail ? detail : ""));
}
static unsigned partner(unsigned pin) {
    return ((pin ^ 1u));
} // 34<->35, 36<->37, ...

static void all_inputs(int pull) {
    for (unsigned p = PIN_FIRST; (p <= PIN_LAST); (p++)) {
        (void)sgx->gpio_init(p);
        (void)sgx->gpio_set_pull(p, pull);
    }
}
static void settle(void) {
    sgx->sleep_us(50);
}

// 1. SIO の出力 -> 相方の入力
static void test_sio(unsigned a) {
    const unsigned b = partner(a);
    char name[48], d[64];
    all_inputs(SGX_GPIO_PULL_NONE);
    (void)sgx->gpio_set_dir(a, true);
    bool ok = true;
    unsigned bad = 0;
    for (unsigned i = 0; (i < 8u); (i++)) {
        const bool v = (((i & 1u) != 0));
        sgx->gpio_put(a, v);
        settle();
        if ((sgx->gpio_get(b) != v)) {
            ok = false;
            bad++;
        }
    }
    snprintf(name, sizeof name, "SIO GP%u -> GP%u", a, b);
    snprintf(d, sizeof d, (bad ? "%u of 8 levels wrong" : ""), bad);
    check(name, ok, d);
    (void)sgx->gpio_init(a);
}

// 2. プル: 片方だけプルをかけると、相方もそのレベルになる
static void test_pull(unsigned a) {
    const unsigned b = partner(a);
    char name[48];
    all_inputs(SGX_GPIO_PULL_NONE);
    (void)sgx->gpio_set_pull(a, SGX_GPIO_PULL_UP);
    sgx->sleep_us(2000);
    const bool up = sgx->gpio_get(b);
    (void)sgx->gpio_set_pull(a, SGX_GPIO_PULL_DOWN);
    sgx->sleep_us(2000);
    const bool down = sgx->gpio_get(b);
    (void)sgx->gpio_set_pull(a, SGX_GPIO_PULL_NONE);
    snprintf(name, sizeof name, "pull on GP%u seen on GP%u", a, b);
    char d[48];
    snprintf(d, sizeof d, "up -> %u, down -> %u", (up ? 1u : 0u),
             (down ? 1u : 0u));
    check(name, (up && (!down)), d);
}

// 3. 混線: a を High にしたとき、組でないピンは Low のまま
static void test_crosstalk(unsigned a) {
    char name[48], d[96];
    all_inputs(SGX_GPIO_PULL_DOWN);
    (void)sgx->gpio_set_pull(a, SGX_GPIO_PULL_NONE);
    (void)sgx->gpio_set_pull(partner(a), SGX_GPIO_PULL_NONE);
    (void)sgx->gpio_set_dir(a, true);
    sgx->gpio_put(a, true);
    sgx->sleep_us(2000);
    unsigned high = 0;
    d[0] = 0;
    for (unsigned p = PIN_FIRST; (p <= PIN_LAST); (p++)) {
        if (((p == a) || (p == partner(a))))
            continue;
        if (sgx->gpio_get(p)) {
            high++;
            const size_t l = strlen(d);
            snprintf((d + l), (sizeof d - l), "%sGP%u high", (l ? ", " : ""),
                     p);
        }
    }
    const bool mate = sgx->gpio_get(partner(a));
    sgx->gpio_put(a, false);
    (void)sgx->gpio_init(a);
    snprintf(name, sizeof name, "GP%u high: only GP%u follows", a, partner(a));
    if ((!mate)) {
        const size_t l = strlen(d);
        snprintf((d + l), (sizeof d - l), "%sGP%u did not follow",
                 (l ? ", " : ""), partner(a));
    }
    check(name, ((high == 0u) && mate), d);
}

// 4. 連続の切り替え
static void test_toggle(unsigned a) {
    const unsigned b = partner(a);
    char name[48], d[64];
    all_inputs(SGX_GPIO_PULL_NONE);
    (void)sgx->gpio_set_dir(a, true);
    const unsigned n = 10000u;
    unsigned bad = 0;
    const uint64_t t0 = sgx->us();
    for (unsigned i = 0; (i < n); (i++)) {
        const bool v = (((i & 1u) != 0));
        sgx->gpio_put(a, v);
        if ((sgx->gpio_get(b) != v))
            bad++;
    }
    const uint64_t dt = ((sgx->us() - t0));
    (void)sgx->gpio_init(a);
    snprintf(name, sizeof name, "10000 toggles GP%u -> GP%u", a, b);
    snprintf(d, sizeof d, "%u wrong, %lu us (%lu k/s)", bad, (unsigned long)dt,
             (unsigned long)(dt ? (((uint64_t)n * 1000u) / dt) : 0u));
    check(name, (bad == 0u), d);
}

// 5. PIO2: out pins,1 / mov y,y [待ち] / in pins,1。自動の pull / push（32 ビット、右へ）。
// 待ちを 0・1・2・3・5・7・15・31 クロックにした 8 本を最初に 1 回だけ載せる（3 語 x 8 = 24 語、命令メモリは 32 語で外す口は無い。
// 片づけはプログラムの終わりにファームがする）。302MHz（分周 1）では 4 クロック（約 13ns）だと、ジャンパーを通ってピンが変わり
// 入力の同期回路を抜けるのが間に合わず 1 ビット遅れる（2026-11-13 の実機）。そこで分周 1 では読める最小の待ちを測る
static const uint8_t pio_delays[8] = {0u, 1u, 2u, 3u, 5u, 7u, 15u, 31u};
static int pio_offs[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
static bool pio_loaded;

static bool pio_load_all(void) {
    if (pio_loaded)
        return ((pio_offs[7] >= 0));
    pio_loaded = true;
    for (unsigned k = 0; (k < 8u); (k++)) {
        const uint16_t prog[3] = {
            0x6001, (uint16_t)(0xA042u | ((unsigned)pio_delays[k] << 8)),
            0x4001};
        pio_offs[k] = sgx->pio2_load(prog, 3);
        if ((pio_offs[k] < 0))
            return false;
    }
    return true;
}

// 戻り値: 食い違った語の数（負 = 用意に失敗）。first_* に最初の食い違い
static int pio_words(unsigned a, unsigned div, unsigned k, uint32_t *first_want,
                     uint32_t *first_got) {
    const unsigned b = partner(a);
    all_inputs(SGX_GPIO_PULL_NONE);
    const int off = pio_offs[k];
    int bad = -1;
    const bool ok =
        (((((((((((off >= 0) && (sgx->pio2_sm_claim(0) == 0)) &&
                 (sgx->pio2_gpio_init(a) == 0)) &&
                (sgx->pio2_gpio_init(b) == 0)) &&
               (sgx->pio2_sm_config(0, (unsigned)off, div, 0,
                                    ((unsigned)off + 2u), (unsigned)off,
                                    0) == 0)) &&
              (sgx->pio2_sm_pins(0, a, 1, a, 1, b, a, 0, 0, 0, b) == 0)) &&
             (sgx->pio2_sm_shift(0, 1, 1, 32, 1, 1, 32) == 0)) &&
            (sgx->pio2_sm_set_pindirs(0, a, 1u, 1) == 0)) &&
           (sgx->pio2_sm_set_pindirs(0, b, 0u, 1) == 0)) &&
          (sgx->pio2_sm_enable(0, true) == 0)));
    if (ok) {
        static const uint32_t pats[] = {0x00000000u, 0xFFFFFFFFu, 0xA5A5A5A5u,
                                        0x5A5A5A5Au, 0x12345678u, 0x80000001u};
        uint32_t rnd = 0x13579BDFu;
        bad = 0;
        for (unsigned i = 0; (i < (6u + 64u)); (i++)) {
            uint32_t w;
            if ((i < 6u))
                w = pats[i];
            else {
                rnd ^= ((rnd << 13));
                rnd ^= ((rnd >> 17));
                rnd ^= ((rnd << 5));
                w = rnd;
            }
            for (unsigned k2 = 0; ((k2 < 200000u) && (!sgx->pio2_sm_put(0, w)));
                 (k2++)) {
            }
            uint32_t g = 0;
            bool got = false;
            for (unsigned k2 = 0; ((k2 < 200000u) && (!got)); (k2++))
                got = ((sgx->pio2_sm_get(0, (&g)) == 1));
            if (((!got) || (g != w))) {
                if ((!bad)) {
                    *first_want = w;
                    *first_got = ((got ? g : 0xDEADDEADu));
                }
                bad++;
            }
        }
    }
    (void)sgx->pio2_sm_enable(0, false);
    (void)sgx->pio2_sm_unclaim(0);
    (void)sgx->gpio_init(a);
    (void)sgx->gpio_init(b);
    return bad;
}

// 分周 100（約 3MHz）、待ち 3 クロック: 70 語（決まった模様 6 + 乱数 64）が相方から戻る
static void test_pio(unsigned a) {
    char name[56], d[96];
    snprintf(name, sizeof name, "PIO2 GP%u -> GP%u (div 100)", a, partner(a));
    if ((!pio_load_all())) {
        check(name, false, "pio2_load failed");
        return;
    }
    uint32_t w = 0, g = 0;
    const int bad = pio_words(a, 100u, 3u, (&w), (&g));
    if ((bad < 0))
        snprintf(d, sizeof d, "setup failed");
    else if (bad)
        snprintf(d, sizeof d, "%d of 70 words wrong (want %08lx got %08lx)",
                 bad, (unsigned long)w, (unsigned long)g);
    else
        snprintf(d, sizeof d, "70 words");
    check(name, (bad == 0), d);
}

// 分周 1（302MHz）: 読める最小の待ちを測る。31 クロック（約 100ns）で読めれば合格
static void test_pio_fast(unsigned a) {
    char name[56], d[96];
    snprintf(name, sizeof name, "PIO2 GP%u -> GP%u (302 MHz)", a, partner(a));
    if ((!pio_load_all())) {
        check(name, false, "pio2_load failed");
        return;
    }
    int min_ok = -1;
    bool ok31 = false;
    for (unsigned k = 0; (k < 8u); (k++)) {
        uint32_t w = 0, g = 0;
        const int bad = pio_words(a, 1u, k, (&w), (&g));
        if (((bad == 0) && (min_ok < 0)))
            min_ok = (int)pio_delays[k];
        if ((k == 7u))
            ok31 = ((bad == 0));
    }
    if ((min_ok >= 0))
        snprintf(
            d, sizeof d,
            "reads with a wait of %d clocks or more (out -> in = %d clocks, about %d ns)",
            min_ok, (min_ok + 2), (((min_ok + 2) * 10) / 3));
    else
        snprintf(d, sizeof d, "no wait up to 31 clocks reads back");
    check(name, ok31, d);
}

// 6. ADC: 片方をデジタルで駆動、相方を ADC で読む（GP40 / 41）
static void test_adc(unsigned drive, unsigned sense) {
    char name[48], d[64];
    snprintf(name, sizeof name, "ADC GP%u reads GP%u", sense, drive);
    if ((!HAS(adc_read))) {
        check(name, true, "skipped (no ADC in this firmware)");
        return;
    }
    all_inputs(SGX_GPIO_PULL_NONE);
    (void)sgx->gpio_set_dir(drive, true);
    sgx->gpio_put(drive, true);
    sgx->sleep_us(1000);
    const int hi = sgx->adc_read(sense);
    sgx->gpio_put(drive, false);
    sgx->sleep_us(1000);
    const int lo = sgx->adc_read(sense);
    (void)sgx->gpio_init(drive);
    (void)sgx->gpio_init(sense);
    snprintf(d, sizeof d, "high -> %d, low -> %d (of 4095)", hi, lo);
    check(name, (((hi >= 3900) && (lo >= 0)) && (lo <= 200)), d);
}

// 7. ファームのピンは断る
static void test_guard(void) {
    static const unsigned pins[] = {0u, 20u, 44u};
    for (unsigned i = 0; (i < 3u); (i++)) {
        char name[48], d[32];
        const int rc = sgx->gpio_init(pins[i]);
        snprintf(name, sizeof name, "firmware pin GP%u refused", pins[i]);
        snprintf(d, sizeof d, "rc %d", rc);
        check(name, (rc == -SGX_EINVAL), d);
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    (void)argc;
    (void)argv;
    outf(
        "GPIO jumper test: A0-A1 A2-A3 A4-A5 A6-A7 = GP34-35 GP36-37 GP38-39 GP40-41 (ABI %u.%u)\n",
        sgx->abi_major, sgx->abi_minor);
    if (((!HAS(gpio_init)) || (!HAS(pio2_irq_clear)))) {
        out("this firmware has no GPIO / PIO2 (needs ABI 5.0)\n");
        return 1;
    }
    for (unsigned a = PIN_FIRST; (a <= PIN_LAST); (a++))
        test_sio(a);
    for (unsigned a = PIN_FIRST; (a <= PIN_LAST); (a++))
        test_pull(a);
    for (unsigned a = PIN_FIRST; (a <= PIN_LAST); (a++))
        test_crosstalk(a);
    for (unsigned a = PIN_FIRST; (a <= PIN_LAST); (a += 2u)) {
        test_toggle(a);
        test_toggle(partner(a));
    }
    for (unsigned a = PIN_FIRST; (a <= PIN_LAST); (a += 2u)) {
        test_pio(a);
        test_pio(partner(a));
        test_pio_fast(a);
        test_pio_fast(partner(a));
    }
    test_adc(40u, 41u);
    test_adc(41u, 40u);
    test_guard();
    all_inputs(SGX_GPIO_PULL_NONE);
    outf("GPIOLOOP RESULT: %s: %u checks, %u failed\n",
         (fails ? "FAIL" : "PASS"), checks, fails);
    return ((fails ? 1 : 0));
}
