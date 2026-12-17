#!/usr/bin/env python3
"""resources/man/<lang>/ のマニュアルページを言語ごとの man.7z にまとめる（2026-12-14）。

  python3 scripts/make_man_7z.py [出力ルートフォルダ（既定 build/man）]

外部ストレージの <drive>:/man/<lang>/man.7z として配備する前提。
各言語フォルダ（en, ja, ...）ごとに LZMA ソリッド 7z を作る。
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAN_SRC = os.path.join(ROOT, 'resources', 'man')


def main():
    out_root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'man')
    langs = sorted(
        d for d in os.listdir(MAN_SRC)
        if os.path.isdir(os.path.join(MAN_SRC, d)) and not d.startswith('.')
    )
    if not langs:
        raise SystemExit('no language dirs in ' + MAN_SRC)
    with tempfile.TemporaryDirectory() as work:
        tool = os.path.join(work, 'arctool')
        subprocess.run([os.path.join(ROOT, 'scripts', 'host_arc', 'build.sh'), tool],
                       check=True, capture_output=True)
        for lang in langs:
            src_dir = os.path.join(MAN_SRC, lang)
            files = sorted(
                os.path.join(src_dir, f)
                for f in os.listdir(src_dir)
                if os.path.isfile(os.path.join(src_dir, f)) and not f.startswith('.')
            )
            if not files:
                continue
            out_dir = os.path.join(out_root, lang)
            os.makedirs(out_dir, exist_ok=True)
            out = os.path.join(out_dir, 'man.7z')
            if os.path.exists(out):
                os.remove(out)
            subprocess.run([tool, 'create', '7z', 'store', '2', '0', out] + files,
                           check=True, capture_output=True)
            raw = sum(os.path.getsize(f) for f in files)
            print('man/%s/man.7z: %d pages, %d B -> %d B' %
                  (lang, len(files), raw, os.path.getsize(out)))


if __name__ == '__main__':
    main()
