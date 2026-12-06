#!/bin/sh
# libsgnanoime.a を Cortex-M33（sgnano と同じ RP2350）向けに組む。
# 使い方: scripts/build_arm.sh [SGIME_WITH_SGNANO]
set -e
cd "$(dirname "$0")/.."

CC=${CC:-arm-none-eabi-gcc}
AR=${AR:-arm-none-eabi-ar}
WITH_SGNANO=${1:-0}
if [ "$WITH_SGNANO" = "1" ]; then
    OUT=${OUT:-dist/libsgnanoime.a}
else
    OUT=${OUT:-dist/libsgnanoime-generic.a}
fi

CFLAGS="-mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -O2 -std=c11 \
 -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections \
 -fno-common -Iinclude -Isrc -DSGIME_HOST=0 -DSGIME_HAVE_MALLOC=0"
if [ "$WITH_SGNANO" = "1" ]; then
    CFLAGS="$CFLAGS -DSGIME_WITH_SGNANO=1 \
     -I../sgnano/src -I../sgnano/src/ruby -I../sgnano/src/input -I../sgnano/src/fs"
fi

rm -rf build_arm
mkdir -p build_arm dist
for f in src/*.c; do
    o="build_arm/$(basename "$f" .c).o"
    $CC $CFLAGS -c "$f" -o "$o"
done
rm -f "$OUT"
$AR rcs "$OUT" build_arm/*.o
echo "wrote $OUT"
arm-none-eabi-size "$OUT" 2>/dev/null || true
