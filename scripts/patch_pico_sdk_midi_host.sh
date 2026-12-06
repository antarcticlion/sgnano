#!/usr/bin/env bash
# TinyUSB 0.18 の usbh.c は CFG_TUH_MIDI の IAD 判定で AUDIO_SUBCLASS_CONTROL /
# AUDIO_FUNC_PROTOCOL_CODE_UNDEF を使うが、class/audio/audio.h を読んでいない。
# USB MIDI ホスト（src/midi/midi_usb_host.c）をビルドする前に 1 回だけ include を足す。
#   scripts/patch_pico_sdk_midi_host.sh [PICO_SDK_PATH]
set -euo pipefail
SDK=${1:-${PICO_SDK_PATH:-$HOME/pico-sdk}}
F="$SDK/lib/tinyusb/src/host/usbh.c"
[ -f "$F" ] || { echo "no such file: $F" >&2; exit 1; }
if grep -q 'class/audio/audio.h' "$F"; then
    echo "already patched: $F"
    exit 0
fi
python3 - "$F" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
old = '#include "hub.h"\n'
new = '#include "hub.h"\n#if CFG_TUH_MIDI\n#include "class/audio/audio.h"\n#endif\n'
if old not in s:
    raise SystemExit('usbh.c: include "hub.h" not found')
open(p, 'w').write(s.replace(old, new, 1))
print('patched', p)
PY
