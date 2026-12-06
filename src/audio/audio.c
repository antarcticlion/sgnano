// PT8211 ウェーブテーブル音源の本体（audio/audio.h）。
// 1 ボイス = PIO の 1 SM + DMA 1 チャネル。再生中に CPU でサンプルを作らず、
// 32 サンプルの波形テーブルを DMA のリングで繰り返し PT8211 へ送る。
// 音程は PIO の分周、音量は波形テーブルの書き換えで変える。
// 発音の管理は sndmgr.c、SMF/SGT の再生は sndseq.c。関連: docs/notes/audio.md。
#include "audio/audio.h"
#include "audio/audio_internal.h"
#include "board/board.h"
#include "mem/vmem.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/rand.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/sync.h"
#include <math.h>
#include "pt8211.pio.h"

// ---- 標準波形（32サンプル、振幅 ±30000）----
const int16_t audio_wave_sine[AUDIO_WAVE_SAMPLES] = {
    0,      5853,   11481,  16667,  21213,  24944,  27716,  29424,
    30000,  29424,  27716,  24944,  21213,  16667,  11481,  5853,
    0,      -5853,  -11481, -16667, -21213, -24944, -27716, -29424,
    -30000, -29424, -27716, -24944, -21213, -16667, -11481, -5853,
};

const int16_t audio_wave_triangle[AUDIO_WAVE_SAMPLES] = {
    -30000, -26250, -22500, -18750, -15000, -11250, -7500,  -3750,
    0,      3750,   7500,   11250,  15000,  18750,  22500,  26250,
    30000,  26250,  22500,  18750,  15000,  11250,  7500,   3750,
    0,      -3750,  -7500,  -11250, -15000, -18750, -22500, -26250,
};

const int16_t audio_wave_saw[AUDIO_WAVE_SAMPLES] = {
    -29062, -27188, -25312, -23438, -21562, -19688, -17812, -15938,
    -14062, -12188, -10312, -8438,  -6562,  -4688,  -2812,  -938,
    938,    2812,   4688,   6562,   8438,   10312,  12188,  14062,
    15938,  17812,  19688,  21562,  23438,  25312,  27188,  29062,
};

const int16_t audio_wave_square[AUDIO_WAVE_SAMPLES] = {
    30000,  30000,  30000,  30000,  30000,  30000,  30000,  30000,
    30000,  30000,  30000,  30000,  30000,  30000,  30000,  30000,
    -30000, -30000, -30000, -30000, -30000, -30000, -30000, -30000,
    -30000, -30000, -30000, -30000, -30000, -30000, -30000, -30000,
};

// デューティ25%。振幅は非対称にして平均を0にしてある（+22500 x 8 = -7500 x 24）。
// 平均が0でないと、音量を変えるたびに直流成分も変わり、DCカット(1uF+47k, 約3.4Hz)の
// 充放電による低域の過渡音（ボコッという音）が出るため。ピーク間は他と同じ30000。
const int16_t audio_wave_pulse25[AUDIO_WAVE_SAMPLES] = {
    22500, 22500, 22500, 22500, 22500, 22500, 22500, 22500, -7500, -7500, -7500,
    -7500, -7500, -7500, -7500, -7500, -7500, -7500, -7500, -7500, -7500, -7500,
    -7500, -7500, -7500, -7500, -7500, -7500, -7500, -7500, -7500, -7500,
};

const int16_t audio_wave_organ[AUDIO_WAVE_SAMPLES] = {
    0,      9006,   16581,  21646,  23724,  23009,  20259,  16530,
    12857,  9970,   8137,   7171,   6581,   5808,   4459,   2445,
    0,      -2445,  -4459,  -5808,  -6581,  -7171,  -8137,  -9970,
    -12857, -16530, -20259, -23009, -23724, -21646, -16581, -9006,
};

// RNG（RP2350 の TRNG）で作る白色ノイズ。振幅はほかの波形と同じ ±30000 にそろえる。
int16_t audio_wave_noise[AUDIO_WAVE_SAMPLES];
static void fill_noise_wave(void) {
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++)) {
        const int32_t v =
            (((int32_t)(get_rand_32() & 0xFFFFu) - 32768)); // -32768..32767
        audio_wave_noise[i] = (int16_t)((v * 30000) / 32768);
    }
}

// ---- ボイス ----
// 各ボイスの再生用テーブル。1ワード = 上位16bit が左、下位16bit が右。128バイト境界（DMA のリング用）
// 【2026-10-03】wave_buf / stream_buf は SRAM のアリーナの固定として audio_init() で取る
// （SPEC_vram_alloc.md の P2）。DMA のリングに使うので、リングの大きさに整列させる。
// とくに stream_buf の 4KB 整列は、.bss の先頭に置くと詰め物を生み「4KB の崖」の原因になっていた。
// アリーナの上（SRAM の末尾 = 64KB 境界）から最初に取れば、詰め物は出ない。
// 波形は 32 標本のバッファに作り、DMA はそれを読む。以前の「波形 x 音量段」の
// 28,672 B の事前計算表はやめ、音量段のゲインを掛けて必要な行だけ作る（2026-11-04、
// SRAM をローレゾ面・Python に回すため）。
static uint32_t (
    *wave_buf)[AUDIO_WAVE_SAMPLES]; // [AUDIO_MAX_VOICES]、128B 整列
static uint32_t (*wave_buf2)
    [AUDIO_WAVE_SAMPLES]; // パン/任意波形の裏面（DMA が読んでいる面には書かない）

static const int16_t *const std_waves[AUDIO_WAVE_COUNT] = {
    audio_wave_sine,   audio_wave_triangle, audio_wave_saw,
    audio_wave_square, audio_wave_pulse25,  audio_wave_organ,
    audio_wave_noise,
};
static int16_t wave_sram
    [AUDIO_WAVE_COUNT]
    [AUDIO_WAVE_SAMPLES]; // std_waves の写し（ISR からフラッシュを読まない）

// 今、各ボイスが実際に再生している32サンプルバッファの先頭（診断用の照合に使う）
static const uint32_t *voice_cur_buf[AUDIO_MAX_VOICES];

// PCM モードの標本（符号付き 8 ビット、2026-10-30）と、音量段の Q15 ゲイン（audio_set_pcm_voice 用）
static int8_t pcm_data[AUDIO_MAX_VOICES][AUDIO_PCM_SAMPLES];
static int32_t step_gain_q15[AUDIO_GAIN_STEPS];

// asm（audio_poll.S）から見える名前。C の静的変数のままだと別の .o から引けない。
unsigned audio_voice_count_value;
static uint dma_ch[AUDIO_MAX_VOICES];
static uint pio_off[2][2]; // [pio][format]（I2S/LSJ 両方をロードしておく）
static int voice_format[AUDIO_MAX_VOICES];

static void precompute_tables(
    void); // 前方宣言（定義は下。invert/flip_msb が変わったら再計算するため）

// テスト用アプリのキーと起動のときにしか動かない関数はフラッシュに置く（FB を表示しない場面だけ。2026-10-09、
// SRAM が足りずテスト用アプリのローレゾ面が開けなくなったため）
#define FLASH_COLD __attribute__((section(".text.flashcold.audio"), noinline))

static inline uint voice_din(unsigned v) {
    return (((v < 4)
                 ? (AUDIO_PIN_BASE + (AUDIO_PINS_PER_VOICE * v))
                 : (AUDIO_PIN_BASE_HIGH + (AUDIO_PINS_PER_VOICE * (v - 4)))));
}

static int mode_invert, mode_flip_msb;

static inline uint16_t encode_sample(int16_t s) {
    int32_t v = ((mode_invert ? (-(int32_t)s) : (int32_t)s));
    if ((v > 32767))
        v = 32767;
    if ((v < -32768))
        v = -32768;
    uint16_t u = (uint16_t)(int16_t)v;
    return ((mode_flip_msb ? (uint16_t)(u ^ 0x8000u) : u));
}

static inline uint32_t pack_frame(int16_t l, int16_t r) {
    return ((((uint32_t)encode_sample(l) << 16) | encode_sample(r)));
}

// ステートマシンを初期化し直す（止めたまま返す）。プログラムの先頭から、FIFO を空にして、数え（X）を入れ直す。
// クロック分周は保つ。
// 【2026-10-04、積み残し 5d】止めたステートマシンに `set x, 14` だけを実行して再開すると、フレームの途中で
// 数えを書き換えることになり、WS とデータの並びがずれる（試験音を止めたあとの自己診断が NG になっていた）。
// 途中から再開するときは必ずこれを通す。
static void voice_sm_reinit(unsigned v) {
    PIO pio = voice_pio(v);
    const uint sm = voice_sm(v);
    const int format = voice_format[v];
    const uint off = pio_off[((v < 4) ? 0 : 1)][format];
    io_rw_32 saved_div = pio->sm[sm].clkdiv;
    pio_sm_set_enabled(pio, sm, false);
    pio_sm_config c = (((format == PT8211_FORMAT_I2S)
                            ? pt8211_program_get_config_ex(off, voice_din(v),
                                                           (voice_din(v) + 1))
                            : pt8211_lsj_program_get_config_ex(
                                  off, voice_din(v), (voice_din(v) + 1))));
    sm_config_set_fifo_join(
        (&c), PIO_FIFO_JOIN_TX);     // TX FIFO を 4 -> 8 段に（音声の枯渇対策）
    pio_sm_init(pio, sm, off, (&c)); // 先頭から・FIFO も空にする
    pio->sm[sm].clkdiv = saved_div;
    pio_sm_exec(pio, sm, pio_encode_set(pio_x, 14));
}

void audio_set_format(unsigned v, int format) {
    if ((v >= audio_voice_count_value))
        return;
    if (((format != PT8211_FORMAT_I2S) && (format != PT8211_FORMAT_LSJ)))
        return;
    if ((voice_format[v] == format))
        return; // 変更がなければ何もしない（不要なSM再初期化を避ける）
    voice_format[v] = format;
    // クロック分周は維持したまま、プログラムだけ切り替える（音の途切れは1フレーム未満）
    voice_sm_reinit(v);
    pio_sm_set_enabled(voice_pio(v), voice_sm(v), true);
}

void audio_set_data_mode(int invert, int flip_msb) {
    if (((mode_invert == invert) && (mode_flip_msb == flip_msb)))
        return; // 変更なしなら何もしない
    mode_invert = invert;
    mode_flip_msb = flip_msb;
    if (audio_voice_count_value)
        precompute_tables(); // 標準波形テーブル(audio_set_voice用)は値を焼き込んでいるので作り直す
}

unsigned audio_voice_count(void) {
    return audio_voice_count_value;
}

// ---- ストリーミング再生 ----
//
// 【設計】既存の「リング + 無限転送」をそのまま使う。DMA は止めず、
// **読み出し位置より先を CPU が埋め続ける**。リングは2のべき乗の大きさで、
// DMA の `ring` 機能が自動で巻き戻すので、書き込み側も同じ幅で巻き戻せばよい。
//
// 【重要】書き込み位置が読み出し位置を**追い越してはいけない**。追い越すと
// まだ鳴らしていないデータを上書きしてしまう。`audio_stream_space()` で
// 空きを確認してから書く。
#define AUDIO_STREAM_MASK (AUDIO_STREAM_FRAMES - 1u)

static void voice_switch_precomp(unsigned v, unsigned wave_idx,
                                 unsigned gain_step);

typedef struct {
    bool active;
    uint32_t *buf;      // [AUDIO_STREAM_FRAMES]、8KB 整列
    unsigned write;     // 次に書くフレーム番号
    unsigned last_r;    // 前回の DMA 読み出し位置
    uint32_t written;   // 書いたフレーム数の累計
    bool primed;        // 最初の書き込みを済ませた
    uint32_t consumed;  // DMA が読んだフレーム数の累計
    uint32_t underruns; // 追い越された回数
} audio_stream_state_t;

static audio_stream_state_t stream_state[AUDIO_MAX_VOICES];
static uint32_t *stream_mem;
static unsigned legacy_stream_voice = 0xFFu;
volatile uint32_t audio_stream_underruns;
volatile uint32_t audio_stream_consumed;
volatile uint32_t audio_fifo_stalls
    [AUDIO_MAX_VOICES]; // 切り分け用: PIO の TX FIFO が空で止まった回数

// audio_poll_fifo は audio_poll.c（C 版）と audio_poll.S（asm 版）に分けた（2026-11-19、fix/audioasm）。

volatile uint32_t
    audio_switch_timeouts; // 停止待ちが上限に達した回数（切り分け用）
volatile uint32_t audio_abort_us_max; // 停止待ちの最大時間（µs、切り分け用）
// 切り替えの確かめ（2026-11-07）: 窓の中で DMA が動いてやり直した回数 / やり直しても切り替えられず、その tick は見送った回数
volatile uint32_t audio_switch_retries, audio_switch_skipped;

// DMA を止める（ストリームの開始・停止など、めったに通らない道だけ）。
// 波形の切り替えは voice_rewrite() が DMA を止めずに読み出し先だけ差し替える。
static void __not_in_flash_func(audio_dma_abort)(uint ch) {
    const uint32_t t0 = time_us_32();
    dma_hw->abort = ((1u << ch));
    for (uint32_t guard = 1000000;
         ((dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS) && guard);
         (guard--))
        tight_loop_contents();
    if ((dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS))
        audio_switch_timeouts++;
    const uint32_t us = ((time_us_32() - t0));
    if ((us > audio_abort_us_max))
        audio_abort_us_max = us;
}

// DMA がいま読んでいるフレーム番号
static unsigned stream_read_pos(unsigned v) {
    const uint ch = dma_ch[v];
    const uint32_t addr = dma_hw->ch[ch].read_addr;
    return (((unsigned)((addr - (uint32_t)stream_state[v].buf) / 4u) &
             AUDIO_STREAM_MASK));
}

// 旧 API（1 本だけ）の global を、そのストリームの値に合わせる
static void stream_sync_legacy(unsigned v) {
    if ((v == legacy_stream_voice)) {
        audio_stream_underruns = stream_state[v].underruns;
        audio_stream_consumed = stream_state[v].consumed;
    }
}

void audio_stream_poll_voice(unsigned v) {
    if (((v >= audio_voice_count_value) || (!stream_state[v].active)))
        return;
    audio_stream_state_t *s = (&stream_state[v]);
    const unsigned r = stream_read_pos(v);
    s->consumed += (((r - s->last_r) & AUDIO_STREAM_MASK));
    s->last_r = r;
    stream_sync_legacy(v);
}

void audio_stream_poll(void) {
    if ((legacy_stream_voice != 0xFFu))
        audio_stream_poll_voice(legacy_stream_voice);
}

bool audio_stream_active(void) {
    return (((legacy_stream_voice != 0xFFu) &&
             stream_state[legacy_stream_voice].active));
}

bool audio_stream_active_voice(unsigned v) {
    return (((v < audio_voice_count_value) && stream_state[v].active));
}

unsigned audio_stream_underruns_voice(unsigned v) {
    return (((v < audio_voice_count_value) ? stream_state[v].underruns : 0));
}

unsigned audio_stream_consumed_voice(unsigned v) {
    return (((v < audio_voice_count_value) ? stream_state[v].consumed : 0));
}

// 【2026-10-04】DMA が書いた分を追い越していないか（鳴らした累計 >= 書いた累計）を見る。
// 追い越されていたら数え、書く位置を読み出し位置の直後に合わせ直す（新しいデータがすぐ鳴る）。
static void stream_check_lap(unsigned v) {
    audio_stream_state_t *s = (&stream_state[v]);
    audio_stream_poll_voice(v);
    if ((s->primed && ((int32_t)(s->consumed - s->written) < 0)))
        return; // まだ鳴らしていない分がある
    if (s->primed)
        s->underruns++;
    s->primed = true;
    s->write = (((stream_read_pos(v) + 1u) & AUDIO_STREAM_MASK));
    s->written = ((s->consumed + 1u));
    stream_sync_legacy(v);
}

unsigned audio_stream_space_voice(unsigned v) {
    if (((v >= audio_voice_count_value) || (!stream_state[v].active)))
        return 0;
    stream_check_lap(v);
    const unsigned r = stream_read_pos(v);
    // 読み出し位置の1フレーム手前まで埋められる
    return ((((r - stream_state[v].write) - 1u) & AUDIO_STREAM_MASK));
}

unsigned audio_stream_space(void) {
    if ((legacy_stream_voice == 0xFFu))
        return 0;
    return audio_stream_space_voice(legacy_stream_voice);
}

unsigned audio_stream_write_voice(unsigned v, const int16_t *pcm,
                                  unsigned frames) {
    if (((((v >= audio_voice_count_value) || (!stream_state[v].active)) ||
          (!pcm)) ||
         (!frames)))
        return 0;
    unsigned space = audio_stream_space_voice(v);
    if ((frames > space))
        frames = space;
    audio_stream_state_t *s = (&stream_state[v]);
    s->written += frames;
    for (unsigned i = 0; (i < frames); (i++)) {
        // CD は「左, 右」の順。PT8211 へ渡す32bitの並びは pack_frame() に合わせる
        s->buf[s->write] = pack_frame(pcm[(i * 2)], pcm[((i * 2) + 1)]);
        s->write = (((s->write + 1u) & AUDIO_STREAM_MASK));
    }
    stream_sync_legacy(v);
    return frames;
}

unsigned audio_stream_write(const int16_t *pcm, unsigned frames) {
    if ((legacy_stream_voice == 0xFFu))
        return 0;
    return audio_stream_write_voice(legacy_stream_voice, pcm, frames);
}

static void stream_dma_to_buf(unsigned v) {
    audio_stream_state_t *s = (&stream_state[v]);
    PIO pio = voice_pio(v);
    const uint sm = voice_sm(v);
    const uint ch = dma_ch[v];
    audio_dma_abort(ch);
    dma_channel_config dc = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size((&dc), DMA_SIZE_32);
    channel_config_set_read_increment((&dc), true);
    channel_config_set_write_increment((&dc), false);
    unsigned bits = 0, bytes = ((AUDIO_STREAM_FRAMES * 4u));
    while (((1u << bits) < bytes))
        bits++;
    channel_config_set_ring((&dc), false, (uint8_t)bits);
    channel_config_set_dreq((&dc), pio_get_dreq(pio, sm, true));
    channel_config_set_high_priority(
        (&dc), true); // VGA の FB DMA と競合しても音声 FIFO を枯らさない
    dma_channel_configure(ch, (&dc), (&pio->txf[sm]), s->buf, 0xFFFFFFFFu,
                          false);
    dma_channel_start(ch);
}

void audio_stream_start_voice(unsigned v, unsigned sample_rate_hz) {
    if (((v >= audio_voice_count_value) || (sample_rate_hz == 0u)))
        return;
    audio_stream_state_t *s = (&stream_state[v]);
    if ((!s->buf)) { // 使うボイスだけ 8KB を取る（2026-11-10。mplay は voice 0 だけ）
        s->buf = vmem_alloc(
            (AUDIO_STREAM_FRAMES * 4u), (AUDIO_STREAM_FRAMES * 4u),
            VMEM_PLANE_HIGH,
            "audio stream"); // 上の端から（返さない。2026-11-13: テキスト面が上の端に居ると固定の確保は取れない）
        if ((!s->buf))
            return;
        for (unsigned i = 0; (i < AUDIO_STREAM_FRAMES); (i++))
            s->buf[i] = pack_frame(0, 0);
    }
    if (s->active)
        audio_stream_stop_voice(v);

    audio_stop_test_tone(v);
    s->active = true;
    s->write = 0;
    s->last_r = 0;
    s->written = 0;
    s->primed = false;
    s->consumed = 0;
    s->underruns = 0;
    for (unsigned i = 0; (i < AUDIO_STREAM_FRAMES); (i++))
        s->buf[i] = pack_frame(0, 0);
    __dmb();

    // PIO のクロックを「サンプルレート x 64」に合わせる（1サンプル = 64 PIO クロック）
    PIO pio = voice_pio(v);
    const uint sm = voice_sm(v);
    const float div =
        (((float)clock_get_hz(clk_sys) / (64.0f * (float)sample_rate_hz)));
    pio_sm_set_clkdiv(pio, sm, div);
    stream_dma_to_buf(v);
    // `m` キーでミュートしていても鳴るように、このボイスの SM は確実に動かす
    pio_sm_set_enabled(pio, sm, true);

    stream_sync_legacy(v);
    if ((!audio_log_quiet))
        printf(
            "[audio] streaming on voice %u at %u Hz (ring %u frames, %.3f ms)\n",
            v, sample_rate_hz, (unsigned)AUDIO_STREAM_FRAMES,
            (((double)AUDIO_STREAM_FRAMES * 1000.0) / (double)sample_rate_hz));
}

bool audio_stream_start(unsigned voice, unsigned sample_rate_hz) {
    if ((voice >= audio_voice_count_value)) {
        printf("[audio] no such voice\n");
        return false;
    }
    // 旧 API は排他。ほかのストリームを止め、ほかのボイスも無音にする（CD・ADC 用）
    for (unsigned v = 0; (v < audio_voice_count_value); (v++)) {
        if ((v == voice))
            continue;
        audio_stream_stop_voice(v);
        voice_switch_precomp(v, 0, 0);
    }
    audio_stream_start_voice(voice, sample_rate_hz);
    if ((!stream_state[voice].active))
        return false; // 環が取れなかった（SRAM の空き）
    legacy_stream_voice = voice;
    audio_stream_consumed = 0;
    audio_stream_underruns = 0;
    stream_state[voice].consumed = 0;
    stream_state[voice].underruns = 0;
    return true;
}

void audio_stream_stop_voice(unsigned v) {
    if ((v >= audio_voice_count_value))
        return;
    audio_stream_state_t *s = (&stream_state[v]);
    if ((!s->active))
        return;
    for (unsigned i = 0; (i < AUDIO_STREAM_FRAMES); (i++))
        s->buf[i] = pack_frame(0, 0);

    // 【重要】DMA を通常の波形リング（128バイト）へ戻す。戻さないと、以後の
    // voice_rewrite() が「持続している CTRL」を使い、巻き戻し幅が 4KB のまま
    // 波形テーブル(128B)を読み続けて壊れる。
    PIO pio = voice_pio(v);
    const uint sm = voice_sm(v);
    const uint ch = dma_ch[v];
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++))
        wave_buf[v][i] = pack_frame(0, 0);
    __dmb();
    audio_dma_abort(ch);
    dma_channel_config dc = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size((&dc), DMA_SIZE_32);
    channel_config_set_read_increment((&dc), true);
    channel_config_set_write_increment((&dc), false);
    channel_config_set_ring((&dc), false, 7);
    channel_config_set_dreq((&dc), pio_get_dreq(pio, sm, true));
    channel_config_set_high_priority(
        (&dc), true); // VGA の FB DMA と競合しても音声 FIFO を枯らさない
    dma_channel_configure(ch, (&dc), (&pio->txf[sm]), wave_buf[v], 0, false);
    dma_channel_set_trans_count(ch, dma_encode_endless_transfer_count(), true);
    voice_cur_buf[v] = wave_buf[v];
    s->active = false;

    if ((!audio_log_quiet))
        printf("[audio] streaming stopped on voice %u (underruns %lu)\n", v,
               (unsigned long)s->underruns);
    stream_sync_legacy(v);
    if ((legacy_stream_voice == v))
        legacy_stream_voice = 0xFFu;
    // voice 0 以外の動的に取った 8KB 環は閉じたときに返す（2026-11-24: 残すと SRAM 中央を分断する）
    if ((((v != 0u) && s->buf) && (s->buf != stream_mem))) {
        vmem_free(s->buf);
        s->buf = NULL;
    }
}

void audio_stream_stop(void) {
    if ((legacy_stream_voice == 0xFFu))
        return;
    const unsigned v = legacy_stream_voice;
    audio_stream_stop_voice(v);
    legacy_stream_voice = 0xFFu;
}

// 再生位置（位相）を保ったまま、読み出しアドレスを切り替える。
// CTRL・転送数（ENDLESS）・書き込み先は audio_init() で1回設定したまま、以降は一切触らない。
//  1. 今の読み出し位置（リング内のサンプル番号）を READ_ADDR の下位7bitから求める
//     （全ての32サンプルバッファが128バイト境界に置かれているため、バッファが変わっても正しく求まる）
//  2. DMA が転送中でない瞬間を待ち、READ_ADDR に新しいバッファの同じ位置を書く。
//     ABORT しないので PIO の FIFO は枯れず、EN も触らない（RP2350 の errata E5 を踏まない）。
// buf は読み出し専用のデータでよい（このままではCPUは書き換えない。書き換えが要る場合は voice_rewrite() を使う）。
static int debug_switch_voice =
    -1; // audio_debug_switch() で設定。そのボイスの切り替え内容を毎回出力する

void audio_debug_switch(int v) {
    debug_switch_voice = v;
}

// 波形と言量段から 32 標本（128B）を作り、SRAM の wave_buf へ書いて DMA をそこへ向ける。
// 以前は全組み合わせの表（28,672 B）を SRAM に持っていたが、表をやめて 1 音色ぶんだけ計算する。
static void voice_switch_precomp(unsigned v, unsigned wave_idx,
                                 unsigned gain_step) {
    if ((v >= AUDIO_MAX_VOICES))
        return;
    if ((gain_step >= AUDIO_GAIN_STEPS))
        gain_step = ((AUDIO_GAIN_STEPS - 1));
    audio_set_voice_gain(v, wave_idx, step_gain_q15[gain_step]);
}

// 読み出し先を buf へ差し替える。再生位置（0..31）はそのまま続ける。DMA は止めない（止めると PIO の FIFO が枯れてチリチリ鳴る）。
// PIO の TX FIFO が埋まっている間だけ DMA は休んでいて、READ_ADDR が動かない。その間に「位置を読む -> 新しい面の同じ位置を書く ->
// まだ埋まっていて、書いた番地のままか」を、割り込みを止めた十数命令の窓の中で行う（待つのは窓の外）。
// 【2026-11-07】以前は FIFO が埋まった瞬間に位置を読み、32 標本を作ってから書いていた。その間に DMA が 1 語進むと 1 標本前へ
// 巻き戻り、それがプチプチになった（mode2.rb の 30 秒で切り替え 67,648 回のうち 3,392 回）。
// 切り替えられなければ false（呼び手は次の tick にやり直す）。
static bool voice_switch_to(unsigned v, const uint32_t *buf) {
    const uint ch = dma_ch[v];
    const PIO pio = voice_pio(v);
    const uint sm = voice_sm(v);
    if ((!(dma_hw->ch[ch].al1_ctrl &
           DMA_CH0_CTRL_TRIG_EN_BITS))) { // 停止していたときの保険（位置は先頭から）
        dma_hw->ch[ch].al3_read_addr_trig = (uint32_t)buf;
        voice_cur_buf[v] = buf;
        return true;
    }
    for (unsigned attempt = 0; (attempt < 4u); (attempt++)) {
        const uint32_t t0 = time_us_32();
        // FIFO が埋まるのはふつう数µs。上限を設けて、core0 を長く止めない
        for (uint32_t guard = 20000;
             ((!pio_sm_is_tx_fifo_full(pio, sm)) && guard); (guard--))
            tight_loop_contents();
        const uint32_t us = ((time_us_32() - t0));
        if ((us > audio_abort_us_max))
            audio_abort_us_max = us;
        if ((!pio_sm_is_tx_fifo_full(pio, sm))) {
            audio_switch_timeouts++;
            continue;
        }
        const uint32_t irq = save_and_disable_interrupts();
        bool ok = false;
        // cppcheck-suppress knownConditionTrueFalse   // FIFO は PIO が非同期に空けるので、割り込みを止めた後でもう一度見る
        if (pio_sm_is_tx_fifo_full(pio, sm)) {
            const uint32_t idx = (((dma_hw->ch[ch].read_addr & 0x7Fu) /
                                   4u)); // 32 標本の面はどれも 128 バイト境界
            const uint32_t want = (uint32_t)(&buf[idx]);
            dma_hw->ch[ch].read_addr = want;
            ok = ((pio_sm_is_tx_fifo_full(pio, sm) &&
                   (dma_hw->ch[ch].read_addr == want)));
        }
        restore_interrupts(irq);
        if (ok) {
            voice_cur_buf[v] = buf;
            if (((int)v == debug_switch_voice))
                printf("[audio] switch v=%u buf=0x%08x read=0x%08x\n", v,
                       (unsigned)buf, (unsigned)dma_hw->ch[ch].read_addr);
            return true;
        }
        audio_switch_retries++;
    }
    audio_switch_skipped++;
    // 書いたのに確かめで落ちたときは、どちらの面を読んでいるかを読み直して合わせる（次の書き換えが読んでいる面に書かないように）
    const uint32_t ra = ((dma_hw->ch[ch].read_addr & (~0x7Fu)));
    if ((ra == ((uint32_t)buf & (~0x7Fu))))
        voice_cur_buf[v] = buf;
    return false;
}

// 新しい 32 標本を裏面（いま DMA が読んでいない方）に書き、読み出し先を差し替える。
// 【2026-11-07】1 周期のクロスフェード（2026-11-04）はやめた。ループで鳴り続ける面に混ぜた波形を焼き込むので、新しい波形にならず、
// 混ぜ始めの位置で毎周期段差が出ていた。音量の段差は Q15 の補間（1 回の更新で 0.05% ほど）で十分小さい。
static bool voice_rewrite(unsigned v, const uint32_t *new_words) {
    if (((v >= AUDIO_MAX_VOICES) || (!new_words)))
        return false;
    const uint32_t *old = voice_cur_buf[v];
    uint32_t (*dst)[AUDIO_WAVE_SAMPLES] =
        (((old == wave_buf[v]) ? wave_buf2 : wave_buf));
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++))
        dst[v][i] = new_words[i];
    __dmb(); // DMA が読む前に、CPU の書き込みを確定させる
    return voice_switch_to(v, dst[v]);
}

void audio_set_wave(unsigned v, const int16_t *left, const int16_t *right) {
    if ((v >= audio_voice_count_value))
        return;
    uint32_t tmp[AUDIO_WAVE_SAMPLES];
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++))
        tmp[i] = pack_frame(left[i], right[i]);
    voice_rewrite(v, tmp);
}

void audio_set_wave_gain(unsigned v, const int16_t *wave, int32_t gain_q15) {
    if ((v >= audio_voice_count_value))
        return;
    uint32_t tmp[AUDIO_WAVE_SAMPLES];
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++)) {
        int16_t s = (int16_t)(((int32_t)wave[i] * gain_q15) >> 15);
        tmp[i] = pack_frame(s, s);
    }
    voice_rewrite(v, tmp);
}

// Q8 音量段（1.4dB 単位）を Q15 ゲインへ。段の間は線形補間する（2026-11-04）。
// q8 = 0 がフルスケール、-(AUDIO_GAIN_STEPS-1)*256 が無音。
int32_t audio_gain_q15(int32_t q8) {
    const int32_t maxp = (((int32_t)(AUDIO_GAIN_STEPS - 1u) * 256));
    int32_t pos = ((maxp + q8));
    if ((pos <= 0))
        return 0;
    if ((pos >= maxp))
        return step_gain_q15[(AUDIO_GAIN_STEPS - 1u)];
    const unsigned st = (unsigned)(pos >> 8);
    const int32_t frac = ((pos & 0xFF));
    const int32_t a = step_gain_q15[st], b = step_gain_q15[(st + 1u)];
    return ((a + (((b - a) * frac) >> 8)));
}

// Q15 ゲインを直接指定して波形を作り、1 周期かけてクロスフェードする。
bool audio_set_voice_gain(unsigned v, unsigned wave_idx, int32_t gain_q15) {
    if ((v >= audio_voice_count_value))
        return true;
    if (audio_stream_active_voice(v))
        return true; // ストリーム中のボイスを書き換えると、その音が切れる
    if ((wave_idx >= AUDIO_WAVE_COUNT))
        wave_idx = ((AUDIO_WAVE_COUNT - 1));
    if ((gain_q15 < 0))
        gain_q15 = 0;
    else if ((gain_q15 > 32768))
        gain_q15 = 32768;
    uint32_t tmp[AUDIO_WAVE_SAMPLES];
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++)) {
        const int16_t smp =
            (int16_t)(((int32_t)wave_sram[wave_idx][i] * gain_q15) >> 15);
        tmp[i] = pack_frame(smp, smp);
    }
    return voice_rewrite(v, tmp);
}

void audio_set_voice(unsigned v, unsigned wave_idx, unsigned gain_step) {
    if ((v >= audio_voice_count_value))
        return;
    if (audio_stream_active_voice(v))
        return;
    if ((wave_idx >= AUDIO_WAVE_COUNT))
        wave_idx = ((AUDIO_WAVE_COUNT - 1));
    if ((gain_step >= AUDIO_GAIN_STEPS))
        gain_step = ((AUDIO_GAIN_STEPS - 1));
    audio_set_voice_gain(v, wave_idx, step_gain_q15[gain_step]);
}

// パンつきの WT（2026-10-30）。音量段の標本を左右別のゲインで掛け直す。
// 中央（gl = gr = 32767）は audio_set_voice() の方が速いので、呼ぶ側がそちらを選ぶ。
bool audio_set_voice_lr_gain(unsigned v, unsigned wave_idx, int32_t gain_q15,
                             int16_t gl_q15, int16_t gr_q15) {
    if ((v >= audio_voice_count_value))
        return true;
    if (audio_stream_active_voice(v))
        return true;
    if ((wave_idx >= AUDIO_WAVE_COUNT))
        wave_idx = ((AUDIO_WAVE_COUNT - 1));
    if ((gain_q15 < 0))
        gain_q15 = 0;
    else if ((gain_q15 > 32768))
        gain_q15 = 32768;
    uint32_t tmp[AUDIO_WAVE_SAMPLES];
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++)) {
        const int32_t s =
            ((((int32_t)wave_sram[wave_idx][i] * gain_q15) >> 15));
        tmp[i] = pack_frame((int16_t)((s * gl_q15) >> 15),
                            (int16_t)((s * gr_q15) >> 15));
    }
    return voice_rewrite(v, tmp);
}

void audio_set_voice_lr(unsigned v, unsigned wave_idx, unsigned gain_step,
                        int16_t gl_q15, int16_t gr_q15) {
    if ((v >= audio_voice_count_value))
        return;
    if ((gain_step >= AUDIO_GAIN_STEPS))
        gain_step = ((AUDIO_GAIN_STEPS - 1));
    audio_set_voice_lr_gain(v, wave_idx, step_gain_q15[gain_step], gl_q15,
                            gr_q15);
}

// PCM（2026-10-30）: 標本を写す（core0 の割り込みから呼ぶ。32 バイトなので軽い）。n が 32 未満なら 0 で埋める
void audio_set_pcm_data(unsigned v, const int8_t *data, unsigned n) {
    if (((v >= audio_voice_count_value) || (!data)))
        return;
    if ((n > AUDIO_PCM_SAMPLES))
        n = AUDIO_PCM_SAMPLES;
    for (unsigned i = 0; (i < AUDIO_PCM_SAMPLES); (i++))
        pcm_data[v][i] = (((i < n) ? data[i] : 0));
}

// PCM の 32 サンプルを、Q15 ゲインとパンで作り直す（音程は audio_set_freq がそのまま使う）
bool audio_set_pcm_voice_gain(unsigned v, int32_t gain_q15, int16_t gl_q15,
                              int16_t gr_q15) {
    if (((v >= audio_voice_count_value) || audio_stream_active_voice(v)))
        return true;
    if ((gain_q15 < 0))
        gain_q15 = 0;
    else if ((gain_q15 > 32768))
        gain_q15 = 32768;
    uint32_t tmp[AUDIO_WAVE_SAMPLES];
    for (unsigned i = 0; (i < AUDIO_PCM_SAMPLES); (i++)) {
        int32_t s =
            (((int32_t)pcm_data[v][i] << 8)); // 符号付き 8 ビット -> 16 ビット
        s = (((s * gain_q15) >> 15));
        tmp[i] = pack_frame((int16_t)((s * gl_q15) >> 15),
                            (int16_t)((s * gr_q15) >> 15));
    }
    return voice_rewrite(v, tmp);
}

void audio_set_pcm_voice(unsigned v, unsigned gain_step, int16_t gl_q15,
                         int16_t gr_q15) {
    if ((v >= audio_voice_count_value))
        return;
    if ((gain_step >= AUDIO_GAIN_STEPS))
        gain_step = ((AUDIO_GAIN_STEPS - 1));
    audio_set_pcm_voice_gain(v, step_gain_q15[gain_step], gl_q15, gr_q15);
}

float audio_set_freq(unsigned v, float hz) {
    if (((v >= audio_voice_count_value) || (hz <= 0.0f)))
        return 0.0f;
    const float fs_max = (float)AUDIO_FS_MAX_HZ;
    float fs = ((hz * (float)AUDIO_WAVE_SAMPLES));
    if ((fs > fs_max))
        fs = fs_max;
    // PIO クロック = 64 x サンプルレート。分周 = clk_sys / PIO クロック（整数16bit + 小数8bit）
    float div = (((float)clock_get_hz(clk_sys) / (64.0f * fs)));
    if ((div < 1.0f))
        div = 1.0f;
    if ((div > 65535.0f))
        div = 65535.0f;
    uint32_t div_int = (uint32_t)div;
    uint32_t div_frac = (uint32_t)((div - (float)div_int) * 256.0f);
    pio_sm_set_clkdiv_int_frac8(voice_pio(v), voice_sm(v), div_int,
                                (uint8_t)div_frac);
    float real_div = (((float)div_int + ((float)div_frac / 256.0f)));
    return ((((float)clock_get_hz(clk_sys) / (64.0f * real_div)) /
             (float)AUDIO_WAVE_SAMPLES));
}

// 音量段のゲインを1回だけ計算する。音量段階は対数的な間隔（1段あたり比0.848≒-1.4dB）で、
// gain_step=0 が無音(0)、AUDIO_GAIN_STEPS-1 がフルスケール(32768)になるようにする。
// 波形の元データは std_waves から SRAM の wave_sram へ写す（ISR からフラッシュを読まない）。
static void precompute_tables(void) {
    const float ratio = 0.8483f;
    float gs = 32768.0f;
    for (unsigned step = AUDIO_GAIN_STEPS; ((step--) > 0);) {
        step_gain_q15[step] = (((step == 0) ? 0 : (int32_t)(gs + 0.5f)));
        gs *= ratio;
    }
    for (unsigned w = 0; (w < AUDIO_WAVE_COUNT); (w++))
        for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++))
            wave_sram[w][i] = std_waves[w][i];
}

// 返さないバッファをアリーナの上の端から取る。**整列の大きいものから**取る。【2026-11-13】固定（VMEM_FIXED）から上の端（VMEM_PLANE_HIGH）へ:
// テキスト面を上の端から取るようにしたので、固定の区画のすぐ下が空いていない（固定の確保は失敗し、音が出なくなった）
static bool alloc_buffers(unsigned voices) {
    (void)voices;
    if (wave_buf)
        return true;
    // ストリームの環は voice 0 だけ先に取る。ほかのボイスは audio_stream_start_voice が
    // 使うときに 8KB ずつ取る（mplay は voice 0 だけなので、24KB を空けておける。2026-11-10）
    stream_mem =
        vmem_alloc((AUDIO_STREAM_FRAMES * 4u), (AUDIO_STREAM_FRAMES * 4u),
                   VMEM_PLANE_HIGH, "audio stream 0");
    wave_buf =
        vmem_alloc(((sizeof(uint32_t) * AUDIO_MAX_VOICES) * AUDIO_WAVE_SAMPLES),
                   128, VMEM_PLANE_HIGH, "audio wave");
    wave_buf2 =
        vmem_alloc(((sizeof(uint32_t) * AUDIO_MAX_VOICES) * AUDIO_WAVE_SAMPLES),
                   128, VMEM_PLANE_HIGH, "audio wave 2");
    if (stream_mem)
        stream_state[0].buf = stream_mem;
    if (((stream_mem && wave_buf) && wave_buf2))
        return true;
    printf(
        "[audio] ERROR: could not allocate the audio buffers -- audio is disabled\n");
    wave_buf = NULL;
    return false;
}

FLASH_COLD void audio_init(unsigned voices) {
    if ((!board_has_audio())) {
        audio_voice_count_value =
            0; // F ボード: PT8211 を載せない。GP18〜29 も触らない
        printf("[audio] none (F board)\n");
        return;
    }
    if ((voices < 1))
        voices = 1;
    if ((voices > AUDIO_MAX_VOICES))
        voices = AUDIO_MAX_VOICES;
    // C ボードは PT8211 が 4 個。5/6 声にすると voice4/5 の GP33〜38 が GPIO A0〜A5 と衝突するので、
    // 設定に関係なく 4 で止める（2026-11-11 ユーザー決定）。
    if ((board_is_c() && (voices > 4u))) {
        printf("[audio] C board has 4 PT8211 voices; using 4 (requested %u)\n",
               voices);
        voices = 4;
    }
    audio_voice_count_value = voices;
    if ((!alloc_buffers(voices)))
        return;

    fill_noise_wave();
    precompute_tables();

    // PIO1/PIO2 は GPIOBASE=16（GP16..GP47）。プログラムは使う PIO にだけロードする
    const unsigned pios = (((voices > 4) ? 2 : 1));
    for (unsigned p = 0; (p < pios); (p++)) {
        PIO pio = (((p == 0) ? pio1 : pio2));
#if PICO_PIO_USE_GPIO_BASE
        pio_set_gpio_base(pio, 16);
#endif
        pio_off[p][PT8211_FORMAT_I2S] = pio_add_program(pio, (&pt8211_program));
        pio_off[p][PT8211_FORMAT_LSJ] =
            pio_add_program(pio, (&pt8211_lsj_program));
    }

    uint32_t mask[2] = {0, 0};
    for (unsigned v = 0; (v < voices); (v++)) {
        PIO pio = voice_pio(v);
        const uint sm = voice_sm(v), din = voice_din(v), bck = ((din + 1));
        pio_sm_claim(pio, sm);

        for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++))
            wave_buf[v][i] = ((wave_buf2[v][i] = 0)); // 初期は無音
        __dmb();

        voice_format[v] = PT8211_FORMAT_DEFAULT;
        const uint off = pio_off[((v < 4) ? 0 : 1)][PT8211_FORMAT_DEFAULT];
        pio_sm_config c =
            (((PT8211_FORMAT_DEFAULT == PT8211_FORMAT_I2S)
                  ? pt8211_program_get_config_ex(off, din, bck)
                  : pt8211_lsj_program_get_config_ex(off, din, bck)));
        sm_config_set_clkdiv_int_frac8((&c), 256,
                                       0); // 仮の分周（音程設定で上書き）
        sm_config_set_fifo_join((&c),
                                PIO_FIFO_JOIN_TX); // TX FIFO を 4 -> 8 段に
        pio_sm_init(pio, sm, off, (&c));
        pio_sm_exec(pio, sm, pio_encode_set(pio_x, 14)); // x = 14
        pio->fdebug = PIO_FDEBUG_TXSTALL_BITS; // 起動前の枯渇の印を消す
        audio_fifo_stalls[v] = 0;
        for (unsigned k = 0; (k < AUDIO_PINS_PER_VOICE); (k++))
            pio_gpio_init(pio, (din + k));
        pio_sm_set_consecutive_pindirs(pio, sm, din, AUDIO_PINS_PER_VOICE,
                                       true);

        // DMA: 128バイトのリングを無限に読み、TX FIFO へ送る
        dma_ch[v] = dma_claim_unused_channel(true);
        dma_channel_config dc = dma_channel_get_default_config(dma_ch[v]);
        channel_config_set_transfer_data_size((&dc), DMA_SIZE_32);
        channel_config_set_read_increment((&dc), true);
        channel_config_set_write_increment((&dc), false);
        channel_config_set_ring((&dc), false,
                                7); // 読み出し側 2^7=128バイトで巻き戻す
        channel_config_set_dreq((&dc), pio_get_dreq(pio, sm, true));
        channel_config_set_high_priority(
            (&dc), true); // VGA の FB DMA と競合しても音声 FIFO を枯らさない
        dma_channel_configure(dma_ch[v], (&dc), (&pio->txf[sm]), wave_buf[v], 0,
                              false);
        dma_channel_set_trans_count(dma_ch[v],
                                    dma_encode_endless_transfer_count(),
                                    true); // 無限転送で開始
        voice_cur_buf[v] = wave_buf[v];

        mask[((v < 4) ? 0 : 1)] |= ((1u << sm));
    }
    // FIFO が満たされてから、各PIO内のSMを同時に起動する
    for (unsigned p = 0; (p < pios); (p++)) {
        PIO pio = (((p == 0) ? pio1 : pio2));
        while ((!pio_sm_is_tx_fifo_full(pio, __builtin_ctz(mask[p]))))
            tight_loop_contents();
        pio_enable_sm_mask_in_sync(pio, mask[p]);
    }
}

void audio_print_info(void) {
    printf("[audio] voices=%u (PT8211), wave=%u samples, fs_max=%u Hz\n",
           audio_voice_count_value, (unsigned)AUDIO_WAVE_SAMPLES,
           (unsigned)AUDIO_FS_MAX_HZ);
    for (unsigned v = 0; (v < audio_voice_count_value); (v++)) {
        printf(
            "[audio]  voice %u: PIO%u SM%u, DIN=GP%u BCK=GP%u WS=GP%u, DMA ch%u\n",
            v, ((v < 4) ? 1u : 2u), (unsigned)voice_sm(v),
            (unsigned)voice_din(v), ((unsigned)voice_din(v) + 1),
            ((unsigned)voice_din(v) + 2), dma_ch[v]);
    }
}

// 診断専用の領域を入れるか（CMake の SGNANO_DIAG_AUDIO。既定 ON）
#ifndef SGNANO_DIAG_AUDIO
#define SGNANO_DIAG_AUDIO 1
#endif

// ============================================================================
// ここから下の2つ（ピンのキャプチャ / 固定サンプルレートの試験音）は**診断専用**で、
// 普段の再生には一切使わない。合わせて SRAM を 16KB 使うので、
// `-DSGNANO_DIAG_AUDIO=OFF` で丸ごと外せる（T1・2026-09-27）。
// 外したときは、呼ばれても「このビルドには入っていない」と言うだけの実装に差し替わる。
// ============================================================================
#if SGNANO_DIAG_AUDIO

// ---- 自己診断（ピンのキャプチャ）----
// 【2026-09-26】USB メモリ（MSC）を足したら SRAM が 984 バイト足りなくなった。
// `docs/notes/audio.md`（映像と音源の同時動作の SRAM の項）の方針どおり、まずここを削る。**`C` キーの自己診断専用**の領域で、
// 普段の再生には一切使わない。32768 サンプルを 8192 に減らした（32KB -> 8KB）。
// PT8211 の形式の確認には、1ボイスぶんの数周期があれば足りる。
// 元に戻したいときは `-DSGNANO_AUDIO_CAP_WORDS=8192`。
#ifndef SGNANO_AUDIO_CAP_WORDS
#define SGNANO_AUDIO_CAP_WORDS 2048u
#endif
#define CAP_WORDS SGNANO_AUDIO_CAP_WORDS // 4サンプル/ワード
#define CAP_DIV 16u       // サンプル周波数 = clk_sys / 16（約18.9MHz）
static uint32_t *cap_buf; // キャプチャの間だけアリーナから取る（2026-10-03）

static inline uint32_t cap_sample(unsigned i) {
    return (((cap_buf[(i >> 2)] >> ((i & 3u) * 8u)) & 0xffu));
}

FLASH_COLD void audio_capture_test(unsigned v) {
    if ((v >= audio_voice_count_value)) {
        printf("[capture] voice %u does not exist\n", v);
        return;
    }
    cap_buf = vmem_alloc((CAP_WORDS * 4u), 4, VMEM_PLANE, "audio capture");
    if ((!cap_buf))
        return;

    PIO pio = pio2;
    static bool loaded;
    static uint off, sm;
#if PICO_PIO_USE_GPIO_BASE
    pio_set_gpio_base(pio, 16);
#endif
    if ((!loaded)) {
        // ボイス4・5 が PIO2 の SM0/1 と命令メモリを使っている。空きがあるときだけ使う（無ければ断る）
        const int s = pio_claim_unused_sm(pio, false);
        if (((s < 0) || (!pio_can_add_program(pio, (&pin_capture_program))))) {
            if ((s >= 0))
                pio_sm_unclaim(pio, (uint)s);
            printf(
                "[capture] PIO2 has no free state machine or instruction memory\n");
            vmem_free(cap_buf);
            cap_buf = NULL;
            return;
        }
        off = pio_add_program(pio, (&pin_capture_program));
        sm = (uint)s;
        loaded = true;
    }
    const uint base = voice_din(v);
    pio_sm_config c = pin_capture_program_get_config_ex(off, base);
    sm_config_set_clkdiv_int_frac8((&c), CAP_DIV, 0);
    pio_sm_init(pio, sm, off, (&c));
    pio_sm_clear_fifos(pio, sm);

    int ch = dma_claim_unused_channel(true);
    dma_channel_config dc = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size((&dc), DMA_SIZE_32);
    channel_config_set_read_increment((&dc), false);
    channel_config_set_write_increment((&dc), true);
    channel_config_set_dreq((&dc), pio_get_dreq(pio, sm, false));
    dma_channel_configure(ch, (&dc), cap_buf, (&pio->rxf[sm]), CAP_WORDS, true);
    pio_sm_set_enabled(pio, sm, true);
    dma_channel_wait_for_finish_blocking(ch);
    pio_sm_set_enabled(pio, sm, false);
    dma_channel_unclaim(ch);

    const float fsamp = (((float)clock_get_hz(clk_sys) / (float)CAP_DIV));
    const unsigned n = ((CAP_WORDS * 4u));

    // BCK 立ち上がりごとに DIN と WS を取り込み、WS が同じ区間ごとに MSB 先頭で16bit値へまとめる
    enum { MAXSEG = 64 };
    uint32_t seg_val[MAXSEG];
    uint8_t seg_ws[MAXSEG];
    uint8_t seg_n[MAXSEG];
    unsigned segs = 0, edges = 0, first_edge = 0, last_edge = 0, ws_toggles = 0;
    int cur_ws = -1;
    uint32_t val = 0;
    unsigned cnt = 0, prev_bck = 0, prev_ws = 2;
    for (unsigned i = 0; (i < n); (i++)) {
        const uint32_t s = cap_sample(i);
        const unsigned bck = (((s >> 1) & 1u)), ws = (((s >> 2) & 1u)),
                       din = ((s & 1u));
        if ((ws != prev_ws)) {
            if ((prev_ws != 2))
                ws_toggles++;
            prev_ws = ws;
        }
        if ((bck && (!prev_bck))) {
            if ((!edges))
                first_edge = i;
            last_edge = i;
            edges++;
            if (((int)ws != cur_ws)) {
                if (((cur_ws >= 0) && (segs < MAXSEG))) {
                    seg_val[segs] = val;
                    seg_ws[segs] = (uint8_t)cur_ws;
                    seg_n[segs] = (uint8_t)cnt;
                    segs++;
                }
                cur_ws = (int)ws;
                val = 0;
                cnt = 0;
            }
            val = (((val << 1) | din));
            cnt++;
        }
        prev_bck = bck;
    }

    const float t_span = (((float)(last_edge - first_edge) / fsamp));
    const float f_bck = (((edges > 1) ? ((float)(edges - 1) / t_span) : 0.0f));
    const float f_ws =
        ((ws_toggles ? ((((float)ws_toggles / (float)n) * fsamp) / 2.0f)
                     : 0.0f)); // WS 立ち上がり(=フレーム)周波数
    printf(
        "[capture] voice %u: %u edges, BCK=%.0f Hz, WS=%.0f Hz (frame rate), BCK/WS=%.1f\n",
        v, edges, f_bck, f_ws, ((f_ws > 0) ? (f_bck / f_ws) : 0.0f));

    // 最初の区間は途中から始まるため飛ばし、次の数区間を表示
    printf("[capture] segments (skip 1st): ");
    for (unsigned k = 1; ((k < segs) && (k < 9)); (k++))
        printf("[ws=%u n=%u 0x%04x] ", seg_ws[k], seg_n[k],
               (unsigned)(seg_val[k] & 0xffff));
    printf("\n");

    // 復元した左(ws=0)の値が波形テーブルの左チャネルと周期的に一致するか
    uint16_t dec[16];
    unsigned nd = 0;
    for (unsigned k = 1; ((k < segs) && (nd < 16)); (k++))
        if (((seg_ws[k] == 0) && (seg_n[k] == 16)))
            dec[(nd++)] = (uint16_t)seg_val[k];
    int match = -1;
    if ((nd >= 4)) {
        for (unsigned j = 0; ((j < AUDIO_WAVE_SAMPLES) && (match < 0)); (j++)) {
            unsigned ok = 0;
            for (unsigned k = 0; (k < nd); (k++))
                if ((dec[k] == (uint16_t)(voice_cur_buf[v][(
                                              (j + k) % AUDIO_WAVE_SAMPLES)] >>
                                          16)))
                    ok++;
            if ((ok == nd))
                match = (int)j;
        }
    }
    printf("[capture] expected L[0..7]: ");
    for (unsigned i = 0; (i < 8); (i++))
        printf("0x%04x ", (unsigned)(voice_cur_buf[v][i] >> 16));
    printf("\n");
    if ((nd < 4))
        printf("[capture] result: too few segments (BCK/WS may be stopped)\n");
    else if ((match >= 0))
        printf(
            "[capture] result: OK pin data matches wave table (phase offset=%d)\n",
            match);
    else
        printf("[capture] result: NG pin data does not match wave table\n");
    vmem_free(cap_buf);
    cap_buf = NULL;
}

// ---- 診断用: 長い取り込みで全フレームを照らし合わせる（2026-11-07、ポート 3 のベースのプチプチの切り分け）----
// audio_capture_test は 18.9MHz で 0.4ms しか取らず、低い音の 1 フレーム（82Hz で約 0.4ms）が入らない。こちらは clk_sys / div で
// words x 4 標本（1 標本 = DIN・BCK・WS の 3 ビット + 隣のピン）を取り込み、BCK の立ち上がりごとにビットを集めて、
// 半フレーム（WS が同じ区間）ごとの BCK の数・BCK の間隔の幅・左右の値を、いま DMA が読んでいる 32 標本と照らし合わせる。
// 取り込みの置き場は SRAM のアリーナ（words x 4 バイト）。PIO2 の空いた SM を使う（4CH の間は空いている）。
FLASH_COLD void audio_capture_frames(unsigned v, unsigned div, unsigned words) {
    if ((v >= audio_voice_count_value)) {
        printf("[audcap] voice %u does not exist\n", v);
        return;
    }
    if ((div < 2u))
        div = 2u;
    if ((words < 256u))
        words = 256u;
    uint32_t *buf = vmem_alloc((words * 4u), 4, VMEM_PLANE, "audio capture");
    if ((!buf)) {
        printf("[audcap] no room for %u words\n", words);
        return;
    }
    uint32_t want
        [AUDIO_WAVE_SAMPLES]; // 照らし合わせる 32 標本（いま鳴っている面の写し）
    const uint32_t *cur = voice_cur_buf[v];
    for (unsigned i = 0; (i < AUDIO_WAVE_SAMPLES); (i++))
        want[i] = ((cur ? cur[i] : 0u));

    PIO pio = pio2;
#if PICO_PIO_USE_GPIO_BASE
    pio_set_gpio_base(pio, 16);
#endif
    const int s = pio_claim_unused_sm(pio, false);
    if (((s < 0) || (!pio_can_add_program(pio, (&pin_capture_program))))) {
        if ((s >= 0))
            pio_sm_unclaim(pio, (uint)s);
        printf(
            "[audcap] PIO2 has no free state machine or instruction memory\n");
        vmem_free(buf);
        return;
    }
    const uint off = pio_add_program(pio, (&pin_capture_program));
    const uint sm = (uint)s;
    pio_sm_config c = pin_capture_program_get_config_ex(off, voice_din(v));
    sm_config_set_clkdiv_int_frac8((&c), div, 0);
    pio_sm_init(pio, sm, off, (&c));
    pio_sm_clear_fifos(pio, sm);
    const int ch = dma_claim_unused_channel(true);
    dma_channel_config dc = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size((&dc), DMA_SIZE_32);
    channel_config_set_read_increment((&dc), false);
    channel_config_set_write_increment((&dc), true);
    channel_config_set_dreq((&dc), pio_get_dreq(pio, sm, false));
    dma_channel_configure(ch, (&dc), buf, (&pio->rxf[sm]), words, true);
    pio_sm_set_enabled(pio, sm, true);
    dma_channel_wait_for_finish_blocking(ch);
    pio_sm_set_enabled(pio, sm, false);
    dma_channel_unclaim(ch);
    pio_remove_program(pio, (&pin_capture_program), off);
    pio_sm_unclaim(pio, sm);

    // BCK の立ち上がりで DIN・WS を取る。WS が変わったら、それまでの区間を 1 つの半フレームとして閉じる
    const unsigned n = ((words * 4u));
    unsigned prev_bck = 1u, cur_ws = 2u, bits = 0, last_edge = 0, edges = 0;
    unsigned per_min = 0xFFFFu, per_max = 0, nbits_bad = 0, halves = 0,
             frames = 0, bad_l = 0, bad_r = 0;
    uint32_t val = 0;
    int32_t lval = 0x7FFFFFFF; // 左の値（右を受け取ったら 1 フレーム）
    int phase =
        -1; // want の何番目から始まったか（頭の 2 フレームで決める。三角波は同じ値が 2 回出る）
    uint32_t first = 0; // 頭のフレーム（L << 16 | R）
    unsigned shown = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        const unsigned smp = (((buf[(i >> 2)] >> ((i & 3u) * 8u)) & 0xFFu));
        const unsigned bck = (((smp >> 1) & 1u)), ws = (((smp >> 2) & 1u)),
                       din = ((smp & 1u));
        if ((bck && (!prev_bck))) {
            if (edges) {
                const unsigned d = ((i - last_edge));
                if ((d < per_min))
                    per_min = d;
                if ((d > per_max))
                    per_max = d;
            }
            last_edge = i;
            edges++;
            if ((ws != cur_ws)) {
                if ((cur_ws != 2u)) {
                    halves++;
                    if ((halves >
                         1u)) { // 最初の区間は途中から始まるので数えない
                        if ((bits != 16u))
                            nbits_bad++;
                        const int16_t x = (int16_t)(val & 0xFFFFu);
                        if ((cur_ws == 0u))
                            lval = x;
                        else if ((lval != 0x7FFFFFFF)) {
                            const int16_t l = (int16_t)lval, r = x;
                            const uint32_t fw =
                                ((((uint32_t)(uint16_t)l << 16) | (uint16_t)r));
                            if ((frames == 0u))
                                first = fw;
                            else if ((frames ==
                                      1u)) { // 頭の 2 フレームが続けて並ぶ位置
                                for (unsigned j = 0;
                                     ((j < AUDIO_WAVE_SAMPLES) && (phase < 0));
                                     (j++))
                                    if (((want[j] == first) &&
                                         (want[((j + 1u) & (AUDIO_WAVE_SAMPLES -
                                                            1u))] == fw)))
                                        phase = (int)j;
                                if ((phase < 0)) {
                                    bad_l++;
                                    bad_r++;
                                }
                            } else if ((phase >= 0)) {
                                const unsigned j =
                                    (((unsigned)(phase + (int)frames) &
                                      (AUDIO_WAVE_SAMPLES - 1u)));
                                const int16_t el = (int16_t)(want[j] >> 16),
                                              er = (int16_t)want[j];
                                if ((l != el))
                                    bad_l++;
                                if ((r != er))
                                    bad_r++;
                                if ((((l != el) || (r != er)) &&
                                     (shown < 6u))) {
                                    printf(
                                        "[audcap]  frame %u: got L=%d R=%d, want L=%d R=%d (bits %u)\n",
                                        frames, l, r, el, er, bits);
                                    shown++;
                                }
                            }
                            frames++;
                            lval = 0x7FFFFFFF;
                        }
                    }
                }
                cur_ws = ws;
                val = 0;
                bits = 0;
            }
            val = (((val << 1) | din));
            bits++;
        }
        prev_bck = bck;
    }
    vmem_free(buf);
    const float fs = (((float)clock_get_hz(clk_sys) / (float)div));
    printf(
        "[audcap] voice %u: %.1f ms at %.0f kHz, %u BCK edges (period %u..%u samples), %u half-frames, %u with != 16 bits\n",
        v, (double)(((float)n / fs) * 1000.0f), (double)(fs / 1000.0f), edges,
        per_min, per_max, halves, nbits_bad);
    printf(
        "[audcap] voice %u: %u frames compared (phase %d): left wrong %u, right wrong %u\n",
        v, frames, phase, bad_l, bad_r);
}

// ---- 診断用: サンプルレート/音程を独立指定した正弦波（固定アドレス再トリガのDMA 2チャンネル）----
// VGA(vga.c)のデータch+制御chと同じ方式。制御chは常に同じアドレスをデータchのREAD_ADDR_TRIGへ書き込み続ける。
#define TEST_TONE_MAX_N 256u
// 鳴らしているボイスのぶん（1KB）だけ、鳴らし始めにアリーナから取り、止めたら返す（2026-10-03）。
// 以前は全ボイスぶん（8KB）を常に持っていた
static uint32_t *test_tone_buf[AUDIO_MAX_VOICES];
static uint32_t test_tone_srcptr
    [AUDIO_MAX_VOICES]; // 制御chが読む、固定の「データchの読み出しアドレス」
static uint dma_test_ctrl[AUDIO_MAX_VOICES];
static bool test_tone_active[AUDIO_MAX_VOICES];

FLASH_COLD void audio_test_tone(unsigned v, uint32_t sample_rate_hz,
                                float tone_hz) {
    if (((v >= audio_voice_count_value) || (tone_hz <= 0.0f)))
        return;
    PIO pio = voice_pio(v);
    const uint sm = voice_sm(v);

    if ((!test_tone_buf[v])) {
        test_tone_buf[v] = vmem_alloc((TEST_TONE_MAX_N * 4u), 4, VMEM_PLANE,
                                      "audio test tone");
        if ((!test_tone_buf[v]))
            return;
    }
    uint32_t n = (uint32_t)((sample_rate_hz / tone_hz) + 0.5f);
    if ((n < 2))
        n = 2;
    if ((n > TEST_TONE_MAX_N))
        n = TEST_TONE_MAX_N;
    for (uint32_t i = 0; (i < n); (i++)) {
        int16_t s =
            (int16_t)(sinf((((2.0f * (float)M_PI) * (float)i) / (float)n)) *
                      30000.0f);
        test_tone_buf[v][i] = pack_frame(s, s);
    }
    test_tone_srcptr[v] = (uint32_t)(&test_tone_buf[v][0]);

    // PIOクロック = 64 x sample_rate_hz（audio_set_freqと同じ計算をサンプルレート基準で行う）
    float div =
        (((float)clock_get_hz(clk_sys) / (64.0f * (float)sample_rate_hz)));
    if ((div < 1.0f))
        div = 1.0f;
    if ((div > 65535.0f))
        div = 65535.0f;
    uint32_t div_int = (uint32_t)div;
    uint8_t div_frac = (uint8_t)((div - (float)div_int) * 256.0f);
    pio_sm_set_clkdiv_int_frac8(pio, sm, div_int, div_frac);

    if ((!test_tone_active[v])) {
        pio_sm_set_enabled(pio, sm, false);
        dma_channel_abort(dma_ch[v]);
        dma_test_ctrl[v] = dma_claim_unused_channel(true);

        dma_channel_config dd = dma_channel_get_default_config(dma_ch[v]);
        channel_config_set_transfer_data_size((&dd), DMA_SIZE_32);
        channel_config_set_read_increment((&dd), true);
        channel_config_set_write_increment((&dd), false);
        channel_config_set_dreq((&dd), pio_get_dreq(pio, sm, true));
        channel_config_set_chain_to((&dd), dma_test_ctrl[v]);
        dma_channel_configure(dma_ch[v], (&dd), (&pio->txf[sm]),
                              test_tone_buf[v], n, false);

        dma_channel_config dc =
            dma_channel_get_default_config(dma_test_ctrl[v]);
        channel_config_set_transfer_data_size((&dc), DMA_SIZE_32);
        channel_config_set_read_increment(
            (&dc), false); // 常に同じ固定アドレス(test_tone_srcptr[v])を読む
        channel_config_set_write_increment((&dc), false);
        channel_config_set_chain_to(
            (&dc),
            dma_test_ctrl
                [v]); // 自分自身 = チェインなし（データchの完了時のみ起動される）
        dma_channel_configure(dma_test_ctrl[v], (&dc),
                              (&dma_hw->ch[dma_ch[v]].al3_read_addr_trig),
                              (&test_tone_srcptr[v]), 1, false);

        voice_sm_reinit(
            v); // 先頭から・FIFO も空にして始める（途中の数えを書き換えない）
        dma_channel_start(dma_ch[v]);
        voice_cur_buf[v] = test_tone_buf[v];
        pio_sm_set_enabled(pio, sm, true);
        test_tone_active[v] = true;
    } else {
        // 実行中はデータ本体(N,アドレス)を書き換えるだけ。次の自動再トリガから反映される
        dma_channel_set_trans_count(dma_ch[v], n, false);
    }
    printf(
        "[audio] test tone: voice %u, N=%u samples, sample_rate=%u Hz (requested), tone=%.2f Hz (actual %.2f Hz)\n",
        v, (unsigned)n, (unsigned)sample_rate_hz, tone_hz,
        ((float)sample_rate_hz / (float)n));
}

void audio_stop_test_tone(unsigned v) {
    if (((v >= audio_voice_count_value) || (!test_tone_active[v])))
        return;
    PIO pio = voice_pio(v);
    const uint sm = voice_sm(v);
    pio_sm_set_enabled(pio, sm, false);
    dma_channel_abort(dma_ch[v]);
    dma_channel_abort(dma_test_ctrl[v]);
    dma_channel_unclaim(dma_test_ctrl[v]);
    test_tone_active[v] = false;

    // 通常再生（リング方式）へ戻す
    dma_channel_config dd = dma_channel_get_default_config(dma_ch[v]);
    channel_config_set_transfer_data_size((&dd), DMA_SIZE_32);
    channel_config_set_read_increment((&dd), true);
    channel_config_set_write_increment((&dd), false);
    channel_config_set_ring((&dd), false, 7);
    channel_config_set_dreq((&dd), pio_get_dreq(pio, sm, true));
    dma_channel_configure(dma_ch[v], (&dd), (&pio->txf[sm]), wave_buf[v], 0,
                          false);
    voice_sm_reinit(
        v); // 試験音の途中で止めたので、先頭から・FIFO も空にして始め直す
    dma_channel_set_trans_count(dma_ch[v], dma_encode_endless_transfer_count(),
                                true);
    voice_cur_buf[v] = wave_buf[v];
    pio_sm_set_enabled(pio, sm, true);
    vmem_free(test_tone_buf[v]); // DMA を通常のリングへ戻したあとで返す
    test_tone_buf[v] = NULL;
}

#else // SGNANO_DIAG_AUDIO == 0

void audio_capture_test(unsigned v) {
    (void)v;
    printf("[capture] not built in (rebuild with -DSGNANO_DIAG_AUDIO=ON)\n");
}

void audio_test_tone(unsigned v, uint32_t sample_rate_hz, float tone_hz) {
    (void)v;
    (void)sample_rate_hz;
    (void)tone_hz;
    printf(
        "[audio] test tone not built in (rebuild with -DSGNANO_DIAG_AUDIO=ON)\n");
}

// 【重要】これは通常再生の経路（manual_apply / note_on）から必ず呼ばれる。
// 診断を外したビルドでは「試験音は動いていない」が常に成り立つので、何もしなくてよい。
void audio_stop_test_tone(unsigned v) {
    (void)v;
}

#endif // SGNANO_DIAG_AUDIO

bool
    audio_log_quiet; // true の間は、ストリームの開始・消音のログを出さない（2026-10-05、ファイラーの CD 再生）

void audio_mute_all(bool mute) {
    for (unsigned v = 0; (v < audio_voice_count_value); (v++)) {
        PIO pio = voice_pio(v);
        const uint sm = voice_sm(v);
        const uint din = voice_din(v);
        pio_sm_set_enabled(pio, sm, (!mute));
        if (mute) {
            for (unsigned k = 0; (k < AUDIO_PINS_PER_VOICE); (k++)) {
                gpio_set_function((din + k), GPIO_FUNC_SIO);
                gpio_put((din + k), 0);
                gpio_set_dir((din + k), GPIO_OUT);
            }
        } else {
            for (unsigned k = 0; (k < AUDIO_PINS_PER_VOICE); (k++))
                pio_gpio_init(pio, (din + k));
        }
    }
    if ((!audio_log_quiet))
        printf("[audio] mute_all(%s): all voice SMs %s, DIN/BCK/WS %s\n",
               (mute ? "true" : "false"), (mute ? "stopped" : "restarted"),
               (mute ? "held low as GPIO" : "back to PIO"));
}
