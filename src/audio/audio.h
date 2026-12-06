// sgnano ウェーブテーブル音源（PT8211 x 最大6個）
//
// 1チップ = 1ボイス。各ボイスは PIO の1 SM と DMA 1チャネルを使い、32サンプル(ステレオ 128バイト)の
// 波形テーブルを DMA のリングで無限に繰り返し PT8211 へ送る。CPU は再生中にサンプルを作らない。
//   音程 : PIO の分周でサンプルレートを変えて決める（1周期 = 32サンプル → サンプルレート = 32 x 周波数）
//   音量 : 波形テーブルの内容を書き換えて変える（audio_set_wave_gain）
// ピン（2026-10-03 の基板）: ボイス0..3 は GP18〜29（DIN=GP(18+3k), BCK=+1, WS=+2）、PIO1。
//   ボイス4..5 は GP33〜38（DIN=GP(33+3(k-4))）、PIO2（GPIOBASE=16）。
//   GP30/31 は VGA の DDC（I2C）、GP32 は VGA の 5V 給電、GP40〜43 は ADC に回ったので連番ではない。
#ifndef SGNANO_AUDIO_AUDIO_H
#define SGNANO_AUDIO_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#define AUDIO_MAX_VOICES 6u // 基板の PT8211 の数（2026-10-03 に8から6へ）
#define AUDIO_WAVE_SAMPLES 32u
#define AUDIO_PIN_BASE 18u      // ボイス0..3
#define AUDIO_PIN_BASE_HIGH 33u // ボイス4..5
#define AUDIO_PINS_PER_VOICE 3u

// PT8211 に与えるサンプルレートの上限（Hz）。これを超える周波数は丸める。PT8211 のデータシートで要確認
#ifndef AUDIO_FS_MAX_HZ
#define AUDIO_FS_MAX_HZ 96000u
#endif

// 標準の波形テーブル（32サンプル、振幅 ±30000）
extern const int16_t audio_wave_sine[AUDIO_WAVE_SAMPLES];
extern const int16_t audio_wave_triangle[AUDIO_WAVE_SAMPLES];
extern const int16_t audio_wave_saw[AUDIO_WAVE_SAMPLES];
extern const int16_t audio_wave_square[AUDIO_WAVE_SAMPLES];
extern const int16_t audio_wave_pulse25[AUDIO_WAVE_SAMPLES];
extern const int16_t audio_wave_organ[AUDIO_WAVE_SAMPLES];
// ノイズ（2026-10-29）: audio_init() で RNG（get_rand_32）から作る 32 サンプルの白色ノイズ。
// 音程は WT と同じ（audio_set_freq）、音量・EG も sndmgr が同じように扱う。
extern int16_t audio_wave_noise[AUDIO_WAVE_SAMPLES];

// 標準波形の番号（audio_set_voice の wave_idx に使う。並び順は上の宣言と一致）
enum {
    AUDIO_WAVE_SINE,
    AUDIO_WAVE_TRIANGLE,
    AUDIO_WAVE_SAW,
    AUDIO_WAVE_SQUARE,
    AUDIO_WAVE_PULSE25,
    AUDIO_WAVE_ORGAN,
    AUDIO_WAVE_NOISE, // 2026-10-29: RNG のノイズ（4チャンネル目のドラム用）
    AUDIO_WAVE_COUNT
};

// 音量の段階数。0=無音、AUDIO_GAIN_STEPS-1=フルスケール。1段あたり約-1.4dB（対数的な間隔）。
// 起動時に各段のゲインだけ計算し、audio_set_voice() が波形に掛けて 32 標本を作る
// （1 周期のクロスフェードで切り替えるので、段差は「チリチリ」になりにくい）。
#define AUDIO_GAIN_STEPS 32u

// clk_sys 設定後に呼ぶ。voices 個（1..8）のボイスを初期化して開始する（初期は無音）
void audio_init(unsigned voices);

// ---- ストリーミング再生（CD などの連続した PCM を流す） ----
//
// 既存の「リング + 無限転送」をそのまま使い、**リングを大きくして
// DMA の読み出し位置より先を埋め続ける**。DMA は止めない。
//
// 1フレーム = 32bit（左16bit + 右16bit）。CD の生データと同じ並び。
// 【重要・2026-09-27】この値は **DMA のリングの整列要求**（フレーム数 x 4 バイト）を決める。
// 2048（8KB）にしていたとき、`.data` が数バイト増えるだけで **8KB 近い詰め物**が入り、
// SRAM の残りが突然 5KB 足りなくなった（リンカが `.bss` の先頭でこの整列に合わせるため）。
// 1024（4KB）へ下げて詰め物を減らしたが、2026-11-08 に 48kHz の MP3 で 1 回のデコードが最大 21ms かかり、
// 21.3ms のリングでは足りなくなったので 2048（8KB = 44.1kHz で約46ms、48kHz で約42.7ms）へ戻した。
#define AUDIO_STREAM_FRAMES                                                    \
    2048u // 2のべき乗であること（8KB = 44.1kHz で約46ms）

// ストリーミングを始める。voice はどれか1つを占有する
bool audio_stream_start(
    unsigned voice,
    unsigned sample_rate_hz); // false = 環（8KB）が取れない（2026-11-13）
void audio_stream_stop(void);
bool audio_stream_active(void);

// 複数ストリーム（2026-11-07、SGX ABI 4.2）。voice ごとに独立したリングを持つ。
// start_voice はほかのボイスに触らない。stop_voice はそのボイスだけを波形リングへ戻す。
void audio_stream_start_voice(unsigned voice, unsigned sample_rate_hz);
void audio_stream_stop_voice(unsigned voice);
bool audio_stream_active_voice(unsigned voice);
unsigned audio_stream_space_voice(unsigned voice);
unsigned audio_stream_write_voice(unsigned voice, const int16_t *pcm,
                                  unsigned frames);
unsigned audio_stream_underruns_voice(unsigned voice);
unsigned audio_stream_consumed_voice(unsigned voice);
void audio_stream_poll_voice(unsigned voice);
// いま書き込めるフレーム数（DMA の読み出し位置を追い越さない範囲）
unsigned audio_stream_space(void);
// PCM を書き込む。戻り値は実際に書けたフレーム数。
// `pcm` は「左, 右」が交互に並ぶ 16bit 符号付き（CD の生データそのまま）
unsigned audio_stream_write(const int16_t *pcm, unsigned frames);
// 途切れた回数（書き込みが間に合わず、DMA が古いデータを鳴らした回数）
extern volatile uint32_t audio_stream_underruns;
extern volatile uint32_t audio_fifo_stalls
    [AUDIO_MAX_VOICES]; // PIO の TX FIFO が空で止まった回数（切り分け用）
extern volatile uint32_t
    audio_switch_timeouts; // DMA の停止待ちが上限に達した回数（切り分け用）
extern volatile uint32_t
    audio_abort_us_max; // DMA の停止待ちの最大時間（µs、切り分け用）
extern volatile uint32_t audio_switch_retries,
    audio_switch_skipped; // 切り替えのやり直し / 見送り（2026-11-07）
void audio_poll_fifo(void);
// 実際に DAC へ送り出したフレーム数の累計（audio_stream_poll() で更新する）
extern volatile uint32_t audio_stream_consumed;
void audio_stream_poll(void);
unsigned audio_voice_count(void);

// ボイス v の波形を設定する。left / right は 32サンプル（int16）
void audio_set_wave(unsigned v, const int16_t *left, const int16_t *right);
// モノラル波形に gain_q15（32768 = 1.0）を掛けて左右同じに設定する（音量・エンベロープ用）。
// 任意波形用。標準波形の再生には audio_set_voice() を使うこと
// （どちらもバッファに作るが、こちらは元の波形をコピーするぶん少し高い）。
void audio_set_wave_gain(unsigned v, const int16_t *wave, int32_t gain_q15);

// 標準波形(AUDIO_WAVE_*)と量子化した音量段階(0..AUDIO_GAIN_STEPS-1)を指定する。
// 波形と音量段から 32 標本を作り、再生位置（位相）を保ったまま 1 周期かけてクロスフェードする。
// 音色・音量の切り替えに使う通常の入り口はこちら。
void audio_set_voice(unsigned v, unsigned wave_idx, unsigned gain_step);
// Q8 音量段（1.4dB 単位、負が小さい）を Q15 ゲインへ。段の間は線形補間する（2026-11-04）。
int32_t audio_gain_q15(int32_t q8);
// 音量段を Q15 ゲインで直接指定する（シーケンサーの補間用）。0..32768。
bool audio_set_voice_gain(unsigned v, unsigned wave_idx, int32_t gain_q15);
// 同じだが、左右のゲインを別々に掛ける（パン。2026-10-30）。gl / gr は Q15（32768 = そのまま）。
// 中央（両方 32768）なら audio_set_voice() を使うこと（左右の掛け直しが不要）。
void audio_set_voice_lr(unsigned v, unsigned wave_idx, unsigned gain_step,
                        int16_t gl_q15, int16_t gr_q15);
bool audio_set_voice_lr_gain(unsigned v, unsigned wave_idx, int32_t gain_q15,
                             int16_t gl_q15, int16_t gr_q15);
// PCM（2026-10-30）: 符号付き 8 ビットの標本を 32 個まで持つ（AUDIO_WAVE_SAMPLES に合わせる）。
// audio_set_pcm_voice() が、いまの音量段とパンで 32 サンプルのバッファを作り直す（音程は audio_set_freq() がそのまま使える）。
#define AUDIO_PCM_SAMPLES AUDIO_WAVE_SAMPLES
void audio_set_pcm_data(unsigned v, const int8_t *data, unsigned n);
void audio_set_pcm_voice(unsigned v, unsigned gain_step, int16_t gl_q15,
                         int16_t gr_q15);
bool audio_set_pcm_voice_gain(unsigned v, int32_t gain_q15, int16_t gl_q15,
                              int16_t gr_q15);

// 診断用: ボイス v の切り替え(voice_rewrite)ごとに、計算したアドレス・レジスタ値を出力する。-1で無効。
void audio_debug_switch(int v);

// ボイス v の音程を Hz で設定する（サンプルレート = 32 x hz を PIO の分周で作る）。実際の周波数を返す。
float audio_set_freq(unsigned v, float hz);

// 診断用: サンプルレートと音程を独立に指定して正弦波を鳴らす（2チャンネルDMAの固定アドレス再トリガ、
// 32サンプル固定の通常再生とは別経路。N=round(sample_rate_hz/tone_hz) サンプル、2..256に制限）。
// 通常のウェーブテーブル再生（audio_set_wave 等）とは排他。audio_stop_test_tone() で通常再生に戻せる。
void audio_test_tone(unsigned v, uint32_t sample_rate_hz, float tone_hz);
void audio_stop_test_tone(unsigned v);

// 診断用: 全ボイスの PIO を停止し、DIN/BCK/WS を GPIO 出力の Low に固定する（無音であるはずの状態）。
// この状態でも音が聞こえる場合、原因は生成しているデータではなく配線・電源・DAC側にある。
void audio_mute_all(bool mute);
// true の間は、ストリームの開始・消音のログを出さない（FB を表示したままの再生で、UART の約 1ms の待ちが表示と取り合うため）
extern bool audio_log_quiet;

// フォーマット: PT8211_FORMAT_LSJ が既定（LSB詰め＝WS遷移の直前にLSBが来る、遅延なし）。
// PT8211 のようなシフトレジスタ型DAC（WS遷移の時点で直前16ビットを確定する）には LSJ が正しい。
// PT8211_FORMAT_I2S は標準I2S（1BCK遅延）で、真のI2Sレシーバ向け。比較用に残している。
// 2026-09-23: PIOの出力ビット列をシミュレートして検証した結果、シフトレジスタ型DACでは
//   LSJ   → 意図した値と完全一致（THD 0.001%）
//   I2S   → 1ビットずれた値になり、第2高調波が基本波より +10dB 大きくなる（THD 458%）
// となり、既定を I2S から LSJ へ戻した（scripts/sim_pt8211.py で再現できる）。
#define PT8211_FORMAT_I2S 0
#define PT8211_FORMAT_LSJ 1
#define PT8211_FORMAT_DEFAULT                                                  \
    PT8211_FORMAT_LSJ // 既定。ここ1か所で切り替えられる
void audio_set_format(unsigned v, int format);

// 試験用: データの解釈を切り替える（PT8211 の符号・ビット解釈の切り分け用）。設定後に波形を書き直すこと。
//   invert   = 符号を反転する
//   flip_msb = 最上位ビットを反転する（2の補数 <-> オフセットバイナリ）
void audio_set_data_mode(int invert, int flip_msb);

// 自己診断: ボイス v の出力ピン(DIN/BCK/WS)を PIO でサンプリングし、BCK/WS の周波数と、
// 復元した16bit値・波形テーブルとの一致を出力する（PT8211 とは無関係に、出力側が正しいかを確認できる）。
// ボイス数が4以下のときだけ使える（PIO2 の SM を使うため）。
void audio_capture_test(unsigned v);
void audio_capture_frames(
    unsigned v, unsigned div,
    unsigned
        words); // 長い取り込みで全フレームを照らし合わせる（診断、2026-11-07）

// 起動ログ用
void audio_print_info(void);

#endif
