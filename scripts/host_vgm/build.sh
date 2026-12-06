#!/bin/bash
# VGM の再生エンジン（src/audio/music）をホストで組む: scripts/host_vgm/build.sh [出力のフォルダ]  -> <フォルダ>/vgmhost
# sgnano-audio は src/sgnano-audio（2026-11-17 から本体の中。SGNANO_AUDIO_DIR で替えられる）
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:-$ROOT/build/host_vgm}
SA=${SGNANO_AUDIO_DIR:-$ROOT/src/sgnano-audio}
YM=$ROOT/third_party/ymfm/src                 # sgnano の版（third_party/ymfm/UPSTREAM.md）
mkdir -p "$OUT"
INC="-I$ROOT/src/audio/music -I$SA/include -I$ROOT/third_party/miniz -I$YM"
DEF="-DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES"
objs=()
for f in "$ROOT"/scripts/host_vgm/main.c "$ROOT"/src/audio/music/vgm_engine.c "$ROOT"/src/audio/music/vgm_pcm.c \
         "$ROOT"/src/audio/music/vgm_extra.c "$ROOT"/src/audio/music/vgm_extra2.c "$ROOT"/src/audio/music/vgm_rf5c.c \
         "$ROOT"/third_party/miniz/miniz_tinfl.c "$SA"/src/common/sgn_common.c; do
    o=$OUT/$(basename "$f").o; gcc -O3 -w $INC $DEF -c "$f" -o "$o"; objs+=("$o")
done
for f in "$ROOT"/src/audio/music/vgm_ymfm.cpp "$ROOT"/src/audio/music/vgm_ymfm_opl.cpp "$ROOT"/src/audio/music/vgm_ymfm_opm.cpp "$YM"/ymfm_opl.cpp "$YM"/ymfm_pcm.cpp "$YM"/ymfm_opm.cpp "$YM"/ymfm_ssg.cpp "$YM"/ymfm_misc.cpp "$YM"/ymfm_adpcm.cpp; do
    o=$OUT/$(basename "$f").o; g++ -O3 -w -std=c++14 -fno-exceptions -fno-rtti $INC -c "$f" -o "$o"; objs+=("$o")
done
g++ -o "$OUT/vgmhost" "${objs[@]}" -lm
