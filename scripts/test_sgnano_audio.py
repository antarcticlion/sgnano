#!/usr/bin/env python3
"""取り込んだ sgnano-audio の自分のホスト試験（2026-11-17、src/sgnano-audio/UPSTREAM.md）を回す。
本体の外の作業フォルダ build_sgnano_audio_host で CMake を組み、ctest を走らせる。"""
import os, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'src', 'sgnano-audio')
OUT = os.path.join(ROOT, 'build_sgnano_audio_host')

def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        print('failed:', ' '.join(cmd)); print(r.stdout[-3000:]); print(r.stderr[-3000:])
    return r.returncode

def main():
    if 'sgnano_audio' == 'sgnanoime' and run(['sh', os.path.join(SRC, 'scripts', 'install_host_dict.sh')]): return 1
    if run(['cmake', '-S', SRC, '-B', OUT, '-G', 'Ninja']): return 1
    if run(['cmake', '--build', OUT]): return 1
    if run(['ctest', '--test-dir', OUT, '--output-on-failure']): return 1
    print('sgnano_audio: OK')
    return 0

if __name__ == '__main__':
    sys.exit(main())
