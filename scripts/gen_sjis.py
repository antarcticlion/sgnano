#!/usr/bin/env python3
# Shift_JIS（cp932）-> Unicode の変換表を作る（2026-10-05、ファイラーのテキストビュアー）。
# 出力: src/filer/sjis_tbl.c。2バイト文字だけ（1バイト目 0x81-0x9F / 0xE0-0xFC の 60 通り x 2バイト目 0x40-0xFC の 189 通り）。
# 読めない組は 0。半角カナ（0xA1-0xDF）は表を使わず U+FF61 + (b - 0xA1)。
# 表はフラッシュに置き（__in_flash）、アプリ時間にだけ引く。
import os
HERE = os.path.dirname(os.path.abspath(__file__))
leads = list(range(0x81, 0xA0)) + list(range(0xE0, 0xFD))
tbl = []
for l in leads:
    for t in range(0x40, 0xFD):
        try:
            s = bytes([l, t]).decode("cp932")
            cp = ord(s) if len(s) == 1 and ord(s) <= 0xFFFF else 0
        except UnicodeDecodeError:
            cp = 0
        tbl.append(cp)
out = ["// 生成: scripts/gen_sjis.py（手で直さない）。Shift_JIS（cp932）の2バイト文字 -> Unicode（読めない組は 0）",
       "#include \"filer/sjis.h\"", "#ifndef __in_flash", "#include \"pico.h\"", "#endif", "",
       "const uint16_t __in_flash(\"sjis\") sjis_tbl[SJIS_LEADS * SJIS_TRAILS] = {"]
for i in range(0, len(tbl), 12):
    out.append("    " + " ".join(f"0x{v:04X}," for v in tbl[i:i + 12]))
out.append("};")
open(os.path.join(HERE, "..", "src", "filer", "sjis_tbl.c"), "w").write("\n".join(out) + "\n")
print(f"{len(tbl)} entries, {sum(1 for v in tbl if v)} mapped")
