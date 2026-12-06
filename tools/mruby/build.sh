#!/bin/bash
# mruby 4.0.0 を sgnano 向けに組む（2026-10-16）。
#   tools/mruby/build.sh          -> build_mruby/out/rp2350/lib/libmruby.a（と、比べ用のホストの mruby）
# ソースは build_mruby/mruby-4.0.0 に取ってくる（無ければ git clone）。設定は tools/mruby/rp2350.rb。
# CRuby・rake・bison が要る。全部組むと 15〜20 分かかる
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
SRC=$ROOT/build_mruby/mruby-4.0.0
OUT=${SGNANO_MRUBY_OUT:-$ROOT/build_mruby/out}
if [ ! -d "$SRC" ]; then
  mkdir -p "$ROOT/build_mruby"
  git clone --depth 1 --branch 4.0.0 https://github.com/mruby/mruby.git "$SRC"
fi
cd "$SRC"
# sgnano の手直し（tools/mruby/patches/*.patch）を番号の順に当てる。当てたものは .sgnano_patches に書いておく
# （後の手直しが前の手直しの行を書き換えると、前のものを逆に当てて確かめる方法が使えないので）
STAMP=$SRC/.sgnano_patches
touch "$STAMP"
for p in "$HERE"/patches/*.patch; do
  n=$(basename "$p")
  if grep -qx "$n" "$STAMP"; then continue; fi
  if git apply --reverse --check "$p" 2>/dev/null; then :; else git apply "$p"; echo "applied $n"; fi
  echo "$n" >> "$STAMP"
done
MRUBY_BUILD_DIR="$OUT" rake -j8 MRUBY_CONFIG="$HERE/rp2350.rb"
ls -la "$OUT/rp2350/lib/libmruby.a"
