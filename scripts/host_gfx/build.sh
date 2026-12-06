#!/bin/bash
# gfx のホストの実行器を組む: build.sh <出力のフォルダ>
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:-/tmp/host_gfx}
mkdir -p "$OUT"
# libwebp（2026-12-05）は警告を見ずに先に組む（SSE は使わない。ファームと同じ C の版）
WEBP="$ROOT/third_party/libwebp"
if [ ! -f "$OUT/libwebp.a" ]; then
    mkdir -p "$OUT/webp"
    for c in "$WEBP"/src/dec/*.c "$WEBP"/src/enc/*.c "$WEBP"/src/dsp/*.c "$WEBP"/src/utils/*.c "$WEBP"/src/demux/demux.c "$WEBP"/sharpyuv/*.c; do
        o="$OUT/webp/$(echo "$c" | sed "s|$WEBP/||; s|/|_|g").o"
        gcc -O2 -w -U__SSE2__ -U__SSE4_1__ -DWEBP_SGNANO_ALLOC -DWEBP_DISABLE_STATS -I"$WEBP" -c "$c" -o "$o" &
    done
    wait
    ar rcs "$OUT/libwebp.a" "$OUT"/webp/*.o
fi
gcc -O1 -g -Wall -Wextra -Werror -DSGNANO_HOST_TEST -I"$ROOT/scripts/host_gfx/include" -I"$ROOT/src" -o "$OUT/gfxhost" "$ROOT/scripts/host_gfx/gfxhost.c" \
    "$ROOT"/src/gfx/gfx_core.c "$ROOT"/src/gfx/gfx_path.c "$ROOT"/src/gfx/gfx_raster.c "$ROOT"/src/gfx/gfx_stroke.c \
    "$ROOT"/src/gfx/gfx_shape.c "$ROOT"/src/gfx/gfx_blt.c "$ROOT"/src/gfx/gfx_image.c "$ROOT"/src/gfx/gfx_tiff.c \
    "$ROOT"/src/gfx/gfx_text.c "$ROOT"/src/gfx/gfx_font.c "$ROOT"/src/gfx/gfx_ttf.c \
    "$ROOT"/src/gfx/gfx_exif.c "$ROOT"/src/gfx/gfx_save.c "$ROOT"/src/gfx/gfx_xform.c "$ROOT"/src/gfx/gfx_webp.c -I"$WEBP" "$ROOT"/src/video/fonts/font128_set_normal.c \
    "$ROOT"/third_party/miniz/miniz_tinfl.c -I"$ROOT/third_party" -I"$ROOT/third_party/miniz" "$OUT/libwebp.a" -lm
