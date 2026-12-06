#!/usr/bin/env python3
# src/audio/sndtabs.h を作る（2026-10-18）。python3 scripts/host_sound/gen_tabs.py > src/audio/sndtabs.h
import math
STEP = -20 * math.log10(0.8483)   # audio.c の音量の段の比（1 段 = 約 1.43 dB）
def arr(name, typ, vals, per=8, fmt="%6d", attr=""):
    s = "static const %s %s[%d]%s = {\n" % (typ, name, len(vals), attr)
    for i in range(0, len(vals), per): s += "    " + ", ".join(fmt % v for v in vals[i:i + per]) + ",\n"
    return s + "};\n"
lv = [-32768] + [int(round(20 * math.log10(L / 255) / STEP * 256)) for L in range(1, 256)]     # レベル -> 段 Q8
mv = [-32768] + [int(round(40 * math.log10(x / 127) / STEP * 256)) for x in range(1, 128)]     # MIDI の値 -> 段 Q8（GM の推奨）
nh = [440.0 * 2 ** ((n - 69) / 12) for n in range(128)]
ct = [2 ** (c / 1200) for c in range(100)]
print("// scripts/host_sound/gen_tabs.py で作った表（1 段 = %.4f dB）" % STEP)
print(arr("lvl_steps_q8", "int16_t", lv))
print(arr("midi_steps_q8", "int16_t", mv, attr=" __in_flash(\"snd\")"))
print(arr("note_hz", "float", nh, per=6, fmt="%.6ff", attr=" __in_flash(\"snd\")"))
print(arr("cent_ratio", "float", ct, per=6, fmt="%.7ff", attr=" __in_flash(\"snd\")"))
