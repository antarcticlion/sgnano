#!/usr/bin/env bash
# TinyUSB の外部チェックアウトに、sgnano の差分を当てる（2026-11-30）。
#
#   scripts/tinyusb_patch.sh           差分が無ければ当てる
#   scripts/tinyusb_patch.sh --check   当てられるかだけ見る（何も変えない）
#
# 環境変数:
#   TINYUSB_PATH       TinyUSB のチェックアウト（既定: ~/tinyusb-master）
#   PICO_TINYUSB_PATH  TINYUSB_PATH が無いときに使う（ビルドと同じ所を指す）
#
# 差分の base は befe85e（2026-11-29 の master）。別の版に当てるときは、
# 当たったあとにビルドと実機（パッド・HDD・CD）を確かめること。
set -eu
cd "$(dirname "$0")/.."

PATCH="$PWD/patches/tinyusb-master-sgnano-2026-11-30.patch"
T="${TINYUSB_PATH:-${PICO_TINYUSB_PATH:-$HOME/tinyusb-master}}"

[ -f "$PATCH" ] || { echo "patch not found: $PATCH" >&2; exit 1; }
[ -d "$T/.git" ] || { echo "not a git checkout: $T" >&2; exit 1; }

# すでに当たっている（逆向きに当てられる）
if git -C "$T" apply --reverse --check "$PATCH" >/dev/null 2>&1; then
    echo "already applied: $T"
    exit 0
fi

# 当てられるか
if ! git -C "$T" apply --check "$PATCH" >/dev/null 2>&1; then
    echo "the patch does not apply to $T" >&2
    echo "check the checkout version (base: befe85e):" >&2
    git -C "$T" log -1 --format='  HEAD %H %ad %s' --date=short >&2 || true
    git -C "$T" apply --check "$PATCH" >&2 || true
    exit 2
fi

if [ "${1:-}" = "--check" ]; then
    echo "ready to apply: $T"
    exit 0
fi

git -C "$T" apply "$PATCH"
echo "applied: $(basename "$PATCH") -> $T"
