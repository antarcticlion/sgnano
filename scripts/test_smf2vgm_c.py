#!/usr/bin/env python3
"""smf2vgm の C 版（apps/smf2vgm、実機の SGX と同じ中身）が Python 版（scripts/smf2vgm.py）と同じ VGM を出すか（2026-11-14）。

- ホストで C 版（scripts/host_smf2vgm/main.c）を組み、同じ引数で両方を走らせ、展開した VGM をバイト単位で比べる。
- 曲: samples/sound/WTF4CH.mid と、乱数で作る MIDI（複数トラック・テンポの変化・ランニングステータス・ピッチベンド・
  ペダル・CC7/10/11/121/120・ベンドの幅（RPN）・バンク・ドラム）。チップ 5 つと主な引数。
- --full: /mnt/c/Temp/sol_midi の SC0111 / XG / S8 を、本命の設定（MuseScore_General_Full）で（Python 版で数分かかる）。
"""
import gzip
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
MUSE = '/usr/share/sounds/sf2/MuseScore_General_Full.sf2'
ok_all = True


def check(ok, what):
    global ok_all
    print(('  OK  ' if ok else '  NG  ') + what)
    if not ok:
        ok_all = False


def build(tmp):
    exe = os.path.join(tmp, 's2vhost')
    a = os.path.join(ROOT, 'apps/smf2vgm')
    m = os.path.join(ROOT, 'third_party/miniz')
    cmd = ['gcc', '-O2', '-Wall', '-Werror', '-I' + a, '-I' + m, '-DMINIZ_NO_STDIO', '-DMINIZ_NO_TIME',
           '-DMINIZ_NO_ARCHIVE_APIS', '-DMINIZ_NO_ZLIB_COMPATIBLE_NAMES', '-o', exe,
           os.path.join(ROOT, 'scripts/host_smf2vgm/main.c'), os.path.join(a, 's2v.c'), os.path.join(a, 's2v_args.c'),
           os.path.join(a, 's2v_gz.c'), os.path.join(m, 'miniz_tdef.c'), '-lm']
    subprocess.check_call(cmd)
    return exe


def vlq(n):
    out = [n & 0x7F]
    n >>= 7
    while n:
        out.append(0x80 | (n & 0x7F))
        n >>= 7
    return bytes(reversed(out))


def make_random_midi(path, seed):
    rnd = random.Random(seed)
    tracks = []
    # トラック 0: テンポ
    ev = []
    t = 0
    for _ in range(rnd.randint(1, 4)):
        us = rnd.randint(300000, 900000)
        ev.append((t, b'\xff\x51\x03' + us.to_bytes(3, 'big')))
        t += rnd.randint(0, 1500)
    tracks.append(ev)
    for tr in range(rnd.randint(2, 5)):
        ev = []
        t = 0
        chans = rnd.sample(range(16), rnd.randint(1, 3))
        for ch in chans:
            ev.append((0, bytes((0xC0 | ch, rnd.randint(0, 127)))))
            if rnd.random() < 0.3:
                ev.append((0, bytes((0xB0 | ch, 0, rnd.choice((0, 0, 1, 8, 127))))))
        for _ in range(rnd.randint(40, 120)):
            t += rnd.choice((0, 0, 30, 60, 120, 240, 480))
            ch = rnd.choice(chans)
            k = rnd.random()
            if k < 0.45:
                note = rnd.randint(24, 100)
                ln = rnd.choice((20, 60, 240, 480, 1920))
                ev.append((t, bytes((0x90 | ch, note, rnd.randint(1, 127)))))
                ev.append((t + ln, bytes((0x90 | ch, note, 0)) if rnd.random() < 0.5 else bytes((0x80 | ch, note, 64))))
            elif k < 0.55:
                ev.append((t, bytes((0xE0 | ch, rnd.randint(0, 127), rnd.randint(0, 127)))))
            elif k < 0.62:
                ev.append((t, bytes((0xB0 | ch, 64, rnd.choice((0, 127))))))
            elif k < 0.75:
                ev.append((t, bytes((0xB0 | ch, rnd.choice((7, 10, 11)), rnd.randint(0, 127)))))
            elif k < 0.78:
                ev += [(t, bytes((0xB0 | ch, 101, 0))), (t, bytes((0xB0 | ch, 100, 0))),
                       (t, bytes((0xB0 | ch, 6, rnd.randint(1, 12)))), (t, bytes((0xB0 | ch, 38, rnd.randint(0, 99))))]
            elif k < 0.80:
                ev.append((t, bytes((0xB0 | ch, rnd.choice((120, 121, 123)), 0))))
            elif k < 0.85:
                ev.append((t, bytes((0xC0 | ch, rnd.randint(0, 127)))))
            elif k < 0.90:
                ev.append((t, b'\xf0' + vlq(3) + b'\x7e\x7f\xf7'))      # SysEx（読み飛ばす）
            else:
                ev.append((t, b'\xff\x01' + vlq(4) + b'text'))
        tracks.append(ev)
    # ドラム（ch10）
    ev = []
    t = 0
    for _ in range(60):
        t += rnd.choice((60, 120, 240))
        n = rnd.choice((35, 36, 38, 42, 46, 49, 51))
        ev.append((t, bytes((0x99, n, rnd.randint(40, 127)))))
        ev.append((t + 30, bytes((0x89, n, 0))))
    tracks.append(ev)
    out = b'MThd' + (6).to_bytes(4, 'big') + (1).to_bytes(2, 'big') + len(tracks).to_bytes(2, 'big') + (480).to_bytes(2, 'big')
    for ev in tracks:
        ev = sorted(ev, key=lambda x: x[0])
        body = b''
        last = 0
        running = None
        for t, msg in ev:
            st = msg[0]
            if st < 0xF0 and st == running and rnd.random() < 0.7:
                msg = msg[1:]                                   # ランニングステータス
            elif st < 0xF0:
                running = st
            else:
                running = None if st in (0xF0, 0xF7) else running
            body += vlq(t - last) + msg
            last = t
        body += b'\x00\xff\x2f\x00'
        out += b'MTrk' + len(body).to_bytes(4, 'big') + body
    open(path, 'wb').write(out)


def unpack(path):
    d = open(path, 'rb').read()
    return gzip.decompress(d) if d[:2] == b'\x1f\x8b' else d


def compare(exe, tmp, midi, args, label, ext='.vgm'):
    py = os.path.join(tmp, 'py' + ext)
    c = os.path.join(tmp, 'c' + ext)
    for p in (py, c):
        if os.path.exists(p):
            os.remove(p)
    rp = subprocess.run([sys.executable, os.path.join(ROOT, 'scripts/smf2vgm.py'), midi, py] + args,
                        capture_output=True, text=True)
    rc = subprocess.run([exe, midi, c] + args, capture_output=True, text=True)
    if rp.returncode != 0:
        check(rc.returncode != 0, '%s: both refuse (python: %s)' % (label, rp.stderr.strip().splitlines()[-1:]))
        return
    if rc.returncode != 0:
        check(False, '%s: C failed: %s' % (label, rc.stderr.strip()))
        return
    a, b = unpack(py), unpack(c)
    same = a == b
    detail = '%d bytes' % len(b)
    if not same:
        i = next((k for k in range(min(len(a), len(b))) if a[k] != b[k]), min(len(a), len(b)))
        detail = 'python %d / C %d bytes, first difference at 0x%x' % (len(a), len(b), i)
    check(same, '%s: same VGM (%s)' % (label, detail))
    # 表示の 1 行（steals など）も同じ
    lp = rp.stdout.strip().splitlines()[-1].split(': ', 1)[-1] if rp.stdout.strip() else ''
    lc = rc.stdout.strip().splitlines()[-1].split(': ', 1)[-1] if rc.stdout.strip() else ''
    lp = lp.rsplit(',', 1)[0]
    lc = lc.rsplit(',', 1)[0]
    check(lp == lc, '%s: same summary (%s)' % (label, lc))


def main():
    full = '--full' in sys.argv
    # サウンドフォントは MuseScore_General（MIT）だけを使う（2026-11-14 ユーザー指示: ライセンスの混ざった TimGM6mb は使わない）
    if not os.path.exists(MUSE):
        print('skip: no %s' % MUSE)
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(tmp)
        wtf = os.path.join(ROOT, 'samples/sound/WTF4CH.mid')
        tim = ['--sf2', MUSE]
        for chip in ('c352', 'c140', 'segapcm', 'auto'):
            compare(exe, tmp, wtf, ['--chip', chip] + tim, 'WTF4CH %s' % chip)
        compare(exe, tmp, wtf, ['--chip', 'ym2151'], 'WTF4CH ym2151')
        compare(exe, tmp, wtf, ['--chip', 'c352', '--loop', '--layers', '1', '--max-sample', '4096', '--resample'] + tim, 'WTF4CH c352 loop/resample')
        compare(exe, tmp, wtf, ['--chip', 'c352', '--compact'] + tim, 'WTF4CH c352 compact')
        compare(exe, tmp, wtf, ['--chip', 'segapcm', '--max-sample', '16384', '--max-banks', '8'] + tim, 'WTF4CH segapcm small')
        compare(exe, tmp, wtf, ['--chip', 'c140', '--max-sample', '3000', '--env-ms', '10', '--env-max-ms', '100', '--volume-step', '2'] + tim, 'WTF4CH c140 limits')
        compare(exe, tmp, wtf, ['--chip', 'c352', '--max-banks', '1', '--tail', '0.5', '--title', 'T', '--author', 'A'] + tim, 'WTF4CH c352 one bank')
        compare(exe, tmp, wtf, ['--chip', 'c352'] + tim, 'WTF4CH c352 .vgz', ext='.vgz')
        # ROM の予算（--rom-budget: 損の小さい標本から間引く。下限まで・下限を越える・ほかの上限との組み合わせ）
        for b in ('400000', '150000', '60000', '1000'):
            compare(exe, tmp, wtf, ['--chip', 'c352', '--rom-budget', b] + tim, 'WTF4CH c352 budget %s' % b)
        compare(exe, tmp, wtf, ['--chip', 'segapcm', '--rom-budget', '200000'] + tim, 'WTF4CH segapcm budget')
        compare(exe, tmp, wtf, ['--chip', 'c140', '--rom-budget', '100000', '--max-sample', '8192', '--layers', '1'] + tim, 'WTF4CH c140 budget + max-sample')
        compare(exe, tmp, wtf, ['--chip', 'auto', '--rom-budget', '120000', '--max-sample', '8192', '--resample'] + tim, 'WTF4CH auto budget + resample')
        for seed in range(12):
            midi = os.path.join(tmp, 'r%d.mid' % seed)
            make_random_midi(midi, seed)
            chip = ('c352', 'c140', 'segapcm', 'auto', 'ym2151')[seed % 5]
            args = ['--chip', chip] + ([] if chip == 'ym2151' else tim)
            if seed % 3 == 1:
                args += ['--max-sample', '8192']
            if seed % 4 == 2:
                args += ['--loop', '--layers', '2']
            if seed % 2 == 1 and chip != 'ym2151':
                args += ['--rom-budget', str(40000 * (1 + seed))]
            compare(exe, tmp, midi, args, 'random %d %s' % (seed, chip))
        if full and os.path.exists(MUSE):
            for n in ('SC0111', 'SC0111XG', 'SC0111S8'):
                midi = '/mnt/c/Temp/sol_midi/%s.MID' % n
                if os.path.exists(midi):
                    compare(exe, tmp, midi, ['--chip', 'c352', '--layers', '1', '--max-banks', '64', '--max-sample', '16384',
                                             '--env-ms', '10', '--env-max-ms', '100', '--volume-step', '2', '--sf2', MUSE],
                            '%s c352 (MuseScore)' % n, ext='.vgz')
                    compare(exe, tmp, midi, ['--chip', 'c352', '--layers', '1', '--max-banks', '64', '--rom-budget', '1048576',
                                             '--env-ms', '10', '--env-max-ms', '100', '--volume-step', '2', '--sf2', MUSE],
                            '%s c352 budget 1MB (MuseScore)' % n, ext='.vgz')
    print('all OK' if ok_all else 'FAILED')
    return 0 if ok_all else 1


if __name__ == '__main__':
    sys.exit(main())
