#!/usr/bin/env bash
# Build AUDIOTEST.SGX and AUDIOSTREAM.SGX for sgnano.
#
#   ./build.sh
#
# Environment:
#   SGNANO_SDK          path to sgnano/sdk/sgx (default: ../../../sgnano/sdk/sgx)
#   SGNANO_AUDIO_BUILD  output directory (default: <repo>/build/sgx)
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
SDK=${SGNANO_SDK:-$(CDPATH= cd -- "$ROOT/../sgnano/sdk/sgx" && pwd)}
OUT=${SGNANO_AUDIO_BUILD:-$ROOT/build/sgx}
OBJ=$OUT/obj

mkdir -p "$OBJ"

COMMON=(-mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -O3
        -ffunction-sections -fdata-sections -DNDEBUG
        -I"$SDK/include" -I"$ROOT/include"
        -I"$ROOT/third_party/ymfm/src"
        -I"$ROOT/third_party/minimp3"
        -I"$ROOT/third_party/stb")
CFLAGS=("${COMMON[@]}" -std=c11)
CXXFLAGS=("${COMMON[@]}" -std=c++14 -fno-exceptions -fno-rtti
          -fno-threadsafe-statics -fno-unwind-tables -fno-asynchronous-unwind-tables)

python3 "$HERE/gen_assets.py" \
    "$ROOT/tests/data/test_sine.ogg" \
    "$ROOT/tests/data/l3-he_32khz.mp3" \
    "$OBJ/assets.c"

cc_file() {
    local src=$1 out=$2; shift 2
    arm-none-eabi-gcc "${CFLAGS[@]}" "$@" -c "$src" -o "$out"
}
cxx_file() {
    local src=$1 out=$2; shift 2
    arm-none-eabi-g++ "${CXXFLAGS[@]}" "$@" -c "$src" -o "$out"
}

cc_file "$OBJ/assets.c" "$OBJ/assets.o"
cc_file "$ROOT/src/common/sgn_common.c" "$OBJ/sgn_common.o"
cc_file "$ROOT/src/codec/sgn_codec.c" "$OBJ/sgn_codec.o"
cc_file "$ROOT/src/codec/minimp3_impl.c" "$OBJ/minimp3_impl.o"
cc_file "$ROOT/third_party/stb/stb_vorbis.c" "$OBJ/stb_vorbis.o"
cxx_file "$ROOT/src/fm/sgn_fm_ym2203.cpp" "$OBJ/sgn_fm_ym2203.o"
cxx_file "$ROOT/third_party/ymfm/src/ymfm_opn.cpp" "$OBJ/ymfm_opn.o"
cxx_file "$ROOT/third_party/ymfm/src/ymfm_ssg.cpp" "$OBJ/ymfm_ssg.o"
cc_file "$SDK/sgx_libc.c" "$OBJ/sgx_libc.o"
arm-none-eabi-gcc "${CFLAGS[@]}" -c "$SDK/sgx_dmath.S" -o "$OBJ/sgx_dmath.o"

COMMON_OBJS=("$OBJ/assets.o" "$OBJ/sgn_common.o" "$OBJ/sgn_codec.o" "$OBJ/minimp3_impl.o"
             "$OBJ/stb_vorbis.o" "$OBJ/sgn_fm_ym2203.o" "$OBJ/ymfm_opn.o" "$OBJ/ymfm_ssg.o"
             "$OBJ/sgx_libc.o" "$OBJ/sgx_dmath.o")

build_app() {
    local target=$1 name=$2 src=$3
    local app_obj=$OBJ/$target.o crt_obj=$OBJ/crt_$target.o
    cc_file "$src" "$app_obj" -DSGX_APP_NAME=\"$name\" -DSGX_APP_FLAGS=0u -DSGX_APP_STACK=32768u
    cc_file "$SDK/sgx_crt0.c" "$crt_obj" -DSGX_APP_NAME=\"$name\" -DSGX_APP_FLAGS=0u -DSGX_APP_STACK=32768u
    arm-none-eabi-g++ -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp \
        -T"$SDK/sgx.ld" -nostartfiles --specs=nano.specs \
        -Wl,--gc-sections -Wl,-q -Wl,-Map="$OUT/$target.map" \
        -o "$OUT/$target.elf" "$crt_obj" "$app_obj" "${COMMON_OBJS[@]}" -lm -lc -lgcc
    python3 "$SDK/sgx_link.py" "$OUT/$target.elf" "$OUT/$name.SGX"
    arm-none-eabi-size "$OUT/$target.elf"
    echo "wrote $OUT/$name.SGX"
}

build_app audiotest AUDIOTEST "$HERE/audiotest.c"
build_app audiostream AUDIOSTREAM "$HERE/audiostream.c"
