#!/usr/bin/env python3
"""表示の言語のファイルを 1 つの 7z にまとめる（2026-11-17、src/filer/fstr.c）。

resources/locale/<lang>.txt（template.txt と ja.txt は除く。日本語はファームに入っている）を、
ファームと同じ 7z の作り手（src/archive/、ホストの道具 scripts/host_arc/）で LZMA のソリッド 1 ブロック・辞書 512KB
（段 2）にまとめ、build/locale/locales.7z に書く。実機では S:/SystemFiles/Locale/locales.7z に置き、
選んだ言語だけを平文に展開して読む（辞書が小さいので展開の作業場も小さい）。
  python3 scripts/make_locale_7z.py            作る（7z があれば 7z t で確かめる）
  scripts/zm.sh put --remote-dir S:/SystemFiles/Locale build/locale/locales.7z   実機へ
"""
import os, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOC = os.path.join(ROOT, 'resources', 'locale')
OUT = os.path.join(ROOT, 'build', 'locale')

def main():
    os.makedirs(OUT, exist_ok=True)
    tool = os.path.join(OUT, 'arctool')
    r = subprocess.run([os.path.join(ROOT, 'scripts', 'host_arc', 'build.sh'), tool], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); return 1
    files = sorted(f for f in os.listdir(LOC) if f.endswith('.txt') and f not in ('template.txt', 'ja.txt'))
    out = os.path.join(OUT, 'locales.7z')
    if os.path.exists(out): os.remove(out)
    r = subprocess.run([tool, 'create', '7z', 'store', '2', '0', out] + [os.path.join(LOC, f) for f in files], capture_output=True, text=True)
    if r.returncode: print(r.stdout + r.stderr); return 1
    total = sum(os.path.getsize(os.path.join(LOC, f)) for f in files)
    print(f'{out}: {len(files)} languages, {total} -> {os.path.getsize(out)} bytes')
    # 確かめ: 自分の読み手で全部を展開して元と比べる。7z があればそれでも
    x = os.path.join(OUT, 'check')
    shutil.rmtree(x, ignore_errors=True); os.makedirs(x)
    r = subprocess.run([tool, 'x', out, x], capture_output=True, text=True, env=dict(os.environ, ARC_MEMLIM='1500000'))
    bad = [f for f in files if open(os.path.join(LOC, f), 'rb').read() != open(os.path.join(x, f), 'rb').read()] if r.returncode == 0 else files
    print('check (1.5 MB of work area):', 'ok' if not bad else 'NG ' + ' '.join(bad), r.stderr.strip().splitlines()[-1] if r.stderr.strip() else '')
    if shutil.which('7z'):
        t = subprocess.run(['7z', 't', out], capture_output=True, text=True)
        print('7z t:', 'ok' if 'Everything is Ok' in t.stdout else 'NG')
        if 'Everything is Ok' not in t.stdout: return 1
    shutil.rmtree(x, ignore_errors=True)
    return 1 if bad else 0

sys.exit(main())
