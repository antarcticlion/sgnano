// シーケンサー（2026-10-18、SPEC_sound.md）。説明は sndseq.h
//
// 時刻: tick T の出来事の時刻 = 曲の頭 + base_us + (T - base_tick) x tempo / div、をテンポの倍率で割る。テンポが変わったら
// base を付け替える。曲の頭の時刻（start_us）は、一時停止・テンポの倍率の変更のときに付け替えて、位置を保つ。
// SGT は曲データの order / pattern を直接読み、1 tick = 2,500,000 / BPM µs、1 行 = speed tick で進める。
// ポートの割り当ては、BGM が 16 チャンネル分、効果音のフレーズが指定のポート 1 つ。SGT は 4 トラックに 4 ポート。
#include "audio/sndseq.h"
#include "audio/sndmgr.h"
#include "audio/audio.h"
#include <stdio.h>
#include <string.h>
#ifdef PICO_ON_DEVICE
#include "midi/midi.h"
#else
static inline unsigned midi_write(const uint8_t *b, unsigned n) {
    (void)b;
    (void)n;
    return 0;
}
#endif

#ifdef PICO_ON_DEVICE
#include "pico.h"
#include "m33beatos.h"
#include "mem/vmem.h"
#else
#define __in_flash(x)
#endif
#ifndef __in_flash // 解析の道具（cppcheck）が pico-sdk の定義を広げないとき（timing.c と同じ）
#define __in_flash(group)
#endif

#define PCT_SCALE(p, us) ((us) * 100u / (p)->pct)

// ---- GM の音色 -> 波形・ADSR（MIDI の値）----
// 8 つずつの家族ごとに決め、曲に出てくるものなどを手で直した（WTF4CH.mid: 56 トランペット・40 バイオリン・60 ホルン・41 ビオラ・58 チューバ）。
// 波形は AUDIO_WAVE_*（0 正弦・1 三角・2 のこぎり・3 矩形・4 25% パルス・5 オルガン）
#define W_SIN AUDIO_WAVE_SINE
#define W_TRI AUDIO_WAVE_TRIANGLE
#define W_SAW AUDIO_WAVE_SAW
#define W_SQR AUDIO_WAVE_SQUARE
#define W_P25 AUDIO_WAVE_PULSE25
#define W_ORG AUDIO_WAVE_ORGAN
#define F8(w, a, d, s, r)                                                      \
    {w, a, d, s, r}, {w, a, d, s, r}, {w, a, d, s, r}, {w, a, d, s, r},        \
        {w, a, d, s, r}, {w, a, d, s, r}, {w, a, d, s, r}, {                   \
        w, a, d, s, r                                                          \
    }
const seq_patch_t seq_gm_patch[128] __in_flash("snd") = {
    F8(W_TRI, 0, 70, 0, 50),    //   0 ピアノ: 減衰する
    F8(W_SIN, 0, 60, 0, 45),    //   8 クロマチック・パーカッション
    F8(W_ORG, 0, 0, 127, 12),   //  16 オルガン
    F8(W_P25, 0, 62, 20, 30),   //  24 ギター
    F8(W_SAW, 0, 55, 70, 15),   //  32 ベース
    F8(W_SAW, 34, 40, 105, 36), //  40 ストリングス（40 バイオリン・41 ビオラ）
    F8(W_SAW, 46, 40, 100, 46), //  48 アンサンブル
    F8(W_SAW, 14, 34, 100, 22), //  56 ブラス（56 トランペット）
    F8(W_SQR, 12, 30, 100, 20), //  64 リード
    F8(W_SIN, 18, 20, 110, 22), //  72 パイプ
    F8(W_SQR, 0, 20, 110, 16),  //  80 シンセ・リード
    F8(W_TRI, 62, 50, 100, 60), //  88 シンセ・パッド
    F8(W_SIN, 40, 60, 80, 60),  //  96 シンセ・効果
    F8(W_P25, 0, 55, 30, 30),   // 104 民族楽器
    F8(W_SIN, 0, 40, 0, 30),    // 112 打楽器
    F8(W_SQR, 0, 50, 0, 40),    // 120 効果音
};

// 個別の手直し（const の表に後から重ねる）
seq_patch_t seq_patch_of(unsigned prog) {
    seq_patch_t p = seq_gm_patch[(prog & 127u)];
    switch ((prog & 127u)) {
    case 58:
        p.wave = W_TRI;
        p.a = 16;
        p.d = 30;
        p.s = 110;
        p.r = 20;
        break; // チューバ: やわらかく
    case 60:
        p.wave = W_TRI;
        p.a = 22;
        p.d = 30;
        p.s = 105;
        p.r = 26;
        break; // ホルン
    case 57:
        p.wave = W_SAW;
        p.a = 18;
        break; // トロンボーン
    case 33:
    case 34:
        p.wave = W_TRI;
        p.d = 50;
        p.s = 50;
        break; // フィンガー・ピック・ベース
    case 19:
        p.wave = W_ORG;
        p.a = 20;
        p.r = 30;
        break; // チャーチ・オルガン
    case 73:
        p.wave = W_SIN;
        p.a = 12;
        break; // フルート
    default:
        break;
    }
    return p;
}

// ---- チャンネルとポート ----
typedef struct {
    uint8_t prog, vol, expr, pan, range, rpn_msb, rpn_lsb;
    bool sustain;
    int16_t bend;
} mch_t;
typedef struct {
    int8_t player, mch; // -1 = 空き
    uint8_t note, vel;
    bool on, held; // 鳴っている（ゲートが開いている）、サステインで持っている
    uint32_t age;
    int16_t patch; // いま設定している音色（-1 = 未設定）
    int16_t bend;
    uint8_t range; // いま設定しているピッチベンド（同じなら送らない）
} voice_t;

static mch_t mch[SEQ_PLAYERS][16];
static voice_t vo[AUDIO_MAX_VOICES];
static uint32_t age_n;
static uint16_t reserved;  // BGM に使わせないポート（ビット）
static uint16_t sfx_owned; // 効果音が占有しているポート
static bool bgm_on[SEQ_PLAYERS]
                  [16]; // BGM のチャンネルが音を出している（声が無くても追う）
static uint8_t bgm_note[SEQ_PLAYERS][16];
static uint8_t bgm_vel[SEQ_PLAYERS][16];
typedef struct {
    bool valid;
    uint8_t mch;
} bgm_saved_t;
static bgm_saved_t
    bgm_saved[AUDIO_MAX_VOICES]; // 効果音にポートを貸した BGM のチャンネル
static int8_t
    last_mch[AUDIO_MAX_VOICES]; // そのポートを最後に使った BGM のチャンネル
static int8_t home_port[16]; // BGM のチャンネルごとの固定ポート（-1 = 未割当）

#ifdef SNDSEQ_HOST_TEST
// ホストの試験用: いま音を出しているポートの MIDI チャンネル（-1 = 空き）
int seq_debug_voice_mch(unsigned v) {
    return ((((v < AUDIO_MAX_VOICES) && (vo[v].on || vo[v].held)) ? vo[v].mch
                                                                  : -1));
}
#endif

static void mch_reset(mch_t *c) {
    c->vol = 100;
    c->expr = 127;
    c->pan = 64;
    c->range = 2;
    c->rpn_msb = ((c->rpn_lsb = 127));
    c->sustain = false;
    c->bend = 0;
}

void seq_engine_reset(void) {
    for (unsigned p = 0; (p < SEQ_PLAYERS); (p++))
        for (unsigned c = 0; (c < 16); (c++)) {
            mch[p][c].prog = 0;
            mch_reset((&mch[p][c]));
            bgm_on[p][c] = false;
            bgm_note[p][c] = ((bgm_vel[p][c] = 0));
        }
    for (unsigned c = 0; (c < 16); (c++))
        home_port[c] = -1;
    for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++)) {
        vo[v].player = ((vo[v].mch = -1));
        vo[v].on = ((vo[v].held = false));
        vo[v].patch = -1;
        vo[v].bend = 0;
        vo[v].range = 2;
        vo[v].vel = 0;
        bgm_saved[v].valid = false;
        last_mch[v] = -1;
    }
    sfx_owned = 0;
}

// ---- 外部 MIDI（2026-11-11）----
// BGM（player 0）のチャンネルイベントを、そのまま MIDI OUT へ写す。チャンネルは 0..15 を
// そのまま出し、必要なら sndseq_midi_channel() で別のチャンネルへ移す（-1 で送らない）。
static volatile bool midi_out;
static volatile int8_t midi_map[16] = {0, 1, 2,  3,  4,  5,  6,  7,
                                       8, 9, 10, 11, 12, 13, 14, 15};

static void midi_all_notes_off(void) {
    for (unsigned ch = 0; (ch < 16u); (ch++)) {
        const uint8_t m[3] = {(uint8_t)(0xB0u | ch), 123u, 0u};
        (void)midi_write(m, 3);
        const uint8_t r[3] = {(uint8_t)(0xB0u | ch), 121u, 0u};
        (void)midi_write(r, 3);
    }
}
void sndseq_midi_out(bool on) {
    if ((midi_out && (!on)))
        midi_all_notes_off();
    midi_out = on;
}
bool sndseq_midi_out_enabled(void) {
    return midi_out;
}
void sndseq_midi_channel(unsigned src, int dst) {
    if ((src >= 16u))
        return;
    if ((dst < -1))
        dst = -1;
    if ((dst > 15))
        dst = 15;
    midi_map[src] = (int8_t)dst;
}
static void midi_mirror(uint8_t st, uint8_t a, uint8_t b) {
    if ((!midi_out))
        return;
    const unsigned hi = ((st & 0xF0u)), ch = ((st & 15u));
    if (((hi < 0x80u) || (hi > 0xE0u)))
        return;
    const int dst = midi_map[ch];
    if ((dst < 0))
        return;
    const uint8_t m[3] = {(uint8_t)(hi | (unsigned)dst), a, b};
    const unsigned n = ((((hi == 0xC0u) || (hi == 0xD0u)) ? 2u : 3u));
    (void)midi_write(m, n);
}

static void voice_release(unsigned v);
static void note_on(unsigned pi, const seq_player_t *p, unsigned ch,
                    unsigned note, unsigned vel);
static void bgm_restore(unsigned v);

// ポートを BGM に使わせない / 返す（2026-10-29）。
// on にしたとき、そのポートで BGM が鳴っていたら、いま止めて返す。効果音がすぐ使えるようにするため。
// BGM が 4 チャンネル・効果音が 1 本のとき、起動時から固定で 1 ポートを空けると BGM が 3 声になり、
// 1 チャンネルが欠ける。効果音の間だけ借りて、終わったら返す使い方をできるようにする。
void seq_set_reserved(unsigned voice, bool on) {
    if ((voice >= AUDIO_MAX_VOICES))
        return;
    const uint16_t bit = (uint16_t)(1u << voice);
    if (on) {
        if ((!(reserved &
               bit))) { // 効果音が重なっても、最初に借りたときのチャンネルを保つ
            bgm_saved[voice].valid = false;
            if (((vo[voice].player == 0) && (vo[voice].on || vo[voice].held))) {
                bgm_saved[voice] = (bgm_saved_t){true, (uint8_t)vo[voice].mch};
                voice_release(voice);
                vo[voice].player = ((vo[voice].mch = -1));
            } else if ((last_mch[voice] >= 0)) {
                // 効果音が始まった瞬間にこのポートが空でも、最後にこのポートを使った
                // BGM チャンネルを貸出中は黙らせる（残り 3 声、とくにベースを守る）。
                bgm_saved[voice] =
                    (bgm_saved_t){true, (uint8_t)last_mch[voice]};
            }
        }
        reserved |= bit;
    } else {
        if ((reserved & bit)) {
            reserved &= (uint16_t)(~bit);
            if ((!(sfx_owned &
                   bit))) { // 効果音のフレーズがまだ使っているなら触らない
                snd_set_mode(voice,
                             SND_MODE_WT); // ノイズの効果音が残したモードを戻す
                vo[voice].patch = -1; // 次の BGM の音で波形・ADSR を送り直す
                bgm_restore(voice);   // 貸す前に鳴っていた音をすぐ戻す
            }
        }
    }
}

static void voice_release(unsigned v) {
    if ((vo[v].on || vo[v].held))
        snd_note_off(v);
    vo[v].on = ((vo[v].held = false));
}

// 効果音へ貸したポートを BGM に返す。貸したチャンネルがまだ音を出していれば、
// いまのノート（効果音の間に来た新しいノートを含む）を鳴らし直す。
static void bgm_restore(unsigned v) {
    if ((!bgm_saved[v].valid))
        return;
    if (((reserved | sfx_owned) & (1u << v)))
        return; // まだ貸している
    const uint8_t m = bgm_saved[v].mch;
    bgm_saved[v].valid = false;
    if (((m >= 16u) || (!bgm_on[0][m])))
        return; // チャンネルはもう音を出していない
    for (unsigned i = 0; (i < snd_port_count());
         (i++)) // ほかのポートですでに鳴っているなら重ねない
        if (((((vo[i].player == 0) && (vo[i].mch == (int8_t)m)) &&
              (vo[i].note == bgm_note[0][m])) &&
             (vo[i].on || vo[i].held)))
            return;
    seq_player_t tmp;
    memset((&tmp), 0, sizeof tmp);
    tmp.voice = (int8_t)v;
    note_on(0, (&tmp), m, bgm_note[0][m], bgm_vel[0][m]);
}

static void apply_levels(unsigned v, const mch_t *c) {
    snd_volume(v, c->vol);
    snd_expression(v, c->expr);
    snd_pan(v, c->pan); // CC10（2026-10-30）
}

static int pick_voice(unsigned pi, unsigned ch, unsigned note, int fixed) {
    const unsigned n = snd_port_count();
    if ((fixed >= 0))
        return (((fixed < (int)n) ? fixed : -1));
    // 4 声機で 4 チャンネル以下の曲は、チャンネルごとにポートを固定する（2026-11-12）。
    // 効果音がポート 0 を借りても、ほかのチャンネルがそのポートへ移らないので、
    // 借りるたびにベースラインが犠牲になることがない。
    const int home = ((((pi == 0) && (ch < 16u)) ? home_port[(ch & 15u)] : -1));
    uint16_t keep = 0; // ほかのチャンネルの固定ポート
    if (((pi == 0) && (ch < 16u)))
        for (unsigned c = 0; (c < 16u); (c++))
            if (((c != ch) && (home_port[c] >= 0)))
                keep |= (uint16_t)(1u << home_port[c]);
    int best = -1;
    uint32_t best_age = 0xFFFFFFFFu;
    int same = -1, prev = -1;
    for (unsigned v = 0; (v < n); (v++)) {
        const uint16_t bit = (uint16_t)(1u << v);
        if (((reserved | sfx_owned) & bit))
            continue;
        if ((keep & bit))
            continue;
        if (((((vo[v].player == (int8_t)pi) && (vo[v].mch == (int8_t)ch)) &&
              (vo[v].note == note)) &&
             (vo[v].on || vo[v].held)))
            same = (int)v;
        if (((!vo[v].on) && (!vo[v].held))) {
            if (((vo[v].player == (int8_t)pi) && (vo[v].mch == (int8_t)ch))) {
                if ((prev < 0))
                    prev = (int)v;
            } else if ((((vo[v].age < best_age) || (best < 0)) ||
                        vo[best].on)) {
                best = (int)v;
                best_age = vo[v].age;
            }
        }
    }
    if ((same >= 0))
        return same;
    if (((home >= 0) && (home < (int)n))) {
        const uint16_t bit = (uint16_t)(1u << home);
        if ((((!((reserved | sfx_owned) & bit)) && (!vo[home].on)) &&
             (!vo[home].held)))
            return home;
    }
    if ((prev >= 0))
        return prev;
    if ((((best >= 0) && (!vo[best].on)) && (!vo[best].held)))
        return best;
    // 効果音がポートを借りていて空きが無いときは、ほかのチャンネルの持続音を奪わない。
    // 新しい音を落とす（ベースラインなどが次の音まで消えるのを防ぐ）。
    if ((reserved || sfx_owned))
        return -1;
    best = -1;
    best_age = 0xFFFFFFFFu; // 空きが無い: いちばん古い音を止めて使う
    for (unsigned v = 0; (v < n); (v++)) {
        const uint16_t bit = (uint16_t)(1u << v);
        if ((keep & bit))
            continue;
        if ((vo[v].age < best_age)) {
            best = (int)v;
            best_age = vo[v].age;
        }
    }
    return best;
}

static void note_on(unsigned pi, const seq_player_t *p, unsigned ch,
                    unsigned note, unsigned vel) {
    if ((ch < 16u)) {
        bgm_on[pi][ch] = true;
        bgm_note[pi][ch] = (uint8_t)note;
        bgm_vel[pi][ch] = (uint8_t)vel;
    }
    // 効果音に貸したポートのチャンネルは、返すまでほかのポートへ広がらない。
    // 3 声しかないときに、このチャンネルがベースラインの声を奪うのを防ぐ。
    if ((pi == 0))
        for (unsigned r = 0; (r < snd_port_count()); (r++))
            if (((((reserved | sfx_owned) & (1u << r)) && bgm_saved[r].valid) &&
                 (bgm_saved[r].mch == ch)))
                return;
    if ((ch == 9u)) { // SMF のチャンネル 10: ノイズのドラム（2026-10-29）
        const int v = pick_voice(pi, ch, note, -1);
        if ((v < 0))
            return;
        if ((vo[v].patch != -2)) { // -2 = ノイズのドラム
            snd_set_mode((unsigned)v, SND_MODE_NOISE);
            snd_wave((unsigned)v, AUDIO_WAVE_NOISE);
            snd_adsr((unsigned)v, 0, 18, 0, 12); // 短く減衰する一発
            vo[v].patch = -2;
        }
        const mch_t *c = (&mch[pi][9]);
        if (((vo[v].player != (int8_t)pi) || (vo[v].mch != 9)))
            apply_levels((unsigned)v, c);
        vo[v].player = (int8_t)pi;
        vo[v].mch = 9;
        vo[v].note = (uint8_t)note;
        vo[v].vel = (uint8_t)vel;
        if ((pi == 0))
            last_mch[v] = 9;
        vo[v].on = true;
        vo[v].held = false;
        vo[v].age = (++age_n);
        snd_note_on((unsigned)v, note, vel);
        return;
    }
    const int v = pick_voice(pi, ch, note, p->voice);
    if ((v < 0))
        return;
    const mch_t *c = (&mch[pi][ch]);
    if ((vo[v].patch == -2))
        snd_set_mode((unsigned)v, SND_MODE_WT); // ドラムのノイズから WT へ戻す
    if ((vo[v].patch != (int16_t)c->prog)) {
        const seq_patch_t pt = seq_patch_of(c->prog);
        snd_wave((unsigned)v, pt.wave);
        snd_adsr((unsigned)v, pt.a, pt.d, pt.s, pt.r);
        vo[v].patch = (int16_t)c->prog;
    }
    if (((vo[v].player != (int8_t)pi) || (vo[v].mch != (int8_t)ch)))
        apply_levels((unsigned)v, c);
    if (((vo[v].bend != c->bend) || (vo[v].range != c->range))) {
        snd_bend((unsigned)v, c->bend, c->range);
        vo[v].bend = c->bend;
        vo[v].range = c->range;
    }
    vo[v].player = (int8_t)pi;
    vo[v].mch = (int8_t)ch;
    vo[v].note = (uint8_t)note;
    vo[v].vel = (uint8_t)vel;
    if ((pi == 0))
        last_mch[v] = (int8_t)ch;
    vo[v].on = true;
    vo[v].held = false;
    vo[v].age = (++age_n);
    snd_note_on((unsigned)v, note, vel);
}

static void note_off(unsigned pi, unsigned ch, unsigned note) {
    if (((bgm_note[pi][ch] == note) && (!mch[pi][ch].sustain)))
        bgm_on[pi][ch] = false;
    for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++)) {
        if (((((vo[v].player != (int8_t)pi) || (vo[v].mch != (int8_t)ch)) ||
              (vo[v].note != note)) ||
             (!vo[v].on)))
            continue;
        if (mch[pi][ch].sustain) {
            vo[v].held = true;
            vo[v].on = false;
            continue;
        } // ペダルを離すまでゲートを開けておく
        snd_note_off(v);
        vo[v].on = false;
    }
}

static void for_ch(unsigned pi, unsigned ch,
                   void (*f)(unsigned v, const mch_t *c)) {
    for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++))
        if (((vo[v].player == (int8_t)pi) && (vo[v].mch == (int8_t)ch)))
            f(v, (&mch[pi][ch]));
}
static void f_levels(unsigned v, const mch_t *c) {
    apply_levels(v, c);
}
static void f_pan(unsigned v, const mch_t *c) {
    snd_pan(v, c->pan);
}
static void f_bend(unsigned v, const mch_t *c) {
    snd_bend(v, c->bend, c->range);
    vo[v].bend = c->bend;
    vo[v].range = c->range;
}
static void f_off(unsigned v, const mch_t *c) {
    (void)c;
    voice_release(v);
}
static void f_unhold(unsigned v, const mch_t *c) {
    (void)c;
    if (vo[v].held) {
        snd_note_off(v);
        vo[v].held = false;
    }
}

static void control(unsigned pi, unsigned ch, unsigned cc, unsigned val) {
    mch_t *c = (&mch[pi][ch]);
    switch (cc) {
    case 7:
        c->vol = (uint8_t)val;
        for_ch(pi, ch, f_levels);
        break;
    case 11:
        c->expr = (uint8_t)val;
        for_ch(pi, ch, f_levels);
        break;
    case 10:
        c->pan = (uint8_t)val;
        for_ch(pi, ch, f_pan);
        break;
    case 64:
        c->sustain = ((val >= 64u));
        if ((!c->sustain)) {
            for_ch(pi, ch, f_unhold);
            bool any = false;
            for (unsigned v = 0; (v < snd_port_count()); (v++))
                if ((((vo[v].player == (int8_t)pi) &&
                      (vo[v].mch == (int8_t)ch)) &&
                     (vo[v].on || vo[v].held)))
                    any = true;
            bgm_on[pi][ch] = any;
        }
        break;
    case 101:
        c->rpn_msb = (uint8_t)val;
        break;
    case 100:
        c->rpn_lsb = (uint8_t)val;
        break;
    case 6:
        if (((c->rpn_msb == 0) && (c->rpn_lsb == 0))) {
            c->range = (uint8_t)((val > 24u) ? 24u : val);
            for_ch(pi, ch, f_bend);
        }
        break;
    case 121:
        mch_reset(c);
        for_ch(pi, ch, f_levels);
        for_ch(pi, ch, f_bend);
        break;
    case 120:
    case 123:
        bgm_on[pi][ch] = false;
        for_ch(pi, ch, f_off);
        break;
    default:
        break;
    }
}

// ---- SGT（SGNO TRACKER の曲）----
// 形式は docs/format.md（SGT v1 / v2）。SMF と同じシーケンサの枠で、4 トラックを直接 4 ポートに割り当てる。
#define SGT_PATTERN_BYTES (64u * 4u * 5u)
#define SGT_EMPTY 0xFFu
#define SGT_NOTE_OFF 0xFEu

static const seq_patch_t sgt_patch[9] = {
    {W_SIN, 20, 30, 100, 50}, // 01 SINE PAD
    {W_TRI, 0, 35, 90, 40},   // 02 TRIANGLE
    {W_SAW, 0, 25, 80, 30},   // 03 SAW LEAD
    {W_SQR, 0, 40, 90, 50},   // 04 SQUARE
    {W_P25, 0, 30, 85, 35},   // 05 PULSE 25
    {W_ORG, 0, 20, 127, 20},  // 06 ORGAN
    {W_TRI, 0, 20, 70, 20},   // 07 BASS
    {W_SIN, 0, 60, 0, 80},    // 08 BELL
    {W_ORG, 0, 18, 0, 12},    // 09 NOISE（波形は NOISE モードで使う）
};
static const uint8_t sgt_inst_vol[9] = {90, 100, 90,  100, 95,
                                        90, 110, 100, 100};

static unsigned sgt_clamp(unsigned v, unsigned lo, unsigned hi) {
    return (((v < lo) ? lo : ((v > hi) ? hi : v)));
}

static bool sgt_bad(const char **why, const char *text) {
    *why = text;
    return false;
}

// 目次を作る。曲データは p->d に置いたまま。
static bool sgt_parse(seq_player_t *p, const uint8_t *d, uint32_t len,
                      const char **why) {
    memset((&p->sgt), 0, sizeof p->sgt);
    p->is_sgt = false;
    if (((len < 12u) || (memcmp(d, "SGTRK", 5) != 0)))
        return sgt_bad(why, "not an SGT file (no SGTRK)");
    const uint8_t version = d[5];
    if (((version < 1u) || (version > 2u)))
        return sgt_bad(why, "unsupported SGT version");
    const uint8_t bpm = d[6], speed = d[7];
    if ((((bpm < 32u) || (speed < 1u)) || (speed > 31u)))
        return sgt_bad(why, "bad SGT BPM or speed");
    uint32_t pos = 8u;
    const uint8_t title_len = d[(pos++)];
    if (((title_len > 32u) || ((pos + title_len) > len)))
        return sgt_bad(why, "bad SGT title");
    for (unsigned i = 0; (i < title_len); (i++))
        if (((d[(pos + i)] < 0x20u) || (d[(pos + i)] > 0x7Eu)))
            return sgt_bad(why, "bad SGT title");
    pos += title_len;
    if ((pos >= len))
        return sgt_bad(why, "truncated SGT header");
    const uint8_t order_len = d[(pos++)];
    if ((((order_len < 1u) || (order_len > 128u)) || ((pos + order_len) > len)))
        return sgt_bad(why, "bad SGT order");
    const uint16_t order_off = (uint16_t)pos;
    pos += order_len;
    if ((pos >= len))
        return sgt_bad(why, "truncated SGT header");
    const uint8_t pattern_count = d[(pos++)];
    if (((pattern_count < 1u) || (pattern_count > SEQ_SGT_PATTERNS)))
        return sgt_bad(why, "bad SGT pattern count");

    for (unsigned i = 0; (i < pattern_count); (i++)) {
        if ((pos >= len))
            return sgt_bad(why, "truncated SGT pattern list");
        const uint8_t pn = d[(pos++)];
        if (((pn >= SEQ_SGT_PATTERNS) || p->sgt.pat_used[pn]))
            return sgt_bad(why, "bad SGT pattern number");
        if (((pos + SGT_PATTERN_BYTES) > len))
            return sgt_bad(why, "truncated SGT pattern");
        for (unsigned j = 0; (j < SGT_PATTERN_BYTES); (j += 5u)) {
            const uint8_t note = d[(pos + j)], inst = d[((pos + j) + 1u)];
            const uint8_t vol = d[((pos + j) + 2u)], fx = d[((pos + j) + 3u)];
            if ((((note > 127u) && (note != SGT_EMPTY)) &&
                 (note != SGT_NOTE_OFF)))
                return sgt_bad(why, "bad SGT note");
            if (((inst != SGT_EMPTY) && (inst > ((version >= 2u) ? 8u : 7u))))
                return sgt_bad(why, "bad SGT instrument");
            if (((vol != SGT_EMPTY) && (vol > 64u)))
                return sgt_bad(why, "bad SGT volume");
            if (((fx != SGT_EMPTY) && ((fx < 0x41u) || (fx > 0x5Au))))
                return sgt_bad(why, "bad SGT effect");
        }
        p->sgt.pat_used[pn] = true;
        p->sgt.pat_off[pn] = pos;
        pos += SGT_PATTERN_BYTES;
    }
    if ((pos != len))
        return sgt_bad(why, "trailing data in SGT");
    for (unsigned i = 0; (i < order_len); (i++))
        if ((!p->sgt.pat_used[d[(order_off + i)]]))
            return sgt_bad(why, "SGT order refers to a missing pattern");

    p->sgt.version = version;
    p->sgt.bpm = bpm;
    p->sgt.speed = speed;
    p->sgt.order_len = order_len;
    p->sgt.pattern_count = pattern_count;
    p->sgt.order_off = order_off;
    p->is_sgt = true;
    p->d = d;
    p->len = len;
    p->ntrk = 0;
    p->div = 0;
    if ((!p->pct))
        p->pct = 100;
    return true;
}

// 1 回通した長さ（F のテンポ・スピード変化を入れる。トラッカーと同じ tick の刻み）
static uint32_t sgt_measure_ms(const seq_player_t *p) {
    unsigned speed = p->sgt.speed, bpm = p->sgt.bpm;
    uint64_t us = 0;
    for (unsigned oi = 0; (oi < p->sgt.order_len); (oi++)) {
        const uint8_t pn = p->d[(p->sgt.order_off + oi)];
        const uint8_t *pat = ((p->d + p->sgt.pat_off[pn]));
        for (unsigned row = 0; (row < 64u); (row++)) {
            for (unsigned t = 0; (t < 4u); (t++)) {
                const uint8_t *cell = ((pat + (((row * 4u) + t) * 5u)));
                if (((cell[3] == 'F') && (cell[4] != 0u))) {
                    const unsigned prm = cell[4];
                    if ((prm < 0x20u))
                        speed = sgt_clamp(prm, 1u, 31u);
                    else
                        bpm = sgt_clamp(prm, 32u, 255u);
                }
            }
            us += (((uint64_t)(2500000u / bpm) * speed));
        }
    }
    const uint64_t ms = ((us / 1000u));
    return (((ms > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)ms));
}

// ---- SMF ----
static uint32_t be32(const uint8_t *b) {
    return ((((((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16)) |
              ((uint32_t)b[2] << 8)) |
             b[3]));
}
static bool vlq(const seq_player_t *p, uint32_t *pos, uint32_t end,
                uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; (i < 4); (i++)) {
        if (((*pos) >= end))
            return false;
        const uint8_t c = p->d[((*pos)++)];
        v = (((v << 7) | (c & 0x7Fu)));
        if ((!(c & 0x80u))) {
            *out = v;
            return true;
        }
    }
    return false;
}

// SMF の全トラックをさらって、使われている MIDI チャンネルを集める（2026-11-12）。
// 4 声機で 4 チャンネル以下の曲は、チャンネルごとにポートを固定すると効果音の借用で
// 別のチャンネル（とくにベース）のポートが動かなくなる。
static uint16_t smf_channels(const seq_player_t *p) {
    uint16_t used = 0;
    for (unsigned i = 0; (i < p->ntrk); (i++)) {
        uint32_t pos = p->t[i].pos, end = p->t[i].end;
        uint8_t run = 0;
        while ((pos < end)) {
            uint32_t delta, l;
            if ((!vlq(p, (&pos), end, (&delta))))
                break;
            if ((pos >= end))
                break;
            uint8_t st = p->d[pos];
            if ((st & 0x80u)) {
                run = st;
                pos++;
            } else if ((!run))
                break;
            else
                st = run;
            if ((st == 0xFFu)) {
                if ((pos >= end))
                    break;
                pos++; // 種類
                if (((!vlq(p, (&pos), end, (&l))) || ((pos + l) > end)))
                    break;
                pos += l;
                continue;
            }
            if (((st == 0xF0u) || (st == 0xF7u))) {
                if (((!vlq(p, (&pos), end, (&l))) || ((pos + l) > end)))
                    break;
                pos += l;
                continue;
            }
            const unsigned hi = ((st & 0xF0u));
            if (((hi >= 0x80u) && (hi <= 0xE0u)))
                used |= (uint16_t)(1u << (st & 15u));
            const unsigned n = ((((hi == 0xC0u) || (hi == 0xD0u)) ? 1u : 2u));
            if (((pos + n) > end))
                break;
            pos += n;
        }
    }
    return used;
}

bool seq_parse(seq_player_t *p, const uint8_t *d, uint32_t len,
               const char **why) {
    memset(p->t, 0, sizeof p->t);
    p->is_sgt = false;
    p->d = d;
    p->len = len;
    p->ntrk = 0;
    p->ch_used = 0;
    if (((len >= 5u) && (memcmp(d, "SGTRK", 5) == 0)))
        return sgt_parse(p, d, len, why);
    if ((((len < 14) || memcmp(d, "MThd", 4)) || (be32((d + 4)) < 6))) {
        *why = "not a standard MIDI file (no MThd)";
        return false;
    }
    const unsigned fmt = ((((unsigned)d[8] << 8) | d[9])),
                   ntrk = ((((unsigned)d[10] << 8) | d[11])),
                   div = ((((unsigned)d[12] << 8) | d[13]));
    if ((fmt > 1u)) {
        *why = "SMF format 2 is not supported (0 and 1 only)";
        return false;
    }
    if (((div & 0x8000u) || (!div))) {
        *why = "SMPTE time division is not supported";
        return false;
    }
    uint32_t pos = ((8u + be32((d + 4))));
    for (unsigned i = 0; ((i < ntrk) && ((pos + 8u) <= len)); (i++)) {
        const uint32_t tl = be32(((d + pos) + 4));
        if ((memcmp((d + pos), "MTrk", 4) || (((pos + 8u) + tl) > len))) {
            *why = "a track is broken (MTrk)";
            return false;
        }
        if ((p->ntrk < SEQ_TRK_MAX)) {
            seq_trk_t *t = (&p->t[(p->ntrk++)]);
            t->pos = ((pos + 8u));
            t->end = (((pos + 8u) + tl));
        }
        pos += ((8u + tl));
    }
    if ((!p->ntrk)) {
        *why = "no tracks";
        return false;
    }
    p->div = (uint16_t)div;
    p->ch_used = smf_channels(p);
    if ((!p->pct))
        p->pct = 100;
    return true;
}

void seq_rewind(seq_player_t *p, uint64_t now_us) {
    if (p->is_sgt) {
        p->start_us = now_us;
        p->paused = false;
        return;
    }
    for (unsigned i = 0; (i < p->ntrk); (i++)) {
        seq_trk_t *t = (&p->t[i]);
        t->done = false;
        t->run = 0;
        t->next_tick = 0;
    }
    p->tempo = 500000u;
    p->base_us = 0;
    p->base_tick = 0;
    p->tick = 0;
    p->start_us = now_us;
    p->paused = false;
}

// トラックの頭の位置（読み進めると pos が動くので、parse の直後に覚える。繰り返しのときに戻す）
static uint32_t trk_head[SEQ_PLAYERS][SEQ_TRK_MAX];

static uint64_t time_of(const seq_player_t *p, uint32_t tick) {
    const uint64_t us = ((
        p->base_us + (((uint64_t)(tick - p->base_tick) * p->tempo) / p->div)));
    return ((p->start_us + PCT_SCALE(p, us)));
}

static void trk_first_delta(const seq_player_t *p, seq_trk_t *t) {
    uint32_t dt;
    if ((!vlq(p, (&t->pos), t->end, (&dt)))) {
        t->done = true;
        return;
    }
    t->next_tick = dt;
}

static void player_start(unsigned pi, seq_player_t *p, uint64_t now_us) {
    for (unsigned c = 0; (c < 16); (c++))
        bgm_on[pi][c] = false;
    seq_rewind(p, now_us);
    for (unsigned i = 0; (i < p->ntrk); (i++)) {
        p->t[i].pos = trk_head[pi][i];
        trk_first_delta(p, (&p->t[i]));
    }
    for (unsigned c = 0; (c < 16); (c++)) {
        mch[pi][c].prog = 0;
        mch_reset((&mch[pi][c]));
    }
    p->active = true;
}

// ---- SGT の再生 ----
static unsigned sgt_vol127(unsigned v) {
    return ((((v * 127u) + 32u) / 64u));
}

static void sgt_config(unsigned port, unsigned inst) {
    if ((inst == 8u)) {
        snd_set_mode(port, SND_MODE_NOISE);
        snd_wave(port, AUDIO_WAVE_NOISE);
    } else {
        snd_set_mode(port, SND_MODE_WT);
        snd_wave(port, sgt_patch[inst].wave);
    }
    const seq_patch_t *pt = (&sgt_patch[inst]);
    snd_adsr(port, pt->a, pt->d, pt->s, pt->r);
}

static void sgt_set_vol127(seq_player_t *p, unsigned t, unsigned v) {
    v = (((v > 127u) ? 127u : v));
    p->sp.vol[t] = (uint8_t)v;
    if ((p->sp.port[t] >= 0))
        snd_volume((unsigned)p->sp.port[t], v);
}

static void sgt_note_off(seq_player_t *p, unsigned t) {
    if ((p->sp.port[t] >= 0)) {
        snd_note_off((unsigned)p->sp.port[t]);
        snd_bend((unsigned)p->sp.port[t], 0, 2);
    }
    p->sp.note[t] = -1;
    p->sp.bend[t] = 0;
    p->sp.cut[t] = -1;
}

static void sgt_note_on(seq_player_t *p, unsigned t, unsigned note,
                        unsigned inst, unsigned vol) {
    const int port = p->sp.port[t];
    if ((port >= 0))
        sgt_config((unsigned)port, inst);
    const unsigned v =
        (((vol != SGT_EMPTY) ? sgt_vol127(vol) : sgt_inst_vol[inst]));
    sgt_set_vol127(p, t, v);
    p->sp.note[t] = (int8_t)note;
    p->sp.bend[t] = 0;
    if ((port >= 0)) {
        snd_bend((unsigned)port, 0, 2);
        snd_note_on((unsigned)port, note, 100);
    }
}

static void sgt_tick_effects(seq_player_t *p) {
    for (unsigned t = 0; (t < 4u); (t++)) {
        const unsigned port =
            (((p->sp.port[t] >= 0) ? (unsigned)p->sp.port[t] : 0u));
        const int note = p->sp.note[t];
        const unsigned fx = p->sp.fx[t], prm = p->sp.prm[t];
        if (((fx == 'A') && (note >= 0))) {
            const int up = (int)(prm >> 4), down = (int)(prm & 15u);
            int v = ((((int)p->sp.vol[t] + (up * 2)) - (down * 2)));
            if ((v < 0))
                v = 0;
            if ((v > 127))
                v = 127;
            sgt_set_vol127(p, t, (unsigned)v);
        } else if (((fx == 'H') && (note >= 0))) {
            unsigned off = 0;
            if (((p->sp.tick % 3u) == 1u))
                off = ((prm >> 4));
            else if (((p->sp.tick % 3u) == 2u))
                off = ((prm & 15u));
            const unsigned n = sgt_clamp(((unsigned)note + off), 0u, 127u);
            if ((p->sp.port[t] >= 0))
                snd_freq(port, snd_note_hz(n));
        } else if ((((fx == 'P') || (fx == 'Q')) && (note >= 0))) {
            int bend = (((int)p->sp.bend[t] +
                         ((((fx == 'P') ? 1 : -1) * (int)prm) * 32)));
            if ((bend < -8192))
                bend = -8192;
            if ((bend > 8191))
                bend = 8191;
            p->sp.bend[t] = (int16_t)bend;
            if ((p->sp.port[t] >= 0))
                snd_bend(port, bend, 2);
        } else if ((((((fx == 'A') || (fx == 'H')) || (fx == 'P')) ||
                     (fx == 'Q')) &&
                    (note < 0))) {
            p->sp.fx[t] = SGT_EMPTY;
        }

        if ((p->sp.cut[t] >= 0)) {
            if ((p->sp.cut[t] <= 0)) {
                sgt_note_off(p, t);
                p->sp.fx[t] = SGT_EMPTY;
            } else {
                p->sp.cut[t]--;
            }
        }
    }
}

static void sgt_trigger_row(seq_player_t *p) {
    const uint8_t pn = p->d[(p->sgt.order_off + p->sp.order_pos)];
    const uint8_t *pat =
        (((p->d + p->sgt.pat_off[pn]) + (((uint32_t)p->sp.row * 4u) * 5u)));
    for (unsigned t = 0; (t < 4u); (t++)) {
        const uint8_t *cell = ((pat + (t * 5u)));
        const uint8_t note = cell[0], inst = cell[1], vol = cell[2],
                      fx = cell[3], prm = cell[4];
        const uint8_t prev_fx = p->sp.fx[t];
        p->sp.cut[t] = -1;
        if (((inst != SGT_EMPTY) && (inst < 9u)))
            p->sp.inst[t] = inst;
        if ((note == SGT_NOTE_OFF))
            sgt_note_off(p, t);
        else if ((note <= 127u))
            sgt_note_on(p, t, note, p->sp.inst[t], vol);
        else if ((vol != SGT_EMPTY))
            sgt_set_vol127(p, t, sgt_vol127(vol));

        p->sp.fx[t] = fx;
        p->sp.prm[t] = prm;
        if (((fx == 'F') && (prm != 0u))) {
            if ((prm < 0x20u))
                p->sp.speed = (uint8_t)sgt_clamp(prm, 1u, 31u);
            else
                p->sp.bpm = (uint8_t)sgt_clamp(prm, 32u, 255u);
        } else if ((fx == 'D')) {
            sgt_set_vol127(p, t, ((prm > 127u) ? 127u : prm));
        } else if ((fx == 'C')) {
            p->sp.cut[t] = (int16_t)prm;
        }
        if (((((prev_fx == 'H') && (fx != 'H')) && (p->sp.note[t] >= 0)) &&
             (p->sp.port[t] >= 0)))
            snd_freq((unsigned)p->sp.port[t],
                     snd_note_hz((unsigned)p->sp.note[t]));
    }
    sgt_tick_effects(p);
}

static void sgt_silence(seq_player_t *p) {
    for (unsigned t = 0; (t < 4u); (t++)) {
        if ((p->sp.port[t] >= 0)) {
            snd_note_off((unsigned)p->sp.port[t]);
            snd_bend((unsigned)p->sp.port[t], 0, 2);
        }
        p->sp.note[t] = -1;
        p->sp.bend[t] = 0;
        p->sp.cut[t] = -1;
        p->sp.fx[t] = SGT_EMPTY;
    }
}

static void sgt_begin(unsigned pi, seq_player_t *p, uint64_t now_us) {
    for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++))
        if ((vo[v].player == (int8_t)pi)) {
            voice_release(v);
            vo[v].player = ((vo[v].mch = -1));
        }
    if (p->active)
        sgt_silence(p);
    for (unsigned t = 0; (t < 4u); (t++))
        p->sp.port[t] = -1;
    unsigned next = 0;
    const unsigned n = snd_port_count();
    for (unsigned t = 0; (t < 4u); (t++)) {
        while (((next < n) && ((reserved | sfx_owned) & (1u << next))))
            next++;
        p->sp.port[t] = (((next < n) ? (int8_t)(next++) : -1));
        p->sp.note[t] = -1;
        p->sp.inst[t] = 0;
        p->sp.vol[t] = 127;
        p->sp.bend[t] = 0;
        p->sp.cut[t] = -1;
        p->sp.fx[t] = SGT_EMPTY;
        p->sp.prm[t] = 0;
    }
    p->sp.order_pos = 0;
    p->sp.row = 0;
    p->sp.tick = 0;
    p->sp.speed = p->sgt.speed;
    p->sp.bpm = p->sgt.bpm;
    p->sp.next_us = now_us;
    p->start_us = now_us;
    p->paused = false;
    p->active = true;
}

static void sgt_stop(unsigned pi, seq_player_t *p) {
    sgt_silence(p);
    for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++))
        if ((vo[v].player == (int8_t)pi)) {
            voice_release(v);
            vo[v].player = ((vo[v].mch = -1));
        }
    for (unsigned t = 0; (t < 4u); (t++))
        p->sp.port[t] = -1;
    p->active = false;
}

static uint64_t sgt_advance(unsigned pi, seq_player_t *p, uint64_t now_us) {
    (void)pi;
    if (((!p->active) || p->paused))
        return UINT64_MAX;
    for (unsigned guard = 0; (guard < 4096u); (guard++)) {
        if ((p->sp.next_us > now_us))
            return p->sp.next_us;
        if ((p->sp.tick == 0))
            sgt_trigger_row(p);
        else
            sgt_tick_effects(p);

        p->sp.tick++;
        if ((p->sp.tick >= p->sp.speed)) {
            p->sp.tick = 0;
            p->sp.row++;
            if ((p->sp.row >= 64u)) {
                p->sp.row = 0;
                p->sp.order_pos++;
                if ((p->sp.order_pos >= p->sgt.order_len)) {
                    if (p->loop)
                        p->sp.order_pos = 0;
                    else {
                        sgt_stop(pi, p);
                        return UINT64_MAX;
                    }
                }
            }
        }
        const uint32_t tick_us = ((2500000u / p->sp.bpm));
        p->sp.next_us +=
            ((((uint64_t)tick_us * 100u) / (p->pct ? p->pct : 100u)));
    }
    return ((now_us + 1000u));
}

// 1 つの出来事を処理する。終わりのメタは false
static bool event(unsigned pi, seq_player_t *p, seq_trk_t *t) {
    if ((t->pos >= t->end))
        return false;
    uint8_t st = p->d[t->pos];
    if ((st == 0xFFu)) {
        if (((t->pos + 2u) > t->end))
            return false;
        const uint8_t ty = p->d[(t->pos + 1)];
        uint32_t pos = ((t->pos + 2u)), l;
        if (((!vlq(p, (&pos), t->end, (&l))) || ((pos + l) > t->end)))
            return false;
        if ((ty == 0x2Fu))
            return false;
        if (((ty == 0x51u) && (l == 3u))) { // テンポ: いまの tick で付け替える
            p->base_us += ((
                ((uint64_t)(t->next_tick - p->base_tick) * p->tempo) / p->div));
            p->base_tick = t->next_tick;
            p->tempo = (((((uint32_t)p->d[pos] << 16) |
                          ((uint32_t)p->d[(pos + 1)] << 8)) |
                         p->d[(pos + 2)]));
            if ((!p->tempo))
                p->tempo = 1;
        }
        t->pos = ((pos + l));
        return true;
    }
    if (((st == 0xF0u) || (st == 0xF7u))) {
        uint32_t pos = ((t->pos + 1u)), l;
        if (((!vlq(p, (&pos), t->end, (&l))) || ((pos + l) > t->end)))
            return false;
        t->pos = ((pos + l));
        return true;
    }
    if ((st & 0x80u)) {
        t->run = st;
        t->pos++;
    } else if ((!t->run))
        return false;
    else
        st = t->run;
    const unsigned hi = ((st & 0xF0u)), ch = ((st & 15u)),
                   n = ((((hi == 0xC0u) || (hi == 0xD0u)) ? 1u : 2u));
    if (((t->pos + n) > t->end))
        return false;
    const unsigned a = ((p->d[t->pos] & 0x7Fu)),
                   b = (((n > 1u) ? (p->d[(t->pos + 1)] & 0x7Fu) : 0u));
    if ((pi == 0u))
        midi_mirror(st, (uint8_t)a, (uint8_t)b);
    t->pos += n;
    switch (hi) {
    case 0x90:
        if (b)
            note_on(pi, p, ch, a, b);
        else
            note_off(pi, ch, a);
        break;
    case 0x80:
        note_off(pi, ch, a);
        break;
    case 0xB0:
        control(pi, ch, a, b);
        break;
    case 0xC0:
        mch[pi][ch].prog = (uint8_t)a;
        break;
    case 0xE0:
        mch[pi][ch].bend = (int16_t)((int)((b << 7) | a) - 8192);
        for_ch(pi, ch, f_bend);
        break;
    default:
        break; // アフタータッチは使わない
    }
    return true;
}

void seq_begin(unsigned pi, seq_player_t *p, uint64_t now_us) {
    if (p->is_sgt) {
        sgt_begin(pi, p, now_us);
        return;
    }
    if ((pi == 0)) { // BGM: チャンネルごとの固定ポート
        for (unsigned c = 0; (c < 16); (c++))
            home_port[c] = -1;
        unsigned nch = 0;
        for (unsigned c = 0; (c < 16); (c++))
            if ((p->ch_used & (1u << c)))
                nch++;
        if ((nch && (nch <= snd_port_count()))) {
            int port = 0;
            for (unsigned c = 0; (c < 16); (c++))
                if ((p->ch_used & (1u << c)))
                    home_port[c] = (int8_t)(port++);
        }
    }
    for (unsigned i = 0; (i < p->ntrk); (i++))
        trk_head[pi][i] = p->t[i].pos;
    if ((p->voice >= 0)) {
        const uint16_t bit = (uint16_t)(1u << p->voice);
        if (((((!(reserved & bit)) && (!(sfx_owned & bit))) &&
              (vo[p->voice].player == 0)) &&
             (vo[p->voice].on || vo[p->voice].held)))
            bgm_saved[p->voice] =
                (bgm_saved_t){true, (uint8_t)vo[p->voice].mch};
        if (((vo[p->voice].player >= 0) && (vo[p->voice].player != (int8_t)pi)))
            voice_release((unsigned)p->voice);
        vo[p->voice].player = ((vo[p->voice].mch = -1));
        sfx_owned |= bit;
    }
    player_start(pi, p, now_us);
}

void seq_player_stop(unsigned pi, seq_player_t *p) {
    if (p->is_sgt) {
        sgt_stop(pi, p);
        return;
    }
    p->active = false;
    for (unsigned c = 0; (c < 16); (c++))
        bgm_on[pi][c] = false;
    if ((pi == 0)) {
        for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++))
            last_mch[v] = -1;
        for (unsigned c = 0; (c < 16); (c++))
            home_port[c] = -1;
    }
    for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++))
        if ((vo[v].player == (int8_t)pi)) {
            voice_release(v);
            vo[v].player = ((vo[v].mch = -1));
        }
    if ((p->voice >= 0)) {
        sfx_owned &= (uint16_t)(~(1u << p->voice));
        bgm_restore((unsigned)p->voice);
    }
}

uint64_t seq_advance(unsigned pi, seq_player_t *p, uint64_t now_us) {
    if (p->is_sgt)
        return sgt_advance(pi, p, now_us);
    if (((!p->active) || p->paused))
        return UINT64_MAX;
    for (unsigned guard = 0; (guard < 4096u); (guard++)) {
        seq_trk_t *nt = NULL;
        for (unsigned i = 0; (i < p->ntrk); (i++)) {
            seq_trk_t *t = (&p->t[i]);
            if (((!t->done) && ((!nt) || (t->next_tick < nt->next_tick))))
                nt = t;
        }
        if ((!nt)) { // 全トラックが終わった
            if (p->loop) {
                player_start(pi, p, now_us);
                for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++))
                    if ((vo[v].player == (int8_t)pi))
                        voice_release(v);
                continue;
            }
            seq_player_stop(pi, p);
            return UINT64_MAX;
        }
        const uint64_t at = time_of(p, nt->next_tick);
        if ((at > now_us))
            return at;
        p->tick = nt->next_tick;
        if ((!event(pi, p, nt))) {
            nt->done = true;
            continue;
        }
        uint32_t dt;
        if ((!vlq(p, (&nt->pos), nt->end, (&dt))))
            nt->done = true;
        else
            nt->next_tick += dt;
    }
    return ((now_us + 1000u)); // 同じ時刻に出来事が多すぎる: 次の回に続ける
}

uint32_t seq_measure_ms(const uint8_t *d, uint32_t len) {
    static seq_player_t m;
    const char *why;
    memset((&m), 0, sizeof m);
    if ((!seq_parse((&m), d, len, (&why))))
        return 0;
    if (m.is_sgt)
        return sgt_measure_ms((&m));
    m.pct = 100;
    m.tempo = 500000u;
    uint32_t last = 0;
    for (unsigned i = 0; (i < m.ntrk);
         (i++)) { // テンポの出来事だけを tick の順に拾う（全トラック）
        seq_trk_t *t = (&m.t[i]);
        uint32_t dt;
        if (vlq((&m), (&t->pos), t->end, (&dt)))
            t->next_tick = dt;
        else
            t->done = true;
    }
    for (unsigned guard = 0; (guard < 200000u); (guard++)) {
        seq_trk_t *nt = NULL;
        for (unsigned i = 0; (i < m.ntrk); (i++))
            if (((!m.t[i].done) &&
                 ((!nt) || (m.t[i].next_tick < nt->next_tick))))
                nt = (&m.t[i]);
        if ((!nt))
            break;
        if ((nt->next_tick > last))
            last = nt->next_tick;
        const uint8_t st = m.d[nt->pos];
        bool ok = true;
        if ((((st == 0xFFu) && ((nt->pos + 2u) <= nt->end)) &&
             (m.d[(nt->pos + 1)] == 0x51u))) {
            uint32_t pos = ((nt->pos + 2u)), l;
            if ((vlq((&m), (&pos), nt->end, (&l)) && (l == 3u))) {
                m.base_us +=
                    ((((uint64_t)(nt->next_tick - m.base_tick) * m.tempo) /
                      m.div));
                m.base_tick = nt->next_tick;
                m.tempo = (((((uint32_t)m.d[pos] << 16) |
                             ((uint32_t)m.d[(pos + 1)] << 8)) |
                            m.d[(pos + 2)]));
                nt->pos = ((pos + l));
            } else
                ok = false;
        } else {
            // テンポ以外は読み飛ばす（event と同じ並びの読み方。音は出さない）
            if ((st == 0xFFu)) {
                uint32_t pos = ((nt->pos + 2u)), l;
                if (((m.d[(nt->pos + 1)] == 0x2Fu) ||
                     (!vlq((&m), (&pos), nt->end, (&l)))))
                    ok = false;
                else
                    nt->pos = ((pos + l));
            } else if (((st == 0xF0u) || (st == 0xF7u))) {
                uint32_t pos = ((nt->pos + 1u)), l;
                if ((!vlq((&m), (&pos), nt->end, (&l))))
                    ok = false;
                else
                    nt->pos = ((pos + l));
            } else {
                uint8_t s = st;
                if ((s & 0x80u)) {
                    nt->run = s;
                    nt->pos++;
                } else
                    s = nt->run;
                const unsigned hi = ((s & 0xF0u));
                nt->pos += ((((hi == 0xC0u) || (hi == 0xD0u)) ? 1u : 2u));
                if ((!s))
                    ok = false;
            }
        }
        uint32_t dt;
        if ((((!ok) || (nt->pos >= nt->end)) ||
             (!vlq((&m), (&nt->pos), nt->end, (&dt)))))
            nt->done = true;
        else
            nt->next_tick += dt;
    }
    return (uint32_t)((m.base_us +
                       (((uint64_t)(last - m.base_tick) * m.tempo) / m.div)) /
                      1000u);
}

// ==================== タスク（実機）====================
#ifdef PICO_ON_DEVICE
static seq_player_t pl[SEQ_PLAYERS];
static uint8_t
    *buf[SEQ_PLAYERS]; // 写した曲データ（PSRAM）。返すのはアプリのタスクだけ
static uint8_t *retired[SEQ_PLAYERS * 2];
static uint32_t bgm_len_ms;

enum { R_NONE, R_PLAY, R_STOP, R_PAUSE, R_RESUME, R_TEMPO, R_END };
typedef struct {
    uint8_t op;
    uint8_t pi;
    bool loop;
    int8_t voice;
    uint8_t *data;
    uint32_t len;
    uint16_t pct;
} req_t;
#define REQ_N 8u
static req_t rq[REQ_N];
static volatile uint32_t rq_head, rq_tail;
static volatile uint32_t rq_done;
static mb_flags_t seq_flags;
static mb_task_t seq_tcb;
static uint32_t seq_stack[384] __attribute__((aligned(8)));

static void retire(uint8_t *p) {
    if ((!p))
        return;
    const uint32_t s = mb_lock();
    for (unsigned i = 0; (i < (SEQ_PLAYERS * 2)); (i++))
        if ((!retired[i])) {
            retired[i] = p;
            p = NULL;
            break;
        }
    mb_unlock(s);
}
static void reap(void) { // アプリのタスクから: 使い終えた曲データを返す
    for (unsigned i = 0; (i < (SEQ_PLAYERS * 2)); (i++)) {
        uint8_t *p;
        const uint32_t s = mb_lock();
        p = retired[i];
        retired[i] = NULL;
        mb_unlock(s);
        if (p)
            pmem_free(p);
    }
}

static bool post(const req_t *r) {
    const uint32_t s = mb_lock();
    const bool ok = (((rq_head - rq_tail) < REQ_N));
    if (ok) {
        rq[(rq_head % REQ_N)] = (*r);
        rq_head++;
    }
    mb_unlock(s);
    if (ok)
        mb_flags_set((&seq_flags), 1u);
    return ok;
}
static void wait_done(void) { // 頼みを処理し終えるまで（上限 50ms）
    const uint32_t want = rq_head;
    for (int i = 0; ((i < 50) && ((int32_t)(rq_done - want) < 0)); (i++))
        mb_sleep_us(1000);
}

static void handle(const req_t *r, uint64_t now) {
    seq_player_t *p = (&pl[r->pi]);
    switch (r->op) {
    case R_PLAY: {
        if (p->active)
            seq_player_stop(r->pi, p);
        retire(buf[r->pi]);
        buf[r->pi] = r->data;
        const char *why;
        const uint16_t pct = ((r->pi ? 100 : pl[0].pct));
        memset(p, 0, sizeof *p);
        p->pct = ((pct ? pct : 100));
        if ((!seq_parse(p, r->data, r->len,
                        (&why)))) { // 呼び手が確かめてあるので、ふつうは通る
            printf(
                "[seq] play: the copied song no longer parses (%s) at %p: %02x %02x %02x %02x\n",
                (why ? why : "?"), (void *)r->data, r->data[0], r->data[1],
                r->data[2], r->data[3]);
            break;
        }
        p->voice = r->voice;
        p->loop = r->loop;
        seq_begin(r->pi, p, now);
        break;
    }
    case R_STOP:
        seq_player_stop(r->pi, p);
        break;
    case R_PAUSE:
        if ((p->active && (!p->paused))) {
            p->paused = true;
            p->pause_us = now;
            if (p->is_sgt)
                sgt_silence(p);
            else
                for (unsigned v = 0; (v < AUDIO_MAX_VOICES); (v++))
                    if ((vo[v].player == (int8_t)r->pi))
                        voice_release(v);
        }
        break;
    case R_RESUME:
        if ((p->active && p->paused)) {
            const uint64_t delta = ((now - p->pause_us));
            p->start_us += delta;
            if (p->is_sgt)
                p->sp.next_us += delta;
            p->paused = false;
        }
        break;
    case R_TEMPO:
        if ((p->active &&
             (!p->paused))) { // いまの位置を保って倍率を替える: start = now - 曲の中の時間 x 100 / 新しい倍率
            const uint64_t song = ((((now - p->start_us) * p->pct) / 100u));
            const uint16_t old_pct = p->pct;
            p->pct = r->pct;
            p->start_us = ((now - ((song * 100u) / p->pct)));
            if (p->is_sgt) {
                const uint64_t rem =
                    (((p->sp.next_us > now) ? (p->sp.next_us - now) : 0u));
                p->sp.next_us = ((now + ((rem * old_pct) / p->pct)));
            }
        } else
            p->pct = r->pct;
        break;
    case R_END:
        for (unsigned i = 0; (i < SEQ_PLAYERS); (i++)) {
            if (pl[i].active)
                seq_player_stop(i, (&pl[i]));
            retire(buf[i]);
            buf[i] = NULL;
        }
        break;
    default:
        break;
    }
}

// 次の出来事の時刻から起きるまでの遅れ（2026-11-07）。シーケンサーのコードをフラッシュへ移したので、FB の取得の関所で待たされる分を
// 見張る。止めずに SWD で読む（mdw &seq_lag_max_us）。最大と 2ms を超えた回数、大きすぎる値（一時停止・曲の変わり目）は数えない
volatile uint32_t seq_lag_max_us, seq_lag_over2ms, seq_lag_count;

static void seq_task(void *arg) {
    (void)arg;
    uint64_t due = 0; // 待つ前に決めた、次の出来事の時刻（0 = 無し）
    for (;;) {
        mb_prof_count();
        uint64_t now = mb_now_us();
        if (((due && (now > due)) && ((now - due) < 100000u))) {
            const uint32_t lag = (uint32_t)(now - due);
            if ((lag > seq_lag_max_us))
                seq_lag_max_us = lag;
            if ((lag > 2000u))
                seq_lag_over2ms++;
            seq_lag_count++;
        }
        due = 0;
        while ((rq_tail != rq_head)) {
            req_t r = rq[(rq_tail % REQ_N)];
            rq_tail++;
            handle((&r), now);
            rq_done++;
        }
        uint64_t next = UINT64_MAX;
        if (snd_is_open()) {
            for (unsigned i = 0; (i < SEQ_PLAYERS); (i++)) {
                const uint64_t n = seq_advance(i, (&pl[i]), now);
                if ((n < next))
                    next = n;
            }
        }
        now = mb_now_us();
        int64_t wait = (((next == UINT64_MAX)
                             ? MB_FOREVER
                             : (int64_t)((next > now) ? (next - now) : 0)));
        if (((wait != MB_FOREVER) && (wait > 100000)))
            wait = 100000;
        if ((((wait != MB_FOREVER) && (next != UINT64_MAX)) && (next > now)))
            due = next;
        if (wait)
            mb_flags_wait((&seq_flags), 1u, (MB_FLAGS_ANY | MB_FLAGS_CLEAR),
                          wait, NULL);
    }
}

void sndseq_task_init(void) {
    mb_flags_init((&seq_flags));
    seq_engine_reset();
    for (unsigned i = 0; (i < SEQ_PLAYERS); (i++)) {
        pl[i].pct = 100;
        pl[i].voice = -1;
    }
    mb_task_create((&seq_tcb), "sndseq", seq_task, NULL, seq_stack,
                   sizeof seq_stack, 8); // 優先度 8（2026-11-20 まで 4）
}

static uint8_t *copy_in(const uint8_t *data, uint32_t len, const char **why) {
    reap();
    uint8_t *b = pmem_alloc(len, 4, VMEM_PLANE, "sound song");
    if ((!b)) {
        *why = "not enough PSRAM for the song";
        return NULL;
    }
    memcpy(b, data, len);
    return b;
}

static bool start(unsigned pi, const uint8_t *data, uint32_t len, bool loop,
                  int voice, const char **why) {
    static seq_player_t chk;
    memset((&chk), 0, sizeof chk);
    if ((!seq_parse((&chk), data, len, why)))
        return false;
    uint8_t *b = copy_in(data, len, why);
    if ((!b))
        return false;
    if (memcmp(b, data, len))
        printf(
            "[seq] play: the copy at %p differs from the song at %p right after memcpy\n",
            (void *)b, (const void *)data);
    const req_t r = {R_PLAY, (uint8_t)pi, loop, (int8_t)voice, b, len, 0};
    if ((!post((&r)))) {
        pmem_free(b);
        *why = "the sequencer is busy";
        return false;
    }
    wait_done();
    return true;
}

bool sndseq_play(const uint8_t *data, uint32_t len, bool loop,
                 const char **why) {
    if ((!snd_is_open())) {
        *why = "the sound is not open";
        return false;
    }
    if ((!start(0, data, len, loop, -1, why)))
        return false;
    bgm_len_ms = seq_measure_ms(data, len);
    return true;
}
void sndseq_stop(void) {
    const req_t r = {R_STOP, 0, false, -1, NULL, 0, 0};
    post((&r));
    wait_done();
    reap();
}
bool sndseq_pause(bool pause) {
    if ((!pl[0].active))
        return false;
    const req_t r = {((pause ? R_PAUSE : R_RESUME)), 0, false, -1, NULL, 0, 0};
    post((&r));
    wait_done();
    return true;
}
bool sndseq_sfx(const uint8_t *data, uint32_t len, unsigned voice,
                const char **why) {
    if ((!snd_is_open())) {
        *why = "the sound is not open";
        return false;
    }
    if ((voice >= snd_port_count())) {
        *why = "no such channel";
        return false;
    }
    if (((len >= 5u) && (!memcmp(data, "SGTRK", 5)))) {
        *why = "SGT can only be played as BGM";
        return false;
    }
    if ((pl[0].active && pl[0].is_sgt)) {
        *why = "SGT playback uses all ports (stop the song first)";
        return false;
    }
    unsigned pi = 1; // そのポートを持っている効果音か、空いている枠
    for (unsigned i = 1; (i < SEQ_PLAYERS); (i++))
        if ((pl[i].active && (pl[i].voice == (int8_t)voice))) {
            pi = i;
            goto got;
        }
    for (unsigned i = 1; (i < SEQ_PLAYERS); (i++))
        if ((!pl[i].active)) {
            pi = i;
            goto got;
        }
got:
    return start(pi, data, len, false, (int)voice, why);
}
void sndseq_sfx_stop(unsigned voice) {
    for (unsigned i = 1; (i < SEQ_PLAYERS); (i++))
        if ((pl[i].active && (pl[i].voice == (int8_t)voice))) {
            const req_t r = {R_STOP, (uint8_t)i, false, -1, NULL, 0, 0};
            post((&r));
        }
    wait_done();
    reap();
}
bool sndseq_playing(void) {
    return pl[0].active;
}
bool sndseq_paused(void) {
    return ((pl[0].active && pl[0].paused));
}
bool sndseq_sfx_playing(unsigned voice) {
    for (unsigned i = 1; (i < SEQ_PLAYERS); (i++))
        if ((pl[i].active && (pl[i].voice == (int8_t)voice)))
            return true;
    return false;
}
uint32_t sndseq_position_ms(void) {
    const seq_player_t *p = (&pl[0]);
    // cppcheck-suppress knownConditionTrueFalse   // pl[0] はシーケンサーのタスクが書き替える（道具は値を決め打ちする）
    if ((!p->active))
        return 0;
    // cppcheck-suppress knownConditionTrueFalse
    const uint64_t now = ((p->paused ? p->pause_us : mb_now_us()));
    return (uint32_t)((((now - p->start_us) * p->pct) / 100u) / 1000u);
}
uint32_t sndseq_length_ms(void) {
    return bgm_len_ms;
}
void sndseq_tempo(unsigned pct) {
    if ((pct < 25u))
        pct = 25u;
    if ((pct > 400u))
        pct = 400u;
    const req_t r = {R_TEMPO, 0, false, -1, NULL, 0, (uint16_t)pct};
    post((&r));
    wait_done();
}
void sndseq_reserve(unsigned voice, bool on) {
    const uint32_t s = mb_lock();
    seq_set_reserved(voice,
                     on); // BGM がそのポートを使っていれば、ここで止めて返す
    mb_unlock(s);
}
void sndseq_end_all(void) {
    const req_t r = {R_END, 0, false, -1, NULL, 0, 0};
    post((&r));
    wait_done();
    reap();
    const uint32_t s = mb_lock();
    reserved = 0;
    mb_unlock(s);
    seq_engine_reset();
    bgm_len_ms = 0;
}
#endif
