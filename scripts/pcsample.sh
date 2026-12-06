#!/bin/bash
# 止めずにコアの PC（DWT_PCSR、0xE000101C）を N 回読み、関数ごとの割合を出す（2026-11-13。VGM の重い所を探すのに使った）。
#   使い方: scripts/pcsample.sh [ELF] [コア 0|1] [回数]     例: scripts/pcsample.sh build/sgnano.elf 1 3000
# halt しない（mdw だけ）。終わったら両コアの C_DEBUGEN を下ろす（OpenOCD は接続するだけで立てる。立てたままだと
# TinyUSB の TU_BREAKPOINT で止まる）。USB の列挙が落ち着いてから使う。フラッシュにある関数は [flash] を付ける。
set -u
cd "$(dirname "$0")/.."
ELF=${1:-build/sgnano.elf}; CORE=${2:-1}; N=${3:-2000}
OPENOCD=${OPENOCD:-$HOME/Project/openocd/src/openocd}
OPENOCD_SCRIPTS=${OPENOCD_SCRIPTS:-$HOME/Project/openocd/tcl}
TMP=$(mktemp)
trap 'rm -f "$TMP"' EXIT
"$OPENOCD" -s "$OPENOCD_SCRIPTS" -f interface/cmsis-dap.cfg -f target/rp2350.cfg -c "adapter speed 5000" -c init \
  -c "for {set i 0} {\$i < $N} {incr i} { echo [rp2350.cm$CORE mdw 0xE000101C] }" \
  -c "rp2350.cm0 mww 0xE000EDF0 0xA05F0000" -c "rp2350.cm1 mww 0xE000EDF0 0xA05F0000" -c exit 2>&1 \
  | awk '/^0xe000101c/{print $2}' > "$TMP"
echo "samples: $(wc -l < "$TMP") (core $CORE)"
python3 - "$ELF" "$TMP" <<'P'
import sys, subprocess, bisect, collections
elf, pcs = sys.argv[1], sys.argv[2]
syms = []
for l in subprocess.run(['arm-none-eabi-nm', '-C', '-n', '-S', elf], capture_output=True, text=True).stdout.splitlines():
    p = l.split(None, 3)
    if len(p) == 4 and p[2] in 'tTwW':
        syms.append((int(p[0], 16), int(p[1], 16), p[3]))
addrs = [s[0] for s in syms]
c = collections.Counter(); n = 0
for l in open(pcs):
    a = int(l, 16) & ~1; n += 1
    i = bisect.bisect_right(addrs, a) - 1
    name = '?'
    if i >= 0 and a < syms[i][0] + max(syms[i][1], 1) + 64:
        name = syms[i][2][:90] + (' [flash]' if a < 0x20000000 else '')
    c[name] += 1
for k, v in c.most_common(30):
    print('%5.1f%% %s' % (100 * v / max(n, 1), k))
P
