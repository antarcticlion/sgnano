#!/usr/bin/env python3
"""VGM の合成のオーバーレイ（.music_ovl、2026-11-13）へ外から入る所を洗い出す。
オーバーレイはふだん SRAM に居ない（番地の範囲はアリーナに貸している）ので、外から呼べるのは音楽の口（music.c）が
取り戻して写したあと = 曲を鳴らす・書き出す間だけ。外の関数からの bl / b.w と、外のデータ・文字の表にある番地（関数ポインタ・
表）を並べ、許した呼び手（ALLOW）以外があれば失敗する。
  python3 scripts/check_music_ovl.py [build/sgnano.elf]"""
import bisect, re, subprocess, sys
ELF = sys.argv[1] if len(sys.argv) > 1 else "build/sgnano.elf"
# オーバーレイを写したあとにだけ走る、外の関数（冷たい半分 = フラッシュに残した vgm / ymfm の関数と music.c）
# （music.c は task_main = 音楽のタスクだけ。music_cfg_* は起動時に走るので許さない）
ALLOW_RE = re.compile(r"^(vgm_|_ZN4ymfm|_ZNK4ymfm|task_main$|open_in_task$|music_pcm_open$|music_pcm_read$|music_pcm_render$|pcm_close_locked$|data_block_paged$|parse_gd3$|render_paged$|copy_block$|in_sample(\.part\.[0-9]+)?$|fill_input$|c352_render_slow$|c352_voice_block(\.constprop\.[0-9]+)?$|mp3_open$|mp3_open_stream$|mp3_decode_wrap$|fill_mp3$|sgn_codec_open_memory$|sgn_codec_open_read$)")   # music_pcm_*: オーバーレイを取り戻してから呼ぶ（2026-11-15）。data_block_paged など: 書き出しで曲を開いている間だけ（2026-11-16）。c352_*/in_sample/mp3_*: オーバーレイ取得中のみ（2026-11-24/27）
def run(*a): return subprocess.run(a, capture_output=True, text=True).stdout
syms = {}
for l in run("arm-none-eabi-nm", ELF).splitlines():
    p = l.split()
    if len(p) == 3 and p[2] in ("__music_ovl_start__", "__music_ovl_end__"): syms[p[2]] = int(p[0], 16)
lo, hi = syms["__music_ovl_start__"], syms["__music_ovl_end__"]   # 本体オーバーレイ（OPL は sgmod 動的ロードへ移行）
funcs = []
for l in run("arm-none-eabi-nm", "-S", "--defined-only", ELF).splitlines():
    p = l.split()
    if len(p) == 4 and p[2] in "tTwW": funcs.append((int(p[0], 16), int(p[1], 16), p[3]))
funcs.sort(); starts = [f[0] for f in funcs]
def owner(a):
    i = bisect.bisect_right(starts, a) - 1
    return funcs[i][2] if i >= 0 and funcs[i][0] <= a < funcs[i][0] + max(funcs[i][1], 2) else "?"
inside = lambda a: lo <= (a & ~1) < hi
bad, seen = [], {}
# 長い分岐の中継（__X_veneer）: 中継の行き先を調べ、中継への呼び出しを行き先への呼び出しとみなす
veneer = {}
dis = run("arm-none-eabi-objdump", "-d", "--no-show-raw-insn", ELF).splitlines()
cur = None
for l in dis:
    m = re.match(r"^([0-9a-f]+) <(.+)>:$", l)
    if m: cur = (int(m.group(1), 16), m.group(2)); continue
    if cur and cur[1].endswith("_veneer"):
        m = re.search(r"(?:\.word|; \()\s*0x([0-9a-f]+)", l)
        if m and cur[0] not in veneer: veneer[cur[0]] = int(m.group(1), 16)
for l in dis:
    m = re.match(r"^([0-9a-f]+) <(.+)>:$", l)
    if m: cur = (int(m.group(1), 16), m.group(2)); continue
    m = re.match(r"^\s*([0-9a-f]+):\s+(bl|b\.w|blx|b)\s+([0-9a-f]+)\s", l)
    if not (m and cur) or inside(int(m.group(1), 16)) or cur[1].endswith("_veneer"): continue
    t = int(m.group(3), 16)
    t = veneer.get(t, t)
    if inside(t): seen.setdefault(cur[1], set()).add(owner(t))
# データ（変数・定数の表）に置かれた、オーバーレイの関数の番地（関数ポインタ）。コードの中の定数は見ない（誤って当たるので）
import struct
objs = []
for l in run("arm-none-eabi-nm", "-S", "--defined-only", ELF).splitlines():
    p = l.split()
    if len(p) == 4 and p[2] in "dDrRvV" and int(p[1], 16) >= 4:
        a = int(p[0], 16)
        if not inside(a): objs.append((a, int(p[1], 16), p[3]))
secs = []
for l in run("arm-none-eabi-objdump", "-h", ELF).splitlines():
    p = l.split()
    if len(p) >= 7 and p[1].startswith(".") and p[1] in (".rodata", ".data", ".text"):
        secs.append((p[1], int(p[2], 16), int(p[3], 16)))
blobs = {n: (v, subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "-j", n, ELF, "/dev/stdout"], capture_output=True).stdout) for n, sz, v in secs}
for a, n, name in objs:
    for sec, (v, data) in blobs.items():
        if v <= a and a + n <= v + len(data):
            for off in range(a - v, a - v + n - 3, 4):
                w = struct.unpack_from("<I", data, off)[0]
                if inside(w) and (w & 1): seen.setdefault(name + " (table)", set()).add(owner(w & ~1))
            break
for caller, callees in sorted(seen.items()):
    ok = ALLOW_RE.match(caller.split(" ")[0]) is not None
    if not ok: bad.append(caller)
    print(("   " if ok else "NG ") + caller + " -> " + ", ".join(sorted(callees)[:4]) + (" ..." if len(callees) > 4 else ""))
print(f"music overlay 0x{lo:08x}..0x{hi:08x} ({hi - lo} B): {len(seen)} outside callers, {len(bad)} not allowed")
sys.exit(1 if bad else 0)
