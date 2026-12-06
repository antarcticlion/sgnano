#!/usr/bin/env bash
# Build sgbasic.sgx for sgnano without modifying the sgnano tree.
#
#   SGNANO_DIR=../sgnano ./targets/sgnano/build.sh
#
# Uses only the public SGX SDK headers, crt0, libc shim, DSP wrappers and
# linker script.  The result is ./sgbasic.sgx plus build/sgnano/*.elf/map.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SGNANO_DIR=${SGNANO_DIR:-"$ROOT/../.."}   # sgnano の中に取り込んだ（2026-10-31）
SDK=${SGNANO_SDK:-"$SGNANO_DIR/sdk/sgx"}
OUT="$ROOT/build/sgnano"
CC=${ARM_CC:-}
if [ -z "$CC" ]; then
    if command -v arm-none-eabi-gcc >/dev/null 2>&1; then
        CC=$(command -v arm-none-eabi-gcc)
    elif [ -x $HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc ]; then
        CC=$HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc
    else
        echo "arm-none-eabi-gcc not found; set ARM_CC" >&2
        exit 1
    fi
fi
if [ ! -f "$SDK/sgx.ld" ]; then
    echo "SGX SDK not found at $SDK (set SGNANO_DIR or SGNANO_SDK)" >&2
    exit 1
fi

rm -rf "$OUT"
mkdir -p "$OUT"

CFLAGS=(
    -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -O2 -g -std=c11
    -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
    -ffunction-sections -fdata-sections -fno-common
    -I"$ROOT/include" -I"$SDK/include"
    -DSG_TARGET_SGNANO -DSGX_TARGET_SGNANO
    '-DSGX_APP_NAME="SG BASIC"' -DSGX_APP_FLAGS=4u -DSGX_APP_STACK=262144u
)

# R03: the grammar (bison) and the words (flex) are generated first
GEN="$OUT/gen"
mkdir -p "$GEN"
${BISON:-bison} -Wall -Werror -o "$GEN/parser.c" --header="$GEN/parser.h" "$ROOT/src/compiler/parser.y"
${FLEX:-flex} -o "$GEN/lexer.c" "$ROOT/src/compiler/lexer.l"
CFLAGS+=(-I"$ROOT/src/compiler" -I"$GEN")

objs=()
for src in \
    "$ROOT"/src/main.c \
    "$ROOT"/src/vm/*.c \
    "$ROOT"/src/compiler/*.c \
    "$GEN"/parser.c "$GEN"/lexer.c \
    "$ROOT"/src/target/sgnano/*.c \
    "$SDK/sgx_crt0.c"
do
    rel=${src#"$ROOT"/}
    obj="$OUT/${rel//\//_}.o"
    "$CC" "${CFLAGS[@]}" -c -o "$obj" "$src"
    objs+=("$obj")
done
"$CC" "${CFLAGS[@]}" -c -o "$OUT/sgx_dmath.o" "$SDK/sgx_dmath.S"
objs+=("$OUT/sgx_dmath.o")

wraps=()
while IFS= read -r name; do
    wraps+=("-Wl,--wrap=$name")
done < <(sed -n 's/^SGX_DF(\([A-Za-z0-9_]*\)).*/\1/p' "$SDK/include/sgx_dfuncs.inc")

"$CC" "${CFLAGS[@]}" \
    -T"$SDK/sgx.ld" -nostartfiles --specs=nano.specs \
    -Wl,--gc-sections -Wl,-q \
    -Wl,--defsym=__exidx_start=0 -Wl,--defsym=__exidx_end=0 \
    -Wl,-Map="$OUT/sgbasic.map" \
    "${wraps[@]}" -o "$OUT/sgbasic.elf" "${objs[@]}" -lm -lc -lgcc

python3 "$SDK/sgx_link.py" "$OUT/sgbasic.elf" "$ROOT/sgbasic.sgx"
ls -l "$ROOT/sgbasic.sgx" "$OUT/sgbasic.elf"
