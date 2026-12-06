// シーケンサー（2026-10-18、SPEC_sound.md）。core1 の独立したタスク（M33BEATOS、優先度 4）で、曲データ（SMF のフォーマット 0・1、
// SGT のバージョン 1・2）を時刻に合わせて読み、発音マネージャ（sndmgr.h）へノートなどを送る。BGM 1 本と効果音のフレーズ 2 本を同時に進める。
//
// - BGM は 16 の MIDI チャンネルを、空いているポートへ割り当てる（同じチャンネルが前に使ったポートを優先、無ければいちばん古い音を止めて使う）。
//   SGT は 4 トラックを 4 ポートへ直接割り当てる（SGT の BGM 中は効果音を受けない）
//   効果音のフレーズは指定のポートを占有する（BGM はそのポートを使わない。終わったら返す）。snd_reserve でポートを BGM から外しておける
// - 音色は SMF では GM（プログラムチェンジ）を、こちらの波形と ADSR に置き換える（gm_patch の表）。チャンネル 10（ドラム）は鳴らさない（ノイズの波形が無い）
//   SGT ではトラッカーの音色 0〜8（WT 8 種類 + NOISE）をそのまま使う
// - 扱うもの: ノートオン・オフ、CC7 ボリューム・CC11 エクスプレッション・CC64 サステイン・CC121 リセット・CC120/123 全部止める、
//   RPN 0（ピッチベンドの幅）、ピッチベンド、プログラムチェンジ、テンポ。CC10 パンは覚えるだけ（いまは左右に同じ音を出す）
//   SGT では A/C/D/F/H/P/Q の効果も扱う
// - 曲データは呼び手が渡したものを PSRAM に写して持つ（Ruby の GC と関係なく）。写す・返すのはアプリのタスク（呼び手）だけ
#ifndef SGNANO_AUDIO_SNDSEQ_H
#define SGNANO_AUDIO_SNDSEQ_H

#include <stdbool.h>
#include <stdint.h>

#define SEQ_TRK_MAX 16u
#define SEQ_SGT_PATTERNS 64u       // SGT のパターン番号 0..63
#define SEQ_SFX 2u                 // 効果音のフレーズの数
#define SEQ_PLAYERS (1u + SEQ_SFX) // 0 = BGM

// ---- タスクの口（core1 のアプリのタスクから） ----
void sndseq_task_init(void); // core1 で mb_start の前に（タスクを作る）
bool sndseq_play(
    const uint8_t *data, uint32_t len, bool loop,
    const char **why);         // BGM を替えて始める（SMF 0・1 / SGT v1・v2）
void sndseq_stop(void);        // BGM を止める
bool sndseq_pause(bool pause); // BGM の一時停止・再開（鳴っている音はリリース）
bool sndseq_sfx(const uint8_t *data, uint32_t len, unsigned voice,
                const char **why); // 効果音のフレーズ（SMF のみ。voice を占有）
void sndseq_sfx_stop(unsigned voice);
bool sndseq_playing(void); // BGM が進んでいる
bool sndseq_paused(void);
bool sndseq_sfx_playing(unsigned voice);
uint32_t sndseq_position_ms(void); // BGM の頭からの時間
uint32_t sndseq_length_ms(
    void); // BGM の長さ（テンポの変化も入れて。読み込んだときに数える）
void sndseq_tempo(unsigned percent);          // 速さ（100 = そのまま、25..400）
void sndseq_reserve(unsigned voice, bool on); // ポートを BGM に使わせない
void sndseq_end_all(void); // Ruby の終わり: 全部止めて曲データを返す
// 外部 MIDI（2026-11-11）: BGM（SMF）のチャンネルイベントを MIDI OUT へも送る。
// on を切るときは全チャンネルへ All Notes Off を送る。src 0..15 -> dst 0..15（-1 = 送らない）。
void sndseq_midi_out(bool on);
bool sndseq_midi_out_enabled(void);
void sndseq_midi_channel(unsigned src, int dst);

// ---- 中身（ホストの試しからも使う）----
typedef struct {
    uint32_t pos, end, next_tick;
    uint8_t run;
    bool done;
} seq_trk_t;

// SGT（SGNO TRACKER の曲）の目次。曲データそのものは p->d に置いたまま読む
typedef struct {
    uint8_t version, bpm, speed;
    uint8_t order_len, pattern_count;
    uint16_t order_off;
    uint32_t pat_off[SEQ_SGT_PATTERNS];
    bool pat_used[SEQ_SGT_PATTERNS];
} seq_sgt_t;

// SGT の再生位置（4 トラック。ポートは始めに割り当てる）
typedef struct {
    uint8_t order_pos, row, tick, speed, bpm;
    int8_t port[4], note[4];
    uint8_t inst[4], vol[4], fx[4], prm[4];
    int16_t bend[4], cut[4];
    uint64_t next_us;
} seq_sgt_play_t;

typedef struct {
    const uint8_t *d;
    uint32_t len;
    uint16_t div;
    uint8_t ntrk;
    uint16_t
        ch_used; // SMF で使う MIDI チャンネル（ビット 0..15。4 声機の固定割当に使う）
    seq_trk_t t[SEQ_TRK_MAX];
    uint32_t tempo; // µs / 四分音符
    uint64_t base_us;
    uint32_t
        base_tick; // いまのテンポが始まった時刻（曲の頭から、テンポの倍率を掛ける前）と tick
    uint32_t tick; // 最後に処理した tick
    uint64_t
        start_us; // 曲の頭の時刻（mb_now_us の値。一時停止・テンポの変更で付け替える）
    uint64_t pause_us;
    uint16_t pct; // テンポの倍率（%）
    int8_t voice; // 効果音: 占有するポート（BGM は -1）
    bool active, loop, paused;
    bool is_sgt; // SGT（SMF ではない）
    seq_sgt_t sgt;
    seq_sgt_play_t sp;
} seq_player_t;

bool seq_parse(seq_player_t *p, const uint8_t *d, uint32_t len,
               const char **why); // 頭を確かめてトラックを並べる
void seq_rewind(seq_player_t *p, uint64_t now_us);
void seq_begin(
    unsigned pi, seq_player_t *p,
    uint64_t
        now_us); // parse のあと: 頭を覚えて始める（voice と loop を先に決めておく）
uint64_t seq_advance(
    unsigned pi, seq_player_t *p,
    uint64_t
        now_us); // now までの出来事を出す。次の出来事の時刻（無ければ UINT64_MAX）
uint32_t seq_measure_ms(const uint8_t *d,
                        uint32_t len); // 曲の長さ（テンポの変化を入れて）
void seq_engine_reset(void);
void seq_player_stop(unsigned pi,
                     seq_player_t *p); // その曲の音を止め、ポートを返す
void seq_set_reserved(unsigned voice, bool on);

// GM の音色の置き換え（波形・ADSR）
typedef struct {
    uint8_t wave, a, d, s, r;
} seq_patch_t;
extern const seq_patch_t seq_gm_patch[128];
seq_patch_t seq_patch_of(
    unsigned prog); // 表に個別の手直しを重ねたもの（Sound.program もこれ）

#endif
