#!/usr/bin/env bash
# 両コアが描いているかを、**止めずに**確かめる（2026-10-02 に作り、2026-10-03 に scripts/ へ移した）。
#
#   scripts/check_cores.sh [file.elf]        既定は build/sgnano.elf
#
# 実行したまま `render_core_beat`（コアごとの「描画の段を回した数」、2語。2026-10-16 にペアの取り合いへ変えてからは、片方のコアが
# ほとんどのペアを取ることがあるので、描いたペアの数ではなく生きているしるしを見る）を 0.3 秒あけて2回読み、
# **両方の値が進んでいれば ok**（それより前の ELF には無いので、そのときは `render_core_next` を読む）。終了コード 0 = ok、1 = NG、2 = 使い方・環境の誤り。
# NG のときは、描画まわりの状態変数・両コアの DHCSR と PC（DWT_PCSR）・GP0 の状態をまとめて出す。
#
# 【なぜ要るか】OpenOCD の `reset` は1コアずつリセットするので、core1 だけがブートROM に戻って
# 描画が止まることがあった（9回に1回、CLAUDE.md の「書き込み・リセットの作法」）。測る前に毎回これで確かめる。
# - `halt` しない（PSRAM の QPI の最中に止めると QSPI が壊れる）。読むのは `mdw` と DWT_PCSR だけ。
# - 読み終わったら、**両コアの** C_DEBUGEN を落とす。OpenOCD は接続するだけで立てるので、残すと TinyUSB の
#   assert（TU_BREAKPOINT）で CPU が止まる。
# - GP0（PSRAM の CS）の状態も出すのは、「ファームが起動しない」件の仮説（GP0 のプルダウン）を確かめるため。
#
# 書き込みと組み合わせる例（core1 が止まったら書き込み直す）:
#   for i in 1 2 3 4; do scripts/flash_swd.sh && scripts/check_cores.sh >/dev/null && break; done
set -u
cd "$(dirname "$0")/.."

OPENOCD=${OPENOCD:-$HOME/Project/openocd/src/openocd}
OPENOCD_SCRIPTS=${OPENOCD_SCRIPTS:-$HOME/Project/openocd/tcl}
ADAPTER_SPEED=${ADAPTER_SPEED:-5000}
IFACE=${IFACE:-interface/cmsis-dap.cfg}
TARGET=${TARGET:-target/rp2350.cfg}
ELF=${1:-build/sgnano.elf}

[ -x "$OPENOCD" ] || { echo "OpenOCD が見つかりません: $OPENOCD（環境変数 OPENOCD で指定）" >&2; exit 2; }
[ -f "$ELF" ]     || { echo "ELF が見つかりません: $ELF" >&2; exit 2; }

sym() { arm-none-eabi-nm "$ELF" | awk -v n="$1" '$3==n{print "0x"$1; exit}'; }
ocd() { "$OPENOCD" -s "$OPENOCD_SCRIPTS" -f "$IFACE" -f "$TARGET" -c "adapter speed $ADAPTER_SPEED" -c init "$@" -c exit 2>&1; }
disarm() { ocd -c "rp2350.cm0 mww 0xE000EDF0 0xA05F0000" -c "rp2350.cm1 mww 0xE000EDF0 0xA05F0000" >/dev/null; }

A=$(sym render_core_beat)
[ -n "$A" ] || A=$(sym render_core_next)
[ -n "$A" ] || { echo "render_core_beat が $ELF に見つかりません" >&2; exit 2; }
# 【2026-10-17】core1 が M33BEATOS の ELF（core1_beat がある）: core0 = 描画のループのしるし（render_core_beat[0]）、
# core1 = アプリのループのしるし（core1_beat）。core1 の描画の手伝いは遅れたときだけ描くので、そのしるしは進まないことがある
B=$(sym core1_beat)
if [ -n "$B" ]; then
    rd() { ocd -c "mdw $A 1" -c "mdw $B 1" | grep -E "^0x" | awk '{printf "%s ", $2} END {print ""}'; }
else
    rd() { ocd -c "mdw $A 2" | grep -E "^0x" | awk '{print $2, $3}'; }
fi

first=$(rd); sleep 0.3; second=$(rd)
set -- $first $second
if [ $# -eq 4 ] && [ "$1" != "$3" ] && [ "$2" != "$4" ]; then
    disarm
    echo ok
    exit 0
fi

echo "NG core0 ${1:-?}->${3:-?} core1 ${2:-?}->${4:-?}"
args=()
for s in vga_frame_count vga_underrun_count render_pair_max_us render_halt render_helper_active render_help_wakes core1_beat \
         render_next_f render_next_abs render_busy_f render_busy_abs render_core_pairs \
         pair_f pair_k pair_abs video_start_seq video_core_frame_done render_timeout; do
    a=$(sym "$s"); [ -n "$a" ] && args+=(-c "echo {$s}" -c "mdw $a 2")
done
ocd "${args[@]}" \
    -c "echo {dhcsr0}" -c "rp2350.cm0 mdw 0xE000EDF0" -c "echo {dhcsr1}" -c "rp2350.cm1 mdw 0xE000EDF0" \
    -c "echo {pc0}" -c "rp2350.cm0 mdw 0xE000101C" -c "echo {pc1}" -c "rp2350.cm1 mdw 0xE000101C" \
    -c "echo {sio_gpio_in}" -c "rp2350.cm0 mdw 0xd0000004" -c "echo {pads_gpio0}" -c "rp2350.cm0 mdw 0x40038004" \
    -c "echo {io_gpio0_status}" -c "rp2350.cm0 mdw 0x40028000" -c "echo {io_gpio0_ctrl}" -c "rp2350.cm0 mdw 0x40028004" \
    | grep -A1 -E "^[a-z_0-9]+$" | grep -v "^--" | paste - - | grep -v "^ocd_" | sed 's/^/  /'
disarm
exit 1
