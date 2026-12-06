#!/usr/bin/env bash
# SGCALC static analysis using the same tools/settings as sgnano:
#   cppcheck 2.18+ (warning/style/performance/portability, SARIF)
#   Arm GCC 14 -fanalyzer (SARIF)
#   lizard complexity report (sgnano's scripts/lizard_report.py)
#
#   ./scripts/analyze.sh
#   SGCALC_CPPCHECK_EXHAUSTIVE=1 ./scripts/analyze.sh   # slower, deeper
#
# Reports: build/reports/{cppcheck.sarif,lizard.md,gcc-analyzer.sarif,static-analysis.md}
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
SGNANO_DIR=${SGNANO_DIR:-"$ROOT/../.."}
SDK=${SGNANO_SDK:-"$SGNANO_DIR/sdk/sgx"}
OUT="$ROOT/build/reports"
mkdir -p "$OUT" "$ROOT/build/analyze/gcc"
export PATH="$HOME/.local/bin:$PATH"

CC=${ARM_CC:-}
if [ -z "$CC" ]; then
    if [ -x $HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc ]; then
        CC=$HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc
    elif command -v arm-none-eabi-gcc >/dev/null 2>&1; then
        CC=$(command -v arm-none-eabi-gcc)
    else
        echo "arm-none-eabi-gcc not found; set ARM_CC" >&2
        exit 1
    fi
fi

CPPCHECK_LEVEL=normal
if [ "${SGCALC_CPPCHECK_EXHAUSTIVE:-0}" = "1" ]; then
    CPPCHECK_LEVEL=exhaustive
fi

echo "SGCALC static analysis"
echo "  cppcheck : $(command -v cppcheck >/dev/null 2>&1 && cppcheck --version || echo 'not found')"
echo "  gcc      : $("$CC" --version | head -1)"
echo "  lizard   : $(command -v lizard >/dev/null 2>&1 && lizard --version || echo 'not found')"

CPP_STATUS="skipped"
if command -v cppcheck >/dev/null 2>&1; then
    echo
    echo "== cppcheck ($CPPCHECK_LEVEL) =="
    cppcheck -q --check-level="$CPPCHECK_LEVEL" \
        --enable=warning,style,performance,portability \
        --inline-suppr --platform=unix32 --std=c11 -D__ARM_FEATURE_SIMD32=1 \
        -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -DSGX_TARGET_SGNANO \
        -I "$ROOT/src" -I "$ROOT/src/core" -I "$ROOT/src/app" -I "$SDK/include" \
        --suppress=missingIncludeSystem \
        --output-format=sarif --output-file="$OUT/cppcheck.sarif" \
        "$ROOT"/src/core/*.c "$ROOT"/src/app/*.c 2>"$OUT/cppcheck.log" || true
    CPP_COUNT=$(python3 - "$OUT/cppcheck.sarif" <<'PY'
import json, sys
try:
    d = json.load(open(sys.argv[1], encoding='utf-8'))
except Exception:
    print('?'); raise SystemExit
n = sum(1 for r in d.get('runs', []) for x in r.get('results', [])
        if x.get('level') in ('error', 'warning'))
print(n)
PY
)
    if command -v sarif >/dev/null 2>&1; then
        sarif summary "$OUT/cppcheck.sarif" | tee "$OUT/cppcheck_summary.txt" | head -20
    fi
    echo "  findings (error/warning): $CPP_COUNT"
    CPP_STATUS="$CPP_COUNT"
else
    echo "cppcheck not found (install 2.16+ for SARIF output)" >&2
fi

echo
echo "== GCC analyzer =="
GCC_COUNT=0
rm -f "$ROOT"/build/analyze/gcc/*.sarif "$ROOT"/build/analyze/gcc/*.log
ANALYZE_CFLAGS=(
    -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -O2 -g -std=c11
    -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -DSGX_TARGET_SGNANO
    -ffunction-sections -fdata-sections -fno-common
    -I "$ROOT/src" -I "$ROOT/src/core" -I "$ROOT/src/app" -I "$SDK/include"
    -fanalyzer -fdiagnostics-format=sarif-file
)
(
    cd "$ROOT/build/analyze/gcc"
    for src in "$ROOT"/src/core/*.c "$ROOT"/src/app/*.c; do
        base=$(basename "$src")
        "$CC" "${ANALYZE_CFLAGS[@]}" -c -o "${base}.o" "$src" 2>"${base}.log" || true
    done
)
python3 - "$ROOT/build/analyze/gcc" "$OUT/gcc-analyzer.sarif" <<'PY'
import glob, json, os, sys
src, out = sys.argv[1], sys.argv[2]
runs, seen = [], set()
for f in sorted(glob.glob(os.path.join(src, '*.sarif'))):
    try:
        d = json.load(open(f, encoding='utf-8'))
    except Exception:
        continue
    for r in d.get('runs', []):
        keep = []
        for x in r.get('results', []):
            try:
                pl = x['locations'][0]['physicalLocation']
                key = (pl['artifactLocation']['uri'], pl['region'].get('startLine'), x.get('ruleId'))
            except (KeyError, IndexError):
                key = None
            if key and key in seen:
                continue
            if key:
                seen.add(key)
            keep.append(x)
        if keep:
            r['results'] = keep
            runs.append(r)
merged = {'$schema': 'https://json.schemastore.org/sarif-2.1.0.json',
          'version': '2.1.0', 'runs': runs}
json.dump(merged, open(out, 'w', encoding='utf-8'))
print(sum(len(r.get('results', [])) for r in runs))
PY
GCC_COUNT=$(python3 - "$OUT/gcc-analyzer.sarif" <<'PY'
import json, sys
d = json.load(open(sys.argv[1], encoding='utf-8'))
print(sum(len(r.get('results', [])) for r in d.get('runs', [])))
PY
)
if command -v sarif >/dev/null 2>&1; then
    sarif summary "$OUT/gcc-analyzer.sarif" | tee "$OUT/gcc-analyzer_summary.txt" | head -20
fi
echo "  findings: $GCC_COUNT"
NEW_WARN=$(grep -h -c "warning:" "$ROOT"/build/analyze/gcc/*.log 2>/dev/null | awk '{s+=$1} END {print s+0}' || true)
if [ "${NEW_WARN:-0}" != "0" ]; then
    echo "  compiler warnings during analyzer build: $NEW_WARN" >&2
fi

echo
echo "== lizard complexity =="
if command -v lizard >/dev/null 2>&1 && [ -f "$SGNANO_DIR/scripts/lizard_report.py" ]; then
    python3 "$SGNANO_DIR/scripts/lizard_report.py" src -o "$OUT/lizard.md"
    grep -E "関数|CCN が|最大 CCN|最長" "$OUT/lizard.md" | head -5 | sed 's/^/  /' || true
else
    echo "  skipped (lizard or sgnano lizard_report.py not found)" >&2
fi

echo
echo "== report =="
{
    echo "# SGCALC static analysis"
    echo
    echo "- cppcheck ($CPPCHECK_LEVEL): **$CPP_STATUS** error/warning"
    echo "- GCC analyzer: **$GCC_COUNT** finding(s)"
    echo "- lizard: \`build/reports/lizard.md\`"
    echo
    echo "Generated by \`scripts/analyze.sh\` using sgnano's tool settings."
} > "$OUT/static-analysis.md"
cat "$OUT/static-analysis.md"

if [ "$CPP_STATUS" != "0" ] || [ "$GCC_COUNT" != "0" ]; then
    exit 1
fi
