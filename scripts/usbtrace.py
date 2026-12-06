#!/usr/bin/env python3
"""USB の出来事の記録（src/input/usbfix.c の usbtrace、2026-10-24）を SWD で止めずに読んで並べる。
   使い方: python3 scripts/usbtrace.py [elf] [--now | --enum | --stale]（--enum は列挙を打ち切ったとき、--stale は割り込みの枠の残りを初めて下ろしたときの写し）   （既定は前の起動の分 usbtrace_prev、--now はいまの起動の分）
   種類: 1 SETUP を預けた / 2 SETUP を出した / 3 預けた SETUP を出した / 0x10 転送を頼まれた / 0x11 裏読みの間なので断った /
         0x12 裏で始めた（extra 1 = 書き込み）/ 0x13 その場で読んだ / 0x14 従来の経路へ / 0x15 従来の経路が断った /
         0x20 完了（extra = 結果: 0 成功 1 失敗 2 STALL 3 時間切れ）/ 0x21 機器が外れた / 0x22 ほかの出来事 / 0x30 制御転送を打ち切った / 0x16 EP0 の前に epx の残りを下ろした / 0x17 割り込みの枠の残りを下ろした
   印: b = 裏読みの最中、c = 制御転送の最中、p = SETUP を預かっている、s = 状態の段を出した、1 = core1、i = 割り込みの中"""
import os, re, struct, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
exec(open(os.path.join(ROOT, "scripts", "mbprof.py")).read().split("def main")[0])
a = [x for x in sys.argv[1:] if not x.startswith("--")]
elf = a[0] if a else os.path.join(ROOT, "build", "sgnano.elf")
name = "usbtrace_keep" if "--now" in sys.argv else "usbtrace_enum" if "--enum" in sys.argv else "usbtrace_prev"  # --stale は 2026-12-04 に外した
nm = subprocess.run(["arm-none-eabi-nm", elf], capture_output=True, text=True).stdout
addr = next(int(l.split()[0], 16) for l in nm.splitlines() if l.split()[-1] == name)
N = 64
d = read(addr, 8 + 12 * N)
magic, n = struct.unpack_from("<II", d, 0)
if magic != 0x55545243: sys.exit("no record (magic %08x)" % magic)
K = {1: "SETUP-defer", 2: "SETUP", 3: "SETUP-flush", 0x10: "xfer", 0x11: "xfer-refused(bg)", 0x12: "xfer-bg", 0x13: "xfer-fg",
     0x14: "xfer-real", 0x15: "xfer-real-FAIL", 0x20: "done", 0x21: "remove", 0x22: "event", 0x30: "ctrl-abort", 0x16: "epx-stale-cleared", 0x17: "slot-stale-cleared", 0x40: "ENUM-ABORT", 0x18: "ep0-empty->retry", 0x19: "ep0-retry-sent"}
ents = []
for i in range(min(n, N)):
    k = (n - min(n, N) + i) % N
    us, kind, ad, ep, fl, ln, ex = struct.unpack_from("<IBBBBHH", d, 8 + 12 * k)
    ents.append((us, kind, ad, ep, fl, ln, ex))
t0 = ents[0][0] if ents else 0
for us, kind, ad, ep, fl, ln, ex in ents:
    f = "".join(c for b, c in ((1, "b"), (2, "c"), (4, "p"), (8, "s"), (0x10, "1"), (0x20, "i")) if fl & b)
    extra = ("req=%04x" % ex) if kind in (1, 2) else ("res=%d" % ex) if kind == 0x20 else ("%d" % ex if ex else "")
    print("%10.3f ms  %-17s addr=%-2d ep=%02x len=%-5d %-9s [%s]" % (((us - t0) & 0xFFFFFFFF) / 1000.0, K.get(kind, hex(kind)), ad, ep, ln, extra, f))
print("(%d events in all)" % n)
