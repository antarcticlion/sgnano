#!/usr/bin/env python3
"""SID プレイヤーのホスト試験（SPEC_sidplay.md §10 の P0・P2・P3・P5 の分）。

- 頭の読み取り（正しい・壊れた 20 通り）
- 自作の PSID を host_sidplay で WAV にし、周波数・ADSR・WAV の頭を確かめる

使い方: python3 scripts/test_sidplay.py
"""
import math
import os
import struct
import subprocess
import sys
import tempfile
import wave

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HOST = os.path.join(ROOT, "build_tools", "host_sidplay")
TONE = os.path.join(ROOT, "resources", "sid", "tone.sid")
TONE2 = os.path.join(ROOT, "resources", "sid", "tone2.sid")
TONE3 = os.path.join(ROOT, "resources", "sid", "tone3.sid")
RSID = os.path.join(ROOT, "resources", "sid", "rsid.sid")
RSIDVIC = os.path.join(ROOT, "resources", "sid", "rsidvic.sid")

ok_n = ng_n = 0


def check(name, cond, detail=""):
    global ok_n, ng_n
    if cond:
        ok_n += 1
        print(f"OK  {name}")
    else:
        ng_n += 1
        print(f"NG  {name}  {detail}")


def build_host():
    src = [os.path.join(ROOT, "apps", "sidplay", x) for x in
           ("host_sidplay.c", "sidfile.c", "c64.c", "sid.c", "wavout.c", "songlen.c")]
    src.append(os.path.join(ROOT, "apps", "lib", "cpu", "cpu6502.c"))
    cmd = ["gcc", "-O2", "-Wall", "-Wextra",
           "-I" + os.path.join(ROOT, "apps", "sidplay"),
           "-I" + os.path.join(ROOT, "apps", "lib", "cpu"),
           "-o", HOST] + src + ["-lm"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stderr)
        raise SystemExit("host_sidplay build failed")


def info(path):
    r = subprocess.run([HOST, "-info", path], capture_output=True, text=True)
    d = {}
    for line in r.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            d[k] = v
    return r.returncode, d


def goertzel(x, rate, hz):
    """1 つの周波数の振幅（試験用。窓は無し）"""
    w = 2.0 * math.pi * hz / rate
    c = 2.0 * math.cos(w)
    s1 = s2 = 0.0
    for v in x:
        s0 = v + c * s1 - s2
        s2 = s1
        s1 = s0
    return math.sqrt(max(0.0, s1 * s1 + s2 * s2 - c * s1 * s2)) / len(x)


def mutate(base, fn):
    b = bytearray(base)
    fn(b)
    return bytes(b)


def main():
    build_host()
    if not os.path.exists(TONE):
        subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "make_test_sid.py"), TONE], check=True)
    base = open(TONE, "rb").read()

    # ---- 正しい頭 ----
    rc, d = info(TONE)
    check("info: ok", rc == 0 and d.get("title") == "Test Tone" and d.get("author") == "sgnano"
          and d.get("version") == "2" and d.get("songs") == "1" and d.get("start") == "1"
          and d.get("load") == "4096" and d.get("init") == "4096" and d.get("play") == "4128"
          and d.get("model") == "1" and d.get("clock") == "1", str(d))

    # Latin-1 -> UTF-8
    def latin(b):
        b[0x16:0x36] = b"\xE9" + b"\0" * 31
    with tempfile.NamedTemporaryFile(suffix=".sid", delete=False) as f:
        p = f.name
        f.write(mutate(base, latin))
    rc, d = info(p)
    os.unlink(p)
    check("info: latin-1 title", rc == 0 and d.get("title") == "\u00e9", str(d.get("title")))

    # ---- 壊れたもの ----
    bad = [
        ("empty", b""),
        ("short magic", base[:3]),
        ("bad magic", mutate(base, lambda b: b.__setitem__(slice(0, 4), b"NOPE"))),
        ("version 0", mutate(base, lambda b: struct.pack_into(">H", b, 4, 0))),
        ("version 5", mutate(base, lambda b: struct.pack_into(">H", b, 4, 5))),
        ("data offset 0", mutate(base, lambda b: struct.pack_into(">H", b, 6, 0))),
        ("data offset 0x70", mutate(base, lambda b: struct.pack_into(">H", b, 6, 0x70))),
        ("data offset past end", mutate(base, lambda b: struct.pack_into(">H", b, 6, len(b)))),
        ("v1 short", base[:0x75]),
        ("v2 short", base[:0x7B]),
        ("load 0, no address", mutate(base, lambda b: (struct.pack_into(">H", b, 8, 0), b.__setitem__(slice(0x7C, 0x7E), b"")))),
        ("load 0, address 0", mutate(base, lambda b: (struct.pack_into(">H", b, 8, 0), b.__setitem__(slice(0x7C, 0x7E), b"\0\0")))),
        ("data past 64k", mutate(base, lambda b: (struct.pack_into(">H", b, 8, 0xFF00),)) + b"\0" * 300),
        ("init outside", mutate(base, lambda b: struct.pack_into(">H", b, 0x0A, 0x2000))),
        ("play outside", mutate(base, lambda b: struct.pack_into(">H", b, 0x0C, 0x2000))),
        ("songs 257", mutate(base, lambda b: struct.pack_into(">H", b, 0x0E, 257))),
        ("start > songs", mutate(base, lambda b: struct.pack_into(">H", b, 0x10, 2))),
        ("MUS bit", mutate(base, lambda b: struct.pack_into(">H", b, 0x76, struct.unpack_from(">H", b, 0x76)[0] | 1))),
        ("no data", base[:0x7C]),
        ("data offset 0x7D", mutate(base, lambda b: struct.pack_into(">H", b, 6, 0x7D))),
    ]
    for name, data in bad:
        with tempfile.NamedTemporaryFile(suffix=".sid", delete=False) as f:
            p = f.name
            f.write(data)
        rc, d = info(p)
        os.unlink(p)
        check("info: rejects " + name, rc != 0, str(d))

    # ---- 音 ----
    with tempfile.TemporaryDirectory() as td:
        wav = os.path.join(td, "tone.wav")
        r = subprocess.run([HOST, TONE, wav, "1", "2", "44100", "16", "1", "1"], capture_output=True, text=True)
        check("wav: host exit", r.returncode == 0, r.stderr)
        with wave.open(wav, "rb") as w:
            nch, rate, sw, nf = w.getnchannels(), w.getframerate(), w.getsampwidth(), w.getnframes()
            raw = w.readframes(nf)
        check("wav: header", nch == 2 and rate == 44100 and sw == 2 and nf == 2 * 44100,
              f"ch={nch} rate={rate} sw={sw} frames={nf}")
        s = struct.unpack("<%dh" % (len(raw) // 2), raw)
        left = s[0::2]
        mid = left[rate // 2: rate * 3 // 2]
        rms = (sum(x * x for x in mid) / len(mid)) ** 0.5
        check("wav: not silent", rms > 500, f"rms={rms:.0f}")
        z = sum(1 for i in range(1, len(mid)) if (mid[i - 1] < 0) != (mid[i] < 0))
        hz = z / 2.0 / (len(mid) / rate)
        check("wav: 240.6 Hz triangle", abs(hz - 240.6) < 12.0, f"hz={hz:.1f}")

        wav24 = os.path.join(td, "tone24.wav")
        r = subprocess.run([HOST, TONE, wav24, "1", "1", "96000", "24", "1", "1"], capture_output=True, text=True)
        check("wav24: host exit", r.returncode == 0, r.stderr)
        with wave.open(wav24, "rb") as w:
            check("wav24: header", w.getnchannels() == 2 and w.getframerate() == 96000
                  and w.getsampwidth() == 3 and w.getnframes() == 96000,
                  f"ch={w.getnchannels()} rate={w.getframerate()} sw={w.getsampwidth()} frames={w.getnframes()}")

    # ---- 2SID / 3SID / RSID ----
    rc, d = info(TONE2)
    check("2sid: info", rc == 0 and d.get("sids") == "2" and d.get("sid2") == "54304"
          and d.get("version") == "3", str(d))
    rc, d = info(TONE3)
    check("3sid: info", rc == 0 and d.get("sids") == "3" and d.get("sid3") == "54336"
          and d.get("version") == "4", str(d))
    rc, d = info(RSID)
    check("rsid: info", rc == 0 and d.get("rsid") == "1" and d.get("play") == "0", str(d))

    base2 = open(TONE2, "rb").read()
    bad2 = [
        ("SID2 odd address", mutate(base2, lambda b: b.__setitem__(0x7A, 0x43))),
        ("SID2 outside", mutate(base2, lambda b: b.__setitem__(0x7A, 0x20))),
        ("SID3 without SID2", mutate(base2, lambda b: (struct.pack_into(">H", b, 4, 4),
                                                       b.__setitem__(0x7A, 0), b.__setitem__(0x7B, 0x44)))),
        ("SID2 and SID3 overlap",
         mutate(base2, lambda b: (b.__setitem__(4, 0), b.__setitem__(5, 4), b.__setitem__(0x7B, 0x43)))),
    ]
    for name, data in bad2:
        with tempfile.NamedTemporaryFile(suffix=".sid", delete=False) as f:
            p = f.name
            f.write(data)
        rc, d = info(p)
        os.unlink(p)
        check("2sid: rejects " + name, rc != 0, str(d))

    with tempfile.TemporaryDirectory() as td:
        wav = os.path.join(td, "tone2.wav")
        r = subprocess.run([HOST, TONE2, wav, "1", "2", "44100", "16", "1", "1"], capture_output=True, text=True)
        check("2sid: host exit", r.returncode == 0, r.stderr)
        with wave.open(wav, "rb") as w:
            raw = w.readframes(w.getnframes())
        v = struct.unpack("<%dh" % (len(raw) // 2), raw)
        left, right = v[0::2], v[1::2]
        mid = slice(44100 // 2, 44100 * 3 // 2)
        l1 = goertzel(left[mid], 44100, 240.6)
        r2 = goertzel(right[mid], 44100, 481.2)
        cross = goertzel(left[mid], 44100, 481.2)
        check("2sid: left 240.6 Hz", l1 > 300 and cross < l1 / 10, f"L={l1:.0f} cross={cross:.0f}")
        check("2sid: right 481.2 Hz", r2 > 300, f"R={r2:.0f}")

        wav = os.path.join(td, "tone3.wav")
        r = subprocess.run([HOST, TONE3, wav, "1", "2", "44100", "16", "1", "1"], capture_output=True, text=True)
        check("3sid: host exit", r.returncode == 0, r.stderr)
        with wave.open(wav, "rb") as w:
            raw = w.readframes(w.getnframes())
        v = struct.unpack("<%dh" % (len(raw) // 2), raw)
        left, right = v[0::2], v[1::2]
        mid = slice(44100 // 2, 44100 * 3 // 2)
        check("3sid: left 240.6 Hz", goertzel(left[mid], 44100, 240.6) > 300)
        check("3sid: right 481.2 Hz", goertzel(right[mid], 44100, 481.2) > 300)
        check("3sid: centre 721.5 Hz on both",
              goertzel(left[mid], 44100, 721.5) > 150 and goertzel(right[mid], 44100, 721.5) > 150)

        # RSID: CIA1 のタイマー A の IRQ が 1 秒に約 240 回、VIC のラスタは約 50 回
        r = subprocess.run([HOST, "-peek", RSID, "C200", "1"], capture_output=True, text=True)
        check("rsid: CIA timer IRQ count", r.returncode == 0 and 220 <= int(r.stdout.split("=")[1].split()[0]) <= 260,
              r.stdout.strip() + r.stderr)
        r = subprocess.run([HOST, "-peek", RSIDVIC, "C201", "1"], capture_output=True, text=True)
        check("rsid: VIC raster IRQ count", r.returncode == 0 and 45 <= int(r.stdout.split("=")[1].split()[0]) <= 55,
              r.stdout.strip() + r.stderr)

    # ---- 音の質（2026-11-22 の作り直し）: エンベロープの時間・$D418 のデジタルの標本・同期の相手 ----
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import make_test_sid as mts
    def render(blob, seconds, model=1):
        with tempfile.NamedTemporaryFile(suffix=".sid", delete=False) as t:
            t.write(blob); sp = t.name
        wp = sp + ".wav"
        r = subprocess.run([HOST, sp, wp, "1", str(seconds), "44100", "16", str(model), "1"], capture_output=True, text=True)
        x = []
        if r.returncode == 0:
            with wave.open(wp) as w:
                raw = w.readframes(w.getnframes())
            x = [struct.unpack_from("<h", raw, i)[0] for i in range(0, len(raw), 4)]
            os.unlink(wp)
        os.unlink(sp)
        return x

    x = render(mts.build_adsr(), 2)
    win = 88                                                # 2ms
    env = [max(abs(v) for v in x[i:i + win]) for i in range(0, len(x) - win, win)]
    # 頭の 30ms は飛ばす（全体の音量を 0 -> 15 にした段差。6581 は音量で直流が動くので、実機と同じく一度ポツッと出る）
    peak_i = max(range(15, len(env)), key=lambda i: env[i]) if len(env) > 15 else 0
    peak_ms = peak_i * 2
    check("adsr: attack 8 peaks near 100 ms", 75 <= peak_ms <= 130, f"peak at {peak_ms} ms")
    below = next((i for i in range(peak_i, len(env)) if env[i] < env[peak_i] * 0.1), None)
    dec_ms = (below - peak_i) * 2 if below is not None else -1
    check("adsr: decay 8 falls to 10% in 100-200 ms (exponential, 3x attack)", 100 <= dec_ms <= 200, f"{dec_ms} ms")

    def rms(v):
        return (sum(a * a for a in v) / len(v)) ** 0.5 if v else 0.0
    d6 = rms(render(mts.build_digi(), 2, 1)[44100:])
    d8 = rms(render(mts.build_digi(), 2, 2)[44100:])
    check("digi: 6581 plays $D418 samples", d6 > 1500, f"rms={d6:.0f}")
    check("digi: 8580 is much quieter", d8 < d6 / 8, f"6581={d6:.0f} 8580={d8:.0f}")

    x = render(mts.build_sync(), 2)
    mid = x[22050:66150]
    g240 = goertzel(mid, 44100, 240.6)
    check("sync: voice 1 follows voice 3 (240.6 Hz)", g240 > 300, f"g240={g240:.0f}")

    # ---- フィルター曲線（6581 S 字 vs 8580 直線）・ノイズ閉じ込め・ADSR 巻き戻り・BASIC SYS RSID (2026-11-27) ----
    f6_lo = rms(render(mts.build_filter(256), 1, 1)[11025:33075])
    f8_lo = rms(render(mts.build_filter(256), 1, 2)[11025:33075])
    f6_hi = rms(render(mts.build_filter(1536), 1, 1)[11025:33075])
    check("filter: 6581 fc=256 attenuates 2kHz more than 8580", f6_lo < f8_lo * 0.5, f"6581={f6_lo:.0f} 8580={f8_lo:.0f}")
    check("filter: 6581 fc=1536 passes 2kHz", f6_hi > f6_lo * 2.5, f"hi={f6_hi:.0f} lo={f6_lo:.0f}")

    nl = render(mts.build_noise_lock(), 2)
    nl_locked = rms(nl[8820:22050])       # 0.2s..0.5s: locked up to 0
    nl_recov = rms(nl[35280:66150])       # 0.8s..1.5s: recovered after test bit
    check("noise: combined noise+saw locks LFSR silent", nl_locked < 120, f"locked={nl_locked:.0f}")
    check("noise: test bit recovers LFSR noise", nl_recov > 1000, f"recov={nl_recov:.0f}")

    ad = render(mts.build_adsr_delay(), 1)
    # 11 回目の play (t=200ms, DC 収束後) で gate ON (A=0) → env_cnt (~9000) が 32768 まで巻き戻るため ~24ms 遅れて立ち上がる
    ad_early = max(abs(v) for v in ad[int(0.201 * 44100):int(0.210 * 44100)])
    ad_late = max(abs(v) for v in ad[int(0.240 * 44100):int(0.260 * 44100)])
    check("adsr delay bug: delayed start after long release", ad_early < 100 and ad_late > 3000, f"early={ad_early} late={ad_late}")

    with tempfile.NamedTemporaryFile(suffix=".sid", delete=False) as tf:
        tf.write(mts.build_rsid_basic()); rbasic = tf.name
    r = subprocess.run([HOST, "-peek", rbasic, "C202", "1"], capture_output=True, text=True)
    os.unlink(rbasic)
    check("rsid: BASIC SYS init + $EA81 IRQ exit",
          r.returncode == 0 and 220 <= int(r.stdout.split("=")[1].split()[0]) <= 260,
          r.stdout.strip() + r.stderr)

    # ---- 曲の長さの表（Songlengths.md5、P8。2026-11-22）----
    import hashlib, random
    md5 = hashlib.md5(base).hexdigest()
    rnd = random.Random(7)
    lines = ["[Database]"]
    for i in range(400):                                    # 作業場 300 バイトをまたぐよう、ほかの行をたくさん置く
        lines.append("; /MUSICIANS/X/x%d.sid" % i)
        lines.append("%032x=%d:%02d" % (rnd.getrandbits(128), rnd.randrange(9), rnd.randrange(60)))
    lines.insert(500, "; /TEST/tone.sid")
    lines.insert(501, md5 + "=3:10 0:12.5 1:02.345(G) 0:07")
    with tempfile.NamedTemporaryFile("w", suffix=".md5", delete=False) as t:
        t.write("\r\n".join(lines) + "\r\n"); tab = t.name
    want = {1: 190000, 2: 12500, 3: 62345, 4: 7000, 5: 0}
    for song, ms in want.items():
        r = subprocess.run([HOST, "-songlen", tab, TONE, str(song)], capture_output=True, text=True)
        got = r.stdout.split()
        check("songlen: song %d = %d ms" % (song, ms), r.returncode == 0 and got[0] == md5 and int(got[1]) == ms, r.stdout + r.stderr)
    for size in (0, 1, 55, 56, 63, 64, 65, 119, 120, 1000):     # MD5 の詰め物の境目
        data = bytes(rnd.randrange(256) for _ in range(size))
        with tempfile.NamedTemporaryFile(suffix=".sid", delete=False) as t:
            t.write(data); dp = t.name
        r = subprocess.run([HOST, "-songlen", tab, dp, "1"], capture_output=True, text=True)
        check("md5: %d bytes" % size, r.stdout.split()[0] == hashlib.md5(data).hexdigest(), r.stdout)
        os.unlink(dp)
    os.unlink(tab)

    # ---- まとめ ----
    print(f"\n{ok_n} OK, {ng_n} NG")
    return 0 if ng_n == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
