#!/bin/sh
# 圧縮の層のホストの道具を組む（scripts/test_archive.py が呼ぶ）。出力は $1（既定 build_host_arc/arctool）
set -e
R=$(cd "$(dirname "$0")/../.." && pwd)
O=${1:-$R/build_host_arc/arctool}
mkdir -p "$(dirname "$O")"
L=$R/third_party/lzma/C; B=$R/third_party/bzip2; M=$R/third_party/miniz
LZ="LzmaDec LzmaEnc LzFind LzFindOpt Lzma2Dec Lzma2Enc Xz XzDec XzEnc XzIn CpuArch Sha256 Sha256Opt Bra Bra86 BraIA64 Delta 7zArcIn 7zDec 7zBuf 7zStream Bcj2"
SRC=""
for f in $LZ; do SRC="$SRC $L/$f.c"; done
for f in blocksort huffman crctable randtable compress decompress bzlib; do SRC="$SRC $B/$f.c"; done
gcc -O2 -g -ffunction-sections -fdata-sections -Wl,--gc-sections ${SGNANO_HOST_CFLAGS} -DZ7_ST "-DLZMA2_UNPACK_SIZE_MAX=(1<<18)" -DBZ_NO_STDIO -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -D_FILE_OFFSET_BITS=64 \
    -I"$R/src" -I"$R/src/archive" -I"$L" -I"$B" -I"$M" -w -o "$O" \
    "$R"/scripts/host_arc/main.c "$R"/scripts/host_arc/archive.c $(ls "$R"/src/archive/*.c | grep -v arcfw.c) $M/miniz_tinfl.c $M/miniz_tdef.c $SRC
