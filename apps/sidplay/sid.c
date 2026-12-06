// SID の合成（SPEC_sidplay.md §5.3）。
// 2026-11-22 作り直し（音の質）: 波形を真ん中 0 にした（ゲートの入り切りの段差をなくす）、6581 は全体の音量で出力の直流が動く
// （$D418 のデジタルの標本が鳴る）、重ねの波形は AND、同期は相手の bit23 の立ち上がり（相手は声 1 なら声 3 の輪）、
// リングは三角の最上位ビットに相手の bit23 を XOR、テストのビット、エンベロープは実機の数えの周期（減衰・リリースは
// 段ごとに 1・2・4・8・16・30 倍遅くなる指数）、3 声目を切るのは直の道だけ、$D41B は 3 声目の波形の上位 8 ビット。
// 数えの周期と指数の段の値は、SID のデータシートと公開の解析の結果（事実の値）。コードは自分で書いた。
#include "sid.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// エンベロープの 1 段を進めるサイクル（設定 0..15）。アタックは 255 段で 2ms〜8s、減衰・リリースは指数で約 3 倍
static const uint16_t env_period[16] = {9,    32,    63,    95,   149,  220,
                                        267,  313,   392,   977,  1954, 3126,
                                        3907, 11720, 19532, 31251};

// 6581 フィルターの典型的な S 字カットオフ曲線（11bit fc を 128 刻みの 17 点で区分線形補間、単位 Hz）
// 8580 は直線、6581 は低域オフセット＋中域の急峻な立ち上がり＋高域の緩やかな飽和を持つ
static const float fc_6581_hz[17] = {
    220.0f,  240.0f,   280.0f,   360.0f,   500.0f,  720.0f,
    1050.0f, 1550.0f,  2300.0f,  3500.0f,  5200.0f, 7200.0f,
    9200.0f, 11000.0f, 12400.0f, 13400.0f, 14200.0f};

// 6581 は声の出力に直流が乗り、全体の音量のレジスタが変わると出力が段で動く（デジタルの標本の仕組み）。8580 はとても小さい
#define BIAS_6581 (3 * 2048 * 255 / 3)
#define BIAS_8580 (3 * 2048 * 255 / 60)

void sid_init(sid_t *s, double clock, double rate, int model) {
    memset(s, 0, sizeof *s);
    s->clock = clock;
    s->rate = rate;
    s->model = model;
    s->cps_q16 = (uint32_t)(((clock / rate) * 65536.0) + 0.5);
    s->vol = 15;
    s->fcoef = 0.1f;
    sid_reset(s);
}

void sid_reset(sid_t *s) {
    for (unsigned i = 0; (i < SID_VOICES); (i++)) {
        s->v[i].acc = 0;
        s->v[i].env_q8 = 0;
        s->v[i].env_cnt = 0;
        s->v[i].env_frac = 0;
        s->v[i].exp_cnt = 0;
        s->v[i].state = 3;
        s->v[i].lfsr = 0x7FFFFF;
        s->v[i].msb = ((s->v[i].msb_rose = 0));
    }
    s->flp = ((s->fbp = 0));
}

static void update_step(sid_t *s, unsigned i) {
    const double step =
        (((((double)s->v[i].freq * s->clock) / s->rate) * 256.0));
    s->v[i].step = (uint32_t)(step + 0.5);
}

static void update_filter(sid_t *s) {
    double hz;
    if ((s->model == 2)) {
        hz = ((20.0 +
               (12480.0 * (s->fc / 2047.0)))); // 8580 はほぼ直線（11 ビット）
    } else {
        const unsigned idx = ((s->fc >> 7)); // 0..15
        const float frac = (((float)(s->fc & 127u) / 128.0f));
        hz = (double)(fc_6581_hz[idx] +
                      ((fc_6581_hz[(idx + 1)] - fc_6581_hz[idx]) * frac));
    }
    // SVF は 2 倍オーバーサンプリング（1 標本あたり 2 段）で回すため 2 * rate で係数を求める
    double f = ((2.0 * sin(((M_PI * hz) / (2.0 * s->rate)))));
    if ((f > 0.85))
        f = 0.85;
    if ((f < 0.0))
        f = 0.0;
    s->fcoef = (float)f;
}

void sid_write(sid_t *s, uint16_t addr, uint8_t v) {
    addr &= 0x1F;
    s->reg[addr] = v;
    if ((addr <= 0x14)) {
        const unsigned i = ((addr / 7));
        const unsigned r = ((addr % 7));
        switch (r) {
        case 0:
            s->v[i].freq = (uint16_t)((s->v[i].freq & 0xFF00) | v);
            update_step(s, i);
            break;
        case 1:
            s->v[i].freq = (uint16_t)((s->v[i].freq & 0x00FF) | (v << 8));
            update_step(s, i);
            break;
        case 2:
            s->v[i].pw = (uint16_t)((s->v[i].pw & 0x0F00) | v);
            break;
        case 3:
            s->v[i].pw = (uint16_t)((s->v[i].pw & 0x00FF) | ((v & 0x0F) << 8));
            break;
        case 4: {
            const uint8_t old = s->v[i].ctrl;
            s->v[i].ctrl = v;
            if (((v & 1) && (!(old & 1))))
                s->v[i].state =
                    0; // ゲート ON -> アタック（いまの値から上がる）
            else if (((!(v & 1)) && (old & 1)))
                s->v[i].state = 3; // ゲート OFF -> リリース
            if ((v &
                 0x08)) { // テストのビット: 累算器を 0 に止め、ノイズを初めに戻す
                s->v[i].acc = 0;
                s->v[i].lfsr = 0x7FFFFF;
            }
        } break;
        case 5:
            s->v[i].ad = v;
            break;
        case 6:
            s->v[i].sr = v;
            break;
        }
    } else if ((addr == 0x15)) {
        s->fc = (uint16_t)((s->fc & 0x07F8) | (v & 7));
        update_filter(s);
    } else if ((addr == 0x16)) {
        s->fc = (uint16_t)((s->fc & 0x0007) | (v << 3));
        update_filter(s);
    } else if ((addr == 0x17)) {
        s->res = ((v >> 4));
        s->filt_en = ((v & 7));
    } else if ((addr == 0x18)) {
        s->vol = ((v & 15));
        s->filt_mode = ((v & 0x70));
    }
}

// 声 i の波形（0..4095、エンベロープを掛ける前）
static inline uint16_t wave_of(const sid_t *s, unsigned i) {
    const uint32_t acc24 = (((s->v[i].acc >> 8) & 0xFFFFFF));
    const uint8_t ctrl = s->v[i].ctrl;
    const unsigned src =
        (((i + 2u) % 3u)); // 同期・リングの相手（声 1 には声 3）
    uint16_t out = 0xFFF;
    bool any = false;
    if ((ctrl & 0x10)) { // 三角（リングなら最上位ビットに相手の bit23 を XOR）
        uint32_t a = acc24;
        if (((ctrl & 0x04) && s->v[src].msb))
            a ^= 0x800000;
        uint16_t t = (uint16_t)((acc24 >> 11) & 0xFFF);
        if ((a & 0x800000))
            t = (uint16_t)((~t) & 0xFFF);
        out &= t;
        any = true;
    }
    if ((ctrl & 0x20)) {
        out &= (uint16_t)(acc24 >> 12);
        any = true;
    }                    // のこぎり
    if ((ctrl & 0x40)) { // 矩形（テストのビットの間は上がりっぱなし）
        const bool hi = (((ctrl & 0x08) || ((acc24 >> 12) >= s->v[i].pw)));
        out &= ((hi ? 0xFFF : 0));
        any = true;
    }
    if ((ctrl & 0x80)) { // ノイズ（LFSR の 8 本のビットから 8 ビット）
        const uint32_t r = s->v[i].lfsr;
        const uint16_t n = (uint16_t)((((((((((r >> 22) & 1) << 11) |
                                            (((r >> 20) & 1) << 10)) |
                                           (((r >> 16) & 1) << 9)) |
                                          (((r >> 13) & 1) << 8)) |
                                         (((r >> 11) & 1) << 7)) |
                                        (((r >> 7) & 1) << 6)) |
                                       (((r >> 4) & 1) << 5)) |
                                      (((r >> 2) & 1) << 4));
        out &= n;
        any = true;
    }
    return ((any ? out : 0));
}

uint8_t sid_read(sid_t *s, uint16_t addr) {
    if (((addr & 0x1F) == 0x1B))
        return (uint8_t)(wave_of(s, 2) >> 4); // 3 声目の波形
    if (((addr & 0x1F) == 0x1C))
        return (uint8_t)(s->v[2].env_q8 >> 8); // 3 声目のエンベロープ
    return 0;
}

static inline void advance(sid_t *s, unsigned i) {
    if ((s->v[i].ctrl & 0x08)) {
        s->v[i].msb_rose = 0;
        return;
    } // テストのビットの間は止まる
    const uint8_t old_msb = s->v[i].msb;
    s->v[i].acc += s->v[i].step;
    // ノイズの LFSR はオシレーターの bit19 の立ち上がりで進む
    const uint32_t ph = (((s->v[i].acc >> 8) & 0xFFFFFF));
    const bool b19 = (((ph & 0x80000) != 0));
    if ((b19 && (!s->v[i].noise_prev))) {
        if (((s->v[i].ctrl & 0x80) && (s->v[i].ctrl & 0x70))) {
            // ノイズの閉じ込め: ノイズと他の波形を同時に選ぶと出力線の結合で LFSR が 0 に引き込まれロックアップする
            // （テストビット 0x08 を立てるまで復帰しない）
            s->v[i].lfsr = (((s->v[i].lfsr << 1) & 0x7FFFFF));
            s->v[i].lfsr &= (~(0x544888u));
        } else {
            const uint32_t bit =
                ((((s->v[i].lfsr >> 22) ^ (s->v[i].lfsr >> 17)) & 1u));
            s->v[i].lfsr = ((((s->v[i].lfsr << 1) | bit) & 0x7FFFFF));
        }
    }
    s->v[i].noise_prev = ((b19 ? 1 : 0));
    s->v[i].msb = (uint8_t)((s->v[i].acc >> 31) & 1); // 24 ビットの bit23
    s->v[i].msb_rose = (uint8_t)((!old_msb) && s->v[i].msb);
}

// エンベロープ: 15bit レートカウンタ（0..32767）を 1 標本ぶん進める。
// 周期が縮んで env_cnt が新しい period を超えてしまった場合は 32768 まで巻き戻ってから一致する（ADSR delay bug）。
static inline void envelope(sid_t *s, unsigned i) {
    unsigned env = ((s->v[i].env_q8 >> 8));
    const uint8_t st = s->v[i].state;
    const uint32_t total_q16 = ((s->v[i].env_frac + s->cps_q16));
    uint32_t cyc = ((total_q16 >> 16));
    s->v[i].env_frac = ((total_q16 & 0xFFFFu));

    if ((st == 2)) {
        // サステイン中もハードのレートカウンタ自体は回り続ける
        s->v[i].env_cnt = (((s->v[i].env_cnt + cyc) & 0x7FFFu));
        return;
    }
    const unsigned set =
        (((st == 0) ? (s->v[i].ad >> 4)
                    : ((st == 1) ? (s->v[i].ad & 15) : (s->v[i].sr & 15))));
    const uint32_t period = env_period[set];
    while ((cyc > 0)) {
        const uint32_t cnt = s->v[i].env_cnt;
        uint32_t to_match;
        if ((cnt < period))
            to_match = ((period - cnt));
        else
            to_match = (((32768u - cnt) +
                         period)); // ADSR 巻き戻り（最大 32768 サイクル遅延）

        if ((cyc < to_match)) {
            s->v[i].env_cnt = (((cnt + cyc) & 0x7FFFu));
            break;
        }
        cyc -= to_match;
        s->v[i].env_cnt = 0;

        unsigned div = 1;
        if ((st != 0)) { // 減衰・リリースは低い所ほど遅い（指数の近似）
            if ((env < 6))
                div = 30;
            else if ((env < 14))
                div = 16;
            else if ((env < 26))
                div = 8;
            else if ((env < 54))
                div = 4;
            else if ((env < 93))
                div = 2;
        }
        if (((++s->v[i].exp_cnt) < div))
            continue;
        s->v[i].exp_cnt = 0;

        if ((st == 0)) {
            if ((env < 255))
                env++;
            if ((env >= 255)) {
                s->v[i].state = 1;
                break;
            } // 次の標本から減衰
        } else if ((st == 1)) {
            const unsigned sus = (((unsigned)(s->v[i].sr >> 4) * 17u));
            if ((env > sus))
                env--;
            if ((env <= sus)) {
                s->v[i].state = 2;
                break;
            }
        } else {
            if ((env > 0))
                env--;
            if ((env == 0))
                break;
        }
    }
    s->v[i].env_q8 = ((env << 8));
}

int32_t sid_render(sid_t *s) {
    for (unsigned i = 0; (i < SID_VOICES); (i++))
        advance(s, i);
    for (unsigned i = 0; (i < SID_VOICES);
         (i++)) { // 同期: 相手の bit23 が立ち上がったら 0 へ
        const unsigned src = (((i + 2u) % 3u));
        if (((s->v[i].ctrl & 0x02) && s->v[src].msb_rose))
            s->v[i].acc = 0;
    }
    int32_t direct = 0, filtered = 0;
    for (unsigned i = 0; (i < SID_VOICES); (i++)) {
        envelope(s, i);
        if ((s->mute_mask & (1 << i)))
            continue;
        const int32_t w = (((int32_t)wave_of(s, i) - 2048));      // 真ん中 0
        const int32_t v = ((w * (int32_t)(s->v[i].env_q8 >> 8))); // ±2048*255
        if ((s->filt_en & (1 << i)))
            filtered += v;
        else if ((!((i == 2) && (s->reg[0x18] & 0x80))))
            direct += v; // 3 声目を切るのは直の道だけ
    }
    if (s->filt_mode) {
        // 8580 は共振が鋭く、6581 はやや緩やか。2 倍オーバーサンプリング SVF で高域カットオフも安定動作させる
        const float q =
            (((s->model == 2) ? (1.0f / (0.707f + ((float)s->res * 0.25f)))
                              : (1.0f / (0.707f + ((float)s->res * 0.14f)))));
        const float in = (((float)filtered / 255.0f));
        float hp = 0.0f;
        for (int step = 0; (step < 2); (step++)) {
            hp = (((in - s->flp) - (q * s->fbp)));
            s->fbp += ((s->fcoef * hp));
            s->flp += ((s->fcoef * s->fbp));
        }
        float out = 0;
        if ((s->filt_mode & 0x10))
            out += s->flp;
        if ((s->filt_mode & 0x20))
            out += s->fbp;
        if ((s->filt_mode & 0x40))
            out += hp;
        direct += (int32_t)(out * 255.0f);
    } else if (s->filt_en) {
        // モードを選ばずにフィルターへ送った声は、実機では出ない（どの出口もつながっていない）
    }
    // 直流（6581 は大きい）を足してから全体の音量を掛ける。音量のレジスタの段がそのまま出力の段になる
    const int32_t bias = (((s->model == 2) ? BIAS_8580 : BIAS_6581));
    int64_t o = ((((int64_t)(direct + bias) * 32767) * (int64_t)s->vol));
    o /= (((((int64_t)3 * 2048) * 255) * 15));
    // 実機はコンデンサで直流を切るので、1 極の高通で中心を 0 にする（約 16Hz）
    const float x = (float)o;
    const float y = (((x - s->dc_x) + (0.9977f * s->dc_y)));
    s->dc_x = x;
    s->dc_y = y;
    if ((y > 32767.0f))
        return 32767;
    if ((y < -32768.0f))
        return -32768;
    return (int32_t)y;
}
