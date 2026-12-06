"""pt8211.pio を1サイクル単位でシミュレートし、DACが受け取る値を復号して検証する。

使い方: python3 scripts/sim_pt8211.py

モデルA: WSの遷移時点で、それ以前の直近16ビット(BCK立ち上がりで取り込んだもの)を確定値とする。
         PT8211 のような単純なシフトレジスタ型DACの挙動。**実機はこちら**。
モデルB: WS遷移後から16ビット数える（標準I2Sレシーバ寄りの挙動。参考）。

2026-09-23 の結果: モデルAに対して pt8211_lsj は誤差0（完全一致）、
pt8211(標準I2S形式) は1ビットずれて大きな誤差が出る（第2高調波が基本波を上回る）。
このため既定フォーマットを LSJ にしている（audio.h の PT8211_FORMAT_DEFAULT）。
"""
import re, math, sys

import os
SRC = open(os.path.join(os.path.dirname(__file__), '..', 'src', 'audio', 'pt8211.pio')).read()

def parse(name):
    start = SRC.index('.program %s\n' % name)
    end = SRC.index('.wrap\n', start) + len('.wrap\n')
    prog, labels = [], {}
    for ln in SRC[start:end].splitlines():
        ln = ln.split(';')[0].strip()
        if not ln or ln.startswith('.'):
            continue
        if ln.endswith(':'):
            labels[ln[:-1]] = len(prog)
            continue
        m = re.match(r'(\w+)\s+(.*?)\s+side\s+(0b[01]+|\d+)$', ln)
        op, args, side = m.group(1), m.group(2), m.group(3)
        side = int(side, 2) if side.startswith('0b') else int(side)
        prog.append((op, args, side))
    return prog, labels

def run(name, words, cycles):
    """PIOを cycles サイクル実行し、(BCK, WS, DIN) の系列を返す。"""
    prog, labels = parse(name)
    x = 14
    pc = 0
    osr = 0
    osr_count = 32          # 32=空(autopullが必要)
    widx = 0
    din_pin = 0          # DINピンは out 以外の命令では値を保持する
    trace = []
    for _ in range(cycles):
        op, args, side = prog[pc]
        bck, ws = side & 1, (side >> 1) & 1
        npc = pc + 1
        if op == 'out':
            if osr_count >= 32:                      # autopull
                osr = words[widx % len(words)]
                widx += 1
                osr_count = 0
            din_pin = (osr >> 31) & 1                # 左シフト = MSB先頭
            osr = (osr << 1) & 0xffffffff
            osr_count += 1
        elif op == 'jmp':
            reg, lbl = [a.strip() for a in args.split(',')]
            taken = x != 0
            x = (x - 1) & 0xffffffff
            if taken:
                npc = labels[lbl]
        elif op == 'set':
            reg, val = [a.strip() for a in args.split(',')]
            x = int(val)
        trace.append((bck, ws, din_pin))
        pc = npc if npc < len(prog) else 0      # .wrap で .wrap_target(先頭)へ戻る
    return trace

def decode(trace, model):
    """BCK立ち上がりでDINを取り込み、WS遷移で値を確定する。"""
    sr = 0          # 16bitシフトレジスタ
    out = []        # (ws_of_latched_channel, value)
    prev_bck, prev_ws = 0, None
    pending = None  # モデルB用: WS遷移後、何ビット数えたか
    for bck, ws, din in trace:
        if prev_ws is not None and ws != prev_ws:
            if model == 'A':
                # WS遷移時点で、直近16ビットを、いま終わったチャンネルの値として確定
                out.append((prev_ws, sr & 0xffff))
            else:
                pending = {'ws': prev_ws ^ 1, 'bits': 0, 'val': 0}
        if bck and not prev_bck:
            sr = ((sr << 1) | din) & 0xffff
            if model == 'B' and pending is not None:
                pending['val'] = ((pending['val'] << 1) | din) & 0xffff
                pending['bits'] += 1
                if pending['bits'] == 16:
                    out.append((pending['ws'], pending['val']))
                    pending = None
        prev_bck, prev_ws = bck, ws
    return out

def s16(u):
    return u - 65536 if u >= 32768 else u

SINE = [int(round(math.sin(2 * math.pi * i / 32) * 30000)) for i in range(32)]
WORDS = [((s & 0xffff) << 16) | (s & 0xffff) for s in SINE]

for prog in ('pt8211', 'pt8211_lsj'):
    trace = run(prog, WORDS, 64 * 40)      # 40フレーム
    for model in ('A', 'B'):
        dec = decode(trace, model)
        # 最初の数フレームは立ち上がり分を捨てる
        vals = [s16(v) for ws, v in dec[4:4 + 16]]
        # 期待値（左右同じ値なので、SINEを2回ずつ並べたもの）と比較
        best, bestoff = None, None
        for off in range(32):
            exp = [SINE[(off + k // 2) % 32] for k in range(16)]
            err = sum(abs(a - b) for a, b in zip(vals, exp))
            if best is None or err < best:
                best, bestoff = err, off
        print('%-12s model %s: 誤差合計=%-9d (位相offset=%2d)  復号値[0:6]=%s' %
              (prog, model, best, bestoff, vals[:6]))
        if best != 0:
            exp = [SINE[(bestoff + k // 2) % 32] for k in range(16)]
            print('%16s 期待値[0:6]=%s' % ('', exp[:6]))
    print()
