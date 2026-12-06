// ADC のステレオ入力を 96kHz で取り込み、ボイス 0 から鳴らす（2026-10-09）。adcin.h を参照。
// 割り込みの処理（adcin_irq）は FB を表示したまま走るので SRAM（__not_in_flash_func）。始める・止めるはアプリ時間（フラッシュでよい）。
#include "audio/adcin.h"
#include "audio/audio.h"
#include "board/board.h"
#include "mem/appmem.h"

#include <string.h>
#include "hardware/adc.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "pico/time.h"
#include "rtos/m33beatos.h"

#define ADCIN_COLD __attribute__((section(".text.flashcold.adcin"), noinline))

#define BLOCK_FRAMES 128u // 受け場 1 つ（1.33ms）
#define BLOCK_SAMPLES (BLOCK_FRAMES * 2u)
#define BLOCK_BYTES                                                            \
    (BLOCK_SAMPLES *                                                           \
     2u)             // 512 B。DMA の書き込みのリングで巻き戻すので 512 B に整列
#define RING_BITS 9u // log2(BLOCK_BYTES)
#define ADC_DIV 249.0f // 48MHz ÷ (1 + 249) = 192kS/s = 2 本 x 96kHz
#define ADCIN_CAPTURE_MAX                                                      \
    (96000u *                                                                  \
     10u) // 1 回の DMA で取れる上限（10 秒。録音用に 16384 から広げた）
#define DC_SHIFT                                                               \
    12 // 直流分の追いかけ（2^12 サンプル = 43ms、約 3.7Hz の高域通過）
#define IRQ_PRIO                                                               \
    0xE0 // いちばん低く（描画 0xC0・USB 0x80・ライン 0 を邪魔しない。ストリームに 10ms の余裕がある）

static bool active;
static volatile bool
    cap_busy; // adcin_capture の最中（2026-11-13 精査: ほかのタスクの単発・連続と混ざらない）
static int dma_a = -1, dma_b = -1;
static uint16_t *blk[2]; // SRAM（app_alloc、512 B 整列）
static int32_t dc_q8[2]; // 直流分（ADC の値 x 256）
static volatile uint32_t n_frames, n_dropped, n_over;
static volatile uint16_t peak[2];
static uint32_t last_underruns;

static inline int16_t clamp16(int32_t v) {
    return (((v > 32767) ? 32767 : ((v < -32768) ? -32768 : (int16_t)v)));
}

// 受け場 1 つ（128 フレーム）を 16 ビットに直してストリームへ。L, R の順（ラウンドロビンは選んだ組の低い方から始まる）
static void __not_in_flash_func(convert_block)(const uint16_t *src) {
    int16_t out[BLOCK_SAMPLES];
    uint16_t pk0 = peak[0], pk1 = peak[1];
    for (unsigned i = 0; (i < BLOCK_SAMPLES); (i += 2)) {
        for (unsigned c = 0; (c < 2); (c++)) {
            const int32_t x = (((int32_t)(src[(i + c)] & 0x0FFFu) << 8));
            dc_q8[c] += (((x - dc_q8[c]) >> DC_SHIFT));
            const int16_t y = clamp16(
                ((x - dc_q8[c]) >> 4)); // 12 ビット x 256 -> 16 ビット（x 16）
            out[(i + c)] = y;
            const uint16_t a = (uint16_t)((y < 0) ? (-(int32_t)y) : y);
            if ((c == 0)) {
                if ((a > pk0))
                    pk0 = a;
            } else {
                if ((a > pk1))
                    pk1 = a;
            }
        }
    }
    peak[0] = pk0;
    peak[1] = pk1;
    const unsigned w = audio_stream_write(out, BLOCK_FRAMES);
    n_frames += BLOCK_FRAMES;
    n_dropped += ((BLOCK_FRAMES - w));
}

static void __not_in_flash_func(adcin_irq)(void) {
    if ((adc_hw->fcs & ADC_FCS_OVER_BITS)) {
        n_over++;
        hw_set_bits((&adc_hw->fcs), ADC_FCS_OVER_BITS);
    } // 書くと下りる
    const uint32_t ints = dma_hw->ints1;
    if (((dma_a >= 0) && (ints & (1u << dma_a)))) {
        dma_hw->ints1 = ((1u << dma_a));
        if (active)
            convert_block(blk[0]);
    }
    if (((dma_b >= 0) && (ints & (1u << dma_b)))) {
        dma_hw->ints1 = ((1u << dma_b));
        if (active)
            convert_block(blk[1]);
    }
}

static ADCIN_COLD void setup_dma(int ch, uint16_t *dst, int chain) {
    dma_channel_config c = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size((&c), DMA_SIZE_16);
    channel_config_set_read_increment((&c), false);
    channel_config_set_write_increment((&c), true);
    channel_config_set_ring(
        (&c), true,
        RING_BITS); // 書き込み側を 512 B で巻き戻す（次に起動されたとき受け場の頭から）
    channel_config_set_dreq((&c), DREQ_ADC);
    channel_config_set_chain_to((&c), (uint)chain); // 埋めたら相方を起動する
    dma_channel_configure((uint)ch, (&c), dst, (&adc_hw->fifo), BLOCK_SAMPLES,
                          false);
}

bool adcin_pin_ok(unsigned pin) {
    if (((pin < ADC_BASE_PIN) || (pin >= (ADC_BASE_PIN + 8u))))
        return false;
    if (board_is_f())
        return ((((pin == 40u) || (pin == 41u)) || (pin == 42u)) ||
                (pin == 43u)); // F ボードの汎用 ADC
    return (((((pin == 40u) || (pin == 41u)) || (pin == 46u)) || (pin == 47u)));
}

bool adcin_pair_ok(unsigned pin_l, unsigned pin_r) {
    if (((!adcin_pin_ok(pin_l)) || (!adcin_pin_ok(pin_r))))
        return false;
    if (board_is_f())
        return false; // F ボードは連続取り込みをしない（単発の adcin_read だけ）
    if (((pin_l == 40u) && (pin_r == 41u)))
        return true; // C の A6/A7
    return (((board_is_c() && (pin_l == 46u)) &&
             (pin_r == 47u))); // C の専用 L/R（ADC6/7）
}

unsigned adcin_pin_list(uint8_t *out, unsigned max) {
    static const uint8_t c_pins[] = {40, 41, 46, 47};
    static const uint8_t f_pins[] = {40, 41, 42, 43};
    const uint8_t *pins = ((board_is_c() ? c_pins : f_pins));
    const unsigned n = 4u;
    if (out)
        for (unsigned i = 0; ((i < n) && (i < max)); (i++))
            out[i] = pins[i];
    return n;
}

int adcin_read(unsigned pin) {
    if ((!adcin_pin_ok(pin)))
        return -1;
    if ((active || cap_busy))
        return -2; // DMA が ADC を使っている
    const uint32_t save =
        save_and_disable_interrupts(); // ほかのタスクと select/read を混ぜない
    adc_init();
    adc_gpio_init(pin);
    adc_select_input((pin - ADC_BASE_PIN));
    (void)adc_read(); // 切り替え後の 1 回目は捨てる
    const uint16_t v = adc_read();
    restore_interrupts(save);
    return (int)(v & 0x0FFFu);
}

bool adcin_temperature_mc(int32_t *out) {
    if ((((!out) || active) || cap_busy))
        return false;
    const uint32_t save = save_and_disable_interrupts();
    adc_init();
    adc_set_temp_sensor_enabled(true);
    adc_select_input(ADC_TEMPERATURE_CHANNEL_NUM);
    (void)adc_read(); // 切り替え後の 1 回目は捨てる
    const uint16_t raw = adc_read();
    adc_set_temp_sensor_enabled(false);
    restore_interrupts(save);
    // RP2350 のデータシートの式: T = 27 - (ADC の電圧 - 0.706) / 0.001721
    const float volts = ((((float)raw * 3.3f) / 4096.0f));
    const float c = ((27.0f - ((volts - 0.706f) / 0.001721f)));
    *out = (int32_t)((c * 1000.0f) + ((c < 0.0f) ? -0.5f : 0.5f));
    return true;
}

int adcin_capture(unsigned pin_l, unsigned pin_r, uint16_t *out,
                  unsigned frames) {
    return adcin_capture_cancelable(pin_l, pin_r, out, frames, NULL);
}

// 【2026-11-27】止めの頼みで途中でやめられる形（cancel が true を返したら DMA を取り下げて -5）。以前は最大 10 秒、止めを見ずに待ち、
// adcrec.sgx を RSTOP / ESC で止められなかった（起動の試しで STOPFAIL）。取り下げてから戻るので、呼び手が受け場を返してもよい
int adcin_capture_cancelable(unsigned pin_l, unsigned pin_r, uint16_t *out,
                             unsigned frames, bool (*cancel)(void)) {
    if ((((!out) || (frames < 1u)) || (frames > ADCIN_CAPTURE_MAX)))
        return -1;
    if ((!board_has_audio()))
        return -4; // F ボード: 音の連続取り込みはしない
    if ((!adcin_pair_ok(pin_l, pin_r)))
        return -1;
    {
        const uint32_t save =
            save_and_disable_interrupts(); // 印を確かめて立てるのを 1 つに（呼び手は core1 のタスク）
        const bool busy = ((active || cap_busy));
        if ((!busy))
            cap_busy = true;
        restore_interrupts(save);
        if (busy)
            return -2;
    }
    const int ch = dma_claim_unused_channel(false);
    if ((ch < 0)) {
        cap_busy = false;
        return -3;
    }
    const unsigned samples = ((frames * 2u));
    adc_init();
    adc_gpio_init(pin_l);
    adc_gpio_init(pin_r);
    adc_select_input((pin_l - ADC_BASE_PIN));
    adc_set_round_robin(
        ((1u << (pin_l - ADC_BASE_PIN)) | (1u << (pin_r - ADC_BASE_PIN))));
    adc_fifo_setup(true, true, 1, false, false);
    adc_set_clkdiv(ADC_DIV);
    adc_fifo_drain();
    dma_channel_config c = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size((&c), DMA_SIZE_16);
    channel_config_set_read_increment((&c), false);
    channel_config_set_write_increment((&c), true);
    channel_config_set_dreq((&c), DREQ_ADC);
    dma_channel_configure((uint)ch, (&c), out, (&adc_hw->fifo), samples, true);
    adc_run(true);
    // 待ちに上限（192kS/s で 1 標本約 5.2µs。倍 + 100ms）。タスクからは眠って待つ（以前は空回りで core1 を塞いだ）
    const uint64_t deadline =
        (((time_us_64() + ((uint64_t)samples * 11u)) + 100000u));
    const bool can_sleep =
        (((mb_self() != NULL) && (__get_current_exception() == 0u)));
    bool timed_out = false, canceled = false;
    while (dma_channel_is_busy((uint)ch)) {
        if ((time_us_64() > deadline)) {
            timed_out = true;
            break;
        }
        if ((cancel && cancel())) {
            canceled = true;
            break;
        }
        if (can_sleep)
            (void)mb_sleep_us(1000);
    }
    if ((timed_out || canceled))
        dma_channel_abort((uint)ch);
    adc_run(false);
    adc_fifo_setup(false, false, 0, false, false);
    adc_fifo_drain();
    adc_set_round_robin(0);
    dma_channel_unclaim((uint)ch);
    cap_busy = false;
    return ((canceled ? -5 : (timed_out ? -4 : 0)));
}

ADCIN_COLD const char *adcin_start(void) {
    return adcin_start_pins(board_adc_left_pin(), board_adc_right_pin());
}

ADCIN_COLD const char *adcin_start_pins(unsigned pin_l, unsigned pin_r) {
    if ((!board_has_audio()))
        return "no audio"; // F ボードは音を出さない（ピンより先に理由を返す）
    if ((!adcin_pair_ok(pin_l, pin_r)))
        return "bad ADC pins";
    if ((active || cap_busy))
        return "already running";
    if ((audio_voice_count() == 0))
        return "no audio";
    if (audio_stream_active())
        return "audio is busy (stop the CD first)";
    blk[0] = app_alloc((BLOCK_BYTES * 2u), (BLOCK_BYTES * 2u),
                       "adc in"); // 2 つを続けて取る（それぞれ 512 B 整列）
    if ((!blk[0]))
        return "no memory";
    blk[1] = ((blk[0] + BLOCK_SAMPLES));
    dma_a = dma_claim_unused_channel(false);
    dma_b = dma_claim_unused_channel(false);
    if (((dma_a < 0) || (dma_b < 0))) {
        if ((dma_a >= 0))
            dma_channel_unclaim((uint)dma_a);
        if ((dma_b >= 0))
            dma_channel_unclaim((uint)dma_b);
        dma_a = ((dma_b = -1));
        app_free(blk[0]);
        blk[0] = ((blk[1] = NULL));
        return "no free DMA channel";
    }

    adc_init();
    adc_gpio_init(pin_l);
    adc_gpio_init(pin_r);
    adc_select_input((
        pin_l - ADC_BASE_PIN)); // ラウンドロビンは先頭から始まる -> 偶数番 = 左
    adc_set_round_robin(
        ((1u << (pin_l - ADC_BASE_PIN)) | (1u << (pin_r - ADC_BASE_PIN))));
    adc_fifo_setup(
        true, true, 1, false,
        false); // FIFO に積む・DMA の要求・1 つで要求・エラーの印なし・12 ビットのまま
    adc_set_clkdiv(ADC_DIV);
    adc_fifo_drain();

    dc_q8[0] =
        ((dc_q8[1] = ((2048 << 8)))); // 真ん中から（始めのポツ音を小さく）
    n_frames = ((n_dropped = ((n_over = 0))));
    peak[0] = ((peak[1] = 0));

    setup_dma(dma_a, blk[0], dma_b);
    setup_dma(dma_b, blk[1], dma_a);
    dma_hw->ints1 = (((1u << dma_a) | (1u << dma_b)));
    dma_channel_set_irq1_enabled((uint)dma_a, true);
    dma_channel_set_irq1_enabled((uint)dma_b, true);
    static bool
        installed; // 受け口は一度だけ登録して外さない（irq_remove_handler は SRAM に 492 B 入るので使わない）
    if ((!installed)) {
        irq_set_exclusive_handler(DMA_IRQ_1, adcin_irq);
        installed = true;
    }
    irq_set_priority(DMA_IRQ_1, IRQ_PRIO);
    irq_set_enabled(DMA_IRQ_1, true);

    active = true; // 失敗したら adcin_stop で片づける
    if ((!audio_stream_start(
            0, ADCIN_RATE_HZ))) { // ボイス 0（ほかのボイスは無音になる）
        adcin_stop();
        return "no memory for the audio stream";
    }
    // 先に無音を 512 フレーム（5.3ms）書いて先行を作る。取り込みと再生は同じ速さなので、最初の先行がずっと続く。
    // 書き足しは 1.33ms ごとで、先行が 1 ブロック（128 フレーム）だけだと割り込みが少し遅れただけで途切れた（26 秒で 4 回）
    // 無音は受け場（まだ DMA を始めていない）を 0 で埋めて使う（定数の表を置くと SRAM に 512 B 入る）
    memset(blk[0], 0, (BLOCK_BYTES * 2u));
    for (unsigned k = 0; (k < 2); (k++))
        audio_stream_write((const int16_t *)(const void *)blk[0],
                           (BLOCK_FRAMES * 2u));
    active = true;
    dma_channel_start((uint)dma_a);
    adc_run(true);
    return NULL; // ログは呼び出し側（アプリ時間の中で printf しない）
}

ADCIN_COLD void adcin_stop(void) {
    if ((!active))
        return;
    adc_run(false);
    active = false;
    // 相方を起動し合っているので、鎖を切ってから止める（自分自身へ鎖をつなぐ = 鎖なし）
    hw_write_masked((&dma_hw->ch[dma_a].al1_ctrl),
                    (uint)dma_a << DMA_CH0_CTRL_TRIG_CHAIN_TO_LSB,
                    DMA_CH0_CTRL_TRIG_CHAIN_TO_BITS);
    hw_write_masked((&dma_hw->ch[dma_b].al1_ctrl),
                    (uint)dma_b << DMA_CH0_CTRL_TRIG_CHAIN_TO_LSB,
                    DMA_CH0_CTRL_TRIG_CHAIN_TO_BITS);
    dma_channel_abort((uint)dma_a);
    dma_channel_abort((uint)dma_b);
    irq_set_enabled(DMA_IRQ_1, false);
    dma_channel_set_irq1_enabled((uint)dma_a, false);
    dma_channel_set_irq1_enabled((uint)dma_b, false);
    dma_hw->ints1 = (((1u << dma_a) | (1u << dma_b)));
    dma_channel_unclaim((uint)dma_a);
    dma_channel_unclaim((uint)dma_b);
    dma_a = ((dma_b = -1));
    adc_fifo_setup(false, false, 0, false, false);
    adc_fifo_drain();
    adc_set_round_robin(0);
    last_underruns =
        audio_stream_underruns; // 止めたあとも adcin_stats で読めるように
    audio_stream_stop();
    app_free(blk[0]);
    blk[0] = ((blk[1] = NULL));
}

bool adcin_active(void) {
    return active;
}

void adcin_stats(adcin_stats_t *s) {
    s->frames = n_frames;
    s->dropped = n_dropped;
    s->underruns = ((active ? audio_stream_underruns : last_underruns));
    s->fifo_over = n_over;
    s->peak[0] = peak[0];
    s->peak[1] = peak[1];
    peak[0] = ((peak[1] = 0));
    s->dc[0] = (uint16_t)(dc_q8[0] >> 8);
    s->dc[1] = (uint16_t)(dc_q8[1] >> 8);
}
