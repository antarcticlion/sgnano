#!/usr/bin/env bash
# フラッシュ後半（0x10800000 から）へ生イメージを書く（2026-11-10、C ボードの S: + フォント ROM 用）。
# 256KB ずつ書き、1 チャンクごとに verify する。probe が外れたら、外れたチャンクから START_CHUNK で再開できる。
#
#   ADAPTER_SPEED=1000 scripts/flash_second_half.sh board_backup/2026-11-10/flash_second_half_8m.bin
#   START_CHUNK=6 ...（chunk 0..5 が検証済みのとき）
#
# HDD は外すこと。100kHz は遅いが確実（README の手順）。1000kHz で probe が外れたら下げる。
set -euo pipefail
BIN=${1:?usage: flash_second_half.sh <bin>}
BASE=${BASE:-0x10800000}
BASE_OFF=$((BASE - 0x10000000))
SPEED=${ADAPTER_SPEED:-1000}
CHUNK=${FLASH_CHUNK:-262144}
RETRIES=${RETRIES:-5}
START_CHUNK=${START_CHUNK:-0}
OPENOCD=${OPENOCD:-$HOME/Project/openocd/src/openocd}
OPENOCD_SCRIPTS=${OPENOCD_SCRIPTS:-$HOME/Project/openocd/tcl}
[ -f "$BIN" ] || { echo "no such file: $BIN" >&2; exit 1; }
total=$(stat -c%s "$BIN")
n=$(( (total + CHUNK - 1) / CHUNK ))
echo "bin=$BIN $total bytes, $n chunks of $CHUNK at $BASE, SWD ${SPEED} kHz"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
ocd() { "$OPENOCD" -s "$OPENOCD_SCRIPTS" -f "$(dirname "$(realpath "$0")")/probe.cfg" -f target/rp2350-rescue.cfg "$@"; }
for i in $(seq "$START_CHUNK" $((n - 1))); do
    off=$((i * CHUNK))
    f="$tmp/chunk_$i.bin"
    dd if="$BIN" of="$f" bs="$CHUNK" skip="$i" count=1 status=none
    sz=$(stat -c%s "$f")
    fo=$((BASE_OFF + off))
    first=$((fo / 4096))
    last=$(((fo + sz - 1) / 4096))
    ok=0
    for attempt in $(seq 1 "$RETRIES"); do
        log="$tmp/chunk_$i.$attempt.log"
        ocd -c "adapter speed $SPEED" -c "init" \
            -c "targets rp2350.cm0 rp2350.cm1" -c "halt" \
            -c "flash erase_sector 0 $first $last" \
            -c "flash write_bank 0 $f $fo" \
            -c "flash verify_bank 0 $f $fo" \
            -c "exit" >"$log" 2>&1 || true
        if grep -q "contents match" "$log" && ! grep -q "Error:" "$log"; then ok=1; break; fi
        echo "  chunk $i attempt $attempt failed; retrying"
    done
    if [ "$ok" -ne 1 ]; then
        echo "chunk $i failed after $RETRIES attempts; logs in $tmp" >&2
        exit 1
    fi
    echo "  chunk $i/$((n - 1)) ok (sector $first..$last)"
done
ocd -c "adapter speed $SPEED" -c "init" -c "cold_reset" \
    -c "rp2350.cm0 mww 0xE000EDF0 0xA05F0000" -c "rp2350.cm1 mww 0xE000EDF0 0xA05F0000" \
    -c "exit" >/dev/null 2>&1 || true
echo "written $BIN at $BASE"
