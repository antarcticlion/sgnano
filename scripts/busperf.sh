#!/bin/bash
# バスの取り合いを数える（2026-10-18）。BUSCTRL の性能カウンタ 4 本を SWD で設定し、止めずに 1 窓ぶん数えて読む。
# 数えられるのはバスの口（SRAM の帯・XIP・APB・速い周辺など）ごとで、どの主（コア・DMA）からかは分からない。
#
#   使い方: scripts/busperf.sh [-w 窓のミリ秒] [-n 回] [組...]
#     組: sram（SRAM0〜3 の取り合い）、sram2（SRAM4〜7）、xip（XIP_MAIN0/1 のアクセスと取り合い）、peri（APB・FASTPERI・SIOB の取り合い）、
#         または 事象の番号を 4 つまで「,」で（例 0x36,0x37,0x0e,0x0f。番号は pico-sdk の hardware/regs/busctrl.h の PERFSEL0_VALUE_*）
#   既定: -w 100 -n 3 sram xip peri
# カウンタは 24 ビットで飽和する（0xFFFFFF）。飽和したら窓を短くする
set -e
cd "$(dirname "$0")/.."
O=${OPENOCD:-$HOME/Project/openocd}
W=100; N=3; SETS=()
while [ $# -gt 0 ]; do
    case "$1" in
        -w) W=$2; shift 2 ;;
        -n) N=$2; shift 2 ;;
        *) SETS+=("$1"); shift ;;
    esac
done
[ ${#SETS[@]} -eq 0 ] && SETS=(sram xip peri)
BASE=0x40068000                                  # BUSCTRL
declare -A NAME=([0x02]=siob_proc1_contested [0x06]=siob_proc0_contested [0x0a]=apb_contested [0x0b]=apb_access
                 [0x0e]=fastperi_contested [0x0f]=fastperi_access
                 [0x22]=sram5_contested [0x26]=sram4_contested [0x1e]=sram6_contested [0x1a]=sram7_contested
                 [0x2a]=sram3_contested [0x2e]=sram2_contested [0x32]=sram1_contested [0x36]=sram0_contested
                 [0x3a]=xip1_contested [0x3b]=xip1_access [0x3e]=xip0_contested [0x3f]=xip0_access)
for set in "${SETS[@]}"; do
    case "$set" in
        sram)  ev=(0x36 0x32 0x2e 0x2a) ;;
        sram2) ev=(0x26 0x22 0x1e 0x1a) ;;
        xip)   ev=(0x3f 0x3e 0x3b 0x3a) ;;
        peri)  ev=(0x0a 0x0e 0x06 0x02) ;;
        *)     IFS=, read -ra ev <<< "$set" ;;
    esac
    cmds=(-c "mww $((BASE + 8)) 1")                  # PERFCTR_EN
    for i in 0 1 2 3; do
        [ -n "${ev[$i]}" ] && cmds+=(-c "mww $((BASE + 0x10 + i * 8)) ${ev[$i]}")
    done
    for r in $(seq 1 "$N"); do
        for i in 0 1 2 3; do cmds+=(-c "mww $((BASE + 0x0c + i * 8)) 0"); done   # 書くと 0 に戻る
        cmds+=(-c "sleep $W")
        for i in 0 1 2 3; do cmds+=(-c "mdw $((BASE + 0x0c + i * 8)) 1"); done
    done
    cmds+=(-c "rp2350.cm0 mww 0xE000EDF0 0xA05F0000" -c "rp2350.cm1 mww 0xE000EDF0 0xA05F0000")
    vals=($("$O/src/openocd" -s "$O/tcl" -f interface/cmsis-dap.cfg -f target/rp2350.cfg -c "adapter speed 5000" -c init "${cmds[@]}" -c exit 2>&1 \
            | awk '/^0x4006/{print strtonum("0x"$2)}'))
    k=0
    for r in $(seq 1 "$N"); do
        line="[$set ${W}ms]"
        for i in 0 1 2 3; do
            [ -z "${ev[$i]}" ] && { k=$((k + 1)); continue; }
            e=$(printf "0x%02x" $((ev[$i])))
            v=${vals[$k]}; k=$((k + 1))
            [ "$v" = 16777215 ] && v="$v(sat)"
            line+=" ${NAME[$e]:-ev$e}=$v"
        done
        echo "$line"
    done
done
