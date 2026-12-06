#!/usr/bin/env bash
# cmake 構成 + ビルド（Ninja）。使い方: scripts/build.sh [clean]
set -euo pipefail
cd "$(dirname "$0")/.."
: "${PICO_SDK_PATH:?PICO_SDK_PATH が未設定です}"
[ "${1:-}" = "clean" ] && rm -rf build
# Ruby の mruby（libmruby.a）はリポジトリに入れていない。無ければ組む（初回だけ 15〜20 分）
[ -f build_mruby/out/rp2350/lib/libmruby.a ] || tools/mruby/build.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
echo
ls -l build/sgnano.uf2 build/sgnano.elf
