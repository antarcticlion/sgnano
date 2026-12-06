// サウンドのホストの試し（2026-10-18、scripts/test_sound.py から）。
//   main env                 : エンベロープ（src/audio/sndenv.h）の時間を測る
//   main seq FILE.mid        : シーケンサー（src/audio/sndseq.c）に曲を仮の時計で流し、発音マネージャへの命令を数える
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "audio/sndenv.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "audio/audio.h"

// ---- 発音マネージャの代わり（命令を数える）----
static uint64_t now_us;
static int on[8], note_of[8], ons, offs, overlaps, max_poly, waves, adsrs, levels, bends, modes, freqs, pans, pcms;
static int port_ons[8], port_offs[8], port_waves[8], mode_of[8];
static long hist_note[128];
unsigned snd_port_count(void) { return 4; }
bool snd_is_open(void) { return true; }
bool snd_note_on(unsigned ch, unsigned note, unsigned vel) {
    if (ch >= 4 || !vel) return false;
    if (on[ch]) overlaps++;              // 同じポートで、前の音をリリースせずに次（モノの書き方なら起きる。数えるだけ）
    on[ch] = 1; note_of[ch] = (int)note; ons++; hist_note[note]++; port_ons[ch]++;
    int p = 0; for (int i = 0; i < 4; i++) p += on[i];
    if (p > max_poly) max_poly = p;
    return true;
}
bool snd_note_off(unsigned ch) { if (ch < 4 && on[ch]) { on[ch] = 0; offs++; port_offs[ch]++; } return true; }
bool snd_volume(unsigned ch, unsigned v) { (void)ch; (void)v; levels++; return true; }
bool snd_expression(unsigned ch, unsigned v) { (void)ch; (void)v; levels++; return true; }
bool snd_pan(unsigned ch, unsigned v) { (void)ch; (void)v; pans++; return true; }
bool snd_pcm(unsigned ch, const int8_t *data, unsigned n) { (void)ch; (void)data; (void)n; pcms++; return true; }
bool snd_adsr(unsigned ch, unsigned a, unsigned d, unsigned s, unsigned r) { (void)ch; (void)a; (void)d; (void)s; (void)r; adsrs++; return true; }
bool snd_wave(unsigned ch, unsigned w) { (void)ch; (void)w; waves++; if (ch < 8) port_waves[ch]++; return true; }
bool snd_bend(unsigned ch, int b, unsigned r) { (void)ch; (void)b; (void)r; bends++; return true; }
bool snd_set_mode(unsigned ch, unsigned m) { (void)ch; (void)m; modes++; if (ch < 8) mode_of[ch] = (int)m; return true; }
bool snd_freq(unsigned ch, float hz) { (void)ch; (void)hz; freqs++; return true; }
float snd_note_hz(unsigned note) { return 440.0f * powf(2.0f, ((float)note - 69.0f) / 12.0f); }

#ifdef SNDSEQ_HOST_TEST
extern int seq_debug_voice_mch(unsigned v);
#endif

static int env_test(void) {
    int fails = 0;
    // アタック: 0 -> 255 にかかる時間、ディケイ・リリース: 255 -> 0
    const unsigned vals[] = { 0, 32, 64, 96, 127 };
    for (unsigned k = 0; k < 5; k++) {
        snd_env_t e = { 0 };
        e.att_inc = snd_attack_inc(vals[k]); e.dec_unit = snd_decay_unit(0); e.rel_unit = snd_decay_unit(vals[k]);
        e.sus_level = SND_LEVEL_MAX;
        snd_env_gate_on(&e);
        unsigned n = 0;
        while (e.phase == SND_PH_ATTACK && n < 100000000u) { snd_env_step(&e); n++; }
        const double att_ms = n * SND_TICK_US / 1000.0, att_want = snd_attack_us_tab[vals[k]] / 1000.0;
        snd_env_gate_off(&e); n = 0;
        while (e.phase == SND_PH_RELEASE && n < 100000000u) { snd_env_step(&e); n++; }
        const double rel_ms = n * SND_TICK_US / 1000.0, rel_want = snd_decay_us_tab[vals[k]] / 1000.0;
        const int ok = (att_ms >= att_want * 0.9 - 0.6 && att_ms <= att_want * 1.1 + 0.6) && (rel_ms >= rel_want * 0.85 - 1.0 && rel_ms <= rel_want * 1.15 + 1.0);
        printf("env %3u: attack %9.1f ms (table %9.1f)  release %9.1f ms (table %9.1f)  %s\n", vals[k], att_ms, att_want, rel_ms, rel_want, ok ? "OK" : "NG");
        fails += !ok;
    }
    // ディケイしてサステインで止まる
    snd_env_t e = { 0 };
    e.att_inc = snd_attack_inc(0); e.dec_unit = snd_decay_unit(20); e.rel_unit = snd_decay_unit(20); e.sus_level = snd_sustain_level(64);
    snd_env_gate_on(&e);
    for (int i = 0; i < 20000; i++) snd_env_step(&e);
    const int ok = e.phase == SND_PH_SUSTAIN && (e.level >> 16) == 128u;
    printf("env sustain 64: phase %u level %u  %s\n", e.phase, e.level >> 16, ok ? "OK" : "NG");
    return fails + !ok;
}

// 2026-10-29: port 0 is borrowed for an effect only while it sounds.  Start the
// BGM, wait until it uses port 0, reserve it (the BGM voice must be released),
// check the BGM stays off port 0 while reserved, then release it and check the
// BGM uses port 0 again.
static int seq_borrow_test(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); return 1; }
    static uint8_t d[1 << 20];
    const uint32_t len = (uint32_t)fread(d, 1, sizeof d, f);
    fclose(f);
    static seq_player_t p;
    seq_engine_reset();
    seq_set_reserved(0, false);
    memset(&p, 0, sizeof p);
    const char *why = "";
    if (!seq_parse(&p, d, len, &why)) { printf("parse: %s\n", why); return 1; }
    now_us = 0;
    p.voice = -1; p.loop = false;
    seq_begin(0, &p, 0);
    int fails = 0;
    while (p.active && !on[0] && now_us < 20000000ull) {
        const uint64_t next = seq_advance(0, &p, now_us);
        if (next == UINT64_MAX) break;
        now_us = next;
    }
    if (!on[0]) { printf("borrow: the BGM never used port 0\n"); return 1; }
    const int borrowed_ch = seq_debug_voice_mch(0);
    if (borrowed_ch < 0) { printf("NG: no BGM channel on port 0\n"); fails++; }
    const int off0 = port_offs[0];
    seq_set_reserved(0, true);
    printf("borrow: reserve(0) -> on[0]=%d off(0) %d->%d\n", on[0], off0, port_offs[0]);
    if (on[0] || port_offs[0] == off0) { printf("NG: the BGM note on port 0 was not released\n"); fails++; }
    // A second effect can start before the first one ends.  Reserve again and
    // release at once: the saved BGM note must not have been forgotten, and it
    // must come back on port 0 (not on another port).
    const int n0i = port_ons[0];
    seq_set_reserved(0, true);
    seq_set_reserved(0, false);
    if (port_ons[0] != n0i + 1) { printf("NG: the borrowed note was not restored at once (port 0 ons %d -> %d)\n", n0i, port_ons[0]); fails++; }
    else printf("borrow: overlapping reserve restored port 0 at once\n");
    seq_set_reserved(0, true);                  // reserve it again for the rest of the test
    if (on[0]) { printf("NG: port 0 is still sounding after the second reserve\n"); fails++; }
    const int n0 = port_ons[0];
    const uint64_t until = now_us + 5000000ull;
    int borrowed_on_other = 0;
    while (p.active && now_us < until) {
        for (int v = 1; v < 4; v++) if (seq_debug_voice_mch((unsigned)v) == borrowed_ch) borrowed_on_other++;
        const uint64_t next = seq_advance(0, &p, now_us);
        if (next == UINT64_MAX) break;
        now_us = next;
    }
    if (port_ons[0] != n0) { printf("NG: the BGM used port 0 while reserved (%d -> %d)\n", n0, port_ons[0]); fails++; }
    // The channel that lost its port to the effect must stay silent until the
    // port is returned: if it moves to another port, it steals the bass etc.
    if (borrowed_ch >= 0 && borrowed_on_other) {
        printf("NG: borrowed channel %d moved to another port (%d steps)\n", borrowed_ch, borrowed_on_other); fails++;
    } else printf("borrow: borrowed channel stayed off the other ports\n");
    // The noise effect leaves the port in NOISE_MODE; releasing it must put the
    // port back in WT and invalidate the cached patch so the BGM reprograms it.
    snd_set_mode(0, SND_MODE_NOISE);
    const int w0 = port_waves[0];
    seq_set_reserved(0, false);
    if (mode_of[0] != SND_MODE_WT) { printf("NG: the port stayed in mode %d after release\n", mode_of[0]); fails++; }
    const int n0b = port_ons[0];
    const uint64_t until2 = now_us + 10000000ull;
    while (p.active && port_ons[0] == n0b && now_us < until2) {
        const uint64_t next = seq_advance(0, &p, now_us);
        if (next == UINT64_MAX) break;
        now_us = next;
    }
    if (port_ons[0] == n0b) { printf("NG: the BGM did not use port 0 after release\n"); fails++; }
    else if (port_waves[0] == w0) { printf("NG: the BGM did not reprogram the wave on port 0\n"); fails++; }
    else printf("borrow: released -> the BGM used port 0 again (WT, wave reprogrammed)\n");
    printf("borrow: %s\n", fails ? "NG" : "OK");
    return fails;
}

// 2026-11-12: jump effects borrow port 0 for 100 ms every 700 ms.  The bass
// (channel 3) must keep exactly the same number of sounding steps as a run
// without effects: a borrowed port must not drift to another channel.
static int seq_cycle_test(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); return 1; }
    static uint8_t d[1 << 20];
    const uint32_t len = (uint32_t)fread(d, 1, sizeof d, f);
    fclose(f);
    unsigned long bass[2] = { 0, 0 }, steps[2] = { 0, 0 };
    int fails = 0;
    for (int run = 0; run < 2; run++) {
        static seq_player_t p;
        const char *why = "";
        seq_engine_reset();
        memset(&p, 0, sizeof p);
        if (!seq_parse(&p, d, len, &why)) { printf("parse: %s\n", why); return 1; }
        now_us = 0;
        p.voice = -1; p.loop = false;
        seq_begin(0, &p, 0);
        int phase = 0;
        uint64_t next_effect = 500000, effect_off = 0;
        while (p.active && now_us < 45000000ull) {
            if (run == 1) {
                if (phase == 0 && now_us >= next_effect) {
                    seq_set_reserved(0, true);
                    effect_off = now_us + 100000ull;
                    phase = 1;
                } else if (phase == 1 && now_us >= effect_off) {
                    seq_set_reserved(0, false);
                    next_effect = now_us + 600000ull;
                    phase = 0;
                }
            }
            const uint64_t next = seq_advance(0, &p, now_us);
            if (next == UINT64_MAX) break;
            now_us = next; steps[run]++;
            int bass_on = 0;
            for (unsigned v = 0; v < 4u; v++) if (seq_debug_voice_mch(v) == 3) bass_on = 1;
            bass[run] += (unsigned long)bass_on;
        }
        printf("cycle: bass %lu/%lu steps %s effects\n", bass[run], steps[run], run ? "with" : "without");
    }
    if (bass[1] != bass[0]) {
        printf("NG: the bass lost %lu steps when port 0 was borrowed\n", bass[0] - bass[1]);
        fails++;
    }
    if (steps[1] != steps[0]) { printf("NG: the song length changed (%lu vs %lu steps)\n", steps[0], steps[1]); fails++; }
    printf("cycle: %s\n", fails ? "NG" : "OK");
    return fails;
}

static int seq_test(const char *path, int want_notes, double want_s) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); return 1; }
    static uint8_t d[1 << 20];
    const uint32_t len = (uint32_t)fread(d, 1, sizeof d, f);
    fclose(f);
    static seq_player_t p;
    const char *why = "";
    seq_engine_reset();
    memset(&p, 0, sizeof p);
    if (!seq_parse(&p, d, len, &why)) { printf("parse: %s\n", why); return 1; }
    p.voice = -1; p.loop = false;
    seq_begin(0, &p, 0);
    uint64_t last_note = 0; int steps = 0;
    while (p.active && now_us < 3600ull * 1000000u) {
        const uint64_t next = seq_advance(0, &p, now_us);
        if (next == UINT64_MAX) break;
        if (ons) last_note = now_us;
        now_us = next; steps++;
    }
    const uint32_t len_ms = seq_measure_ms(d, len);
    int fails = 0;
    printf("seq %s: tracks %u div %u, note on %d off %d (overlaps %d), max poly %d, waves %d adsr %d levels %d bends %d modes %d freq %d pans %d\n",
           path, p.ntrk, p.div, ons, offs, overlaps, max_poly, waves, adsrs, levels, bends, modes, freqs, pans);
    printf("seq: ended at %.3f s (measured length %.3f s), active=%d\n", now_us / 1e6, len_ms / 1000.0, p.active);
    if (want_notes >= 0 && ons != want_notes) { printf("NG: note on %d, want %d\n", ons, want_notes); fails++; }
    if (ons != offs + 0 && on[0] + on[1] + on[2] + on[3]) { printf("NG: notes left sounding\n"); fails++; }
    if (want_s > 0 && (len_ms / 1000.0 < want_s - 0.05 || len_ms / 1000.0 > want_s + 0.05)) { printf("NG: length %.3f s, want %.3f\n", len_ms / 1000.0, want_s); fails++; }
    if (max_poly > 4) { printf("NG: more than 4 voices\n"); fails++; }
    (void)last_note; (void)steps;
    return fails;
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "env")) return env_test() ? 1 : 0;
    if (argc >= 3 && !strcmp(argv[1], "seq")) return seq_test(argv[2], argc > 3 ? atoi(argv[3]) : -1, argc > 4 ? atof(argv[4]) : 0) ? 1 : 0;
    if (argc >= 3 && !strcmp(argv[1], "borrow")) return seq_borrow_test(argv[2]) ? 1 : 0;
    if (argc >= 3 && !strcmp(argv[1], "cycle")) return seq_cycle_test(argv[2]) ? 1 : 0;
    fprintf(stderr, "usage: %s env | seq FILE [notes seconds] | borrow FILE | cycle FILE\n", argv[0]);
    return 2;
}
