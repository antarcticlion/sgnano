#!/usr/bin/env bash
# GCC の静的解析（-fanalyzer）を別のビルドディレクトリで走らせ、SARIF を集める。
#
# **GCC 13 以降が要る。** SDK 付属のツールチェーンは 10.3.1 なので、
# Arm 公式のものを別に入れて PICO_TOOLCHAIN_PATH で指す（sudo は要らない）:
#   scripts/fetch_toolchain.sh
#
#   scripts/analyze_gcc.sh [ビルドディレクトリ]
#
# 通常の build/ は汚さない（プロジェクトの決まり: 別構成は build_* で）。
set -u
cd "$(dirname "$0")/.."
BUILD="${1:-build_analyze}"
export PATH="$HOME/.local/bin:$PATH"

TC=$(ls -d "$HOME"/toolchains/arm-gnu-toolchain-*/bin 2>/dev/null | sort | tail -1)
if [ -z "${TC:-}" ]; then
    echo "新しいツールチェーンが見つからない。scripts/fetch_toolchain.sh を先に実行すること" >&2
    exit 1
fi
echo "toolchain: $("$TC/arm-none-eabi-gcc" --version | head -1)"

cmake -S . -B "$BUILD" -G Ninja \
      -DPICO_TOOLCHAIN_PATH="$TC" \
      -DSGNANO_ANALYZE=ON \
      -Dpicotool_DIR="$PWD/build/_deps/picotool" >/dev/null || exit 1
ninja -C "$BUILD" 2>&1 | tail -5

OUT=build/reports
mkdir -p "$OUT"
# GCC は翻訳単位ごとに <ソース名>.sarif を吐く。1つにまとめる
python3 - "$BUILD" "$OUT/gcc-analyzer.sarif" <<'PY'
import json, sys, os, glob
build, out = sys.argv[1], sys.argv[2]
# 【重要】SDK と TinyUSB のヘッダは自前の翻訳単位へインライン展開されるので、
# 対象を自前ソースに絞っても **SDK 由来の指摘が混ざる**。ここで落とす。
# （落とした数は出す。SDK 側の本物の不具合を見たくなったら --keep-sdk で残せる）
SKIP = ('/pico-sdk/', '/tinyusb/', '/lib/')
keep_sdk = os.environ.get('KEEP_SDK') == '1'

def own(res):
    try:
        uri = res['locations'][0]['physicalLocation']['artifactLocation']['uri']
    except (KeyError, IndexError):
        return True
    return keep_sdk or not any(k in uri for k in SKIP)

runs, dropped, seen = [], 0, set()
for f in sorted(glob.glob(os.path.join(build, '**', '*.sarif'), recursive=True)):
    try:
        d = json.load(open(f, encoding='utf-8'))
    except Exception:
        continue
    for r in d.get('runs', []):
        res = r.get('results', [])
        kept = []
        for x in res:
            if not own(x):
                dropped += 1
                continue
            # 同じ指摘が翻訳単位ごとに重複するので、場所と規則で一意にする
            try:
                pl = x['locations'][0]['physicalLocation']
                key = (pl['artifactLocation']['uri'], pl['region'].get('startLine'),
                       x.get('ruleId'))
            except (KeyError, IndexError):
                key = None
            if key and key in seen:
                continue
            if key:
                seen.add(key)
            kept.append(x)
        if kept:
            r['results'] = kept
            runs.append(r)
merged = {'$schema': 'https://json.schemastore.org/sarif-2.1.0.json',
          'version': '2.1.0', 'runs': runs}
json.dump(merged, open(out, 'w', encoding='utf-8'))
n = sum(len(r.get('results', [])) for r in runs)
print(f'自前のコードの指摘 {n} 件 -> {out}（SDK/TinyUSB 由来 {dropped} 件は除外）')
PY

if command -v sarif >/dev/null 2>&1; then
    sarif word "$OUT/gcc-analyzer.sarif" -o "$OUT/gcc-analyzer.docx" >/dev/null 2>&1 \
        && echo "  -> $OUT/gcc-analyzer.docx"
    sarif summary "$OUT/gcc-analyzer.sarif" | tail -20
fi
