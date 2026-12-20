// クロックと電圧（2026-12-19、ユーザー指示: 既定は定格の 150MHz。設定で変えら
// れる。sgcore だけの設定）。S:/SystemSettings/sgcore.cfg の
//   clock = 302.4      MHz
//   voltage = 1.30     V（1.10〜1.30、0.05 刻み）
//   psram = gp47       PSRAM の CS（gp0・gp47・none。使うのは psram_probe.c）
//   psram_div = 1/2    PSRAM のクロック = clock の何分の 1 か（auto・1/1〜1/3）
// を起動のとき 1 回だけ読む。
// 無理な値で動かなくなると、画面の無い機械は手が出せない。だから定格以外で起
// 動したときは、ウォッチドッグを掛けて印を残し、5 秒動き続けたら印を消す。印
// が残ったまま再起動してきたら、その回は設定を使わず定格で起動する
#include "sgcore.h"
#include <m33beatos.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "hardware/clocks.h"
#include "hardware/structs/qmi.h"
#include "hardware/sync.h"
#include "hardware/vreg.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"
#include "storage/sysdisk.h"

#define CFG_PATH "SystemSettings/sgcore.cfg" // S: の中
#define DEF_KHZ 150000u
#define DEF_MV 1100u
#define MIN_KHZ 48000u
#define MAX_KHZ 400000u
#define TRIAL_MAGIC 0x5347434Bu // scratch[0] = クロック、[1] = PSRAM
#define TRIAL_OK_US 5000000u
#define TRIAL_WDT_MS 8000u
#define QSPI_MAX_KHZ 101000u // フラッシュ・PSRAM とも、実績のある 100.8MHz まで

static uint32_t now_khz = DEF_KHZ, now_mv = DEF_MV;
static bool trial, fell_back;
static bool psram_failed; // 前の起動は PSRAM の試しの途中で止まった
static char cfg[1025];

uint32_t clock_khz(void) {
    return now_khz;
}
uint32_t clock_mv(void) {
    return now_mv;
}
bool clock_fell_back(void) {
    return fell_back;
}
uint32_t clock_qspi_div(uint32_t khz) {
    const uint32_t d = ((((khz + QSPI_MAX_KHZ) - 1u) / QSPI_MAX_KHZ));
    return (((d < 2u) ? 2u : d));
}

// "302.4" -> 302400、"1.3" -> 1300（小数は 3 桁まで）。読めなければ 0
uint32_t clock_milli(const char *s) {
    uint32_t v = 0, frac = 1000;
    bool dot = false, any = false;
    while ((((*s) == ' ') || ((*s) == '\t')))
        s++;
    for (; (*s); (s++)) {
        if ((((*s) >= '0') && ((*s) <= '9'))) {
            any = true;
            if ((!dot)) {
                if ((v > 99999u))
                    return 0;
                v = (((v * 10u) + (uint32_t)((*s) - '0')));
            } else {
                frac /= 10u;
                v += (((uint32_t)((*s) - '0') * frac));
            }
        } else if ((((*s) == '.') && (!dot))) {
            dot = true;
            v *= 1000u;
        } else
            break;
    }
    while ((((*s) == ' ') || (((*s) == '\t') || ((*s) == '\r'))))
        s++;
    if ((((!any) || ((*s) && (((*s) != '\n') && ((*s) != '#'))))))
        return 0;
    return ((dot ? v : (v * 1000u)));
}

// 使ってよい値か。だめなら理由
const char *clock_bad(uint32_t khz, uint32_t mv) {
    uint vco, d1, d2;
    if (((khz < MIN_KHZ) || (khz > MAX_KHZ)))
        return "clock must be 48 to 400 MHz";
    if ((!check_sys_clock_khz(khz, (&vco), (&d1), (&d2))))
        return "the PLL cannot make this clock exactly";
    if ((((mv < 1100u) || (mv > 1300u)) || (mv % 50u)))
        return "voltage must be 1.10, 1.15, 1.20, 1.25 or 1.30";
    return NULL;
}

static bool key_is(const char *l, const char *key, const char **val) {
    while ((((*l) == ' ') || ((*l) == '\t')))
        l++;
    const size_t n = strlen(key);
    if (strncmp(l, key, n))
        return false;
    l += n;
    while ((((*l) == ' ') || ((*l) == '\t')))
        l++;
    if (((*l) != '='))
        return false;
    *val = ((l + 1));
    return true;
}
void clock_parse(const char *t, uint32_t *khz, uint32_t *mv) {
    *khz = DEF_KHZ;
    *mv = DEF_MV;
    while ((t && (*t))) {
        const char *v;
        if (key_is(t, "clock", (&v)))
            *khz = clock_milli(v);
        else if (key_is(t, "voltage", (&v)))
            *mv = clock_milli(v);
        t = strchr(t, '\n');
        if (t)
            t++;
    }
}

// 設定の字のうち key の行だけを替えて out へ（ほかの行は残す。無ければ足す）
bool cfg_set(const char *t, const char *key, const char *val, char *out,
             uint32_t cap) {
    const uint32_t line = (uint32_t)((strlen(key) + strlen(val)) + 5u);
    uint32_t n = 0;
    bool done = false;
    const char *v;
    while ((*t)) {
        const char *e = strchr(t, '\n');
        const uint32_t len = (uint32_t)(e ? ((e + 1) - t) : (int)strlen(t));
        if ((((n + len) + (line + 2u)) > cap))
            return false;
        if ((!key_is(t, key, (&v)))) {
            memcpy((out + n), t, len);
            n += len;
            if ((!e))
                out[(n++)] = '\n';
        } else if ((!done)) {
            done = true;
            n += (uint32_t)snprintf((out + n), (cap - n), "%s = %s\n", key,
                                    val);
        }
        t += len;
    }
    if ((!done))
        n += (uint32_t)snprintf((out + n), (cap - n), "%s = %s\n", key, val);
    out[n] = 0;
    return true;
}

// psram = の値。gp0 / gp47 / none。行が無ければ組んだときの既定、読めない値は
// PSRAM_CS_BAD（違うピンを動かさないよう、PSRAM なしにする）
int psram_cs_value(const char *v) {
    while ((((*v) == ' ') || ((*v) == '\t')))
        v++;
    size_t n = strcspn(v, " \t\r\n#");
    if (((n == 4u) && (!strncasecmp(v, "none", n))))
        return PSRAM_CS_NONE;
    if (((n > 2u) && (!strncasecmp(v, "gp", 2)))) {
        v += 2;
        n -= 2u;
    }
    if (((n == 1u) && ((*v) == '0')))
        return 0;
    if (((n == 1u) && ((*v) == '8')))
        return 8;
    if (((n == 2u) && (!strncmp(v, "19", n))))
        return 19;
    if ((PSRAM_CS_HAS_47 && ((n == 2u) && (!strncmp(v, "47", n)))))
        return 47;
    return PSRAM_CS_BAD;
}
int psram_cs_parse(const char *t) {
    int cs = SGCORE_PSRAM_CS_DEFAULT;
    while ((t && (*t))) {
        const char *v;
        if (key_is(t, "psram", (&v)))
            cs = psram_cs_value(v);
        t = strchr(t, '\n');
        if (t)
            t++;
    }
    return cs;
}
int psram_cs_setting(void) {
    return psram_cs_parse(cfg);
}
// "auto"・"1/2"・"2"。読めなければ -1
int psram_div_value(const char *v) {
    while ((((*v) == ' ') || ((*v) == '\t')))
        v++;
    size_t n = strcspn(v, " \t\r\n#");
    if (((n == 4u) && (!strncasecmp(v, "auto", n))))
        return 0;
    if (((n == 3u) && (!strncmp(v, "1/", 2)))) {
        v += 2;
        n = 1;
    }
    if (((n == 1u) && (((*v) >= '1') && ((*v) <= '3'))))
        return (((*v) - '0'));
    return -1;
}
int psram_div_parse(const char *t) {
    int div = 0;
    while ((t && (*t))) {
        const char *v;
        if (key_is(t, "psram_div", (&v)))
            div = psram_div_value(v);
        t = strchr(t, '\n');
        if (t)
            t++;
    }
    return div;
}
int psram_div_setting(void) {
    return psram_div_parse(cfg);
}
bool psram_trial_failed(void) {
    return psram_failed;
}

#define STR_(x) #x
#define STR(x) STR_(x)
const char clock_cfg_template[] =
    "# sgcore settings. Read once when the board starts.\n"
    "# clock: MHz (48 to 400). 150 is the rated speed of the RP2350.\n"
    "# voltage: V (1.10, 1.15, 1.20, 1.25, 1.30). 1.10 is the rated value.\n"
    "# If the board cannot start with these, it restarts with 150 / 1.10.\n"
    "# psram: chip select of the PSRAM, " PSRAM_CS_CHOICES ".\n"
    "# Only that pin is driven. If the PSRAM does not work, SRAM is used.\n"
    "# psram_div: PSRAM clock = clock x 1/1, 1/2 or 1/3. auto keeps it under\n"
    "# 101 MHz. The PSRAM is rated for 133 MHz.\n"
    "clock = 150\n"
    "voltage = 1.10\n"
    "psram = none\n"
    "psram_div = auto\n";

// フラッシュの分周を替える。走っているコードもフラッシュから読むので SRAM で
static void __no_inline_not_in_flash_func(flash_div)(uint32_t div) {
    const uint32_t irq = save_and_disable_interrupts();
    uint32_t t = qmi_hw->m[0].timing;
    t &= (~(QMI_M0_TIMING_CLKDIV_BITS | QMI_M0_TIMING_RXDELAY_BITS));
    t |= (((div << QMI_M0_TIMING_CLKDIV_LSB) |
           (div << QMI_M0_TIMING_RXDELAY_LSB)));
    qmi_hw->m[0].timing = t;
    __dsb();
    (void)(*(volatile uint32_t *)0x14000000u); // 新しい設定で 1 回読む
    __dsb();
    restore_interrupts(irq);
}

void clock_peri_usb(void) {
    // UART は clk_sys によらない 48MHz から
    clock_configure(clk_peri, 0,
                    CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB,
                    (48u * MHZ), (48u * MHZ));
}

static void trial_begin(unsigned what) {
    trial = true;
    watchdog_hw->scratch[what] = TRIAL_MAGIC;
    watchdog_enable(TRIAL_WDT_MS, true);
}
void psram_trial_begin(void) {
    trial_begin(1);
}

// 起動のとき 1 回（S: の用意のあと、PSRAM とタスクの前）
void clock_apply(void) {
    vreg_set_voltage(VREG_VOLTAGE_1_10); // 前の回の電圧が残っていることがある
    const bool failed = ((watchdog_hw->scratch[0] == TRIAL_MAGIC));
    // クロックも試しの途中だったなら、先にクロックだけを疑う
    psram_failed =
        (((!failed) && (watchdog_hw->scratch[1] == TRIAL_MAGIC)));
    watchdog_hw->scratch[0] = 0;
    watchdog_hw->scratch[1] = 0;
    uint32_t khz = DEF_KHZ, mv = DEF_MV, lba, size;
    if (sysdisk_find(CFG_PATH, (&lba), (&size))) {
        uint32_t n = (((size < 1024u) ? size : 1024u));
        if (sysdisk_file_read(CFG_PATH, 0, (uint8_t *)cfg,
                              ((n + 511u) & (~511u)))) {
            cfg[n] = 0;
            clock_parse(cfg, (&khz), (&mv));
        } else
            cfg[0] = 0;
    }
    const char *why = clock_bad(khz, mv);
    if (why) {
        printf("[clock] sgcore.cfg: %s; using 150 MHz, 1.10 V\n", why);
        khz = DEF_KHZ;
        mv = DEF_MV;
    }
    const bool rated = (((khz == DEF_KHZ) && (mv == DEF_MV)));
    if ((failed && (!rated))) {
        fell_back = true;
        printf("[clock] the last start at %u.%u MHz, %u.%02u V did not last; "
               "using 150 MHz, 1.10 V this time\n",
               (unsigned)(khz / 1000u), (unsigned)((khz % 1000u) / 100u),
               (unsigned)(mv / 1000u), (unsigned)((mv % 1000u) / 10u));
        khz = DEF_KHZ;
        mv = DEF_MV;
    } else if ((!rated)) {
        trial_begin(0);
        vreg_set_voltage((enum vreg_voltage)(VREG_VOLTAGE_1_10 +
                                             ((mv - DEF_MV) / 50u)));
        sleep_ms(10);
    }
    const uint32_t div = clock_qspi_div(khz);
    if ((khz != DEF_KHZ)) {
        // 切り替えの間は、前と後のどちらのクロックでも遅すぎる側で読む
        flash_div(((div > 3u) ? div : 3u));
        (void)set_sys_clock_khz(khz, true);
        clock_peri_usb();
    }
    flash_div(div);
    now_khz = khz;
    now_mv = mv;
    printf("[clock] %u.%u MHz, %u.%02u V, flash %u.%u MHz\n",
           (unsigned)(khz / 1000u), (unsigned)((khz % 1000u) / 100u),
           (unsigned)(mv / 1000u), (unsigned)((mv % 1000u) / 10u),
           (unsigned)((khz / div) / 1000u),
           (unsigned)(((khz / div) % 1000u) / 100u));
}

// 印を消す（動き続けたとき・自分から再起動するとき）
void clock_trial_end(void) {
    if ((!trial))
        return;
    trial = false;
    watchdog_hw->scratch[0] = 0;
    watchdog_hw->scratch[1] = 0;
    watchdog_disable();
    printf("[sgcore] the start-up settings look stable\n");
}
// コンソールのタスクから。RTOS とタスクの切り替えが回っていることの確かめも兼
// ねる
void clock_poll(void) {
    if ((trial && (mb_now_us() > TRIAL_OK_US)))
        clock_trial_end();
}
