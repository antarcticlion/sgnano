#!/usr/bin/env bash
# Arm 公式の GNU Toolchain を ~/toolchains へ入れる（sudo 不要）。
#
# **pico-sdk はツールチェーンを同梱していない。** `arm-none-eabi-gcc` を
# PATH か `PICO_TOOLCHAIN_PATH` から探すだけなので、任意の場所に置いて指せばよい。
# SDK 付属の 10.3.1 は残したまま、解析用に新しいものを併用できる。
set -eu
VER="${1:-14.2.rel1}"
DIR="$HOME/toolchains"
mkdir -p "$DIR"; cd "$DIR"
NAME="arm-gnu-toolchain-${VER}-x86_64-arm-none-eabi"
[ -d "$NAME" ] && { echo "すでにある: $DIR/$NAME"; exit 0; }
URL="https://developer.arm.com/-/media/Files/downloads/gnu/${VER}/binrel/${NAME}.tar.xz"
echo "取得中: $URL"
curl -L -o tc.tar.xz "$URL"
tar xf tc.tar.xz && rm tc.tar.xz
"$DIR/$NAME/bin/arm-none-eabi-gcc" --version | head -1
echo "使い方: cmake -DPICO_TOOLCHAIN_PATH=$DIR/$NAME/bin ..."
