#!/bin/bash
# 実機の負荷試験（2026-10-31、標準の試し）: A:/testapp/sgx/stress.sgx（apps/stress/stress.c。2026-12-18 に S: から変更、STRESS_SGX で変えられる）を遠隔コマンドで走らせ、
# UART のログの "STRESS RESULT:" の行で合否を返す（PASS = 0、FAIL・結果なし = 1）。
#   画面モード 3 で FB・ローレゾの BG 2 面・オブジェクト（乱れが出るまで 1 秒に 1 つ増やし、出たら 1 つ減らす）を描きながら、
#   別のタスクで 128KB の書き込み・読み返し・照らし合わせを 60 秒（準備のできた FAT のドライブ、S: を除く。書いたファイルは終わりに消す）
#   LAN は試しの間止めて（NET OFF）、終わったら戻す: テキスト面 + ローレゾ面 + LAN の受け場で SRAM が埋まり、FAT の受け場が残らないため（2026-10-31）
#   使い方: scripts/stress_sgx.sh [-o ログ] [-d ドライブ（"G:"。無ければ試しに書けた最初の FAT のドライブ）] [-t 秒]   前提: 実機がファイラーで、A:/testapp/sgx/stress.sgx がある（無ければ build/sgx/stress.sgx を zm.sh で入れる）
set -u
cd "$(dirname "$0")/.."
LOG=${CLAUDE_JOB_DIR:-/tmp}/stress_sgx.log
ARGS=""
while [ $# -gt 0 ]; do
  case "$1" in -o) LOG=$2; shift 2 ;; -d|-t|-n) ARGS="$ARGS\t$1\t$2"; shift 2 ;; *) echo "unknown option $1"; exit 2 ;; esac
done
export STRESS_ARGS="$ARGS"
python3 scripts/testapp_dev.py extract sgx || exit 1
python3 - <<'P'
import serial, time
s = serial.Serial('/dev/ttyACM0', 921600, timeout=0.1)
s.write(b"\x1eNET OFF\n"); s.flush(); time.sleep(2)
import os
a = os.environ.get("STRESS_ARGS", "").replace("\\t", "\t")
# testapp は A: に置く（2026-12-17 ユーザー指示）。別の置き場は STRESS_SGX で
s.write(("\x1eRBRUN %s%s\n" % (os.environ.get("STRESS_SGX", "A:/testapp/sgx/stress.sgx"), a)).encode()); s.flush()
P
timeout 90 scripts/console.sh -t 75 -o "$LOG" >/dev/null 2>&1
timeout 6 scripts/console.sh -k ' ' -t 1 >/dev/null 2>&1      # 終わりの「何かキー」でファイラーへ
python3 -c "import serial,time; s=serial.Serial('/dev/ttyACM0',921600,timeout=0.1); time.sleep(1); s.write(b'\x1eNET ON\n'); s.flush()"
R=$(grep -a -o "STRESS RESULT:.*" "$LOG" | tail -1 | tr -d '\r')
grep -a "\[stress\]" "$LOG" | tr -d '\r' | sed -n '1p;$p'
if [ -z "$R" ]; then echo "stress: no result line (log: $LOG)"; exit 1; fi
echo "$R"
case "$R" in "STRESS RESULT: PASS"*) exit 0 ;; *) exit 1 ;; esac
