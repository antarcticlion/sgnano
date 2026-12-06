#!/usr/bin/env python3
"""SMF -> VGM（scripts/smf2vgm.py）のホスト試験（2026-11-13）。

GM の SF2（SGNANO_SF2、apt の MuseScore_General、MS_Basic の順。どちらも MuseScore_General = MIT）と
samples/sound/WTF4CH.mid を使う。
  - C352 / C140 / SegaPCM / YM2151 の 4 つのターゲットが鳴る
  - 同じ音色で 68 -> 71 の音程比が 3 半音になる
  - チャンネル 10（ドラム）が鳴る
  - 音量包絡線（アタックで上がり、note-off の後にリリースが残る）
  - 既定モジュレータ（velocity/CC7/CC11 の concave、attenuation 0.4 倍、CC10 の pan）
  - ステレオの L/R が同じ大きさ（モノ化して中央に置く）
  - 64KB を超えるサンプルが途切れず、音程も変わらない
  - --loop のループ位置がデータの先頭（絶対 0x100）を指す
"""
import os
import struct
import subprocess
import sys
import tempfile
import wave

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
def _find_sf2():
    env = os.environ.get('SGNANO_SF2')
    if env and os.path.exists(env):
        return env
    for p in ('/usr/share/sounds/sf2/MuseScore_General_Full.sf2',
              '/mnt/c/Temp/MS_Basic.sf2'):       # MuseScore_General（MIT）だけ（2026-11-14 ユーザー指示: ライセンスの混ざった TimGM6mb は使わない）
        if os.path.exists(p):
            return p
    return ''


SF2 = _find_sf2()
MIDI = os.path.join(ROOT, 'samples/sound/WTF4CH.mid')
failed = []


def check(ok, what):
    print('  %s  %s' % ('OK' if ok else 'NG', what))
    if not ok:
        failed.append(what)


def check_voice_demand():
    """SegaPCM 自動選択の同時発音数カウント（SF2 不要）。"""
    sys.path.insert(0, os.path.join(ROOT, 'scripts'))
    import smf2vgm as s

    class Z:
        atten = 0

    class FakeSFS:
        def __init__(self, n):
            self.n = n

        def find_all(self, bank, program, note, vel):
            return None, [Z() for _ in range(self.n)]

    ev = []
    for i in range(20):
        ev.append((0.0, 0x90, 0, bytes((48 + i, 100))))
    for i in range(20):
        ev.append((1.0, 0x80, 0, bytes((48 + i, 0))))
    check(s.voice_demand(ev, FakeSFS(1)) == 20, 'auto: 20 voices counted')
    check(s.voice_demand(ev, FakeSFS(3)) == 60, 'auto: layers counted (3x)')
    check(s.voice_demand(ev, FakeSFS(3), max_layers=1) == 20,
          'auto: layer cap applied')
    pedal = [(0.0, 0x90, 0, bytes((60, 100))),
             (0.1, 0xB0, 0, bytes((64, 127))),
             (0.2, 0x80, 0, bytes((60, 0))),
             (0.3, 0xB0, 0, bytes((64, 0)))]
    check(s.voice_demand(pedal, FakeSFS(1)) == 1, 'auto: sustain pedal held')


def check_sample_limits():
    """--max-sample の切り方（音を出さない試験）。

    ループ点が上限より後ろにある標本は、ループが入る最小の倍率で間引く。
    上限内にループがある標本は間引かない（16KB で 0.37 秒に切れるのを防ぐ）。
    """
    sys.path.insert(0, os.path.join(ROOT, 'scripts'))
    import smf2vgm as s

    class Smp:
        start = 0
        end = 0
        rate = 44100
        index = 0

    class Z:
        sample = Smp()
        loop = True
        loop_start = 0
        loop_end = 0

    def add(data, loop=False, ls=0, le=None):
        return (0, 0, len(data), ls, len(data))

    z = Z()
    z.sample.end = 102400
    z.loop_start = 48845
    z.loop_end = 70000
    _, loop, total, factor = s.build_segments(bytes([0, 64, 128, 192]) * 25600,
                                             z, add, 0x7F00, max_sample=16384)
    check(loop and factor == 4 and total == 16384,
          'limit: late loop kept (factor %d, %d bytes)' % (factor, total))

    z.loop_start = 9000
    z.loop_end = 20000
    _, loop, total, factor = s.build_segments(bytes(40000), z, add, 0x7F00,
                                             max_sample=16384)
    check(loop and factor == 1 and total == 16384,
          'limit: early loop not decimated (factor %d)' % factor)

    z.loop = False
    _, loop, total, factor = s.build_segments(bytes(40000), z, add, 0x7F00,
                                             max_sample=16384)
    check(not loop and factor == 1 and total == 16384, 'limit: one-shot truncated')


def check_default_modulators():
    """SF2 の既定モジュレータの式（音を出さない試験）。"""
    sys.path.insert(0, os.path.join(ROOT, 'scripts'))
    import smf2vgm as s

    class Zone:
        atten = 0
        pan = 0

    class Ch:
        vol = 127
        expr = 127
        pan = 64

    def gain(vel, vol=127, expr=127, atten=0):
        z = Zone()
        z.atten = atten
        c = Ch()
        c.vol, c.expr = vol, expr
        return s.Sequencer.make_gain(z, vel, c)

    def close(a, b):
        return abs(a - b) < 1e-9

    check(close(s.concave_att(127), 0.0) and close(s.concave_att(0), 1.0),
          'modulators: concave endpoints')
    g = 10.0 ** (-(960.0 * s.concave_att(100)) / 200.0)
    check(close(gain(100), g), 'modulators: velocity concave')
    check(close(gain(127, vol=100), g), 'modulators: CC7 concave')
    check(close(gain(127, expr=100), g), 'modulators: CC11 concave')
    check(close(gain(127, expr=0), 10.0 ** -4.8), 'modulators: CC11=0 silences')
    check(close(gain(127, atten=100), 10.0 ** -0.2), 'modulators: attenuation 0.4x')
    l, r = s.Sequencer.make_pan(Zone(), Ch())
    check(abs(l - 0.70710678) < 1e-6 and abs(r - 0.70710678) < 1e-6,
          'modulators: CC10 center')
    c = Ch()
    c.pan = 0
    l, r = s.Sequencer.make_pan(Zone(), c)
    check(l > 0.999 and r < 0.001, 'modulators: CC10 left')


def run_host(host, path, wav, secs=10):
    r = subprocess.run([host, path, wav, str(secs)], capture_output=True, text=True)
    return r.stdout


def load_raw(path):
    w = wave.open(path)
    return np.frombuffer(w.readframes(w.getnframes()), dtype='<i2').reshape(-1, 2).astype(float)


def load(path):
    return load_raw(path).mean(axis=1)


def peak_hz(x, lo, hi, rate=44100):
    X = np.abs(np.fft.rfft(x * np.hanning(len(x))))
    f = np.fft.rfftfreq(len(x), 1 / rate)
    X[(f < lo) | (f > hi)] = 0
    return f[int(np.argmax(X))]


def make_drum_midi(path):
    def vlq(n):
        out = [n & 0x7F]
        n >>= 7
        while n:
            out.append((n & 0x7F) | 0x80)
            n >>= 7
        return bytes(reversed(out))

    def track(ev):
        b = bytearray()
        last = 0
        for tick, data in ev:
            b += vlq(tick - last) + data
            last = tick
        b += vlq(0) + b'\xff\x2f\x00'
        return b'MTrk' + struct.pack('>I', len(b)) + bytes(b)

    t0 = [(0, b'\xff\x51\x03\x07\xa1\x20')]
    ev = []
    for n in (36, 38, 42):
        ev.append((0, bytes((0x99, n, 110))))
    for n in (36, 38, 42):
        ev.append((240, bytes((0x89, n, 0))))
    open(path, 'wb').write(b'MThd' + struct.pack('>IHHH', 6, 1, 2, 480) + track(t0) + track(ev))


def make_pitch_midi(path):
    def vlq(n):
        out = [n & 0x7F]
        n >>= 7
        while n:
            out.append((n & 0x7F) | 0x80)
            n >>= 7
        return bytes(reversed(out))

    def track(ev):
        b = bytearray()
        last = 0
        for tick, data in ev:
            b += vlq(tick - last) + data
            last = tick
        b += vlq(0) + b'\xff\x2f\x00'
        return b'MTrk' + struct.pack('>I', len(b)) + bytes(b)

    t0 = [(0, b'\xff\x51\x03\x07\xa1\x20')]
    ev = [(0, bytes((0xC0, 56))), (0, bytes((0x90, 68, 100))), (480, bytes((0x80, 68, 0))),
          (480, bytes((0x90, 71, 100))), (960, bytes((0x80, 71, 0)))]
    open(path, 'wb').write(b'MThd' + struct.pack('>IHHH', 6, 1, 2, 480) + track(t0) + track(ev))


def make_note_midi(path):
    """0.5 秒から 1.5 秒まで、String Ensemble 1（program 48）の C4 を鳴らす。"""
    _make_midi_note(path, 48, 60, 480, 1440)


def make_long_midi(path):
    """0.5 秒から 4.5 秒まで、String Ensemble 1 の C4 を鳴らす（64KB 超の試験）。"""
    _make_midi_note(path, 48, 60, 480, 4320)


def _make_midi_note(path, program, note, on_tick, off_tick):
    def vlq(n):
        out = [n & 0x7F]
        n >>= 7
        while n:
            out.append((n & 0x7F) | 0x80)
            n >>= 7
        return bytes(reversed(out))

    def track(ev):
        b = bytearray()
        last = 0
        for tick, data in ev:
            b += vlq(tick - last) + data
            last = tick
        b += vlq(0) + b'\xff\x2f\x00'
        return b'MTrk' + struct.pack('>I', len(b)) + bytes(b)

    t0 = [(0, b'\xff\x51\x03\x07\xa1\x20')]
    ev = [(0, bytes((0xC0, program))), (on_tick, bytes((0x90, note, 100))),
          (off_tick, bytes((0x80, note, 0)))]
    open(path, 'wb').write(b'MThd' + struct.pack('>IHHH', 6, 1, 2, 480) + track(t0) + track(ev))


def main():
    check_voice_demand()
    check_sample_limits()
    check_default_modulators()
    if not SF2:
        print('skip: no SoundFont (set SGNANO_SF2)')
        return
    tmp = tempfile.mkdtemp(prefix='test_smf2vgm_')
    subprocess.run([os.path.join(ROOT, 'scripts/host_vgm/build.sh'), os.path.join(tmp, 'bin')],
                   check=True, stdout=subprocess.DEVNULL)
    host = os.path.join(tmp, 'bin/vgmhost')
    tools = os.path.join(ROOT, 'scripts/smf2vgm.py')
    wav = os.path.join(tmp, 'out.wav')
    # レイヤーとステレオの統合（MuseScore の弦は複数層 + L/R ペア）
    if 'MuseScore' in os.path.basename(SF2):
        sys.path.insert(0, os.path.join(ROOT, 'scripts'))
        from sf2 import SoundFontSet
        sf, zones = SoundFontSet([SF2]).find_all(0, 48, 60, 100)
        check(len(zones) >= 2, 'layers: strings returns %d zones' % len(zones))
        check(any(z.sample2 is not None for z in zones), 'stereo: linked pair merged')
    for chip, bits in (('c352', '4000000'), ('c140', '100000'), ('segapcm', '20'), ('ym2151', '4')):
        out = os.path.join(tmp, 'wtf_%s.vgz' % chip)
        cmd = [sys.executable, tools, MIDI, out, '--chip', chip]
        if chip != 'ym2151':
            cmd += ['--sf2', SF2]
        r = subprocess.run(cmd, capture_output=True, text=True)
        check(r.returncode == 0, '%s: converted' % chip)
        if r.returncode != 0:
            print(r.stderr[-800:])
            continue
        text = run_host(host, out, wav, 10)
        check('chips ' + bits in text, '%s: chips %s' % (chip, bits))
        m = text.split('rms ')
        rms = int(m[-1].split()[0]) if len(m) > 1 else 0
        check(rms > 200, '%s: not silent (rms %d)' % (chip, rms))
    # pitch: 同じ音色で 68 -> 71（3 半音）の比が 2^(3/12) になる
    pitch_mid = os.path.join(tmp, 'pitch.mid')
    make_pitch_midi(pitch_mid)
    pitch_vgm = os.path.join(tmp, 'pitch.vgz')
    r = subprocess.run([sys.executable, tools, pitch_mid, pitch_vgm, '--chip', 'c352', '--sf2', SF2],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'pitch: converted')
    if r.returncode == 0:
        run_host(host, pitch_vgm, wav, 2)
        x = load(wav)
        f1 = peak_hz(x[int(0.05 * 44100):int(0.35 * 44100)], 300, 900)
        f2 = peak_hz(x[int(0.55 * 44100):int(0.85 * 44100)], 300, 1100)
        check(f2 > 0 and abs((f2 / f1) / (2.0 ** 0.25) - 1) < 0.04,
              'pitch: %.1f -> %.1f Hz (ratio %.3f, 3 semitones)' % (f1, f2, f2 / f1 if f1 else 0))
    # envelope: 弦の C4 を 0.5..1.5 秒鳴らす。アタックで上がり、note-off の後もリリースが残る
    env_mid = os.path.join(tmp, 'envelope.mid')
    make_note_midi(env_mid)
    env_vgm = os.path.join(tmp, 'envelope.vgz')
    r = subprocess.run([sys.executable, tools, env_mid, env_vgm, '--chip', 'c352', '--sf2', SF2,
                        '--tail', '3'], capture_output=True, text=True)
    check(r.returncode == 0, 'envelope: converted')
    if r.returncode == 0:
        run_host(host, env_vgm, wav, 4)
        xr = load_raw(wav)
        x = xr.mean(axis=1)

        def rms(a, b):
            seg = x[int(a * 44100):int(b * 44100)]
            return float(np.std(seg)) if len(seg) else 0.0

        early = rms(0.50, 0.53)
        body = rms(0.65, 0.90)
        held = rms(1.40, 1.50)
        rel = rms(1.55, 1.70)
        late = rms(1.95, 2.20)
        check(body > 5 and early < body * 0.75,
              'envelope: attack ramps up (%.0f -> %.0f)' % (early, body))
        check(held > body * 0.3, 'envelope: sustains before note-off (rms %.0f)' % held)
        check(rel > held * 0.02, 'envelope: release after note-off (rms %.0f)' % rel)
        check(late < held * 0.1, 'envelope: release decays (rms %.0f)' % late)
        a = int(0.65 * 44100)
        b = int(0.90 * 44100)
        lv = float(np.std(xr[a:b, 0]))
        rv = float(np.std(xr[a:b, 1]))
        check(max(lv, rv) > 5 and abs(lv - rv) < max(lv, rv) * 0.1,
              'stereo: L/R balanced (%.0f / %.0f)' % (lv, rv))
    # long samples: 0.5..4.5 秒。64KB で切っていた頃は 1.5 秒以降が壊れていた
    long_mid = os.path.join(tmp, 'long.mid')
    make_long_midi(long_mid)
    for chip in ('c352', 'c140', 'segapcm'):
        long_vgm = os.path.join(tmp, 'long_%s.vgz' % chip)
        r = subprocess.run([sys.executable, tools, long_mid, long_vgm, '--chip', chip,
                            '--sf2', SF2, '--tail', '2'], capture_output=True, text=True)
        check(r.returncode == 0, 'long %s: converted' % chip)
        if r.returncode != 0:
            print(r.stderr[-800:])
            continue
        check('truncated' not in r.stderr, 'long %s: no truncation' % chip)
        run_host(host, long_vgm, wav, 5)
        x = load(wav)
        early = x[int(1.5 * 44100):int(2.0 * 44100)]
        late = x[int(3.5 * 44100):int(4.0 * 44100)]
        re_ = float(np.std(early))
        rl = float(np.std(late))
        f1 = peak_hz(early, 150, 500)
        f2 = peak_hz(late, 150, 500)
        check(re_ > 10 and rl > 10,
              'long %s: still sounding at 3.5s (rms %.0f -> %.0f)' % (chip, re_, rl))
        check(f1 > 0 and f2 > 0 and 180 < f1 < 400 and 180 < f2 < 400 and
              abs(f2 / f1 - 1) < 0.2,
              'long %s: pitch stable (%.1f -> %.1f Hz)' % (chip, f1, f2))
    # drums
    drum_mid = os.path.join(tmp, 'drums.mid')
    make_drum_midi(drum_mid)
    drum_vgm = os.path.join(tmp, 'drums.vgz')
    r = subprocess.run([sys.executable, tools, drum_mid, drum_vgm, '--chip', 'c352', '--sf2', SF2],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'drums: converted')
    if r.returncode == 0:
        text = run_host(host, drum_vgm, wav, 2)
        x = load(wav)
        check(float(np.std(x[:int(0.4 * 44100)])) > 100, 'drums: audible (rms %.0f)' % float(np.std(x[:int(0.4 * 44100)])))
    # loop header
    loop = os.path.join(tmp, 'loop.vgm')
    r = subprocess.run([sys.executable, tools, MIDI, loop, '--chip', 'c352', '--sf2', SF2, '--loop', '--tail', '0.2'],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'loop: converted')
    if r.returncode == 0:
        d = open(loop, 'rb').read(0x24)
        rel = struct.unpack_from('<I', d, 0x1C)[0]
        check(0x1C + rel == 0x100, 'loop: points to data start (0x%x)' % (0x1C + rel))
    if failed:
        print('NG: %d' % len(failed))
        sys.exit(1)
    print('all OK')


if __name__ == '__main__':
    main()
