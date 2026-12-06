#!/bin/bash
# lrzsz（sz / rz）を build_tools/lrzsz に取ってくる（2026-10-16）。sudo は要らない（apt-get download で .deb を取って展開する）。
# ZMODEM のホスト試験（scripts/test_zmodem.py）と、実機とのファイルのやり取り（scripts/zm.sh）が使う
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
D=$ROOT/build_tools/lrzsz
if [ -x "$D/root/usr/bin/sz" ]; then exit 0; fi
mkdir -p "$D"
cd "$D"
apt-get download lrzsz
dpkg-deb -x lrzsz_*.deb root
"$D/root/usr/bin/sz" --version | head -1
