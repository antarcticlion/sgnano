#!/usr/bin/env python3
# サウンドのホストの試し（2026-10-18、SPEC_sound.md）: エンベロープ（src/audio/sndenv.h）の時間が SID の表に合うか、
# シーケンサー（src/audio/sndseq.c）が samples/sound/WTF4CH.mid と NOISE_ROCK.SGT を最後まで進め、ノートの数・長さ・同時の音の数が合うか。
# 曲の長さとノートの数は、ここで SMF / SGT を別に読んで求めた値と比べる（テンポの変化も入れて）
import os, struct, subprocess, sys, tempfile
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MID = os.path.join(ROOT, "samples/sound/WTF4CH.mid")
SGT = os.path.join(ROOT, "samples/sound/NOISE_ROCK.SGT")

def sgt_info(path):
    d = open(path, "rb").read()
    assert d[:5] == b"SGTRK"
    bpm, speed = d[6], d[7]
    pos = 9
    n = d[8]; pos += n
    m = d[pos]; pos += 1
    order = list(d[pos:pos + m]); pos += m
    k = d[pos]; pos += 1
    pats = {}
    for _ in range(k):
        pn = d[pos]; pos += 1
        pats[pn] = d[pos:pos + 1280]; pos += 1280
    notes = 0
    us = 0
    for pn in order:
        pat = pats[pn]
        for row in range(64):
            for tr in range(4):
                cell = pat[(row * 4 + tr) * 5:(row * 4 + tr) * 5 + 5]
                if cell[0] <= 127:
                    notes += 1
                if cell[3] == 70 and cell[4] != 0:      # 'F'
                    prm = cell[4]
                    if prm < 0x20: speed = max(1, min(31, prm))
                    else: bpm = max(32, min(255, prm))
            us += (2500000 // bpm) * speed
    return notes, us / 1e6


def smf_info(path):
    d = open(path, "rb").read()
    fmt, ntr, div = struct.unpack(">HHH", d[8:14])
    p = 14; tempos = []; last = 0; notes = 0
    def vlq(b, i):
        v = 0
        while True:
            c = b[i]; i += 1; v = (v << 7) | (c & 0x7f)
            if c < 0x80: return v, i
    for _ in range(ntr):
        ln = struct.unpack(">I", d[p + 4:p + 8])[0]; b = d[p + 8:p + 8 + ln]; p += 8 + ln
        i = 0; tick = 0; run = 0
        while i < len(b):
            dt, i = vlq(b, i); tick += dt
            st = b[i]
            if st == 0xff:
                ty = b[i + 1]; l, j = vlq(b, i + 2)
                if ty == 0x51: tempos.append((tick, int.from_bytes(b[j:j + l], "big")))
                i = j + l
                last = max(last, tick)              # トラックの終わりの印の時刻も曲の長さに入れる
                if ty == 0x2f: break
                continue
            if st in (0xf0, 0xf7):
                l, j = vlq(b, i + 1); i = j + l; continue
            if st & 0x80: run = st; i += 1
            else: st = run
            hi = st & 0xf0; n = 1 if hi in (0xc0, 0xd0) else 2
            if hi == 0x90 and b[i + 1]: notes += 1
            i += n; last = max(last, tick)
    tempos.sort(); us = 0; t0 = 0; tempo = 500000
    for t, v in tempos:
        if t > last: break
        us += (t - t0) * tempo / div; t0 = t; tempo = v
    us += (last - t0) * tempo / div
    return notes, us / 1e6


def make_drums(path):
    """チャンネル 10（0 始まりで 9）のドラム 2 発だけの SMF（2026-10-29）。"""
    track = bytearray()
    track += b"\x00\xff\x51\x03\x07\xa1\x20"              # tempo 500000
    track += b"\x00\x99\x24\x64"                          # ch10 note 36 on
    track += b"\x00\xb9\x0a\x00"                          # ch10 CC10 pan left
    track += b"\x81\x70\x89\x24\x40"                      # 240 tick 後 off
    track += b"\x00\xb9\x0a\x7f"                          # ch10 CC10 pan right
    track += b"\x00\x99\x26\x64"                          # note 38 on
    track += b"\x81\x70\x89\x26\x40"                      # 240 tick 後 off
    track += b"\x00\xff\x2f\x00"
    hdr = b"MThd" + struct.pack(">IHHH", 6, 0, 1, 480)
    trk = b"MTrk" + struct.pack(">I", len(track)) + track
    open(path, "wb").write(hdr + trk)

tmp = tempfile.mkdtemp(prefix="sndtest_")
exe = os.path.join(tmp, "sndtest")
r = subprocess.run(["cc", "-O1", "-g", "-Wall", "-Wno-unused-function", "-DSNDSEQ_HOST_TEST", "-I" + os.path.join(ROOT, "src"), "-I" + os.path.join(ROOT, "scripts/host_sound"),
                    os.path.join(ROOT, "scripts/host_sound/main.c"), os.path.join(ROOT, "src/audio/sndseq.c"), "-lm", "-o", exe], capture_output=True, text=True)
if r.returncode:
    print(r.stdout + r.stderr); print("sound: NG (build)"); sys.exit(1)
fails = 0
r = subprocess.run([exe, "env"], capture_output=True, text=True); print(r.stdout, end=""); fails += r.returncode != 0
notes, secs = smf_info(MID)
r = subprocess.run([exe, "seq", MID, str(notes), "%.3f" % secs], capture_output=True, text=True); print(r.stdout, end=""); fails += r.returncode != 0
r = subprocess.run([exe, "borrow", MID], capture_output=True, text=True); print(r.stdout, end=""); fails += r.returncode != 0
r = subprocess.run([exe, "cycle", MID], capture_output=True, text=True); print(r.stdout, end=""); fails += r.returncode != 0
DRUM = os.path.join(tmp, "drums.mid")
make_drums(DRUM)
r = subprocess.run([exe, "seq", DRUM, "2", "0.500"], capture_output=True, text=True); print(r.stdout, end=""); fails += r.returncode != 0
if "modes 0" in r.stdout:
    print("NG: channel 10 did not switch to the noise mode"); fails += 1
if "pans 0" in r.stdout:
    print("NG: CC10 pan was not applied"); fails += 1
notes, secs = sgt_info(SGT)
r = subprocess.run([exe, "seq", SGT, str(notes), "%.3f" % secs], capture_output=True, text=True); print(r.stdout, end=""); fails += r.returncode != 0
bad = bytearray(open(SGT, "rb").read())
bad[5] = 3
bad_path = os.path.join(tmp, "bad_version.sgt")
open(bad_path, "wb").write(bad)
r = subprocess.run([exe, "seq", bad_path, "-1", "0"], capture_output=True, text=True)
print("bad SGT version rejected: %s" % ("OK" if r.returncode != 0 else "NG"))
fails += r.returncode == 0
print("sound: %s" % ("OK" if not fails else "NG"))
sys.exit(1 if fails else 0)
