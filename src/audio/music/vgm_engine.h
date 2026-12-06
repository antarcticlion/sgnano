// VGM の再生エンジン（2026-11-07）。ファーム（音楽の口 music.c）・SGX（VGMPLAY.SGX の古い形）・ホストの試し（scripts/host_vgm）で同じもの。
// 鳴らすチップ: YM2203（1 つか 2 つ）・YM2151 / YM2149 / AY-3-8910 / YM2612 / YM2610(B) / YM2608 / YM3526 / YM3812 / YMF262（ymfm）・
// SN76489 / NES APU / MSM5205 / OKIM6258 / SegaPCM / C140 / FDS / HuC6280 / K051649 / OKIM6295 / K054539 / C352（自前）。
// ほかのチップの命令は読み飛ばす。
// 出力は 44.1kHz（VGM の時間の単位）のステレオ 16 ビット。曲の中身は呼び手が持ち、閉じるまで消さない（gzip ならエンジンが展開して持つ）。
// 置き場は vgm_set_mem のつなぎ口から取る（ファームは PSRAM、SGX はそのヒープ、ホストは malloc）。1 度に 1 曲
#ifndef VGM_ENGINE_H
#define VGM_ENGINE_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VGM_OUT_RATE 44100u

enum { // vgm_info_t の chips
    VGM_CHIP_YM2203 = ((1u << 0)),
    VGM_CHIP_YM2203x2 = ((1u << 1)),
    VGM_CHIP_YM2151 = ((1u << 2)),
    VGM_CHIP_YM2149 = ((1u << 3)),
    VGM_CHIP_OKIM6258 = ((1u << 4)),
    VGM_CHIP_SEGAPCM = ((1u << 5)),
    VGM_CHIP_SN76489 = ((1u << 6)),
    VGM_CHIP_YM2612 = ((1u << 7)),
    VGM_CHIP_NES_APU = ((1u << 8)),
    VGM_CHIP_AY8910 = ((1u << 9)),
    VGM_CHIP_YM2610 = ((1u << 10)),
    VGM_CHIP_YM2610B = ((1u << 11)),
    VGM_CHIP_MSM5205 = ((1u << 12)),
    VGM_CHIP_AY8910x2 =
        ((1u << 13)), // 2 台目（表示用。チップのビットは 1 台目と同じ扱い）
    VGM_CHIP_YM2149x2 = ((1u << 14)),
    VGM_CHIP_SN76489x2 = ((1u << 15)),
    VGM_CHIP_YM2608 = ((1u << 16)),
    VGM_CHIP_YM3812 = ((1u << 17)),   // OPL2
    VGM_CHIP_YM3526 = ((1u << 18)),   // OPL
    VGM_CHIP_YMF262 = ((1u << 19)),   // OPL3
    VGM_CHIP_C140 = ((1u << 20)),     // Namco C140（PCM）
    VGM_CHIP_FDS = ((1u << 21)),      // ファミコンの FDS（波形 1 声）
    VGM_CHIP_HUC6280 = ((1u << 22)),  // PC エンジンの HuC6280（波形 6 声）
    VGM_CHIP_K051649 = ((1u << 23)),  // コナミ SCC（波形 5 声）
    VGM_CHIP_OKIM6295 = ((1u << 24)), // OKI M6295（ADPCM 4 声）
    VGM_CHIP_K054539 = ((1u << 25)),  // コナミ K054539（PCM 8 声）
    VGM_CHIP_C352 = ((1u << 26)),     // Namco C352（PCM 32 声）
    VGM_CHIP_YM2612x2 =
        ((1u << 27)), // YM2612 / YM3438 の 2 台目（2026-11-13、セガ System 18）
    VGM_CHIP_RF5C68 = ((1u << 28)),  // RF5C68（PCM 8 声。System 18・FM TOWNS）
    VGM_CHIP_RF5C164 = ((1u << 29)), // RF5C164（PCM 8 声。メガ CD）
};

typedef struct {
    uint32_t version; // 0x171 = 1.71
    uint32_t total_samples,
        loop_samples; // 44.1kHz の標本（ループの無い曲は loop_samples = 0）
    uint32_t chips;   // VGM_CHIP_*
    uint32_t
        unsupported; // 鳴らさないチップを頭に見つけた（印は VGM の頭のクロックの位置の番号のビット）
    char track[96], track_jp[96], game[96], game_jp[96], system[96],
        author[96]; // GD3（UTF-8）
} vgm_info_t;

typedef struct {
    void *(*alloc)(
        uint32_t bytes); // 4 バイト以上に整列した置き場（中身は消さなくてよい）
    void (*free)(void *p);
    void *(*alloc_fast)(
        uint32_t
            bytes); // よく触るチップの状態（YM2203・YM2151）の置き場（SRAM など）。NULL か取れなければ alloc
    void (*free_fast)(void *p);
} vgm_mem_t;

// チップごとの出力（2026-11-07、ユーザー指示: 2 チップなら 2 ボイス、チップごとに PT8211 のポートを分ける）。最大 4、5 チップ目からは 4 つ目へまとめる
#define VGM_MAX_OUT 4u

void vgm_set_mem(const vgm_mem_t *m);

// 曲を開く（gzip の .vgz も）。NULL = できた、ほかは理由
const char *vgm_open(const uint8_t *data, uint32_t len);
// 書き出し（WAV・MP3）用（2026-11-16、積み残し #82）: VGM を丸ごと持たずに、read で要る所だけを 4KB のページで引く。
// cache_bytes はページのキャッシュの大きさ（16KB の倍数がよい）。曲は展開した .vgm（.vgz は呼び手が先に展開してファイルにする）。
// ページの中身は鳴らす間に要るたびに読むので、read は鳴らすタスクから呼べる口（rbfs のランダム読み出しなど）にする
#define VGM_PAGED_MAX                                                          \
    (256u * 1024u *                                                            \
     1024u) // ページで引く道で受ける曲の大きさ（仮想のポインタの幅）
typedef struct {
    uint32_t len;
    int (*read)(void *user, uint32_t off, uint8_t *dst, uint32_t n);
    void *user;
} vgm_src_t; // read は 0 = 読めた
const char *vgm_open_src(const vgm_src_t *src, uint32_t cache_bytes);
bool vgm_read_error(void); // 書き出しの途中で曲が読めなかった
const vgm_info_t *vgm_info(void);
void vgm_set_loops(unsigned loops); // くり返す回数（既定 2。0 = いつまでも）
void vgm_set_gain(unsigned pct);    // 合算後の出力ゲイン（%、既定 100。0..100）
// frames フレームまで作る。作ったフレーム数を返す（曲が終われば frames より少なく、終わったあとは 0）
unsigned
vgm_render(int16_t *stereo,
           unsigned frames); // 全部を 1 本に混ぜる（4 ポートを作ってから足す）
unsigned vgm_render_mixed(
    int16_t *stereo,
    unsigned frames); // 全部を最初から 1 本に混ぜる（1 I2S 用。2026-11-10）
int16_t *vgm_mixed_sram_buf(
    unsigned *
        cap_frames); // vgm_render_mixed 専用の SRAM 出力受け場（V->w の空き枠を再利用、2026-11-24）
unsigned vgm_outputs(
    uint32_t chip_of_out
        [VGM_MAX_OUT]); // 出力の数と、それぞれのチップ（VGM_CHIP_* の 1 つ、まとめた 4 つ目は複数）
unsigned vgm_render_multi(
    int16_t *const out[],
    unsigned
        frames); // 出力ごとに作る（out[k] は frames x 2）。戻りは vgm_render と同じ
uint64_t vgm_played(void);
uint32_t vgm_data_pos(
    uint32_t *
        len); // 読んでいる命令の位置（len に全体の長さ）。切り分け用                  // 作り終えた標本の数
unsigned vgm_loops_done(void);
bool vgm_ended(void);
void vgm_close(void);

#ifdef __cplusplus
}
#endif
#endif
