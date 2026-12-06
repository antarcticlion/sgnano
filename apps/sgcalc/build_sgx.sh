#!/usr/bin/env bash
# Build sgcalc.sgx with the public sgnano SGX SDK.
#
#   SGNANO_DIR=../.. ./build_sgx.sh
#
# The sgnano tree is not modified.  The output is ./sgcalc.sgx plus
# build/sgcalc.elf and build/sgcalc.map.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")" && pwd)
SGNANO_DIR=${SGNANO_DIR:-"$ROOT/../.."}
SDK=${SGNANO_SDK:-"$SGNANO_DIR/sdk/sgx"}
OUT="$ROOT/build"
CC=${ARM_CC:-}
if [ -z "$CC" ]; then
    if [ -x $HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc ]; then
        CC=$HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc
    elif command -v arm-none-eabi-gcc >/dev/null 2>&1; then
        CC=$(command -v arm-none-eabi-gcc)
    else
        echo "arm-none-eabi-gcc not found; set ARM_CC" >&2
        exit 1
    fi
fi
if [ ! -f "$SDK/sgx.ld" ] || [ ! -f "$SDK/sgx_link.py" ]; then
    echo "SGX SDK not found at $SDK (set SGNANO_DIR or SGNANO_SDK)" >&2
    exit 1
fi

mkdir -p "$OUT"
rm -f "$OUT"/*.o "$OUT/sgcalc.elf" "$OUT/sgcalc.map"

# GCC folds malloc+memset into calloc.  Inside the SDK's own calloc that
# becomes a self-call (calloc -> calloc) and hangs on the first use.
# -fno-builtin-malloc keeps the malloc call in that function.
# SGX_APP_FLAGS 25 = SGX_F_ESC_KEY (1) | SGX_F_FULL_TEXT (8) | SGX_F_LOCALIZE (16):
# ESC to the application, all 30 text rows for the filer-style bottom bar,
# and the UI strings follow the firmware's display language.
CFLAGS=(
    -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -O2 -g -std=c11
    -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
    -ffunction-sections -fdata-sections -fno-common
    -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation
    -fno-builtin-malloc
    -I"$ROOT/src" -I"$ROOT/src/core" -I"$ROOT/src/app" -I"$SDK/include"
    -DSGX_TARGET_SGNANO
    '-DSGX_APP_NAME="SGCALC"' -DSGX_APP_FLAGS=25u -DSGX_APP_STACK=131072u
)

objs=()
for src in "$ROOT"/src/core/*.c "$ROOT"/src/app/*.c \
           "$SDK/sgx_crt0.c" "$SDK/sgx_libc.c"; do
    rel=${src#"$ROOT"/}
    if [[ $src == "$SDK"/* ]]; then rel="sdk_$(basename "$src")"; fi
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
    -Wl,-Map="$OUT/sgcalc.map" \
    "${wraps[@]}" -o "$OUT/sgcalc.elf" "${objs[@]}" -lm -lc -lgcc

python3 "$SDK/sgx_link.py" "$OUT/sgcalc.elf" "$ROOT/sgcalc.sgx"
ls -l "$ROOT/sgcalc.sgx" "$OUT/sgcalc.elf"
