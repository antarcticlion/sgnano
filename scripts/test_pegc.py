#!/usr/bin/env python3
"""pc98emu の PEGC を FreeDOS(98) 上の PEGCTEST.COM で端から端まで試す（2026-12-08）。

  python3 scripts/test_pegc.py

- tools/pegctest/pegctest.asm を nasm で組み立てる。
- build_tools/pc98/fd98_2hd.img のコピーに PEGCTEST.COM を足す。
- scripts/host_cpu/run_pc98.c のランナーで FreeDOS を起動し、PEGCTEST 1/2/3 を走らせる。
- 画面の PPM を読み、パックト/プレーン/1画面の色を確かめる。
- PEGCTEST 4 を AUTOEXEC.BAT から走らせ、PEGCREG.TXT の 43 項目を確かめる。
"""
from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BUILD = ROOT / 'build' / 'pegctest'
RUNNER = ROOT / 'build' / 'run_pc98'
COM = BUILD / 'PEGCTEST.COM'
IMG = BUILD / 'fd98_pegctest.img'
REG_IMG = BUILD / 'fd98_pegreg.img'
REG_OUT = BUILD / 'fd98_pegreg_out.img'
AUTOEXEC = BUILD / 'AUTOEXEC.BAT'
SRC_IMG = ROOT / 'build_tools' / 'pc98' / 'fd98_2hd.img'
sys.path.insert(0, str(ROOT / 'tools' / 'pegctest'))
from add_fat12 import Fat12Image  # noqa: E402

g_pass = 0
g_fail = 0


def check(cond: bool, name: str) -> None:
    global g_pass, g_fail
    if cond:
        g_pass += 1
        print(f'ok   {name}')
    else:
        g_fail += 1
        print(f'FAIL {name}')


def run(cmd: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, check=True, **kwargs)


def build() -> None:
    BUILD.mkdir(parents=True, exist_ok=True)
    run(['nasm', '-f', 'bin', '-o', str(COM),
         str(ROOT / 'tools' / 'pegctest' / 'pegctest.asm')])
    run(['python3', str(ROOT / 'tools' / 'pegctest' / 'add_fat12.py'),
         str(SRC_IMG), str(IMG), str(COM), 'PEGCTEST.COM'])
    # モード 4（表示レジスタの読み返し）は AUTOEXEC.BAT から自動で走らせる。
    AUTOEXEC.write_bytes(b'@ECHO OFF\r\nPEGCTEST 4\r\n')
    run(['python3', str(ROOT / 'tools' / 'pegctest' / 'add_fat12.py'),
         '--replace', str(IMG), str(REG_IMG), str(AUTOEXEC), 'AUTOEXEC.BAT'])
    run(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-std=c11',
         '-I' + str(ROOT / 'apps' / 'pc98emu'),
         '-I' + str(ROOT / 'apps' / 'lib' / 'cpu'),
         '-I' + str(ROOT / 'src' / 'audio' / 'music'),
         '-I' + str(ROOT / 'src' / 'sgx'),
         '-I' + str(ROOT / 'sdk' / 'sgx' / 'include'),
         str(ROOT / 'apps' / 'lib' / 'cpu' / 'cpu386.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'egc.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'opna.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'opna_synth.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'disk98.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'cfg98.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'netdrv98.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'pc98.c'),
         str(ROOT / 'apps' / 'pc98emu' / 'bios98.c'),
         str(ROOT / 'scripts' / 'host_cpu' / 'run_pc98.c'),
         '-o', str(RUNNER), '-lm'])


def read_ppm(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    if not data.startswith(b'P6\n'):
        raise RuntimeError(f'{path} is not a P6 PPM')
    parts = data.split(b'\n', 3)
    w, h = (int(x) for x in parts[1].split())
    return w, h, parts[3]


def px(pix: bytes, w: int, x: int, y: int) -> tuple[int, int, int]:
    off = (y * w + x) * 3
    return (pix[off], pix[off + 1], pix[off + 2])


def run_mode(mode: str, ppm: Path) -> tuple[int, int, bytes]:
    run([str(RUNNER), str(IMG), '180000000', f'PEGCTEST {mode}\\n', str(ppm)],
        stdout=subprocess.DEVNULL)
    return read_ppm(ppm)


def main() -> int:
    if not SRC_IMG.exists():
        print(f'skip: {SRC_IMG} がありません（FreeDOS(98) のイメージが必要）')
        return 0
    build()

    w, h, pix = run_mode('1', BUILD / 'pegc1.ppm')
    check((w, h) == (640, 480), 'PEGC packed: 640x480')
    expect = [
        (25, (0x00, 0x00, 0x00)),
        (75, (0x00, 0x00, 0xAA)),
        (150, (0xAA, 0x00, 0x00)),
        (200, (0xAA, 0x00, 0xAA)),
        (250, (0x00, 0xAA, 0x00)),
        (300, (0x00, 0xAA, 0xAA)),
        (350, (0x55, 0xAA, 0x00)),
        (400, (0xAA, 0xAA, 0xAA)),
        (450, (0x00, 0x00, 0x00)),
    ]
    for y, rgb in expect:
        check(px(pix, w, 320, y) == rgb, f'PEGC packed band y={y}')

    w, h, pix = run_mode('2', BUILD / 'pegc2.ppm')
    check((w, h) == (640, 480), 'PEGC planar: 640x480')
    check(px(pix, w, 320, 200) == (0xAA, 0xAA, 0x00), 'PEGC planar page 0')
    check(px(pix, w, 320, 450) == (0x00, 0x00, 0x00), 'PEGC planar bottom')

    w, h, pix = run_mode('3', BUILD / 'pegc3.ppm')
    check((w, h) == (640, 480), 'PEGC 1-screen: 640x480')
    check(px(pix, w, 320, 25) == (0x00, 0x00, 0x00), 'PEGC 1-screen band 0')
    # 1画面は 1024 バイト/行。32KB バンクは 32 行ぶん。
    check(px(pix, w, 320, 240) == (0xAA, 0xAA, 0xAA), 'PEGC 1-screen band 7')
    check(px(pix, w, 320, 300) == (0xAA, 0x55, 0xAA), 'PEGC 1-screen band 9')

    # モード 4: 表示レジスタの読み返しと PEGC バンクの書き読み。
    # 結果はエミュレートした FDD の PEGCREG.TXT に書かれるので、書き戻した
    # イメージから取り出して照らし合わせる。
    run([str(RUNNER), str(REG_IMG), '300000000', '', '', str(REG_OUT)],
        stdout=subprocess.DEVNULL)
    try:
        text = Fat12Image(bytearray(REG_OUT.read_bytes())).read_file(
            'PEGCREG.TXT').decode('ascii')
    except Exception:
        text = ''
    lines = text.replace('\r', '').split('\n')
    check(lines[0] == 'PEGCREG1', 'PEGCREG header')
    expected = {
        0x01: 0xFF, 0x02: 0x00, 0x03: 0x01, 0x04: 0x00, 0x05: 0x01,
        0x06: 0x01, 0x07: 0x00, 0x08: 0x00, 0x09: 0x01, 0x0A: 0x00,
        0x0B: 0x01, 0x0C: 0x00, 0x0D: 0x01, 0x0E: 0x00, 0x0F: 0x01,
        0x10: 0x00, 0x11: 0x01, 0x12: 0x00, 0x13: 0x01, 0x14: 0x00,
        0x15: 0x01, 0x16: 0x00, 0x17: 0x01, 0x18: 0x00, 0x19: 0x01,
        0x1A: 0xC0, 0x1B: 0x00, 0x1C: 0x01, 0x1D: 0x00, 0x1E: 0x01,
        0x1F: 0x01, 0x20: 0x00, 0x21: 0x00, 0x22: 0x04, 0x23: 0x00,
        0x24: 0x00, 0x25: 0x00, 0x26: 0xCD, 0x27: 0x00, 0x28: 0x00,
        0x29: 0xFF, 0x2A: 0x80, 0x2B: 0x7F,
    }
    got: dict[int, int] = {}
    for line in lines[1:]:
        if len(line) >= 6 and line[0] == 'T' and line[3] == '=':
            try:
                got[int(line[1:3], 16)] = int(line[4:6], 16)
            except ValueError:
                pass
    check(len(got) == len(expected), 'PEGCREG all lines')
    for n in sorted(expected):
        check(got.get(n) == expected[n], f'PEGCREG T{n:02X}')

    print(f'PEGC end-to-end: {g_pass} pass, {g_fail} fail')
    return 0 if g_fail == 0 else 1


if __name__ == '__main__':
    raise SystemExit(main())
