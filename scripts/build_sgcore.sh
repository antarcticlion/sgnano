#!/bin/bash
# sgcore（ヘッドレス構成）の UF2 を組む。説明は docs/notes/sgcore.md
#   scripts/build_sgcore.sh            2 種類すべて (a / b) -> build_sgcore/*.uf2
#   scripts/build_sgcore.sh b          1 種類だけ (a / b)
# PSRAM の CS ピンはファームを分けず S:/SystemSettings/sgcore.cfg（psram = gp0|gp8|gp19|gp47|none）で指定する
# 追加の CMake の引数は SGCORE_CMAKE_ARGS で（例 -DSGCORE_NO_PSRAM=ON）
set -e
cd "$(dirname "$0")/.."
export PICO_SDK_PATH="${PICO_SDK_PATH:-$HOME/pico-sdk}"
OUT="${SGCORE_OUT:-build_sgcore}"
# 組んである picotool があれば使う（無ければ SDK が初めの 1 回だけ組む）
PT=()
for d in "$PWD"/build*/_deps/picotool; do
    [ -x "$d/picotool" ] && PT=(-Dpicotool_DIR="$d") && break
done
rm -f "$OUT"/sgcore-*-cs*.uf2
for v in ${*:-a b a-nolang b-nolang}; do
    extra=""
    case "$v" in
    a|a0) chip=A; v=a ;;
    b|b0|b47) chip=B; v=b ;;
    a-nolang) chip=A; extra="-DSGCORE_NO_LANGS=ON" ;;
    b-nolang) chip=B; extra="-DSGCORE_NO_LANGS=ON" ;;
    *) echo "unknown variant: $v (a, b, a-nolang, b-nolang)" >&2; exit 2 ;;
    esac
    # shellcheck disable=SC2086
    cmake -S sgcore -B "$OUT/$v" -G Ninja -DSGCORE_CHIP=$chip $extra \
        "${PT[@]}" $SGCORE_CMAKE_ARGS > "$OUT-$v.log" \
        || { cat "$OUT-$v.log"; exit 1; }
    rm -f "$OUT-$v.log"
    ninja -C "$OUT/$v"
    cp "$OUT/$v"/sgcore-*.uf2 "$OUT/"
done
ls -l "$OUT"/*.uf2
