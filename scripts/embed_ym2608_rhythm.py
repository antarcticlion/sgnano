#!/usr/bin/env python3
"""YM2608 の ADPCM-A リズム ROM を C のヘッダにする。

usage: embed_ym2608_rhythm.py [ROM.bin] [OUT.h]

既定は third_party/opna-rhythm/tetorica_ym2608_adpcm_rom.bin ->
src/audio/music/ym2608_rhythm_rom.h。ROM は 8192 バイト（Tetorica OPNA rhythm
sounds、BSD-3-Clause）でなければならない。ヘッダには SHA-256 と出どころを書く。
"""
import hashlib
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_ROM = ROOT / "third_party/opna-rhythm/tetorica_ym2608_adpcm_rom.bin"
DEFAULT_OUT = ROOT / "src/audio/music/ym2608_rhythm_rom.h"


def main() -> int:
    rom = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_ROM
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else DEFAULT_OUT
    data = rom.read_bytes()
    if len(data) != 8192:
        print(f"{rom}: expected 8192 bytes, got {len(data)}", file=sys.stderr)
        return 1
    sha = hashlib.sha256(data).hexdigest()
    lines = [
        "// YM2608 (OPNA) の ADPCM-A リズム ROM（8 KiB）。",
        "// Tetorica OPNA rhythm sounds: https://github.com/kyorohiro/hello_ymfm_wasm/tree/main/assets/opna-rhythm",
        "// Copyright (c) 2026 Tetorica contributors; portions Copyright (c) 2021 Aaron Giles (ymfm ADPCM-A decoding parameters).",
        "// BSD-3-Clause. 元の ROM と生成器の説明・ライセンスは third_party/opna-rhythm/ を参照。",
        "// ヤマハの ROM ではなく、正弦波・ピッチ包絡・種つきの雑音から合成した代替データ。音は実機と異なる。",
        f"// 生成物: {rom.name}（8192 バイト）",
        "// SHA-256: " + sha,
        "// この配列は scripts/embed_ym2608_rhythm.py で作る（手で直さない）。",
        "#ifndef SGNANO_YM2608_RHYTHM_ROM_H",
        "#define SGNANO_YM2608_RHYTHM_ROM_H",
        "",
        "#include <stdint.h>",
        "",
        "static const uint8_t ym2608_rhythm_rom[8192] = {",
    ]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    lines += ["};", "", "#endif", ""]
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(lines), encoding="utf-8")
    print(f"embed: {rom} -> {out} ({len(data)} bytes, SHA-256 {sha})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
