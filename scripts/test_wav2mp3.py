#!/usr/bin/env python3
"""wav2mp3 のホスト試験（2026-11-17 から、別のリポジトリ sgnano_wav2mp3 の試しを走らせる）。

wav2mp3（w2m.c と LAME 3.100）は https://github.com/antarcticlion/sgnano_wav2mp3 に分けた。この台本は隣のフォルダ
（既定 ../sgnano_wav2mp3、環境変数 SGNANO_WAV2MP3_DIR で変えられる）の tests/test_wav2mp3.py をそのまま走らせる
（gcc でその場で組む素の試験。63 項目）。隣に無ければ SKIP と出して失敗にする（黙って飛ばさない）。
"""
import os, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
D = os.environ.get('SGNANO_WAV2MP3_DIR') or os.path.join(os.path.dirname(ROOT), 'sgnano_wav2mp3')
t = os.path.join(D, 'tests', 'test_wav2mp3.py')
if not os.path.exists(t):
    print(f'SKIP: {D} is not there (git clone https://github.com/antarcticlion/sgnano_wav2mp3 next to sgnano)')
    sys.exit(1)
sys.exit(subprocess.run([sys.executable, t], cwd=D).returncode)
