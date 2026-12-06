// 音源の試験（C メジャーの音階をボイスごとにずらして重ねる）。audio/audiotest.h。
// 実機のテスト用アプリから呼ばれる。音源そのものは audio.c、発音の管理は sndmgr.c。
#include "audio/audiotest.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "audio/audio.h"

// Cメジャースケールを上って下りる（ボイスごとに2音ずつずらして重ねる）。
// ノートごとに波形を切り替え、指数的に減衰するエンベロープを付ける。
#define TICK_MS 10
#define NOTE_MS 400
#define PATTERN_LEN 14 // 0..7 を上って 6..1 を下る

static const float scale_hz[8] = {261.63f, 293.66f, 329.63f, 349.23f,
                                  392.00f, 440.00f, 493.88f, 523.25f};
static const int pattern[PATTERN_LEN] = {0, 1, 2, 3, 4, 5, 6,
                                         7, 6, 5, 4, 3, 2, 1};

#define WAVE_COUNT                                                             \
    AUDIO_WAVE_COUNT // audio.h の AUDIO_WAVE_* と並び順を一致させてある
static const char *const wave_names[WAVE_COUNT] = {
    "sine", "triangle", "saw", "square", "pulse25", "organ", "noise"};

// ---- 手動モード（USB-CDC のキー入力）----
// 定常音を鳴らして、波形・音量・符号解釈を切り替えながら聞き分ける（PT8211 の動作確認用）
static bool verbose; // true: ノートごとに音程をログに出す（既定は静か）
static bool manual;
static unsigned man_wave;
static unsigned man_gain_step = ((AUDIO_GAIN_STEPS - 1)); // フルスケール
static float man_hz = 440.0f;
static int man_invert, man_flip;
static int man_format = PT8211_FORMAT_DEFAULT;

static unsigned step, wave_set, ms_in_note;
static bool
    decay_test; // true: 1音だけ伸ばし、ゆっくり1回だけ32段階を減衰させる（切り分け用）
static int decay_voice =
    -1; // -1: 全ボイス。0以上: そのボイスだけ鳴らし、他は無音にする
static unsigned decay_ms, decay_step;
static bool unison; // true: 全ボイスを同じ音程・同じ波形にする（切り分け用）
static int solo_voice =
    -1; // -1: 通常(全ボイス)。0以上: そのボイスだけ発音し、他は無音にする（切り分け用）
static unsigned gain_step
    [AUDIO_MAX_VOICES]; // 音量の段階（0..AUDIO_GAIN_STEPS-1）。エンベロープで減っていく
static unsigned wave_index[AUDIO_MAX_VOICES];

// 音色・音量は、起動時に計算済みのテーブルへアドレスを切り替えるだけで変える（audio_set_voice）。
// CPU は再生中に波形を書き換えない。

static void note_on(void) {
    const unsigned n = audio_voice_count();
    for (unsigned v = 0; (v < n); (v++)) {
        audio_stop_test_tone(
            v); // T キーの試験音（別経路のDMA）が有効なら通常再生に戻す
        if (((solo_voice >= 0) && ((int)v != solo_voice))) {
            gain_step[v] = 0;
            audio_set_voice(v, wave_index[v], 0); // 無音のまま維持
            continue;
        }
        int deg = pattern[((step + (unison ? 0 : (2 * v))) % PATTERN_LEN)];
        wave_index[v] = ((unison ? (wave_set % WAVE_COUNT)
                                 : ((wave_set + v) % WAVE_COUNT)));
        float real = audio_set_freq(v, scale_hz[deg]);
        gain_step[v] = ((AUDIO_GAIN_STEPS -
                         1)); // フルスケール。以降エンベロープで減衰する
        if ((verbose && (v < 2)))
            printf("[audio] step %u voice %u: %.2f Hz (%s)\n", step, v, real,
                   wave_names[wave_index[v]]);
    }
}

#define MANUAL_VOICE                                                           \
    1u // 手動再生(1-6キー等)はこのボイスだけで鳴らす。他は無音にする

static void manual_apply(void) {
    audio_set_data_mode(man_invert, man_flip);
    const unsigned n = audio_voice_count();
    float real = 0.0f;
    for (unsigned v = 0; (v < n); (v++)) {
        audio_stop_test_tone(
            v); // T キーの試験音（別経路のDMA）が有効なら通常再生に戻す
        if ((v != MANUAL_VOICE)) {
            audio_set_voice(v, man_wave, 0);
            continue;
        } // 無音のまま維持
        audio_set_format(v, man_format);
        real = audio_set_freq(v, man_hz);
        audio_set_voice(v, man_wave, man_gain_step);
    }
    printf(
        "[audio] manual: voice=%u wave=%s freq=%.2f Hz (fs=%.0f Hz) gain_step=%u/%u format=%s invert=%d flip_msb=%d\n",
        MANUAL_VOICE, wave_names[man_wave], real, (real * AUDIO_WAVE_SAMPLES),
        man_gain_step, ((unsigned)AUDIO_GAIN_STEPS - 1),
        ((man_format == PT8211_FORMAT_I2S) ? "I2S" : "LSJ"), man_invert,
        man_flip);
}

// 1音を伸ばし、200msに1段ずつゆっくり32段階だけ減衰させる（繰り返さない）。つなぎ目の確認用。
// only_voice: -1 なら全ボイス、0以上ならそのボイスだけ鳴らし、他は無音にする。
static void start_decay_test(int only_voice) {
    manual = false;
    unison = false;
    solo_voice = -1;
    decay_test = true;
    decay_ms = 0;
    decay_step = ((AUDIO_GAIN_STEPS - 1));
    decay_voice = only_voice;
    audio_set_data_mode(0, 0);
    man_invert = ((man_flip = 0));
    man_format = PT8211_FORMAT_DEFAULT;
    for (unsigned v = 0; (v < audio_voice_count()); (v++)) {
        audio_stop_test_tone(v);
        wave_index[v] = 0; // sine
        bool play = (((only_voice < 0) || ((int)v == only_voice)));
        if (play)
            audio_set_freq(v, 440.0f);
        gain_step[v] = ((play ? decay_step : 0));
        audio_set_voice(v, 0, gain_step[v]);
    }
    printf(
        "[audio] decay test: voice=%s, 440Hz sine, 1 step per 200ms, 32 steps down to silence\n",
        ((only_voice < 0) ? "all" : ((only_voice == 0) ? "0" : "1")));
}

static void print_help(void) {
    printf(
        "[audio] keys: 1-6=wave(sine,triangle,saw,square,pulse25,organ) Ctrl-U/Ctrl-Y(or -)=gain up/down  Ctrl-P/Ctrl-O(or [)=semitone up/down  k=flip MSB  n=invert sign  0=auto melody  9=unison  7=solo next voice (cycles)  8=solo voice1  d=decay test(all)  Ctrl-E=decay test(voice1)  i=toggle I2S/LSJ format  A=48kHz/1kHz fixed test tone  y=stop test tone  m=mute all(wiring test)  M=unmute  C=pin capture test(self-consistency only; cannot judge format)  q=per-note log  h=help\n");
}

void audiotest_key(int c) {
    switch (c) {
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
        man_wave = (unsigned)(c - '1');
        manual = true;
        break;
    // 【2026-10-04】+ = _ ] ? e はキーの表（ストレージ・USB）が先に拾って届いていなかったので Ctrl キーへ移した
    //（docs/sgnano_keys.pdf を作って見つかった）。隣り合うキーを組にする: Ctrl-U/Y = 音量、Ctrl-P/O = 半音
    case 0x15: /* Ctrl-U */
        if ((man_gain_step < (AUDIO_GAIN_STEPS - 1)))
            man_gain_step++;
        manual = true;
        break;
    case 0x19: /* Ctrl-Y */
    case '-':
        if ((man_gain_step > 0))
            man_gain_step--;
        manual = true;
        break;
    case 0x10: /* Ctrl-P */
        man_hz *= 1.0594631f;
        manual = true;
        break;
    case 0x0F: /* Ctrl-O */
    case '[':
        man_hz /= 1.0594631f;
        manual = true;
        break;
    case 'k':
        man_flip = (!man_flip);
        manual = true;
        break; // 旧 'f'（映像のフォント切替と衝突するため移動）
    case 'n':
        man_invert = (!man_invert);
        manual = true;
        break;
    case 'i':
        man_format = (((man_format == PT8211_FORMAT_I2S) ? PT8211_FORMAT_LSJ
                                                         : PT8211_FORMAT_I2S));
        manual = true;
        break;
    case '0':
        manual = false;
        decay_test = false;
        unison = false;
        solo_voice = -1;
        audio_set_data_mode(0, 0);
        man_invert = ((man_flip = 0));
        man_format = PT8211_FORMAT_DEFAULT;
        audiotest_start();
        printf("[audio] auto melody\n");
        return;
    case '9':
        manual = false;
        decay_test = false;
        unison = true;
        solo_voice = -1;
        audio_set_data_mode(0, 0);
        man_invert = ((man_flip = 0));
        man_format = PT8211_FORMAT_DEFAULT;
        audiotest_start();
        printf("[audio] auto melody (unison: same pitch/wave on all voices)\n");
        return;
    case '7': { // 押すたびに 0 -> 1 -> ... -> 最後のボイス -> 0 と回る（2026-10-03、6ボイスの基板を1チップずつ聞くため）
        const int next = ((
            (solo_voice < 0) ? 0
                             : ((solo_voice + 1) % (int)audio_voice_count())));
        manual = false;
        decay_test = false;
        unison = false;
        solo_voice = next;
        audio_set_data_mode(0, 0);
        man_invert = ((man_flip = 0));
        man_format = PT8211_FORMAT_DEFAULT;
        audiotest_start();
        printf(
            "[audio] auto melody (solo: voice %d only, GP%u..GP%u) -- press 7 again for the next voice\n",
            next,
            ((next < 4) ? (18u + (3u * (unsigned)next))
                        : (33u + (3u * (unsigned)(next - 4)))),
            (((next < 4) ? (18u + (3u * (unsigned)next))
                         : (33u + (3u * (unsigned)(next - 4)))) +
             2u));
        return;
    }
    case '8':
        manual = false;
        decay_test = false;
        unison = false;
        solo_voice = 1;
        audio_set_data_mode(0, 0);
        man_invert = ((man_flip = 0));
        man_format = PT8211_FORMAT_DEFAULT;
        audiotest_start();
        printf("[audio] auto melody (solo: voice 1 only)\n");
        return;
    case 'C': // 自己診断: 定常音にして出力ピンをキャプチャ（旧 't'）
        manual = true;
        manual_apply();
        sleep_ms(50);
        audio_capture_test(MANUAL_VOICE);
        return;
    case 'A': // 固定サンプルレート/音程の試験音（旧 'T'。例: 48kHz・1kHzサイン波）
        manual = true;
        for (unsigned v = 0; (v < audio_voice_count()); (v++))
            audio_test_tone(v, 48000, 1000.0f);
        return;
    case 'y': // T の試験音をやめて通常再生に戻す
        for (unsigned v = 0; (v < audio_voice_count()); (v++))
            audio_stop_test_tone(v);
        manual_apply();
        return;
    case 'm': // 全ボイスを停止し配線をLow固定（原因の切り分け用）
        audio_mute_all(true);
        return;
    case 'M': // ミュート解除（直前の設定で再開）
        audio_mute_all(false);
        manual_apply();
        return;
    case 'd':
        start_decay_test(-1);
        return; // 1音(全ボイス)を伸ばし、ゆっくり1回だけ減衰させる（つなぎ目の確認用）
    case 0x05: /* Ctrl-E */
        audio_debug_switch(1);
        start_decay_test(1);
        return; // 同上、ボイス1だけ。切替の詳細をログに出す
    case 'q':   // ノートごとのログを出す/出さない
        verbose = (!verbose);
        printf("[audio] per-note log %s\n", (verbose ? "on" : "off"));
        return;
    case 'h':
        print_help();
        return;
    default:
        return;
    }
    manual_apply();
}

void audiotest_start(void) {
    step = 0;
    wave_set = 0;
    ms_in_note = 0;
    note_on();
}

void audiotest_tick(void) {
    if (manual)
        return;

    if (decay_test) {
        decay_ms += TICK_MS;
        if (((decay_ms >= 200) &&
             (decay_step >
              0))) { // 200msに1段ずつ、ゆっくり下げる（32段で約6.2秒）
            decay_ms = 0;
            decay_step--;
            for (unsigned v = 0; (v < audio_voice_count()); (v++)) {
                if (((decay_voice >= 0) && ((int)v != decay_voice)))
                    continue; // 無音ボイスは触らない
                gain_step[v] = decay_step;
                audio_set_voice(v, wave_index[v], gain_step[v]);
            }
            printf("[audio] decay: gain_step=%u\n", decay_step);
        }
        return; // 0まで下がったら、そのまま無音を保持する（繰り返さない）
    }

    const unsigned n = audio_voice_count();
    ms_in_note += TICK_MS;
    if ((ms_in_note >= NOTE_MS)) {
        ms_in_note = 0;
        if ((((++step) % PATTERN_LEN) == 0))
            wave_set++; // 1巡ごとに波形を変える
        note_on();
    }
    for (unsigned v = 0; (v < n); (v++)) {
        if (((solo_voice >= 0) && ((int)v != solo_voice)))
            continue; // 無音ボイスは書き換えない
        if ((gain_step[v] > 0))
            gain_step[v]--; // 1段ずつ減衰（1段≒-1.4dB、10msごと）
        if ((ms_in_note >= (NOTE_MS - 30)))
            gain_step[v] = 0; // 末尾30msで無音にしてクリックを避ける
        audio_set_voice(v, wave_index[v], gain_step[v]);
    }
}

// 画面のステータス行用（2026-10-03）
void audiotest_describe(char *buf, unsigned n) {
    if ((!n))
        return;
    if (audio_stream_active())
        snprintf(buf, n, "stream (CD)");
    else if (decay_test)
        snprintf(buf, n, "decay test");
    else if (manual)
        snprintf(buf, n, "manual %s %d.%dHz", wave_names[man_wave], (int)man_hz,
                 ((int)(man_hz * 10.0f) % 10));
    else if ((solo_voice >= 0))
        snprintf(buf, n, "solo v%d", solo_voice);
    else if (unison)
        snprintf(buf, n, "unison");
    else
        snprintf(buf, n, "melody");
}
