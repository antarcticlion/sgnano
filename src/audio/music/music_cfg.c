// 音楽の MIX の設定（2026-11-08）。説明は music_cfg.h。
// ファイルは 1 行の key=value。読むのはどのタスクからでもよいが、**書くのはアプリ時間だけ**
// （見本はファイラーの settings_work が music_cfg_ensure_default で書く）。
#include "audio/music/music_cfg.h"
#include "audio/music/vgm_chips.h"
#include "ruby/rbfs.h"

#include <stdio.h>
#include <string.h>

#define CFG_MAX 1024u
#define DEFAULT_SSG_PCT 76u
#define DEFAULT_SN_PCT 50u
#define DEFAULT_VGM_GAIN 80u

static const char DEFAULT_CFG[] =
    "# 音楽の MIX（VGM プレイヤー）\n"
    "# YM2203 の SSG（内蔵の 3 声）の大きさ（FM に対して %）。100 = 元の大きさ、既定 76。0〜200。\n"
    "#   2026-11-08: 前の 85% からさらに 10% 下げた値（85 x 0.9 = 76.5 -> 76）。\n"
    "# SN76489（DCSG。メガドライブなどの PSG）の大きさ（%）。100 = 元の大きさ、既定 50。0〜200。\n"
    "#   2026-11-08: Sonic の実曲で SN76489 が YM2612 より約 3.5 倍大きかったので半分にした。\n"
    "#   鳴っている VGM にも、ABI の music_settings_reload を呼ぶと次の塊から効く。\n"
    "ym2203_ssg=76\n"
    "sn76489=50\n"
    "# 1 本に混ぜた VGM 全体の固定ゲイン（%）。100 = そのまま。0〜100、既定 80（約 -2dB）。\n"
    "#   チップごとの大きさ（上の 2 つ）を変えず、合算したあとに掛ける。自動の正規化はしない。\n"
    "vgm_gain=80\n";

static unsigned vgm_gain_pct = DEFAULT_VGM_GAIN;

void music_cfg_init(void) {
    vgm_opn_set_ssg_pct(DEFAULT_SSG_PCT);
    vgm_sn_set_pct(DEFAULT_SN_PCT);
    vgm_gain_pct = DEFAULT_VGM_GAIN;
}

// 行の頭の "<key>=NN" を探す（注釈の行は飛ばす）。無い・読めない値なら def
static unsigned parse_pct(const char *buf, const char *key, size_t keylen,
                          unsigned def) {
    for (const char *s = buf; (*s);) {
        const char *e = strchr(s, '\n');
        if ((!e))
            e = ((s + strlen(s)));
        const char *p = s;
        while (((p < e) && (((*p) == ' ') || ((*p) == '\t'))))
            p++;
        if (((((p < e) && ((*p) != '#')) && ((size_t)(e - p) >= keylen)) &&
             (!memcmp(p, key, keylen)))) {
            p += keylen;
            while (((p < e) && (((*p) == ' ') || ((*p) == '\t'))))
                p++;
            if (((p < e) && ((*p) == '='))) {
                p++;
                while (((p < e) && (((*p) == ' ') || ((*p) == '\t'))))
                    p++;
                unsigned v = 0;
                bool any = false;
                while ((((p < e) && ((*p) >= '0')) && ((*p) <= '9'))) {
                    v = (((v * 10u) + (unsigned)((*p) - '0')));
                    if ((v > 200u))
                        v = 200u;
                    any = true;
                    p++;
                }
                if (any)
                    return v;
            }
        }
        s = (((*e) ? (e + 1) : e));
    }
    return def;
}

int music_cfg_reload(void) {
    // stat（親の一覧）は SGX の実行中に失敗することがある（ファイラーが止まっているため）。小さいファイルなので直接読む
    char buf[CFG_MAX];
    uint32_t got = 0;
    const rbfs_err_t e =
        rbfs_read(MUSIC_CFG_PATH, (uint8_t *)buf, (CFG_MAX - 1u), (&got));
    if (e) {
        if ((e != RBFS_ENOENT))
            printf("[music] cannot read %s (%s)\n", MUSIC_CFG_PATH,
                   rbfs_strerror(e));
        vgm_opn_set_ssg_pct(DEFAULT_SSG_PCT);
        vgm_sn_set_pct(DEFAULT_SN_PCT);
        return (((e == RBFS_ENOENT) ? 0 : -1));
    }
    buf[got] = 0;
    const unsigned ssg = parse_pct(buf, "ym2203_ssg", 10u, DEFAULT_SSG_PCT);
    const unsigned sn = parse_pct(buf, "sn76489", 7u, DEFAULT_SN_PCT);
    unsigned gain = parse_pct(buf, "vgm_gain", 8u, DEFAULT_VGM_GAIN);
    if ((gain > 100u))
        gain = 100u;
    vgm_opn_set_ssg_pct(ssg);
    vgm_sn_set_pct(sn);
    vgm_gain_pct = gain;
    printf("[music] ym2203_ssg=%u%% sn76489=%u%% vgm_gain=%u%% (%s)\n", ssg, sn,
           gain, MUSIC_CFG_PATH);
    return 0;
}

void music_cfg_ensure_default(void) {
    bool dir = false;
    uint32_t size = 0;
    if ((rbfs_stat(MUSIC_CFG_PATH, (&dir), (&size)) != RBFS_ENOENT))
        return;
    const rbfs_err_t e =
        rbfs_write(MUSIC_CFG_PATH, (const uint8_t *)DEFAULT_CFG,
                   (uint32_t)strlen(DEFAULT_CFG));
    printf("[music] wrote the default %s (%s)\n", MUSIC_CFG_PATH,
           (e ? rbfs_strerror(e) : "ok"));
}

unsigned music_cfg_ssg_pct(void) {
    return vgm_opn_ssg_pct();
}
unsigned music_cfg_sn_pct(void) {
    return vgm_sn_pct();
}
unsigned music_cfg_vgm_gain(void) {
    return vgm_gain_pct;
}
