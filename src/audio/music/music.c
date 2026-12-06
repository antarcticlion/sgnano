// 音楽の口（2026-11-07）。説明は music.h
// 段取り: music_play（呼び手のタスク）がファイルを開いて形式を見分け、デコーダ・VGM のエンジンを用意し、ストリームを開いて
// 裏のタスクを作る。裏のタスクはストリームの空きを埋め続け、止める印が立つか曲が終わったら、ストリームを閉じて自分で片づけて終わる。
// 置き場はどれも PSRAM（pmem）。よく触る VGM のチップの状態（YM2203・YM2151）だけ SRAM（vmem）を先に試す
#include "audio/music/music.h"
#include "audio/music/music_cfg.h"
#include "audio/music/music_meta.h"
#include "audio/music/vgm_engine.h"
#include "audio/music/vgm_wav.h"
#include "audio/audio.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "mem/vmem.h"
#include "rtos/m33beatos.h"
#include "ruby/rbfs.h"
#include "sgn_codec.h"
#include "miniz_tinfl.h"

#include <stdio.h>
#include <string.h>
#include "hardware/sync.h"
#include "pico/time.h"
#include "psram/psram.h"
#include "hardware/xip_cache.h"
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
extern void sgn_codec_mp3_set_sram(void *dec, int16_t *pcm, uint8_t *in,
                                   uint32_t in_cap);
#endif

#define STACK_BYTES                                                            \
    (64u * 1024u) // OGG（stb_vorbis）のスタック。PSRAM（キャッシュの窓）
#define MP3_STACK_BYTES                                                        \
    (4u *                                                                      \
     1024u) // MP3 は scratch を .music_ovl へ外出し（2026-11-24）したので 4KB で十分（SRAM）
#define MP3_SRAM_DEC_BYTES 7168u // mp3dec_t（6,668 B）用の SRAM 枠（32 B 整列）
#define MP3_SRAM_PCM_BYTES (1152u * 2u * 2u) // 1 フレーム出力 PCM（4,608 B）
#define MP3_SRAM_WORK_BYTES (MP3_SRAM_DEC_BYTES + MP3_SRAM_PCM_BYTES)
#define MP3_SCRATCH_RESERVE                                                    \
    16384u // mp3dec_scratch_t（16,220 B）の予約枠（__music_mp3_end__ から）
#define VGM_STACK_BYTES                                                        \
    (8u *                                                                      \
     1024u) // VGM はスタックを SRAM に（ymfm の一時の変数を毎標本読み書きするので。2026-11-08）
#define READER_STACK_BYTES                                                     \
    (8u * 1024u) // 先読みのタスク（MP3 / OGG）。rbfs の待ちに十分
#define READER_PRIO                                                            \
    18 // 音楽（17）の直下、アプリ（SGX / Ruby / Python: 20〜）より上（2026-11-24）
#define PREFETCH_BYTES                                                         \
    (512u * 1024u) // 先読みの環（2 のべき乗）。96k/24bit で約 0.9 秒
#define READ_CHUNK                                                             \
    65536u // 1 回に読む量（96k/24bit は 576KB/s。16KB だと USB の回数が増える）
#define CHUNK 512u // 1 回に作るフレーム数
#define MP3_META_BYTES                                                         \
    (256u * 1024u) // 長さと飛び先を読むために見る頭の窓（#75）
#define OGG_TAIL_BYTES                                                         \
    (128u * 1024u)       // 最後のページの granule を探す尻の窓（#75）
#define TAP_FRAMES 4096u // スペクトログラム用に残す直近のフレーム（2 のべき乗）
#define VGM_MAX_FILE (12u * 1024u * 1024u)
_Static_assert(((PREFETCH_BYTES & (PREFETCH_BYTES - 1u)) == 0u),
               "PREFETCH_BYTES must be a power of two");
_Static_assert(((TAP_FRAMES & (TAP_FRAMES - 1u)) == 0u),
               "TAP_FRAMES must be a power of two");

typedef struct {
    uint32_t *stack;
    bool stack_sram;
    bool ovl;     // VGM の合成オーバーレイを取り戻して写した（2026-11-13）
    bool ovl_mp3; // 動的モジュール codec.mp3 をロードした（2026-11-27）
    uint32_t
        ovl_mods; // 動的ロードしたモジュールのビットマスク（VGM_MOD_*）
    uint8_t *mp3_in_buf; // codec.mp3 から借りた SRAM 入力バッファ（任意）
    uint32_t mp3_in_cap;
    bool
        vgm_borrowed; // M->vgm は呼び手の置き場（music_play_mem の NOCOPY。返さない）
    bool len_guess; // 長さを読んだ量から見積もる（MP3 / OGG のストリーム）
    volatile int32_t seek_ms; // 飛ぶ頼み（-1 = 無し）。音楽のタスクが受ける
    volatile bool
        init_done; // 音楽のタスクが開き終えた（init_err = NULL なら鳴らし始めた）
    const char *init_err;
    volatile bool running, stop_req, paused;
    unsigned flags, vol;
    music_info_t info;
    // 入力
    rbfs_ra_t ra;
    bool ra_open;
    bool
        paged; // PCM の口（書き出し）で、曲を丸ごと持たずにページで引いている（2026-11-16）
    char work[200]; // そのとき .vgz を展開した作業ファイル（閉じるとき消す）
    uint32_t size, rpos;
    // MP3 / OGG / WAV: ファイルの先読み（読み出しのタスクが埋め、音楽のタスクがデコーダへ渡す）
    uint8_t *prefetch;
    uint32_t read_start, read_end; // 先読みする範囲（WAV は data チャンクだけ）
    uint32_t
        file_pos; // 読み出しのタスクがファイルから読んだバイト（先読みの書き手だけが進める）
    volatile uint32_t pref_w,
        pref_r; // 書いた・読んだバイト（累計。環は PREFETCH_BYTES で巻き戻す）
    volatile bool pref_eof, pref_err, rd_stop, rd_running;
    // 先読みタスクへの「頭へ戻る」頼み（2026-11-10）。タスクを作り直さず、同じタスクに環を捨てさせる。
    // HDD の読み出しが詰まっている間にタスクを消すと、残りの転送が環へ書き込んでループの頭を壊す。
    volatile uint32_t read_seek;
    volatile bool read_seek_pending, read_seek_done;
    uint32_t *rd_stack;
    uint32_t read_waits; // 先読みが間に合わずデコーダが待った回数（切り分け用）
    uint32_t produce_max_us, feed_max_us,
        space_max; // 再生中の詰まり（切り分け用）
    volatile uint32_t produce_n, write_n, last_produce_ms, vgm_pos,
        vgm_len; // 作った回数・書いた回数・最後に作った時刻（遠隔の MUSICINFO、2026-11-14）
    // MP3 / OGG
    sgn_codec_t *codec;
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    uint8_t *
        mp3_sram; // MP3 用の SRAM ワーク（mp3dec_t + 1 フレーム PCM。取れれば SRAM 完結デコード）
#endif
    music_mp3_meta_t mp3; // MP3 の頭（長さ・飛び先。2026-11-18、#75）
    bool mp3_meta;
    // WAV
    uint32_t wav_off, wav_len;
    uint16_t wav_ch, wav_bits; // wav_bits = コンテナのビット数
    uint16_t wav_valid_bits;   // 有効ビット数（24-in-32 は 24）
    uint8_t wav_sample_bytes;  // 1 チャンネルあたりのバイト数
    uint16_t wav_frame_bytes;  // 1 フレーム（全チャンネル）のバイト数
    uint8_t *wav_data; // WAV を丸ごと読めたときの PSRAM（読み出しの詰まり対策）
    // VGM
    uint8_t *vgm;
    uint32_t voice_chips
        [VGM_MAX_OUT]; // ボイス（出力ポート）ごとのチップ（SGX_VGM_* と同じビット）
    // 出力
    unsigned nport;
    int16_t buf[VGM_MAX_OUT][CHUNK * 2];
    uint8_t raw[CHUNK * 8]; // 32 ビット・ステレオ 512 フレーム = 4096 B
    unsigned have, at;
    // 鳴らした PCM の直近（ABI 4.9 の music_tap）。表示のタスクが読む。書き終えてから tap_w を進める
    int16_t tap[TAP_FRAMES * 2];
    volatile uint32_t tap_w, tap_n;
    uint64_t
        fed; // 作って流した総フレーム（負荷の計算用。ループでも増え続ける）
    uint64_t pos_fed; // いまの曲の位置（ループ・シークで戻す）
    uint64_t busy_us;
} music_t;

static mb_mutex_t lock;
static music_t *M; // PSRAM（鳴らしている間だけ）
// タスクの TCB は SRAM に置く（2026-11-13: M（PSRAM）の中に置いていて、FB を出したまま鳴らすと、表示の取得の間は PSRAM に触れない
// USB のタスクが眠るときに RTOS の時間切れの列をたどって PSRAM の TCB を読み、MPU に止められて HardFault・ウォッチドッグで再起動した。
// mode2_mp3.sgx で見つけた）。鳴らすのは一度に 1 曲なので 1 組でよい
static mb_task_t music_tcb, music_rd_tcb;
static music_info_t last; // 終わったあとの様子（music_info が返す）

static uint32_t le32(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}
static void *p_alloc(uint32_t n);
static void p_free(void *p);

// ---- VGM の合成のオーバーレイ（2026-11-13、SRAM 不足 #78、ユーザー判断）----
// ymfm と VGM エンジンの熱い半分（ld/placement.cmake の .music_ovl）と OPL 系（.music_ovl_opl）は、番地が SRAM・中身がフラッシュ。
// 鳴らす（書き出す）間だけアリーナから番地の範囲を取り戻し（vmem_lend_claim）、フラッシュから写す。OPL の区画は曲の頭に OPL 系の
// チップ（YM3812 / YM3526 / YMF262）があるときだけ。ほかに貸していて取り戻せなければ VGM は鳴らせない
#include "audio/music/vgm_opl_mod.h"
#include "audio/music/vgm_opm_mod.h"
#include "audio/music/vgm_opn_mod.h"
#include "audio/music/vgm_pcm2_mod.h"
#include "audio/music/codec_mp3_mod.h"
#include "video/vga.h" // vga_get_mode / vga_fb_visible（MUSIC_SRAM_KEEP、2026-11-28）
enum {
    VGM_MOD_OPL = ((1u << 0)),
    VGM_MOD_OPM = ((1u << 1)),
    VGM_MOD_OPN = ((1u << 2)),
    VGM_MOD_PCM2 = ((1u << 3)),
    VGM_MOD_ALL =
        ((((VGM_MOD_OPL | VGM_MOD_OPM) | VGM_MOD_OPN) | VGM_MOD_PCM2)),
};
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
extern char __music_ovl_start__[], __music_ovl_end__[], __music_ovl_source__[];
static bool ovl_copy(unsigned k, char *dst, const char *end, const char *src,
                     const char *owner) {
    const uint32_t n = (uint32_t)(end - dst);
    if ((!n))
        return true;
    if ((!vmem_lend_claim(k, owner)))
        return false;
    memcpy(dst, src, n); // フラッシュ（XIP）から SRAM へ
    __dsb();
    __isb();
    return true;
}
// 戻り値: true = 写した、false = 取り戻せなかった。OPL / OPM / OPN / PCM2 は 動的ローダブルモジュール（SRAM 優先・不足時はフラッシュ実行）
static bool ovl_load(uint32_t mods, uint32_t *mods_loaded) {
    *mods_loaded = 0u;
    if ((!ovl_copy(0, __music_ovl_start__, __music_ovl_end__,
                   __music_ovl_source__, "music engine")))
        return false;
    if ((mods & VGM_MOD_OPL)) {
        bool in_sram = false;
        if ((!vgm_opl_mod_acquire((&in_sram))))
            goto fail;
        *mods_loaded |= VGM_MOD_OPL;
    }
    if ((mods & VGM_MOD_OPM)) {
        bool in_sram = false;
        if ((!vgm_opm_mod_acquire((&in_sram))))
            goto fail;
        *mods_loaded |= VGM_MOD_OPM;
    }
    if ((mods & VGM_MOD_OPN)) {
        bool in_sram = false;
        if ((!vgm_opn_mod_acquire((&in_sram))))
            goto fail;
        *mods_loaded |= VGM_MOD_OPN;
    }
    if ((mods & VGM_MOD_PCM2)) {
        bool in_sram = false;
        if ((!vgm_pcm2_mod_acquire((&in_sram))))
            goto fail;
        *mods_loaded |= VGM_MOD_PCM2;
    }
    return true;
fail:
    if (((*mods_loaded) & VGM_MOD_PCM2))
        vgm_pcm2_mod_release();
    if (((*mods_loaded) & VGM_MOD_OPN))
        vgm_opn_mod_release();
    if (((*mods_loaded) & VGM_MOD_OPM))
        vgm_opm_mod_release();
    if (((*mods_loaded) & VGM_MOD_OPL))
        vgm_opl_mod_release();
    *mods_loaded = 0u;
    vmem_lend_release(0);
    return false;
}
static bool ovl_load_mp3(uint8_t **in_buf, uint32_t *in_cap) {
    bool in_sram = false;
    return codec_mp3_mod_acquire((&in_sram), in_buf, in_cap);
}
static void ovl_unload(uint32_t mods) {
    if ((mods & VGM_MOD_PCM2))
        vgm_pcm2_mod_release();
    if ((mods & VGM_MOD_OPN))
        vgm_opn_mod_release();
    if ((mods & VGM_MOD_OPM))
        vgm_opm_mod_release();
    if ((mods & VGM_MOD_OPL))
        vgm_opl_mod_release();
    vmem_lend_release(0);
}
static void ovl_unload_mp3(void) {
    codec_mp3_mod_release();
}
#else
static bool ovl_load(uint32_t mods, uint32_t *mods_loaded) {
    *mods_loaded = mods;
    return true;
}
static bool ovl_load_mp3(uint8_t **in_buf, uint32_t *in_cap) {
    if (in_buf)
        *in_buf = NULL;
    if (in_cap)
        *in_cap = 0;
    return true;
}
static void ovl_unload(uint32_t mods) {
    (void)mods;
}
static void ovl_unload_mp3(void) {
}
#endif

// VGM の頭（raw は .vgm か .vgz の先頭）を out へ（.vgz は頭だけ展開する）。戻り値は得たバイト数（0 = 分からない）
static uint32_t vgm_head(const uint8_t *raw, uint32_t n, uint8_t *out,
                         uint32_t cap) {
    if (((n >= 4u) && (!memcmp(raw, "Vgm ", 4)))) {
        const uint32_t k = (((n < cap) ? n : cap));
        memcpy(out, raw, k);
        return k;
    }
    if (((((n < 18u) || (raw[0] != 0x1Fu)) || (raw[1] != 0x8Bu)) ||
         (raw[2] != 8u)))
        return 0;
    const uint8_t flg = raw[3];
    uint32_t p = 10;
    if ((flg & 4u))
        p += ((2u + (uint32_t)(raw[p] | (raw[(p + 1u)] << 8))));
    if ((flg & 8u)) {
        while (((p < n) && raw[p]))
            p++;
        p++;
    }
    if ((flg & 16u)) {
        while (((p < n) && raw[p]))
            p++;
        p++;
    }
    if ((flg & 2u))
        p += 2u;
    if ((p >= n))
        return 0;
    tinfl_decompressor *dc =
        p_alloc(sizeof *dc); // 約 11KB（スタックに置かない）
    if ((!dc))
        return 0;
    tinfl_init(dc);
    size_t in_n = ((n - p)), out_n = cap;
    (void)tinfl_decompress(
        dc, (raw + p), (&in_n), out, out, (&out_n),
        (TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | TINFL_FLAG_HAS_MORE_INPUT));
    p_free(dc);
    return (uint32_t)out_n;
}
// 頭に動的ローダブル対象のチップ（OPL: 0x50/0x54/0x5C, OPM: 0x30, OPN/SSG: 0x2C/0x44/0x48/0x4C/0x74）があるか調べる
static uint32_t vgm_head_mods(const uint8_t *h, uint32_t n) {
    if ((n < 0x40u))
        return VGM_MOD_ALL; // 読めない: 念のため全部ロード
    uint32_t mods = 0u;
    if ((le32((h + 0x2Cu)) & 0x3FFFFFFFu))
        mods |= VGM_MOD_OPN; // YM2612 / YM3438
    if ((le32((h + 0x30u)) & 0x3FFFFFFFu))
        mods |= VGM_MOD_OPM; // YM2151 (OPM)
    const uint32_t ver = le32((h + 8u)), d = le32((h + 0x34u));
    uint32_t end = 0x40u;
    if (((ver >= 0x150u) && d))
        end = ((0x34u + d));
    const uint32_t opl_offs[3] = {0x50u, 0x54u, 0x5Cu};
    for (unsigned i = 0; (i < 3u); (i++)) {
        if (((opl_offs[i] + 4u) > end))
            continue;
        if (((opl_offs[i] + 4u) > n)) {
            mods |= VGM_MOD_OPL;
            break;
        }
        if ((le32((h + opl_offs[i])) & 0x3FFFFFFFu)) {
            mods |= VGM_MOD_OPL;
            break;
        }
    }
    const uint32_t opn_offs[4] = {0x44u, 0x48u, 0x4Cu, 0x74u};
    for (unsigned i = 0; (i < 4u); (i++)) {
        if (((opn_offs[i] + 4u) > end))
            continue;
        if (((opn_offs[i] + 4u) > n)) {
            mods |= VGM_MOD_OPN;
            break;
        }
        const uint32_t mask =
            (((opn_offs[i] == 0x4Cu) ? 0x7FFFFFFFu : 0x3FFFFFFFu));
        if ((le32((h + opn_offs[i])) & mask)) {
            mods |= VGM_MOD_OPN;
            break;
        }
    }
    const uint32_t pcm2_offs[3] = {0x98u, 0xA0u,
                                   0xDCu}; // OKIM6295 / K054539 / C352
    for (unsigned i = 0; (i < 3u); (i++)) {
        if (((pcm2_offs[i] + 4u) > end))
            continue;
        if (((pcm2_offs[i] + 4u) > n)) {
            mods |= VGM_MOD_PCM2;
            break;
        }
        if ((le32((h + pcm2_offs[i])) & 0x3FFFFFFFu)) {
            mods |= VGM_MOD_PCM2;
            break;
        }
    }
    return mods;
}
#define OVL_ERR "no SRAM for the VGM engine (another program is using it)"

void music_init(void) {
    mb_mutex_init((&lock), "music");
    music_cfg_init();
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    vgm_opl_mod_register();
    vgm_opm_mod_register();
    vgm_opn_mod_register();
    vgm_pcm2_mod_register();
    codec_mp3_mod_register();
#endif
}

// PSRAM はキャッシュを通る窓で使う（2026-11-08）: pmem_alloc はキャッシュを通らない窓（0x15...）を返す。エンジンの混ぜ場や
// SegaPCM の ROM を毎標本そこで読み書きすると、Power Drift の 4 曲目で負荷が 616%（SGX の口はキャッシュの窓で 106%）。
// SGX の psram_alloc と同じく、取ったらキャッシュの行を捨ててキャッシュの窓を渡し、返すときは書き戻して捨ててから返す
static uintptr_t c_off(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static uint32_t c_lines(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
static void *to_cached(void *u, uint32_t n) {
    if ((!u))
        return NULL;
    void *c = (void *)(((uintptr_t)u - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
    xip_cache_invalidate_range(c_off(c), c_lines(n));
    return c;
}
#define PC_MAGIC                                                               \
    0x50434D55u // "UMCP": キャッシュの窓で渡した塊の頭（返すときに大きさが要る）
static void *p_alloc(uint32_t n) {
    uint32_t *u = pmem_alloc((n + 8u), 8, VMEM_PLANE, "music");
    if ((!u))
        return NULL;
    u[0] = PC_MAGIC;
    u[1] =
        n; // キャッシュを通らない窓で書く（このあとキャッシュの行を捨てるので失われない）
    return (((uint8_t *)to_cached(u, (n + 8u)) + 8u));
}
static void p_free(void *p) {
    if ((!p))
        return;
    uint32_t *c = (uint32_t *)((uint8_t *)p - 8u);
    const uint32_t n = ((c[1] + 8u));
    xip_cache_clean_range(c_off(c), c_lines(n));
    xip_cache_invalidate_range(c_off(c), c_lines(n));
    pmem_free(
        (void *)(((uintptr_t)c - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE));
}
// VGM のチップ状態は SRAM を優先する（毎標本読むので速い）。ただしゲームがローレゾ面で SRAM を
// 使い切っているときは、PSRAM（キャッシュの窓）へ落とす。落とさないとチップを開けず無音になる
// （2026-11-11、jumps の VGM BGM）。
// 【2026-11-13】SRAM に 24KB 残るときだけ SRAM（テキスト面のグリフの行を行ごとに取るようにしたら、曲のスタック・チップが先に取って
// モード 3〜6 のテキストの下の行が出なかった）。余裕のあるモード 1・2 などは今までどおり SRAM
// 【2026-11-28 ユーザー判断】FB を出しているモード（2・3・4）では残さない（0）。FB を出している間、Core 1 のタスクが PSRAM に触ると
// FB の取得の関所で待たされ、作業場を PSRAM に置いた VGM の負荷が 138% になって崩れた（cpubench のモード 3）。テキストの余白は、
// すでに字のある行（取ってあるグリフの行）だけになり、あとから字を増やした行は出ないことがある
#define MUSIC_SRAM_KEEP                                                        \
    (vga_get_mode() != VGA_MODE_NONE && vga_fb_visible() ? 0u : 24u * 1024u)
static void *s_alloc(uint32_t n) {
    if ((vmem_free_largest() >= (((size_t)n + 8u) + MUSIC_SRAM_KEEP))) {
        void *p = vmem_alloc(n, 8, VMEM_PLANE, "music chip");
        if (p)
            return p;
    }
    void *p = p_alloc(n);
    if (((!p) && (vmem_free_largest() >= ((size_t)n + 8u))))
        p = vmem_alloc(n, 8, VMEM_PLANE,
                       "music chip"); // PSRAM が無い（Doom）: 余裕を見ずに SRAM
    return p;
}
static void s_free(void *p) {
    if ((!p))
        return;
    const uintptr_t a = (uintptr_t)p;
    if (((a >= PSRAM_CACHED_BASE) &&
         (a < (PSRAM_CACHED_BASE + PSRAM_SIZE_BYTES))))
        p_free(p);
    else
        vmem_free(p);
}

// ---- 読む ----
static int rdat(uint32_t off, void *dst, uint32_t len) {
    if ((off >= M->size))
        return 0;
    if ((len > (M->size - off)))
        len = ((M->size - off));
    return ((rbfs_ra_read((&M->ra), off, dst, len) ? -1 : (int)len));
}

// ---- MP3 / OGG の長さと飛び先（2026-11-18、#75）----
// 頭の窓を先読みの環から読む（ファイルから二度読まない）。環はまだ消費していないので、窓は環の先頭から連続している。
static bool mp3_meta_read(void) {
    const uint32_t want =
        (((M->size < MP3_META_BYTES) ? M->size : MP3_META_BYTES));
    if ((want < 4u))
        return false;
    if (M->prefetch) {
        const uint64_t t0 = time_us_64();
        while ((((!M->pref_err) && (!M->pref_eof)) && (M->pref_w < want))) {
            if (((time_us_64() - t0) > 2000000u))
                break; // 2 秒で諦める（足りた分で読む）
            (void)mb_sleep_us(1000);
        }
        const uint32_t have = (((M->pref_w < want) ? M->pref_w : want));
        if ((have < 4u))
            return false;
        return music_mp3_meta_scan(M->prefetch, have, M->size, (&M->mp3));
    }
    uint8_t *tmp =
        p_alloc(want); // 先読みの置き場が無いときだけ、このタスクで読む
    bool ok = false;
    if ((tmp && (rdat(0, tmp, want) == (int)want)))
        ok = music_mp3_meta_scan(tmp, want, M->size, (&M->mp3));
    p_free(tmp);
    return ok;
}

static int meta_rdat(void *user, uint32_t off, uint8_t *dst, uint32_t len) {
    (void)user;
    return (((rdat(off, dst, len) == (int)len) ? 0 : -1));
}

// OGG の総標本数（最後のページの granule position）。先読みを始める前に読む（rdat を 2 つのタスクから使わない）。
static uint64_t ogg_total_samples(void) {
    uint8_t *tail = p_alloc(OGG_TAIL_BYTES);
    if ((!tail))
        return 0;
    uint64_t samples = 0;
    if ((!music_ogg_length(meta_rdat, NULL, M->size, tail, OGG_TAIL_BYTES,
                           (&samples))))
        samples = 0;
    p_free(tail);
    return samples;
}

// 先読みのタスク（2026-11-08）: USB の読み出しは 16KB で数十 ms かかることがある。音楽のタスクの中で読むと、その間ストリームの環
// （44.1kHz で約 46ms）が枯れて音が飛ぶ。MP3 はデコーダの入力を 128KB まとめて埋めるので、遅い USB では 0.2 秒を超える。
// ファイルを読むのはこのタスクだけにし、音楽のタスクは環からデコーダへ渡す（環が空なら眠って待つ）。
static void reader_main(void *arg) {
    (void)arg;
    const uint32_t end = ((M->read_end ? M->read_end : M->size));
    while ((!M->rd_stop)) {
        if (M->read_seek_pending) { // 同じタスクのまま頭へ戻る（環を捨てる）
            M->file_pos = M->read_seek;
            M->pref_w = ((M->pref_r = 0));
            M->pref_eof = ((M->pref_err = false));
            __dmb();
            M->read_seek = UINT32_MAX;
            M->read_seek_pending = false;
            M->read_seek_done = true;
            continue;
        }
        if (M->pref_eof) { // 終端: 飛び先か止める印を待つ（タスクは残す）
            (void)mb_sleep_us(2000);
            continue;
        }
        const uint32_t w = M->pref_w, r = M->pref_r;
        const uint32_t space = ((PREFETCH_BYTES - (w - r)));
        uint32_t want = (((M->file_pos < end) ? (end - M->file_pos) : 0));
        if ((want > READ_CHUNK))
            want = READ_CHUNK;
        if ((want && (space >= want))) {
            const uint32_t at = ((w & (PREFETCH_BYTES - 1u)));
            if ((want > (PREFETCH_BYTES - at)))
                want = ((PREFETCH_BYTES - at));
            const int got = rdat(M->file_pos, (M->prefetch + at), want);
            if ((got <= 0)) {
                M->pref_err = true;
                M->read_seek_pending =
                    false; // 待っている wav_read / codec_read を起こす
                M->rd_running = false;
                return;
            }
            M->file_pos += (uint32_t)got;
            __dmb();
            M->pref_w = ((w + (uint32_t)got));
            continue; // 空きがあるだけ続けて読む（rbfs は 1 回ごとに鍵を返す）
        }
        if ((M->file_pos >= end)) {
            M->pref_eof = true;
            continue;
        }
        (void)mb_sleep_us(2000); // 環が満杯・読み出しが遅い: 音楽のタスクへ回す
    }
    M->read_seek_pending = false;
    M->rd_running = false;
}

static bool reader_start_from(uint32_t off) {
    M->file_pos = off;
    M->pref_w = ((M->pref_r = 0));
    M->pref_eof = ((M->pref_err = ((M->rd_stop = false))));
    M->read_seek = UINT32_MAX;
    M->read_seek_pending = ((M->read_seek_done = false));
    M->rd_running = true;
    if ((((!M->prefetch) || (!M->rd_stack)) ||
         (mb_task_create((&music_rd_tcb), "music read", reader_main, NULL,
                         M->rd_stack, READER_STACK_BYTES,
                         READER_PRIO) != MB_OK))) {
        M->rd_running = false;
        return false;
    }
    return true;
}
static bool reader_start(void) {
    return reader_start_from(M->read_start);
}

// 先読みを新しい位置からやり直す。タスクが生きていれば、そのタスクに環を捨てさせる
// （止めて作り直すと、HDD の途中の転送が新しい環を上書きすることがある）。返り値 false = 先読み無し
static bool reader_rewind(uint32_t off) {
    if (((!M->prefetch) || (!M->rd_stack)))
        return false;
    if ((!M->rd_running))
        return reader_start_from(off);
    M->read_seek_done = false;
    M->read_seek = off;
    __dmb();
    M->read_seek_pending = true;
    return true;
}

// 先読みのタスクを止める（音楽のタスクと、止める呼び手の両方から。何度呼んでもよい）
static void reader_stop(void) {
    if (((!M) || (!M->rd_running)))
        return;
    M->rd_stop = true;
    for (unsigned i = 0; ((i < 1000u) && M->rd_running); (i++))
        (void)mb_sleep_us(2000); // 2 秒まで
    if ((M->rd_running && (mb_task_delete((&music_rd_tcb)) == MB_OK)))
        M->rd_running = false; // 読み出しで止まっている
}

// デコーダへ渡す（入力のコールバック）。環が空なら先読みのタスクが埋めるまで眠る。ここで眠っても、音は stream の環から鳴り続ける
static int codec_read(void *user, void *buf, uint32_t bytes) {
    (void)user;
    if ((!M->prefetch)) { // 先読みの置き場が取れなかった: 前と同じくこのタスクで読む
        const int n = rdat(M->rpos, buf, bytes);
        if ((n < 0))
            return SGN_EIO;
        M->rpos += (uint32_t)n;
        return n;
    }
    uint8_t *dst = buf;
    uint32_t done = 0;
    while ((done < bytes)) {
        if (M->read_seek_pending) {
            (void)mb_sleep_us(1000);
            continue;
        } // 先読みが頭へ戻るまで待つ
        const uint32_t r = M->pref_r, w = M->pref_w;
        uint32_t avail = ((w - r));
        if ((!avail)) {
            if (M->pref_err)
                return ((done ? (int)done : SGN_EIO));
            if (M->pref_eof)
                break; // 本当の終わり
            M->read_waits++;
            (void)mb_sleep_us(1000);
            continue;
        }
        if ((avail > (bytes - done)))
            avail = ((bytes - done));
        const uint32_t at = ((r & (PREFETCH_BYTES - 1u)));
        if ((avail > (PREFETCH_BYTES - at)))
            avail = ((PREFETCH_BYTES - at));
        memcpy((dst + done), (M->prefetch + at), avail);
        __dmb();
        M->pref_r = ((r + avail));
        done += avail;
        M->rpos += avail;
    }
    return (int)done;
}
// WAV 用の先読み環から読む（codec_read と同じ待ち方。rpos は呼び手が進める）
static int wav_read(uint8_t *dst, uint32_t len) {
    if ((!M->prefetch))
        return rdat(M->rpos, dst, len);
    uint32_t done = 0;
    while ((done < len)) {
        if (M->read_seek_pending) {
            (void)mb_sleep_us(1000);
            continue;
        } // 先読みが頭へ戻るまで待つ
        const uint32_t r = M->pref_r, w = M->pref_w;
        uint32_t avail = ((w - r));
        if ((!avail)) {
            if (M->pref_err)
                return ((done ? (int)done : SGN_EIO));
            if (M->pref_eof)
                break;
            M->read_waits++;
            (void)mb_sleep_us(1000);
            continue;
        }
        if ((avail > (len - done)))
            avail = ((len - done));
        const uint32_t at = ((r & (PREFETCH_BYTES - 1u)));
        if ((avail > (PREFETCH_BYTES - at)))
            avail = ((PREFETCH_BYTES - at));
        memcpy((dst + done), (M->prefetch + at), avail);
        __dmb();
        M->pref_r = ((r + avail));
        done += avail;
    }
    return (int)done;
}

// MP3 / OGG は sgn_codec_seek が未対応なので、デコーダを開き直す（2026-11-10）。
// 先読みは同じタスクのまま off へ戻し、環に残った前の位置のデータを読まないようにする。
static bool codec_open_from(uint32_t off) {
    if ((!M->codec))
        return false;
    M->rpos = off;
    if ((M->prefetch && (!reader_rewind(off)))) {
        p_free(M->prefetch);
        M->prefetch = NULL;
        p_free(M->rd_stack);
        M->rd_stack = NULL;
    }
    sgn_codec_close(M->codec);
    sgn_codec_config_t cfg;
    sgn_codec_config_default((&cfg));
    return ((sgn_codec_open_read(M->codec, codec_read, NULL, M->size, (&cfg)) ==
             SGN_OK));
}
static bool codec_reopen(void) {
    return codec_open_from((M->mp3_meta ? M->mp3.audio_start : 0u));
}

// 開き直したデコーダから frames フレームを捨てる（シークの位置合わせ）。
static bool codec_drop(uint64_t frames) {
    unsigned rounds = 0;
    while (frames) {
        if (M->stop_req)
            return false;
        const unsigned n = (((frames > CHUNK) ? CHUNK : (unsigned)frames));
        const int got = sgn_codec_decode(M->codec, M->buf[0], n);
        if ((got <= 0))
            return false;
        frames -= (unsigned)got;
        if ((((++rounds) & 7u) == 0u))
            (void)mb_sleep_us(
                2000); // 遠くへ飛んでもアプリに回す（曲の 8 塊ごと）
    }
    return true;
}

// MP3 のフレームの切れ目へそろえる（Xing の TOC はフレームの中を指すことがある）。
// ニセの同期を避けるため、次のフレームもヘッダで、標本の速さが同じものだけを採る。
static uint32_t mp3_align_frame(uint32_t pos) {
    if ((pos >= M->size))
        return UINT32_MAX;
    const uint32_t limit =
        ((((M->size - pos) > 16384u) ? (pos + 16384u) : M->size));
    uint8_t b[1024 + 3];
    while (((pos + 4u) <= limit)) {
        uint32_t n = ((limit - pos));
        if ((n > sizeof b))
            n = sizeof b;
        const int got = rdat(pos, b, n);
        if ((got < 4))
            return UINT32_MAX;
        for (uint32_t i = 0; ((i + 4u) <= (uint32_t)got); (i++)) {
            uint32_t fb, fs, rate, br, ch;
            if ((!music_mp3_parse_header((b + i), (&fb), (&fs), (&rate), (&br),
                                         (&ch))))
                continue;
            const uint32_t at = ((pos + i));
            if (((at + fb) >= M->size))
                return at; // 最後のフレーム
            uint8_t h[4];
            if (((rdat((at + fb), h, 4) == 4) &&
                 music_mp3_parse_header(h, (&fb), (&fs), (&rate), (&br),
                                        (&ch))))
                return at;
        }
        if (((uint32_t)got < n))
            break;
        pos += (((uint32_t)got - 3u));
    }
    return UINT32_MAX;
}

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static const char *wav_open(void) {
    uint8_t h[40];
    if ((((rdat(0, h, 12) != 12) || memcmp(h, "RIFF", 4)) ||
         memcmp((h + 8), "WAVE", 4)))
        return "not a RIFF/WAVE file";
    uint32_t off = 12;
    bool fmt = false;
    while (((off + 8u) <= M->size)) {
        if ((rdat(off, h, 8) != 8))
            return "short read";
        const uint32_t len = le32((h + 4));
        const uint32_t body = ((off + 8u));
        if (((body > M->size) || (len > (M->size - body))))
            return "bad chunk";
        if ((!memcmp(h, "fmt ", 4))) {
            if ((len < 16u))
                return "bad fmt chunk";
            const uint32_t take =
                (((len < sizeof h) ? len : (uint32_t)sizeof h));
            if ((rdat(body, h, take) != (int)take))
                return "bad fmt chunk";
            const uint16_t tag = le16(h);
            const uint16_t ch = le16((h + 2));
            const uint32_t rate = le32((h + 4));
            const uint16_t align = le16((h + 12));
            const uint16_t bits = le16((h + 14));
            uint16_t valid = bits, sub = 1;
            if ((tag == 0xFFFEu)) { // WAVE_FORMAT_EXTENSIBLE
                if ((take < 40u))
                    return "bad extensible fmt chunk";
                valid = le16((h + 18)); // wValidBitsPerSample
                sub = le16((h + 24));   // 先頭 2 バイトが PCM なら 1
            }
            if (((tag != 1u) && (!((tag == 0xFFFEu) && (sub == 1u)))))
                return "only PCM WAV is supported";
            if (((ch != 1u) && (ch != 2u)))
                return "only mono/stereo WAV";
            if ((((!rate) || (!align)) || (align % ch)))
                return "bad WAV format";
            const uint16_t sb =
                (uint16_t)(align / ch); // 1 チャンネルのコンテナのバイト数
            if (((sb < 1u) || (sb > 4u)))
                return "unsupported sample size";
            if ((((bits < 8u) || (bits > 32u)) || (bits > (uint16_t)(sb * 8u))))
                return "unsupported bits";
            if (((valid == 0u) || (valid > bits)))
                return "bad valid bits";
            if ((tag == 1u)) {
                if ((bits != (uint16_t)(sb * 8u)))
                    return "bad block align";
                valid = bits; // 通常の PCM はコンテナ全部が有効
            } else if ((bits != (uint16_t)(sb * 8u))) {
                return "bad extensible block align";
            }
            M->wav_ch = ch;
            M->info.rate = rate;
            M->wav_bits = bits;
            M->wav_valid_bits = valid;
            M->wav_sample_bytes = (uint8_t)sb;
            M->wav_frame_bytes = align;
            fmt = true;
        } else if ((!memcmp(h, "data", 4))) {
            if ((!fmt))
                return "data before fmt";
            M->wav_off = body;
            M->wav_len = (((len > (M->size - body)) ? (M->size - body) : len));
            M->rpos = M->wav_off;
            return NULL;
        }
        off = (((body + len) + (len & 1u)));
    }
    return "no data chunk";
}

// 1 サンプルを 16 ビットへ。24-in-32・32 ビット・8 ビット符号なしにも対応する。
static int16_t wav_sample16(const uint8_t *p) {
    const unsigned sb = M->wav_sample_bytes;
    const unsigned vb = M->wav_valid_bits;
    if ((sb == 1u)) {
        int32_t v = (((int32_t)p[0] - 128)); // 8 ビット PCM は符号なし
        if ((vb < 8u))
            v >>= ((8u - vb));
        v <<= 8;
        if ((v > 32767))
            v = 32767;
        else if ((v < -32768))
            v = -32768;
        return (int16_t)v;
    }
    uint32_t u = 0;
    for (unsigned k = 0; (k < sb); (k++))
        u |= (((uint32_t)p[k] << (8u * k)));
    int64_t v = (int32_t)u;
    const unsigned cbits = ((sb * 8u));
    if (((cbits < 32u) && (u & (1u << (cbits - 1u))))) // コンテナの符号拡張
        v |= (int64_t)((~0ull) << cbits);
    if ((vb < cbits))
        v >>= ((cbits - vb)); // 有効ビットは上位に詰まっている
    if ((vb > 16u)) {
        const unsigned sh = ((vb - 16u));
        v = (((v + ((int64_t)1 << (sh - 1u))) >> sh));
    } else if ((vb < 16u)) {
        v <<= ((16u - vb));
    }
    if ((v > 32767))
        v = 32767;
    else if ((v < -32768))
        v = -32768;
    return (int16_t)v;
}

static int wav_decode(int16_t *out, unsigned frames) {
    const unsigned fb = M->wav_frame_bytes;
    const uint32_t done = ((M->rpos - M->wav_off));
    if ((done >= M->wav_len))
        return 0;
    uint32_t want = ((frames * fb));
    if ((want > (M->wav_len - done)))
        want = ((((M->wav_len - done) / fb) * fb));
    if ((!want))
        return 0;
    int n;
    if (M->wav_data) {
        memcpy(M->raw, (M->wav_data + (M->rpos - M->wav_off)), want);
        n = (int)want;
    } else {
        n = wav_read(M->raw, want);
        if ((n <= 0))
            return (((n < 0) ? SGN_EIO : 0));
    }
    M->rpos += (uint32_t)n;
    const unsigned got = (((unsigned)n / fb));
    for (unsigned i = 0; (i < got); (i++)) {
        const uint8_t *s = ((M->raw + (i * fb)));
        const int16_t l = wav_sample16(s);
        const int16_t r =
            (((M->wav_ch == 2u) ? wav_sample16((s + M->wav_sample_bytes)) : l));
        out[(i * 2u)] = l;
        out[((i * 2u) + 1u)] = r;
    }
    return (int)got;
}

// ---- ストリーム（SGX の ABI 4.2 と同じ段取り。ポートは music が鳴らしている間ほかに渡さない） ----
static bool port_open(unsigned p, uint32_t rate) {
    if (((p >= snd_port_count()) || audio_stream_active_voice(p)))
        return false;
    sndseq_reserve(p, true);
    snd_set_mode(p, SND_MODE_STREAM);
    audio_stream_start_voice(p, rate);
    return audio_stream_active_voice(p);
}
static void port_close(unsigned p) {
    audio_stream_stop_voice(p);
    snd_set_mode(p, SND_MODE_WT);
    sndseq_reserve(p, false);
}

// ---- 作る（MP3 / OGG / WAV は 1 本、VGM はチップごと） ----
static unsigned produce(unsigned frames) {
    if ((M->info.format == MUSIC_FMT_VGM)) {
        vgm_set_gain(
            music_cfg_vgm_gain()); // 合算後の固定ゲイン（既定 80%、SRAM 側で適用）
        return vgm_render_mixed(M->buf[0], frames); // 1 I2S（2026-11-10）
    }
    int n = (((M->info.format == MUSIC_FMT_WAV)
                  ? wav_decode(M->buf[0], frames)
                  : sgn_codec_decode(M->codec, M->buf[0], frames)));
    if (((n == 0) && (M->flags & MUSIC_F_LOOP))) { // 頭からくり返す
        if ((M->info.format == MUSIC_FMT_WAV)) {
            M->rpos = M->wav_off;
            if (((M->prefetch && (!M->wav_data)) &&
                 (!reader_rewind(M->wav_off)))) { // 先読みも頭から
                p_free(M->prefetch);
                M->prefetch = NULL;
                p_free(M->rd_stack);
                M->rd_stack = NULL;
            }
        } else {
            if ((!codec_reopen()))
                return 0;
        }
        M->info.loops++;
        M->pos_fed = 0; // 表示の位置も頭へ（リングに残った終端はそのまま鳴る）
        printf("[music] loop: %s\n", M->info.title);
        n = (((M->info.format == MUSIC_FMT_WAV)
                  ? wav_decode(M->buf[0], frames)
                  : sgn_codec_decode(M->codec, M->buf[0], frames)));
    }
    return (((n > 0) ? (unsigned)n : 0u));
}

// 音量: 127 = 100%、254 = 200%（2026-11-14 ユーザー指示: 200% まで）。100% を超えたら 16 ビットで振り切れないよう丸める
static void apply_volume_buf(int16_t *p, unsigned n) {
    if ((M->vol == 127u))
        return;
    const int32_t g = (int32_t)((M->vol * 32768u) / 127u);
    for (unsigned i = 0; (i < (n * 2u)); (i++)) {
        int32_t v = (((p[i] * g) >> 15));
        if ((v > 32767))
            v = 32767;
        else if ((v < -32768))
            v = -32768;
        p[i] = (int16_t)v;
    }
}
static void apply_volume(unsigned n) {
    if ((M->vol == 127u))
        return;
    for (unsigned k = 0; (k < M->nport); (k++))
        apply_volume_buf(M->buf[k], n);
}

// スペクトログラム用に、鳴らす PCM の直近を環へ残す（2026-11-10、ABI 4.9）。
// 音量を掛けたあとの音を残す（表示と耳を合わせる）。書き終えてから tap_w を進める。
static void tap_put(const int16_t *p, unsigned frames) {
    if ((!frames))
        return;
    if ((frames > TAP_FRAMES)) {
        p += (((frames - TAP_FRAMES) * 2u));
        frames = TAP_FRAMES;
    }
    const uint32_t w = M->tap_w;
    for (unsigned i = 0; (i < frames); (i++)) {
        const uint32_t d = ((((w + i) & (TAP_FRAMES - 1u)) * 2u));
        M->tap[d] = p[(i * 2u)];
        M->tap[(d + 1u)] = p[((i * 2u) + 1u)];
    }
    __dmb();
    M->tap_w = (((w + frames) & (TAP_FRAMES - 1u)));
    const uint32_t n = ((M->tap_n + frames));
    M->tap_n = (((n > TAP_FRAMES) ? TAP_FRAMES : n));
}

// 直近の PCM（左, 右）を out へ写す。戻り値は写したフレーム数（足りなければあるだけ）。
unsigned music_tap(int16_t *out, unsigned frames) {
    if ((((!M) || (!out)) || (!frames)))
        return 0;
    const uint32_t n = M->tap_n, w = M->tap_w; // 一度だけ読む
    __dmb();
    if ((frames > n))
        frames = n;
    if ((frames > TAP_FRAMES))
        frames = TAP_FRAMES;
    const uint32_t start = ((((w + TAP_FRAMES) - frames) & (TAP_FRAMES - 1u)));
    for (unsigned i = 0; (i < frames); (i++)) {
        const uint32_t s = ((((start + i) & (TAP_FRAMES - 1u)) * 2u));
        out[(i * 2u)] = M->tap[s];
        out[((i * 2u) + 1u)] = M->tap[(s + 1u)];
    }
    return frames;
}

// 頭へ戻して、目標のフレームまでデコードして捨てる（VBR で Xing / VBRI が無い MP3 と OGG の道）。
static bool seek_restart(uint64_t frame) {
    const uint32_t from = ((M->mp3_meta ? M->mp3.audio_start : 0u));
    if ((!codec_open_from(from)))
        return false;
    return codec_drop(frame);
}

// 頼まれた位置へ飛ぶ（音楽のタスクの中で。デコーダはこのタスクだけが触る）
static void do_seek(uint32_t ms) {
    const uint64_t frame = ((((uint64_t)ms * M->info.rate) / 1000u));
    if ((M->info.format == MUSIC_FMT_WAV)) {
        const unsigned fb = M->wav_frame_bytes;
        uint64_t off = ((frame * fb));
        if ((off > M->wav_len))
            off = ((((uint64_t)M->wav_len / fb) * fb));
        M->rpos = ((M->wav_off + (uint32_t)off));
        if (((M->prefetch && (!M->wav_data)) &&
             (!reader_rewind(M->rpos)))) { // 先読みを新しい位置からやり直す
            p_free(M->prefetch);
            M->prefetch = NULL;
            p_free(M->rd_stack);
            M->rd_stack = NULL;
        }
    } else if (M->codec) {
        bool ok = false;
        if (((M->info.format == MUSIC_FMT_MP3) && M->mp3_meta)) {
            // Xing / VBRI の TOC か CBR の比例で、目標の近くのフレームへ飛ぶ（2026-11-18、#75）。
            // そこから 1% 以内（TOC は 100 個）をデコードして捨てる。
            uint64_t frame_at = 0;
            const uint32_t off =
                music_mp3_seek_offset((&M->mp3), M->size, ms, (&frame_at));
            uint32_t at = (((off > M->mp3.audio_start) ? mp3_align_frame(off)
                                                       : M->mp3.audio_start));
            if (((at != UINT32_MAX) && codec_open_from(at))) {
                uint64_t drop = 0;
                const uint64_t safe = M->mp3.frame_samples;
                if ((frame > (frame_at + safe)))
                    drop = (((frame - frame_at) - safe));
                (void)codec_drop(drop);
                ok = true;
            }
        }
        if ((!ok))
            ok = seek_restart(frame);
        if ((!ok)) {
            printf("[music] seek: could not restart the decoder\n");
            return;
        }
    } else
        return;
    M->pos_fed = frame;
    M->have =
        ((M->at = 0)); // 作り置きを捨てる（リングに入っている分はそのまま鳴る）
}

// 音楽のタスクの頭で開く（2026-11-08）: minimp3 は開くときに最初のフレームを解き、.vgz の展開も大きい。呼び手のスタック
// （MPLAY は 8KB、言語のタスクも決まった大きさ）に頼らないよう、このタスクのスタックで開く
static int pcm_src_read(void *user, uint32_t off, uint8_t *dst, uint32_t n) {
    return ((rbfs_ra_read((rbfs_ra_t *)user, off, dst, n) ? -1 : 0));
}
static const char *open_in_task(void) {
    const char *e = NULL;
    uint64_t ogg_samples =
        0; // OGG の総標本数（最後のページの granule。2026-11-18、#75）
    if ((M->info.format == MUSIC_FMT_VGM)) {
        (void)
            music_cfg_reload(); // S:/SystemSettings/Music.cfg（YM2203 SSG の大きさ）
        const vgm_mem_t mem = {p_alloc, p_free, s_alloc, s_free};
        vgm_set_mem((&mem));
        if (M->paged) { // ページで引く（2026-11-16）
            const vgm_src_t src = {M->size, pcm_src_read, (&M->ra)};
            e = vgm_open_src((&src), vgm_page_cache_bytes());
        } else
            e = vgm_open(
                to_cached(M->vgm, M->size),
                M->size); // 読み終えたのでキャッシュの窓で読む（書かない）
        if (e)
            return e;
        const vgm_info_t *in = vgm_info();
        vgm_set_loops(((M->flags & MUSIC_F_LOOP) ? 0u : 2u));
        M->info.rate = VGM_OUT_RATE;
        M->info.chips = in->chips;
        // 1 I2S へ統合（2026-11-10）: 出力は 1 本。どのチップが鳴っているかは voice_chips[0] に全部のビットを入れる。
        // 4 ポート経路（vgm_outputs / vgm_render_multi）は VGMPLAY の -local / -bench 用に残す。
        M->nport = 1;
        for (unsigned k = 0; (k < VGM_MAX_OUT); (k++))
            M->voice_chips[k] = 0;
        M->voice_chips[0] = in->chips;
        M->info.len_ms =
            (uint32_t)((((uint64_t)in->total_samples + in->loop_samples) *
                        1000u) /
                       VGM_OUT_RATE);
        if (in->track[0])
            snprintf(M->info.title, sizeof M->info.title, "%s", in->track);
        snprintf(M->info.game, sizeof M->info.game, "%s", in->game);
        snprintf(M->info.system, sizeof M->info.system, "%.63s",
                 in->system); // GD3 は 96 バイト、ここは 64
        snprintf(M->info.author, sizeof M->info.author, "%.63s", in->author);
    } else if ((M->info.format == MUSIC_FMT_WAV)) {
        if ((e = wav_open()))
            return e;
        M->info.len_ms =
            (uint32_t)((((uint64_t)M->wav_len / M->wav_frame_bytes) * 1000u) /
                       M->info.rate);
        // 小さい WAV は丸ごと読む。大きいものは下の先読みタスクで流す
        // （96kHz/24bit は 576KB/s。数百 MB のファイルは丸ごとは置けない）。
        if ((M->wav_len && (M->wav_len <= ((1u * 1024u) * 1024u)))) {
            M->wav_data = p_alloc(M->wav_len);
            if ((M->wav_data && (rdat(M->wav_off, M->wav_data, M->wav_len) !=
                                 (int)M->wav_len))) {
                p_free(M->wav_data);
                M->wav_data = NULL;
            }
        }
        if (M->wav_data) { // 小さいファイルは丸ごと読めた: 先読みは要らない
            p_free(M->prefetch);
            M->prefetch = NULL;
            p_free(M->rd_stack);
            M->rd_stack = NULL;
        } else {
            M->read_start = M->wav_off;
            M->read_end = ((M->wav_off + M->wav_len));
            if (((M->prefetch && M->rd_stack) &&
                 (!reader_start_from(M->read_start)))) {
                printf(
                    "[music] no task for the WAV read-ahead; reading inside the music task\n");
                p_free(M->prefetch);
                M->prefetch = NULL;
                p_free(M->rd_stack);
                M->rd_stack = NULL;
            }
        }
    } else {
        if ((!(M->codec = p_alloc(sizeof(sgn_codec_t)))))
            return "not enough PSRAM for the decoder";
        // OGG の長さは先読みを始める前に読む（rdat を 2 つのタスクから同時に使わない）
        if ((M->info.format == MUSIC_FMT_OGG))
            ogg_samples = ogg_total_samples();
        if ((M->prefetch &&
             (!reader_start()))) { // タスクを作れない: 先読みをあきらめて、このタスクで読む
            printf(
                "[music] no task for the read-ahead; reading inside the music task\n");
            p_free(M->prefetch);
            M->prefetch = NULL;
            p_free(M->rd_stack);
            M->rd_stack = NULL;
        }
        // MP3 の長さと飛び先は、先読みの環の頭から読む（ファイルを二度読まない）
        if ((M->info.format == MUSIC_FMT_MP3))
            M->mp3_meta = mp3_meta_read();
        sgn_codec_config_t cfg;
        sgn_codec_config_default((&cfg));
        if ((sgn_codec_open_read(M->codec, codec_read, NULL, M->size, (&cfg)) !=
             SGN_OK)) {
            reader_stop(); // デコーダが開けなかった: 先読みを止めてから返す
            return "cannot decode the file";
        }
        sgn_codec_info_t ci;
        sgn_codec_info(M->codec, (&ci));
        M->info.rate = ci.sample_rate;
        M->info.len_ms =
            ((ci.sample_rate ? (uint32_t)((ci.frames * 1000u) / ci.sample_rate)
                             : 0u));
        if ((M->info.format == MUSIC_FMT_MP3)) {
            bool exact = false;
            const uint32_t ms = ((
                M->mp3_meta ? music_mp3_length_ms((&M->mp3), M->size, (&exact))
                            : 0u));
            if (ms) {
                M->info.len_ms = ms;
                M->len_guess = false;
            } else
                M->len_guess =
                    true; // 頭が読めなかった: これまでどおり経過から見積もる
        } else if ((M->info.format == MUSIC_FMT_OGG)) {
            if ((ogg_samples && ci.sample_rate)) {
                M->info.len_ms =
                    (uint32_t)((ogg_samples * 1000u) / ci.sample_rate);
                M->len_guess = false;
            } else
                M->len_guess = true;
        } else
            M->len_guess = (!M->info.len_ms);
    }
    if (((M->info.rate < 8000u) || (M->info.rate > 96000u)))
        return "the sample rate is not supported (8000..96000 Hz)";
    // 鳴らし始める前に先読みの環を満たす（48kHz・320kbps では 128KB の補充が約 3 秒ごとに来る。空のまま始めると毎回待つ）
    if (M->prefetch) {
        const uint64_t t0 = time_us_64();
        while ((((!M->pref_err) && (!M->pref_eof)) &&
                ((M->pref_w - M->pref_r) < PREFETCH_BYTES))) {
            if (((time_us_64() - t0) > 3000000u))
                break; // 3 秒で諦める（読めないときも鳴らす）
            (void)mb_sleep_us(1000);
        }
        M->read_waits = 0; // ここから先の待ちだけを数える（切り分け用）
    }
    if ((!snd_is_open()))
        snd_open();
    for (unsigned k = 0; (k < M->nport); (k++))
        if ((!port_open(k, M->info.rate))) {
            for (unsigned j = 0; (j < k); (j++))
                port_close(j);
            M->nport = 0;
            return "the sound ports are busy";
        }
    M->info.voices = (uint8_t)M->nport;
    return NULL;
}

static void task_main(void *arg) {
    (void)arg;
    M->init_err = open_in_task();
    if (M->init_err) {
        reader_stop();
        M->nport = 0;
        M->init_done = true;
        M->running = false;
        return;
    }
    M->info.state = MUSIC_PLAYING;
    M->init_done = true;
    bool ended = false;
    while ((!M->stop_req)) {
        const int32_t sk = M->seek_ms;
        if ((sk >= 0)) {
            M->seek_ms = -1;
            do_seek((uint32_t)sk);
            ended = false;
        }
        if (((!M->paused) && (!ended))) {
            const unsigned min_sp =
                (((M->info.format == MUSIC_FMT_VGM) ? 256u : 64u));
            const uint64_t feed0 = time_us_64();
            for (
                unsigned rounds = 0; (rounds < 16u);
                (rounds++)) { // サビ等の瞬間ピークでもリングを埋め切る（音楽最優先、2026-11-24）
                if (M->stop_req)
                    break; // 止める頼みはすぐ（ページで引く再生は 1 塊が長い。2026-11-16）
                // 【2026-12-06】1 回の送り出しは 20ms まで。合成が実時間に追いつかない曲（全チップを名乗る VGM）では
                // 16 塊で約 720ms 回り続け、低いタスク（曲の読み込み 20）が printf の途中で止まって print の排他を持ったままになり、
                // ログを吐くアプリのループ（16）が待たされてウォッチドッグ（500ms）で再起動した（意地悪テスト mus_allchips.vgm）
                if ((rounds && ((time_us_64() - feed0) > 20000u)))
                    break;
                unsigned space = CHUNK;
                for (unsigned k = 0; (k < M->nport); (k++)) {
                    const unsigned s = audio_stream_space_voice(k);
                    if ((s < space))
                        space = s;
                }
                if ((M->at >= M->have)) {
                    if ((space < min_sp))
                        break;
                    const uint64_t t0 = time_us_64();
                    unsigned vgm_cap = 0;
                    int16_t *vgm_sbuf = ((
                        ((M->info.format == MUSIC_FMT_VGM) && (M->nport == 1u))
                            ? vgm_mixed_sram_buf((&vgm_cap))
                            : NULL));
                    if ((vgm_sbuf && (space <= vgm_cap))) {
                        // VGM は V->w 内の未使用 SRAM 枠へ直接生成し、音声リング（SRAM）へ直書きすることで
                        // ブロックごとの PSRAM 書出（MPU 関所停止）をゼロにする（2026-11-24）
                        vgm_set_gain(music_cfg_vgm_gain());
                        const unsigned n = vgm_render_mixed(vgm_sbuf, space);
                        M->produce_n++;
                        M->last_produce_ms =
                            to_ms_since_boot(get_absolute_time());
                        {
                            uint32_t vl = 0;
                            M->vgm_pos = vgm_data_pos((&vl));
                            M->vgm_len = vl;
                        }
                        if (n) {
                            apply_volume_buf(vgm_sbuf, n);
                            const unsigned sp_now2 =
                                audio_stream_space_voice(0);
                            const unsigned give =
                                (((sp_now2 < n) ? sp_now2 : n));
                            if (give) {
                                (void)audio_stream_write_voice(0, vgm_sbuf,
                                                               give);
                                M->write_n++;
                                M->fed += give;
                                M->pos_fed += give;
                            }
                            const unsigned rem = ((n - give));
                            if (rem) {
                                memcpy(M->buf[0], (vgm_sbuf + (give * 2u)),
                                       ((rem * 2u) * sizeof(int16_t)));
                                M->have = rem;
                                M->at = 0;
                            } else {
                                M->have = 0;
                                M->at = 0;
                            }
                            tap_put(vgm_sbuf, n);
                        } else {
                            M->have = 0;
                            M->at = 0;
                        }
                        const uint32_t dt = (uint32_t)(time_us_64() - t0);
                        M->busy_us += dt;
                        if ((dt > M->produce_max_us))
                            M->produce_max_us = dt;
                        if ((!n)) {
                            ended = true;
                            break;
                        }
                        if ((M->at >= M->have))
                            continue;
                    } else {
                        M->have = produce(space);
                        M->at = 0;
                        M->produce_n++;
                        M->last_produce_ms =
                            to_ms_since_boot(get_absolute_time());
                        if ((M->info.format == MUSIC_FMT_VGM)) {
                            uint32_t vl = 0;
                            M->vgm_pos = vgm_data_pos((&vl));
                            M->vgm_len = vl;
                        }
                        if (M->have) {
                            apply_volume(M->have);
                            tap_put(M->buf[0], M->have);
                        }
                        const uint32_t dt = (uint32_t)(time_us_64() - t0);
                        M->busy_us += dt;
                        if ((dt > M->produce_max_us))
                            M->produce_max_us = dt;
                        if ((!M->have)) {
                            ended = true;
                            break;
                        }
                    }
                }
                unsigned give = ((M->have - M->at));
                for (unsigned k = 0; (k < M->nport); (k++)) {
                    const unsigned s = audio_stream_space_voice(k);
                    if ((s < give))
                        give = s;
                }
                if ((!give))
                    break;
                for (unsigned k = 0; (k < M->nport); (k++))
                    (void)audio_stream_write_voice(
                        k, (M->buf[k] + (M->at * 2u)), give);
                M->write_n++;
                M->at += give;
                M->fed += give;
                M->pos_fed += give;
            }
            const uint32_t fdt = (uint32_t)(time_us_64() - feed0);
            if ((fdt > M->feed_max_us))
                M->feed_max_us = fdt;
            unsigned sp_now = 0;
            for (unsigned k = 0; (k < M->nport); (k++)) {
                const unsigned s = audio_stream_space_voice(k);
                if ((s > sp_now))
                    sp_now = s;
            }
            if (((M->fed > ((uint64_t)M->info.rate / 2u)) &&
                 (sp_now > M->space_max)))
                M->space_max = sp_now;
            M->info.pos_ms =
                ((M->info.rate ? (uint32_t)((M->pos_fed * 1000u) / M->info.rate)
                               : 0u));
            // MP3 / OGG をストリームで開くとデコーダは長さを知らない（0）: 読んだバイト数と経過から見積もる（VBR でも大きくは外れない）
            if (((M->len_guess && (M->rpos > (M->wav_off + 4096u))) &&
                 M->info.pos_ms))
                M->info.len_ms =
                    (uint32_t)(((uint64_t)M->info.pos_ms * M->size) / M->rpos);
            M->info.load_pct =
                ((M->fed ? (uint16_t)(((M->busy_us * M->info.rate) / 10000u) /
                                      M->fed)
                         : 0u));
            unsigned und = 0;
            for (unsigned k = 0; (k < M->nport); (k++))
                und += audio_stream_underruns_voice(k);
            M->info.underruns = (uint16_t)((und > 65535u) ? 65535u : und);
            if ((M->info.format == MUSIC_FMT_VGM))
                M->info.loops = (uint8_t)vgm_loops_done();
            if ((ended && (audio_stream_space_voice(0) >= 1000u)))
                break; // 書いた分を鳴らし切った
            M->info.state = ((M->paused ? MUSIC_PAUSED : MUSIC_PLAYING));
            (void)mb_sleep_us(
                (((sp_now >= 1024u) && (fdt <= 20000u))
                     ? 500
                     : 2000)); // リング半分以上空きなら 0.5ms で即補充へ戻る。追いつけない（20ms 回った）ときは 2ms 譲る
            continue;
        }
        if ((ended && (audio_stream_space_voice(0) >= 1000u)))
            break; // 書いた分を鳴らし切った
        M->info.state = ((M->paused ? MUSIC_PAUSED : MUSIC_PLAYING));
        (void)mb_sleep_us(2000); // リングは 8KB（48kHz で約 42.7ms）
    }
    reader_stop();
    for (unsigned k = 0; (k < M->nport); (k++))
        port_close(k);
    if ((ended && (M->info.state != MUSIC_ERROR)))
        M->info.state = MUSIC_ENDED;
    M->running = false; // あとは music_stop / 次の music_play が片づける
}

// ---- 片づけ（呼び手のタスク。裏のタスクは終わっている） ----
// true = 返した。先読みのタスクがまだ USB の読み出しで止まっている間は、その置き場（M）を返さず false を返す
// （返すと、読み出しが戻ったときに消えた置き場へ書く。rbfs の時間切れは 30 秒）
static bool music_release(void) {
    if ((!M))
        return true;
    reader_stop(); // 先読みのタスクがファイルを読んでいる間は返さない
    last = M->info;
    if (((last.state == MUSIC_PLAYING) || (last.state == MUSIC_PAUSED)))
        last.state = MUSIC_IDLE;
    if (M->rd_running) {
        printf(
            "[music] the read-ahead task is still busy; keeping its memory\n");
        snprintf(M->info.error, sizeof M->info.error,
                 "the previous file is still being read");
        M->info.state = MUSIC_ERROR;
        last = M->info;
        return false;
    }
    if (M->prefetch)
        printf(
            "[music] read-ahead: %lu/%lu bytes, ring %lu, waits %lu, produce max %lu us, feed max %lu us, space max %lu\n",
            (unsigned long)M->file_pos, (unsigned long)M->size,
            (unsigned long)(M->pref_w - M->pref_r),
            (unsigned long)M->read_waits, (unsigned long)M->produce_max_us,
            (unsigned long)M->feed_max_us, (unsigned long)M->space_max);
    else if (M->produce_n)
        printf(
            "[music] stats: produce max %lu us, feed max %lu us, space max %lu\n",
            (unsigned long)M->produce_max_us, (unsigned long)M->feed_max_us,
            (unsigned long)M->space_max);
    // 先読みが「終わった」と印を下ろした直後は、まだタスクの戻り道を走っていることがある。スタックを返す前に外す
    if (((M->rd_stack && (music_rd_tcb.stack == M->rd_stack)) &&
         (music_rd_tcb.state != MB_T_DEAD)))
        (void)mb_task_delete((&music_rd_tcb));
    if ((M->info.format == MUSIC_FMT_VGM))
        vgm_close();
    if (M->codec) {
        sgn_codec_close(M->codec);
        p_free(M->codec);
    }
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
    sgn_codec_mp3_set_sram(NULL, NULL, NULL, 0u);
    if (M->mp3_sram)
        vmem_free(M->mp3_sram);
#endif
    if (M->wav_data)
        p_free(M->wav_data);
    if ((M->vgm && (!M->vgm_borrowed)))
        pmem_free(M->vgm);
    if (M->ra_open)
        rbfs_ra_close((&M->ra));
    if ((M->work[0] && (mb_self() != (&music_tcb))))
        (void)rbfs_delete(
            M->work); // ページで引いた .vgz の作業ファイル（2026-11-16）
    if (M->prefetch)
        p_free(M->prefetch);
    if (M->rd_stack)
        p_free(M->rd_stack);
    if (((M->stack && (music_tcb.stack == M->stack)) &&
         (music_tcb.state != MB_T_DEAD)))
        (void)mb_task_delete((&music_tcb));
    if (M->stack) {
        if (M->stack_sram)
            vmem_free(M->stack);
        else
            p_free(M->stack);
    }
    const bool ovl = M->ovl;
    const bool ovl_mp3 = M->ovl_mp3;
    const uint32_t ovl_mods = M->ovl_mods;
    p_free(M);
    M = NULL;
    if (ovl)
        ovl_unload(
            ovl_mods); // 合成のタスクも片づけも終わった: 番地の範囲を貸せる区画へ戻す
    if (ovl_mp3)
        ovl_unload_mp3();
    return true;
}

// true = 前の曲を片づけた（false = 先読みがまだ止まっていない。M はそのまま残す）
static bool stop_locked(void) {
    if ((!M))
        return true;
    if (M->running) {
        M->stop_req = true;
        // 自分で片づけて終わるのを待つ（1 秒まで。ページで引く再生は 1 塊に USB の読み出しが何度も入るので 10 秒まで。2026-11-16:
        // 1 秒で消して片づけたら、まだ合成していたタスクが返したページのキャッシュに触って HardFault になった）
        const unsigned wait_n = ((M->paged ? 5000u : 500u));
        for (unsigned i = 0; ((i < wait_n) && M->running); (i++))
            (void)mb_sleep_us(2000);
        if (M->running) { // 終わらない（読み出しで止まっている）: 消してポートを返す
            (void)mb_task_delete((&music_tcb));
            for (unsigned k = 0; (k < M->nport); (k++))
                port_close(k);
            M->running = false;
        }
    }
    return music_release();
}

static int fail(const char *e) {
    snprintf(last.error, sizeof last.error, "%s", e);
    last.state = MUSIC_ERROR;
    if (M) {
        snprintf(M->info.error, sizeof M->info.error, "%s", e);
        M->info.state = MUSIC_ERROR;
    }
    (void)music_release();
    last.state = MUSIC_ERROR;
    snprintf(last.error, sizeof last.error, "%s", e);
    printf("[music] %s\n", e);
    return -1;
}

// 失敗を知らせるだけで、いま使っている M（PCM のレンダラなど）は返さない。
// PCMS.on のときに fail() を呼ぶと、ほかの口から来た music_play が
// レンダリング中の M を解放してしまう（2026-11-15）。
static int fail_keep(const char *e) {
    snprintf(last.error, sizeof last.error, "%s", e);
    last.state = MUSIC_ERROR;
    printf("[music] %s\n", e);
    return -1;
}

static int start_locked(const char *path, bool gz);
static void pcm_close_locked(void);
// .vgz を読みながら展開する（2026-11-14）。以前は圧縮のまま丸ごと PSRAM に読み、vgm_open が展開した先をもう 1 つ取っていたので、
// 山が「圧縮 + 展開」になり、exFAT / NTFS の 2MB のキャッシュがある USB メモリでは SC0111（0.95MB -> 2.74MB）が
// 「not enough memory to unpack the .vgz」で鳴らなかった。いまは 16KB ずつ読んで展開し、展開した VGM だけを M->vgm に持つ
#define VGZ_IN_BYTES (16u * 1024u)
static const char *read_vgz(void) {
    uint8_t h[512];
    const int hn = rdat(0, h, sizeof h);
    if (((hn < 18) || (h[2] != 8u)))
        return "unknown gzip method";
    const uint8_t flg = h[3];
    uint32_t p = 10;
    if ((flg & 4u))
        p += ((2u + (uint32_t)(h[10] | (h[11] << 8))));
    if ((flg & 8u)) {
        while (((p < (uint32_t)hn) && h[p]))
            p++;
        p++;
    }
    if ((flg & 16u)) {
        while (((p < (uint32_t)hn) && h[p]))
            p++;
        p++;
    }
    if ((flg & 2u))
        p += 2u;
    uint8_t t[4];
    if ((((p >= (uint32_t)hn) || (M->size < (p + 8u))) ||
         (rdat((M->size - 4u), t, 4) != 4)))
        return "broken gzip header";
    const uint32_t isize =
        (((((uint32_t)t[0] | ((uint32_t)t[1] << 8)) | ((uint32_t)t[2] << 16)) |
          ((uint32_t)t[3] << 24)));
    if ((!isize))
        return "broken gzip header";
    if ((isize > VGM_MAX_FILE))
        return "not enough PSRAM to unpack the .vgz"; // 書き出しはページで引く道へ（2026-11-16）
    uint8_t *u = pmem_alloc(isize, 8, VMEM_PLANE, "music vgm");
    if ((!u))
        return "not enough PSRAM to unpack the .vgz";
    uint8_t *in = p_alloc(VGZ_IN_BYTES);
    tinfl_decompressor *dc = p_alloc(sizeof *dc);
    if (((!in) || (!dc))) {
        p_free(in);
        p_free(dc);
        pmem_free(u);
        return "not enough PSRAM to unpack the .vgz";
    }
    uint8_t *c = to_cached(
        u,
        isize); // 展開はキャッシュの窓で（後ろを何度も読み返すので）。終わったら書き戻す
    tinfl_init(dc);
    const uint32_t in_end = ((M->size - 8u));
    uint32_t rpos = p, out_n = 0;
    tinfl_status st = TINFL_STATUS_NEEDS_MORE_INPUT;
    const char *e = NULL;
    while (((st == TINFL_STATUS_NEEDS_MORE_INPUT) ||
            (st == TINFL_STATUS_HAS_MORE_OUTPUT))) {
        const uint32_t want = ((
            ((in_end - rpos) < VGZ_IN_BYTES) ? (in_end - rpos) : VGZ_IN_BYTES));
        if ((want && (rdat(rpos, in, want) != (int)want))) {
            e = "read error";
            break;
        }
        size_t in_n = want, o_n = ((isize - out_n));
        st = tinfl_decompress(
            dc, in, (&in_n), c, (c + out_n), (&o_n),
            (TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF |
             (((rpos + want) < in_end) ? TINFL_FLAG_HAS_MORE_INPUT : 0u)));
        rpos += (uint32_t)in_n;
        out_n += (uint32_t)o_n;
        if (((!want) && (st == TINFL_STATUS_NEEDS_MORE_INPUT)))
            break;
        // 進まない（入力も出力も 0）なら抜ける（2026-12-05、意地悪テスト。末尾の大きさが中身より小さい
        // 壊れた .vgz で出力がいっぱいになり、HAS_MORE_OUTPUT のまま回り続けて読み込みが終わらなかった）
        if (((!in_n) && (!o_n)))
            break;
    }
    p_free(in);
    p_free(dc);
    xip_cache_clean_range(c_off(c), c_lines(isize));
    __dsb();
    if (((!e) && ((st != TINFL_STATUS_DONE) || (out_n != isize))))
        e = "the .vgz could not be unpacked";
    if (((!e) && ((isize < 4u) || memcmp(u, "Vgm ", 4))))
        e = "not a VGM inside the .vgz";
    if (e) {
        pmem_free(u);
        return e;
    }
    M->vgm = u;
    M->size = isize;
    return NULL;
}

static struct {
    bool on;
    uint32_t mods;
} PCMS;
int music_play(const char *path, unsigned flags) {
    mb_mutex_lock_always((&lock));
    if ((audio_voice_count() == 0)) {
        (void)mb_mutex_unlock((&lock));
        return fail("no audio"); // F ボードなど音源の無い基板
    }
    if (PCMS.on) {
        (void)mb_mutex_unlock((&lock));
        return fail_keep("the music engine is busy (rendering for a program)");
    }
    if ((!stop_locked())) { // 前の曲の先読みがまだ USB で止まっている
        (void)mb_mutex_unlock((&lock));
        return -1;
    }
    memset((&last), 0, sizeof last);
    M = p_alloc(sizeof *M); // 出力の受け場も入っているのでキャッシュの窓で
    if ((!M)) {
        (void)mb_mutex_unlock((&lock));
        return fail("not enough PSRAM for the player");
    }
    memset(M, 0, sizeof *M);
    M->flags = flags;
    M->vol = 127;
    M->seek_ms = -1;
    const char *slash = strrchr(path, '/');
    snprintf(M->info.title, sizeof M->info.title, "%s",
             (slash ? (slash + 1) : path));
    if (vgm_ra_open(path, (&M->ra))) {
        (void)mb_mutex_unlock((&lock));
        return fail("cannot open the file");
    }
    M->ra_open = true;
    M->size = M->ra.size;
    uint8_t head[64];
    const int hn = rdat(0, head, sizeof head);
    const bool gz = ((((hn >= 2) && (head[0] == 0x1Fu)) && (head[1] == 0x8Bu)));
    const char *e = NULL;
    if ((gz ||
         ((hn >= 4) &&
          (!memcmp(head, "Vgm ",
                   4))))) { // VGM / VGZ: 丸ごと読む（開くのは音楽のタスク）
        M->info.format = MUSIC_FMT_VGM;
        if ((M->size > VGM_PAGED_MAX))
            e = "the VGM file is too big";
        else if (gz) {
            e = read_vgz();
            if ((e && strstr(e, "PSRAM"))) {
                e = NULL;
                M->paged = true;
            }
            // 読みながら展開（2026-11-14）
        } else if (((M->size > VGM_MAX_FILE) ||
                    (!(M->vgm =
                           pmem_alloc(M->size, 8, VMEM_PLANE, "music vgm")))))
            M->paged = true;
        else if ((rdat(0, M->vgm, M->size) != (int)M->size))
            e = "read error";
        // PSRAM に入らない（2026-11-16）: 書き出しと同じく、丸ごと持たずにページで引いて鳴らす（.vgz は同じフォルダの作業ファイルへ展開）。
        // 鳴らしながら USB から読むので、PCM の多い曲は途切れることがある
        if (((!e) && M->paged)) {
            printf(
                "[music] %s does not fit in PSRAM: playing it from the file in pages\n",
                path);
            if (gz) {
                vgm_work_path(path, M->work, sizeof M->work);
                rbfs_ra_close((&M->ra));
                M->ra_open = false;
                if (vgm_unpack_to_file(path, M->work, p_alloc, p_free, NULL,
                                       NULL)) {
                    e = vgm_unpack_error();
                    M->work[0] = 0;
                } else if (vgm_ra_open(M->work, (&M->ra)))
                    e = "cannot open the work file";
                else {
                    M->ra_open = true;
                    M->size = M->ra.size;
                }
            }
        }
        if (((!e) && (!M->paged))) {
            rbfs_ra_close((&M->ra));
            M->ra_open = false;
        } // 読み終えた（受け場の SRAM を返す）
        if ((!e)) { // 合成のコードを SRAM へ（2026-11-13）。OPL 系は曲が使うときだけ
            uint8_t h[0x100];
            uint32_t head_len;
            if (M->paged) {
                const int r = rdat(0, h, sizeof h);
                head_len = (((r > 0) ? (uint32_t)r : 0u));
            } else
                head_len = vgm_head(M->vgm, M->size, h, sizeof h);
            if (ovl_load(vgm_head_mods(h, head_len), (&M->ovl_mods)))
                M->ovl = true;
            else
                e = OVL_ERR;
        }
    } else {
        const sgn_codec_format_t f =
            (((hn > 0) ? sgn_codec_probe(head, (uint32_t)hn)
                       : SGN_CODEC_FORMAT_UNKNOWN));
        M->nport = 1;
        if ((f == SGN_CODEC_FORMAT_WAV))
            M->info.format = MUSIC_FMT_WAV;
        else if ((f == SGN_CODEC_FORMAT_MP3)) {
            M->info.format = MUSIC_FMT_MP3;
            if (ovl_load_mp3((&M->mp3_in_buf), (&M->mp3_in_cap)))
                M->ovl_mp3 = true;
            else
                e = OVL_ERR;
        } else if ((f == SGN_CODEC_FORMAT_OGG))
            M->info.format = MUSIC_FMT_OGG;
        else
            e = "not an MP3, Ogg Vorbis, WAV or VGM file";
    }
    if (e) {
        (void)mb_mutex_unlock((&lock));
        return fail(e);
    }
    return start_locked(path, false); // .vgz も展開済み
}

// 鳴らし始める（music_play と music_play_mem の共通の後半。lock を持って呼び、返す前に放す）
static int start_locked(const char *path, bool gz) {
    // MP3 / OGG / WAV はファイルの先読みを別のタスクで（2026-11-08、WAV は 2026-11-10）。
    // 音楽のタスクの中で USB を読むと、その間 stream の環が枯れて音が飛ぶ。
    if ((((M->info.format == MUSIC_FMT_MP3) ||
          (M->info.format == MUSIC_FMT_OGG)) ||
         (M->info.format == MUSIC_FMT_WAV))) {
        M->prefetch = p_alloc(PREFETCH_BYTES);
        M->rd_stack = p_alloc(READER_STACK_BYTES);
        if (((!M->prefetch) ||
             (!M->rd_stack))) { // 取れなくても鳴らす（以前と同じくこのタスクで読む。音は飛びやすい）
            p_free(M->prefetch);
            M->prefetch = NULL;
            p_free(M->rd_stack);
            M->rd_stack = NULL;
            printf(
                "[music] no PSRAM for the read-ahead; reading inside the music task\n");
        }
    }
    // スタックもキャッシュの窓で（Ruby・SGX のタスクと同じ）。キャッシュを通らない窓のままだと、ymfm の一時の変数の読み書きが
    // そのたびに PSRAM へ直に行き、Power Drift の 4 曲目で負荷 506%（コードを SRAM にしても変わらなかった。2026-11-08）
    uint32_t stack_bytes = STACK_BYTES;
    if ((((M->info.format == MUSIC_FMT_VGM) &&
          (vmem_free_largest() >=
           ((VGM_STACK_BYTES + 8u) + MUSIC_SRAM_KEEP))) &&
         (M->stack =
              vmem_alloc(VGM_STACK_BYTES, 8, VMEM_PLANE, "music stack")))) {
        M->stack_sram = true;
        stack_bytes = VGM_STACK_BYTES;
    } else if ((M->info.format == MUSIC_FMT_VGM)) {
        // VGM は 8KB で足りる（2026-11-13: SRAM が取れないと MP3 用の 64KB を PSRAM から取り、PSRAM の細い Doom で取れなかった）
        if ((M->stack = p_alloc(VGM_STACK_BYTES)))
            stack_bytes = VGM_STACK_BYTES;
        else if (((vmem_free_largest() >= (VGM_STACK_BYTES + 8u)) &&
                  (M->stack = vmem_alloc(VGM_STACK_BYTES, 8, VMEM_PLANE,
                                         "music stack")))) {
            M->stack_sram = true;
            stack_bytes = VGM_STACK_BYTES;
        }
    } else if ((M->info.format == MUSIC_FMT_MP3)) {
        // MP3 は .music_ovl_mp3（コード + scratch）を使うため 4KB で足りる。SRAM 優先で取り、Mode 2 等でも関所の裏で並列デコードする
        if (((vmem_free_largest() >=
              ((MP3_STACK_BYTES + 8u) + MUSIC_SRAM_KEEP)) &&
             (M->stack =
                  vmem_alloc(MP3_STACK_BYTES, 8, VMEM_PLANE, "music stack")))) {
            M->stack_sram = true;
            stack_bytes = MP3_STACK_BYTES;
        } else if ((M->stack = p_alloc(MP3_STACK_BYTES))) {
            stack_bytes = MP3_STACK_BYTES;
        } else if (((vmem_free_largest() >= (MP3_STACK_BYTES + 8u)) &&
                    (M->stack = vmem_alloc(MP3_STACK_BYTES, 8, VMEM_PLANE,
                                           "music stack")))) {
            M->stack_sram = true;
            stack_bytes = MP3_STACK_BYTES;
        }
#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
        if ((M->stack_sram &&
             (vmem_free_largest() >=
              ((MP3_SRAM_WORK_BYTES + 8u) + MUSIC_SRAM_KEEP)))) {
            M->mp3_sram =
                vmem_alloc(MP3_SRAM_WORK_BYTES, 8, VMEM_PLANE, "music mp3");
            if (M->mp3_sram) {
                sgn_codec_mp3_set_sram(
                    M->mp3_sram, (int16_t *)(M->mp3_sram + MP3_SRAM_DEC_BYTES),
                    M->mp3_in_buf, M->mp3_in_cap);
            }
        }
#endif
    } else
        M->stack = p_alloc(STACK_BYTES);
    M->running = true;
    // 優先度 17（アプリ 16 の直下、全 SGX / Ruby / Python アプリ 20〜 より高い。2026-11-24）。
    // アプリ（16）より下なので重い曲でもウォッチドッグが止まらず、かつアプリタスクより常に音楽を優先する
    if (((!M->stack) || (mb_task_create((&music_tcb), "music", task_main, NULL,
                                        M->stack, stack_bytes, 17) != MB_OK))) {
        M->running = false;
        (void)mb_mutex_unlock((&lock));
        return fail("cannot start the music task");
    }
    for (unsigned i = 0; ((i < 5000u) && (!M->init_done)); (i++))
        (void)mb_sleep_us(2000); // 開き終えるのを待つ（10 秒まで）
    if ((!M->init_done)) {
        stop_locked();
        (void)mb_mutex_unlock((&lock));
        return fail("the decoder did not start");
    }
    if (M->init_err) {
        const char *ie = M->init_err;
        for (unsigned i = 0; ((i < 500u) && M->running); (i++))
            (void)mb_sleep_us(2000);
        (void)mb_mutex_unlock((&lock));
        return fail(ie);
    }
    if (((gz && M->vgm) && (!M->vgm_borrowed))) {
        pmem_free(M->vgm);
        M->vgm = NULL;
    } // 展開したものはエンジンが持つ。元の .vgz は要らない（鳴らし始めたあと）
    printf("[music] %s: format %u, %lu Hz, %u voice(s)\n", path, M->info.format,
           (unsigned long)M->info.rate, M->nport);
    (void)mb_mutex_unlock((&lock));
    return 0;
}

// メモリの VGM / VGZ を鳴らす（2026-11-13、SGX ABI 5.5。Doom の OPL2 の BGM: Doom が MIDI を GENMIDI で YM3812 の VGM に直して渡す）。
// 中身は PSRAM へ写すので、呼び手は返ったあと data を返してよい
int music_play_mem(const void *data, uint32_t len, unsigned flags) {
    mb_mutex_lock_always((&lock));
    if ((audio_voice_count() == 0)) {
        (void)mb_mutex_unlock((&lock));
        return fail("no audio"); // F ボードなど音源の無い基板
    }
    if (PCMS.on) {
        (void)mb_mutex_unlock((&lock));
        return fail_keep("the music engine is busy (rendering for a program)");
    }
    if ((!stop_locked())) {
        (void)mb_mutex_unlock((&lock));
        return -1;
    }
    memset((&last), 0, sizeof last);
    M = p_alloc(sizeof *M);
    if ((!M)) {
        (void)mb_mutex_unlock((&lock));
        return fail("not enough PSRAM for the player");
    }
    memset(M, 0, sizeof *M);
    M->flags = flags;
    M->vol = 127;
    M->seek_ms = -1;
    snprintf(M->info.title, sizeof M->info.title, "(memory)");
    const uint8_t *d = data;
    const bool gz =
        ((((data && (len >= 2)) && (d[0] == 0x1Fu)) && (d[1] == 0x8Bu)));
    const char *e = NULL;
    if (((!data) || (!(gz || ((len >= 4) && (!memcmp(d, "Vgm ", 4)))))))
        e = "not a VGM";
    else if ((len > VGM_MAX_FILE))
        e = "the VGM is too big";
    else {
        M->info.format = MUSIC_FMT_VGM;
        M->size = len;
        const uintptr_t a = (uintptr_t)data;
        const bool cached =
            (((a >= PSRAM_CACHED_BASE) &&
              ((a + len) <= (PSRAM_CACHED_BASE + PSRAM_SIZE_BYTES))));
        const bool nocache =
            (((a >= PSRAM_NOCACHE_BASE) &&
              ((a + len) <= (PSRAM_NOCACHE_BASE + PSRAM_SIZE_BYTES))));
        if (((flags & MUSIC_F_NOCOPY) && (cached || nocache))) {
            // 写さずに呼び手の置き場をそのまま使う（2026-11-13、Doom: PSRAM が細く、同じ VGM を 2 つ持てない）。止めるまで呼び手が持つ。
            // エンジンはキャッシュの窓で読む（to_cached が行を捨てる）ので、呼び手がキャッシュの窓で書いた分は先に書き戻す
            if (cached) {
                xip_cache_clean_range(c_off((void *)a), c_lines(len));
                __dsb();
            }
            M->vgm =
                (uint8_t *)(cached
                                ? ((a - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE)
                                : a);
            M->vgm_borrowed = true;
            uint8_t h[0x100];
            const uint32_t hn = vgm_head(M->vgm, M->size, h, sizeof h);
            if (ovl_load(vgm_head_mods(h, hn), (&M->ovl_mods)))
                M->ovl = true;
            else
                e = OVL_ERR;
        } else if ((!(M->vgm = pmem_alloc(len, 8, VMEM_PLANE, "music vgm"))))
            e = "not enough PSRAM for the VGM";
        else {
            memcpy(M->vgm, data, len);
            uint8_t h[0x100];
            const uint32_t hn = vgm_head(M->vgm, M->size, h, sizeof h);
            if (ovl_load(vgm_head_mods(h, hn), (&M->ovl_mods)))
                M->ovl = true;
            else
                e = OVL_ERR;
        }
    }
    if (e) {
        (void)mb_mutex_unlock((&lock));
        return fail(e);
    }
    return start_locked("(memory)", gz);
}

void music_stop(void) {
    mb_mutex_lock_always((&lock));
    pcm_close_locked(); // PCM として渡していたら閉じる（プログラムの終わり）
    (void)stop_locked();
    (void)mb_mutex_unlock((&lock));
}
// ページで引いて鳴らしている（2026-11-16）。止めるのに数秒かかり、その間アプリのループを回さないと exFAT の読み出しが進まない
bool music_is_paged(void) {
    return (((M && M->paged) && M->running));
}
void music_pause(bool pause) {
    if (M)
        M->paused = pause;
}
void music_volume(unsigned vol) {
    if (M)
        M->vol = (((vol > MUSIC_VOL_MAX) ? MUSIC_VOL_MAX : vol));
}
int music_seek(uint32_t ms) {
    if ((((((!M) || (!M->running)) || (!M->info.rate)) ||
          (M->info.format == MUSIC_FMT_VGM)) ||
         (M->info.format == MUSIC_FMT_NONE)))
        return -1;
    if ((M->info.len_ms && (ms > M->info.len_ms)))
        ms = M->info.len_ms; // 長さより先へは行かない（2026-11-19、#75）
    M->seek_ms = (int32_t)((ms > 0x7FFFFFFFu) ? 0x7FFFFFFFu : ms);
    return 0;
}
bool music_active(void) {
    return ((M && M->running));
}
void music_info(music_info_t *out) {
    mb_mutex_lock_always((&lock));
    if (M)
        *out = M->info;
    else
        *out = last;
    (void)mb_mutex_unlock((&lock));
}
int music_settings_reload(void) {
    return music_cfg_reload();
}
unsigned music_ssg_pct(void) {
    return music_cfg_ssg_pct();
}
unsigned music_sn_pct(void) {
    return music_cfg_sn_pct();
}
uint32_t music_voice_chip(unsigned port) {
    mb_mutex_lock_always((&lock));
    const uint32_t c = (((M && (port < M->nport)) ? M->voice_chips[port] : 0u));
    (void)mb_mutex_unlock((&lock));
    return c;
}

static volatile unsigned render_progress;
static volatile bool render_cancel;
int music_render_wav(const char *in_path, const char *out_path) {
    if ((((!in_path) || (!out_path)) || (!out_path[0])))
        return -1;
    mb_mutex_lock_always((&lock));
    if (PCMS.on) {
        (void)mb_mutex_unlock((&lock));
        return -2;
    }
    if ((!stop_locked())) {
        (void)mb_mutex_unlock((&lock));
        return -2;
    } // 前の曲の読み出しがまだ USB で止まっている
    render_progress = 0;
    render_cancel = false;
    // 合成のコードを SRAM へ（2026-11-13）。OPL / OPM 系は曲の頭を見て、使うときだけ動的ロード
    uint32_t mods = VGM_MOD_ALL, mods_loaded = 0u;
    {
        rbfs_ra_t ra;
        uint8_t *raw = p_alloc(4096);
        if ((raw && (!rbfs_ra_open(in_path, (&ra))))) {
            const uint32_t n = (((ra.size < 4096u) ? ra.size : 4096u));
            if ((!rbfs_ra_read((&ra), 0, raw, n))) {
                uint8_t h[0x100];
                const uint32_t hn = vgm_head(raw, n, h, sizeof h);
                mods = vgm_head_mods(h, hn);
            }
            rbfs_ra_close((&ra));
        }
        p_free(raw);
    }
    if ((!ovl_load(mods, (&mods_loaded)))) {
        (void)mb_mutex_unlock((&lock));
        printf("[music] %s\n", OVL_ERR);
        return -3;
    }
    const int rc = vgm_wav_render(in_path, out_path, p_alloc, p_free, s_alloc,
                                  s_free, (&render_progress), (&render_cancel));
    ovl_unload(mods_loaded);
    (void)mb_mutex_unlock((&lock));
    return rc;
}
unsigned music_render_progress(void) {
    return render_progress;
}
void music_render_cancel(void) {
    render_cancel = true;
    rbfs_write_stream_request_cancel();
}
const char *music_render_error(void) {
    return vgm_wav_error();
}

// 遠隔コマンド MUSICINFO（2026-11-14、C352 の曲が途中で止まる件の切り分け）: 鳴らしている様子と中の数を 1 行で
void music_debug_print(void) {
    if ((!M)) {
        printf("[music] info: idle (last state %u pos %lu ms)\n",
               (unsigned)last.state, (unsigned long)last.pos_ms);
        return;
    }
    const uint32_t
        vlen = M->vgm_len,
        vpos =
            M->vgm_pos; // 音楽のタスクが作るたびに控える（オーバーレイへは入らない）
    unsigned sp[4] = {0, 0, 0, 0}, un[4] = {0, 0, 0, 0};
    for (unsigned k = 0; ((k < M->nport) && (k < 4u)); (k++)) {
        sp[k] = audio_stream_space_voice(k);
        un[k] = audio_stream_underruns_voice(k);
    }
    const uint32_t now = to_ms_since_boot(get_absolute_time());
    printf(
        "[music] info: state %u running %d paused %d pos %lu/%lu ms load %u%% under %u | produce %lu (last %lu ms ago) write %lu have %u at %u"
        " | vgm %lu/%lu | space %u %u %u %u under %u %u %u %u | produce_max %lu us feed_max %lu us | err \"%s\"\n",
        (unsigned)M->info.state, (int)M->running, (int)M->paused,
        (unsigned long)M->info.pos_ms, (unsigned long)M->info.len_ms,
        (unsigned)M->info.load_pct, (unsigned)M->info.underruns,
        (unsigned long)M->produce_n,
        (unsigned long)(M->last_produce_ms ? (now - M->last_produce_ms) : 0u),
        (unsigned long)M->write_n, (unsigned)M->have, (unsigned)M->at,
        (unsigned long)vpos, (unsigned long)vlen, sp[0], sp[1], sp[2], sp[3],
        un[0], un[1], un[2], un[3], (unsigned long)M->produce_max_us,
        (unsigned long)M->feed_max_us, M->info.error);
}

// ---- VGM / VGZ を PCM として渡す（2026-11-15、SGX ABI 5.7、ユーザー判断: VGZ から直接 MP3 を作る）----
// 外部のプログラム（wav2mp3.sgx）が LAME で MP3 にする。本体は音を作るだけで、LAME（LGPL）は入れない。
// 合成は WAV の書き出し（vgm_wav.c）と同じ: 44.1kHz・16 ビット・ステレオを 1 本に混ぜ、ファイルを 1 回とおす（ループの所も 1 回）。
// 開いている間は M を使うので、ほかの口（music_play など）は断る。プログラムが終わるときの music_stop でも閉じる
static void pcm_close_locked(void) {
    if ((!PCMS.on))
        return;
    vgm_close();
    if ((M &&
         M->paged)) { // ページで引いていた: 入力（か作業ファイル）を閉じ、作業ファイルを消す
        if (M->ra_open) {
            rbfs_ra_close((&M->ra));
            M->ra_open = false;
        }
        if (M->work[0]) {
            (void)rbfs_delete(M->work);
            M->work[0] = 0;
        }
        M->paged = false;
    }
    // オーバーレイは music_release が M->ovl / M->ovl_opl を見て 1 回だけ返す
    PCMS.on = false;
    (void)music_release();
}
int music_pcm_open(const char *path, uint32_t *frames, uint32_t *rate) {
    mb_mutex_lock_always((&lock));
    if (PCMS.on) {
        (void)mb_mutex_unlock((&lock));
        return fail_keep("the music engine is busy (rendering for a program)");
    }
    if ((!stop_locked())) {
        (void)mb_mutex_unlock((&lock));
        return fail("the music engine is busy");
    }
    memset((&last), 0, sizeof last);
    M = p_alloc(sizeof *M);
    if ((!M)) {
        (void)mb_mutex_unlock((&lock));
        return fail("not enough PSRAM for the renderer");
    }
    memset(M, 0, sizeof *M);
    M->vol = 127;
    M->seek_ms = -1;
    const char *slash = strrchr(path, '/');
    snprintf(M->info.title, sizeof M->info.title, "%s",
             (slash ? (slash + 1) : path));
    if (vgm_ra_open(path, (&M->ra))) {
        (void)mb_mutex_unlock((&lock));
        return fail("cannot open the file");
    }
    M->ra_open = true;
    M->size = M->ra.size;
    uint8_t head[64];
    const int hn = rdat(0, head, sizeof head);
    const bool gz = ((((hn >= 2) && (head[0] == 0x1Fu)) && (head[1] == 0x8Bu)));
    const char *e = NULL;
    if (((!gz) && (!((hn >= 4) && (!memcmp(head, "Vgm ", 4))))))
        e = "not a VGM / VGZ file";
    else if ((M->size > VGM_PAGED_MAX))
        e = "the VGM file is too big";
    else if (gz) {
        e = read_vgz();
        if ((e && strstr(e, "PSRAM"))) {
            e = NULL;
            M->paged = true;
        }
    } else if (((M->size > VGM_MAX_FILE) ||
                (!(M->vgm = pmem_alloc(M->size, 8, VMEM_PLANE, "music vgm")))))
        M->paged = true;
    else if ((rdat(0, M->vgm, M->size) != (int)M->size))
        e = "read error";
    // PSRAM に入らない（2026-11-16、積み残し #82）: 丸ごと持たずにページで引く。.vgz は入力と同じフォルダの作業ファイルへ展開する
    if (((!e) && M->paged)) {
        printf("[music] %s does not fit in PSRAM: reading it in pages\n", path);
        if (gz) {
            vgm_work_path(path, M->work, sizeof M->work);
            rbfs_ra_close((&M->ra));
            M->ra_open = false;
            if (vgm_unpack_to_file(path, M->work, p_alloc, p_free, NULL,
                                   NULL)) {
                e = vgm_unpack_error();
                M->work[0] = 0;
            } else if (vgm_ra_open(M->work, (&M->ra)))
                e = "cannot open the work file";
            else {
                M->ra_open = true;
                M->size = M->ra.size;
            }
            if (((!e) && (!M->work[0])))
                e = "cannot unpack the .vgz";
        }
    }
    if (e) {
        if (M->work[0]) {
            if (M->ra_open) {
                rbfs_ra_close((&M->ra));
                M->ra_open = false;
            }
            (void)rbfs_delete(M->work);
        }
        (void)mb_mutex_unlock((&lock));
        return fail(e);
    }
    if ((!M->paged)) {
        rbfs_ra_close((&M->ra));
        M->ra_open = false;
    }
    uint8_t h[0x100];
    uint32_t n;
    if (M->paged) {
        const int r = rdat(0, h, sizeof h);
        n = (((r > 0) ? (uint32_t)r : 0u));
        // 頭だけを読む
    } else
        n = vgm_head(M->vgm, M->size, h, sizeof h);
    uint32_t mods = 0u;
    if ((!ovl_load(vgm_head_mods(h, n), (&mods)))) {
        (void)mb_mutex_unlock((&lock));
        return fail(OVL_ERR);
    }
    PCMS.mods = mods;
    PCMS.on = true;
    M->ovl = true;
    M->ovl_mods = mods;
    const vgm_mem_t mem = {p_alloc, p_free, s_alloc, s_free};
    vgm_set_mem((&mem));
    if (M->paged) {
        const vgm_src_t src = {M->size, pcm_src_read, (&M->ra)};
        e = vgm_open_src((&src), vgm_page_cache_bytes());
    } else
        e = vgm_open(to_cached(M->vgm, M->size), M->size);
    if ((!e)) {
        vgm_set_loops(1);
        const vgm_info_t *in = vgm_info();
        if (((!in) || (!in->total_samples)))
            e = "the VGM has no total length";
        else {
            M->info.format = MUSIC_FMT_VGM;
            M->info.rate = VGM_OUT_RATE;
            M->info.chips = in->chips;
            M->info.len_ms =
                (uint32_t)(((((uint64_t)in->total_samples * 1000u) +
                             VGM_OUT_RATE) -
                            1u) /
                           VGM_OUT_RATE);
            if (frames)
                *frames = in->total_samples;
            if (rate)
                *rate = VGM_OUT_RATE;
        }
    }
    if (e) {
        pcm_close_locked();
        (void)mb_mutex_unlock((&lock));
        return fail(e);
    }
    printf("[music] %s: rendering as PCM for a program\n", path);
    (void)mb_mutex_unlock((&lock));
    return 0;
}
// 次の frames フレーム（左右の 16 ビット）。作った数を返す（0 = 終わり、負 = 開いていない）
int music_pcm_read(int16_t *stereo, unsigned frames) {
    if (((!PCMS.on) || (!stereo)))
        return -1;
    return (int)music_pcm_render(stereo, frames);
}
unsigned music_pcm_render(int16_t *stereo, unsigned frames) {
    return vgm_render(stereo, frames);
}
void music_pcm_close(void) {
    mb_mutex_lock_always((&lock));
    pcm_close_locked();
    (void)mb_mutex_unlock((&lock));
}
