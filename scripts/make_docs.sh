#!/usr/bin/env bash
# レポート一式を build/reports/ に作る。`ninja reports` から呼ばれる。
#
# SGNANO_NO_DOXYGEN=1 なら Doxygen だけ飛ばす（2026-10-25）。
# 【方針】道具が無いものは**飛ばして先へ進む**（止めない）。何を飛ばしたかは最後にまとめて出す。
# 道具はすべて sudo 不要の場所（~/.local/bin、pip）に入れてある。
#   pandoc      … Markdown -> docx
#   doxygen     … API 文書（HTML。2026-10-25 に docx はやめた）
#   cppcheck    … 静的解析（2.16 以降の SARIF 出力を使う）
#   lizard      … 複雑度（pip）
#   sarif       … SARIF -> docx（pip の sarif-tools。LibreOffice は要らない）
set -u
cd "$(dirname "$0")/.."
BUILD="${SGNANO_BUILD_DIR:-build}"
OUT="$BUILD/reports"
mkdir -p "$OUT"
export PATH="$HOME/.local/bin:$PATH"
SKIPPED=()
FAILED=0
have() { command -v "$1" >/dev/null 2>&1; }

md2docx() {  # $1=md $2=docx
    if have pandoc; then
        pandoc "$1" -o "$2" --from=gfm && echo "  -> $2"
    else
        SKIPPED+=("pandoc（$2 を作れない）")
    fi
}

echo "== SRAM =="
python3 scripts/sram_report.py "$BUILD/sgnano.elf.map" -o "$OUT/sram.md" && md2docx "$OUT/sram.md" "$OUT/sram.docx"

echo "== スタック使用量 =="
python3 scripts/stack_report.py "$BUILD" -o "$OUT/stack.md" && md2docx "$OUT/stack.md" "$OUT/stack.docx"

echo "== 複雑度 =="
if have lizard; then
    python3 scripts/lizard_report.py src -o "$OUT/lizard.md" && md2docx "$OUT/lizard.md" "$OUT/lizard.docx"
else
    SKIPPED+=("lizard（pip install lizard）")
fi

echo "== 静的解析（cppcheck） =="
if have cppcheck; then
    # pico-sdk と TinyUSB・取り込んだもの（third_party・mruby）は見ない。SARIF で出して sarif-tools で docx にする。
    # constParameterCallback（関数ポインタに渡すので型を変えられない引数。mruby のメソッドなど）は出さない（2026-10-17）
    # SG BASIC の bison / flex の出力（build/sgbasic_gen と、#line で元の parser.y・lexer.l を指すもの）も見ない（2026-11-01）
    # 【2026-11-28】起動バナーの絵（banner_objs.inc、作った表）は相対のパスで出るので頭の / を外した。sndmgr.c の internalAstError は
    # cppcheck 2.18 の構文木の作り損ね（コードの誤りではない。GCC は警告なしで組める）
    cppcheck -q --project="$BUILD/compile_commands.json" --output-format=sarif \
             --enable=warning,style,performance,portability \
             --inline-suppr --platform=unix32 --std=c11 -D__ARM_FEATURE_SIMD32=1 \
             -i "$HOME/pico-sdk" -i "$HOME/tinyusb-master" \
             --suppress='*:*/pico-sdk/*' --suppress='*:*/tinyusb/*' --suppress='*:*/tinyusb-master/*' \
             --suppress='*:*third_party/*' --suppress='*:*apps/tracker/*' --suppress='*:*build_mruby/*' --suppress=constParameterCallback \
             --suppress='*:*sgbasic_gen/*' --suppress='*:*src/basic/src/compiler/parser.y' --suppress='*:*src/basic/src/compiler/lexer.l' \
             --suppress='*:*src/app/banner_objs.inc' --suppress='internalAstError:*src/audio/sndmgr.c' \
             --output-file="$OUT/cppcheck.sarif" 2>"$OUT/cppcheck.log"
    if have sarif; then
        sarif word "$OUT/cppcheck.sarif" -o "$OUT/cppcheck.docx" >/dev/null 2>&1 \
            && echo "  -> $OUT/cppcheck.docx"
        sarif summary "$OUT/cppcheck.sarif" | tee "$OUT/cppcheck_summary.txt" | tail -5
        # 【回帰の見張り】前回の結果（docs/baseline/）と比べ、**増えていたら失敗**する。
        # 基準を更新するのは `scripts/make_docs.sh --baseline`（増やしてよいと判断したとき）。
        BASE=docs/baseline/cppcheck.sarif
        if [ "${1:-}" = "--baseline" ]; then
            mkdir -p docs/baseline && cp "$OUT/cppcheck.sarif" "$BASE"
            echo "  基準を更新した: $BASE"
        elif [ -f "$BASE" ]; then
            if sarif --check warning diff "$BASE" "$OUT/cppcheck.sarif" > "$OUT/cppcheck_diff.txt" 2>&1; then
                echo "  基準から増えていない"
            else
                echo "  ** 指摘が増えている（docs/baseline との差分）**"
                tail -12 "$OUT/cppcheck_diff.txt" | sed 's/^/    /'
                FAILED=1
            fi
        fi
    else
        SKIPPED+=("sarif-tools（pip install sarif-tools）")
    fi
else
    SKIPPED+=("cppcheck 2.16 以降（ソースからビルドして ~/.local へ）")
fi

echo "== API 文書（Doxygen） =="
if [ "${SGNANO_NO_DOXYGEN:-0}" = "1" ]; then
    echo "  飛ばした（SGNANO_NO_DOXYGEN=1）"            # 2026-10-25: Doxygen だけ飛ばして、ほかの報告を作るとき
elif have doxygen; then
    doxygen Doxyfile >/dev/null 2>&1 && echo "  -> $OUT/doxygen/html/index.html"
else
    SKIPPED+=("doxygen")
fi

if have dot; then :; else SKIPPED+=("graphviz（Doxygen の図。sudo apt install graphviz）"); fi

echo
echo "== できあがり =="
ls -1 "$OUT"/*.docx "$OUT"/*.md 2>/dev/null | sed 's/^/  /'
if [ ${#SKIPPED[@]} -gt 0 ]; then
    echo
    echo "== 道具が無くて飛ばしたもの =="
    printf '  - %s\n' "${SKIPPED[@]}"
fi
exit $FAILED
