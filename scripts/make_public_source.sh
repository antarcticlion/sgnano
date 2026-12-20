#!/usr/bin/env bash
# 公開リポジトリへ入れるソース一式を、本体の git の中身（コミット済みのもの）から作る（2026-12-06）。
#
#   scripts/make_public_source.sh <出力のフォルダ> [コミット（既定 HEAD）]
#
# 作業フォルダのファイルは使わない（git に入っていない私的なファイルを拾わないため）。
# 公開しないもの（CLAUDE.md・AGENTS.md・SPEC・PLAN・HANDOFF・AGENT_CHAT（エージェントの連絡板）・TODO・作業中の KiCad・ハリアー・
# ベンチの曲の SMF とコード譜）は入れない。docs/notes は make_public_notes.py を通したものだけ。
# 出力のフォルダは空であること。できたら、そのフォルダだけで組めるかを scripts/check_public_build.sh で確かめる。
set -euo pipefail
cd "$(dirname "$0")/.."
OUT="${1:?出力のフォルダ}"
REV="${2:-HEAD}"
if [ -e "$OUT" ] && [ -n "$(ls -A "$OUT")" ]; then echo "not empty: $OUT" >&2; exit 1; fi
mkdir -p "$OUT"

# 組むのに要るもの（ここに無いものは入れない。足すときは中身を確かめてから）
PATHS=(
  CMakeLists.txt pico_sdk_import.cmake Doxyfile Doxyfile.public
  src sgcore ld sdk apps third_party tools patches boards
  docs/design docs/BUILDING.md
  resources/locale resources/man resources/banner resources/SystemSettings resources/smf2vgm resources/sid resources/update
  resources/bench/LICENSE.md resources/bench/SOUNDFONT_LICENSE.txt
  resources/bench/skyward_pulse.vgz resources/bench/skyward_pulse.mp3
  samples
  scripts
)
git archive --format=tar "$REV" -- "${PATHS[@]}" | tar -x -C "$OUT"

# 入れないもの（パスの頭で）
DROP=(
  apps/patchimg   # 【2026-12-13】HDD イメージ書き換えの開発用ツール（公開不要）
  scripts/host_harrier
  scripts/sgcore_tools  # 手元ボード 2 用の書き込み補助（ハードコードパス含む）
  tools/win16drv  # 【2026-12-13】Microsoft Windows 3.0 DDK（プレリリース版、配ってよい許諾が無い）のデータを写した make_res.py を含む
  src/basic/docs/SGNANO-HANDOFF.md
  src/sgnanoime/docs/handoff_sgnano_integration.md
  src/sgnanoime/docs/handoff_to_textsim.md
  third_party/micropython/tools/dfu.py  # LGPL-3.0-only（2026-12-15 に削除済み。再取り込み時の保険）
)
for d in "${DROP[@]}"; do rm -rf "${OUT:?}/$d"; done

# 内部の文書が紛れていないか
bad=$(cd "$OUT" && find . \( -name 'CLAUDE.md' -o -name 'AGENTS.md' -o -name 'SPEC_*' -o -name 'PLAN_*' \
       -o -name 'HANDOFF_*' -o -name 'AGENT_CHAT*' -o -name 'TODO.txt' -o -name '*.kicad_*' -o -name '*harrier*' \
       -o -name 'skyward_pulse.mid' -o -name '*chords*' -o -name '*Zone.Identifier' \) -print)
if [ -n "$bad" ]; then echo "NG: 公開しないものが入った:" >&2; echo "$bad" >&2; exit 1; fi
# 私的な文字列（ホームのパス・手元の Windows のパス・内部の呼び名・未公開のアプリ名）
priv=$(cd "$OUT" && grep -rlI -e '/home/antarcticlion' -e 'antarcticlion_' -e 'SG-9' -e 'hitomi' -e 'harrier' \
        -e 'C:\\Temp' -e 'C:/Temp' -e 'multipurposegadget' . | grep -v '^./scripts/make_public_' || true)
if [ -n "$priv" ]; then echo "NG: 私的な文字列が残っている:" >&2; echo "$priv" >&2; exit 1; fi

python3 scripts/make_public_notes.py "$OUT/docs/notes" >/dev/null
echo "ok: $(cd "$OUT" && find . -type f | wc -l) files -> $OUT"
