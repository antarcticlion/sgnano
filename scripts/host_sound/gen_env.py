#!/usr/bin/env python3
# src/audio/sndenv.h の snd_attack_us_tab / snd_decay_us_tab を作る式（2026-10-18）。MIDI の 0..127 を SID の 16 段の間で対数補間する
A = [2, 8, 16, 24, 38, 56, 68, 80, 100, 250, 500, 800, 1000, 3000, 5000, 8000]
D = [6, 24, 48, 72, 114, 168, 204, 240, 300, 750, 1500, 2400, 3000, 9000, 15000, 24000]
def tab(t):
    out = []
    for v in range(128):
        x = v * 15 / 127; i = int(x); f = x - i
        a = t[i]; b = t[min(i + 1, 15)]
        out.append(int(round(a * (b / a) ** f * 1000)))
    return out
if __name__ == "__main__":
    for name, t in (("snd_attack_us_tab", A), ("snd_decay_us_tab", D)):
        v = tab(t)
        print("static const uint32_t %s[128] = {" % name)
        for i in range(0, 128, 8): print("    " + ", ".join("%8d" % x for x in v[i:i + 8]) + ",")
        print("};")
