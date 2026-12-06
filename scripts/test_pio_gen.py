#!/usr/bin/env python3
"""`src/video/vga_pio_gen.c` をホストでコンパイルし、出てきた命令列を
**1サイクル単位で走らせて**波形を確かめる。

  python3 scripts/test_pio_gen.py

見るのは3つ:
  1. 1ラインの長さが記述子どおりか
  2. HSYNC の Low の長さと位置が記述子どおりか
  3. IRQ フラグ4 の発報が「最初の画素の2サイクル前」か
**現行の 31kHz（`vga.pio` のアセンブル結果）と同じ数になること**も確かめる。
"""
import os, subprocess, sys, tempfile, json

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

# 現行の vga.pio をアセンブルした結果から読み取った既知の値（31kHz）
KNOWN_31K = {'total': 9612, 'sync': 1152, 'irq4': 1738}
# RGB 側は**機械語そのもの**を突き合わせる（現行と1語も違わないことを確かめる）
KNOWN_31K_RGB = [0xa022, 0xc044, 0x20c4, 0x6b10, 0x6a10, 0x0043, 0xa003]

MAIN = r'''
#include <stdio.h>
#include "video/vga_pio_gen.h"

int main(void) {
    printf("[\n");
    for (unsigned i = 0; i < vga_timing_count(); i++) {
        const vga_timing_t *t = vga_timing_get(i);
        vga_pio_hsync_t h; vga_pio_rgb_t g;
        vga_pio_build_hsync(t, 24, &h);   /* RGB 用に 8 語残す */
        vga_pio_build_rgb(t, 8, &g);
        printf("{\"name\":\"%s\",\"n\":%u,\"err\":\"%s\","
               "\"total\":%u,\"sync\":%u,\"irq4\":%u,\"instr\":[",
               t->name, h.n, h.err ? h.err : "", h.cycles_total, h.cycles_sync, h.irq4_at);
        for (unsigned k = 0; k < h.n; k++) printf("%s%u", k ? "," : "", h.instr[k]);
        printf("],\"rgb_n\":%u,\"rgb_err\":\"%s\",\"px\":%u,\"cpp\":%u,"
               "\"ppl\":%u,\"y\":%u,\"loop\":%u,\"rgb\":[",
               g.n, g.err ? g.err : "", g.pixels, g.cycles_per_px,
               g.px_per_loop, g.y_init, g.loop_at);
        for (unsigned k = 0; k < g.n; k++) printf("%s%u", k ? "," : "", g.instr[k]);
        printf("]}%s\n", i + 1 < vga_timing_count() ? "," : "");
    }
    printf("]\n");
    return 0;
}
'''

def simulate(instr):
    """PIO の SM を1サイクル単位で走らせ、(合計サイクル, side 0 の長さ, irq4 の位置) を返す。
    side-set は1ビット（HSYNC）。遅延は命令の bits11..8。"""
    pc, x, y, t = 0, 0, 0, 0
    side_hist, irq4_at, irq0_at = [], None, None
    # 1周するまで回す（pc が 0 に戻ったら終わり）
    while True:
        w = instr[pc]
        ds = (w >> 8) & 0x1F
        side, delay = (ds >> 4) & 1, ds & 0x0F
        op = w >> 13
        nxt = pc + 1
        if op == 0b000:                      # JMP
            cond, addr = (w >> 5) & 7, w & 0x1F
            if cond == 2:                    # x--
                take = x != 0
                x = (x - 1) & 0x1F if x != 0 else 0x1F
                if take: nxt = addr
            elif cond == 4:                  # y--
                take = y != 0
                y = (y - 1) & 0x1F if y != 0 else 0x1F
                if take: nxt = addr
            else:
                nxt = addr
        elif op == 0b111:                    # SET
            dst, val = (w >> 5) & 7, w & 0x1F
            if dst == 1: x = val
            elif dst == 2: y = val
        elif op == 0b110:                    # IRQ
            idx = w & 0x1F
            if idx == 0 and irq0_at is None: irq0_at = t
            if idx == 4 and irq4_at is None: irq4_at = t
        # MOV(nop) は何もしない
        n = 1 + delay
        side_hist.append((t, n, side))
        t += n
        # .wrap: 最後まで行ったら先頭へ戻る（wrap_target=0）
        pc = 0 if nxt >= len(instr) else nxt
        if pc == 0: break
        if t > 100000: raise RuntimeError('1周しない')
    low = sum(n for (_s, n, sd) in side_hist if sd == 0)
    return t, low, irq4_at, irq0_at

def rgb_cycles(instr, loop_at, px_per_loop):
    """ループ1周のサイクル数を数える（out/nop/jmp の遅延を足すだけ）"""
    n = 0
    for w in instr[loop_at:]:
        n += 1 + ((w >> 8) & 0x1F)
        if (w >> 13) == 0b000:      # jmp でループの終わり
            break
    return n


def main():
    with tempfile.TemporaryDirectory() as td:
        main_c = os.path.join(td, 'main.c'); open(main_c, 'w').write(MAIN)
        exe = os.path.join(td, 'test')
        r = subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                            '-I', os.path.join(ROOT, 'src'),
                            '-I', os.path.join(HERE, 'host_lowres'),
                            main_c, os.path.join(ROOT, 'src', 'video', 'vga_pio_gen.c'),
                            os.path.join(ROOT, 'src', 'video', 'timing.c'),
                            '-o', exe, '-lm'], capture_output=True, text=True)
        if r.returncode:
            print(r.stderr[:3000], file=sys.stderr); return 2
        rows = json.loads(subprocess.run([exe], capture_output=True, text=True).stdout)

    bad = 0
    print(f'{len(rows)} 行を検算する（PIO の命令メモリは 32 語、HSYNC に使えるのは 24 語）\n')
    for r in rows:
        if r['err']:
            print(f"  {r['name']:<22} NG: {r['err']}"); bad += 1; continue
        total, low, irq4, irq0 = simulate(r['instr'])
        ok = (total == r['total'] and low == r['sync'] and irq4 == r['irq4'] and irq0 == 0)
        print(f"  {r['name']:<22} {r['n']:2d} 語  "
              f"1ライン {total:5d}（記述子 {r['total']:5d}）  "
              f"同期 {low:4d}（{r['sync']:4d}）  "
              f"irq4 @{irq4}（{r['irq4']}）  irq0 @{irq0}  {'OK' if ok else '** 不一致 **'}")
        if not ok: bad += 1
        # --- RGB 側 ---
        if r['rgb_err']:
            print(f"      RGB NG: {r['rgb_err']}"); bad += 1
        else:
            cyc = rgb_cycles(r['rgb'], r['loop'], r['ppl'])
            ok2 = (cyc == r['cpp'] * r['ppl'])
            tot = r['px'] * r['cpp']
            print(f"      RGB {r['rgb_n']} 語  {r['px']:3d} 画素 x {r['cpp']:2d} clk = {tot:5d} clk"
                  f"（{r['ppl']}画素/周、y={r['y']}）  {'OK' if ok2 else '** 1周が ' + str(cyc) + ' clk **'}")
            if not ok2: bad += 1
            if tot > r['total']:
                print('      ** 表示が1ラインに収まらない **'); bad += 1
            if r['name'].startswith('640x480') and r['rgb'] != KNOWN_31K_RGB:
                print(f"      ** 現行 vga.pio と機械語が違う: {[hex(x) for x in r['rgb']]}"); bad += 1
            elif r['name'].startswith('640x480'):
                print('      現行 vga.pio の機械語と**1語も違わない**')
        if r['name'].startswith('640x480'):
            k = KNOWN_31K
            same = (total == k['total'] and low == k['sync'] and irq4 == k['irq4'])
            print(f"      現行 vga.pio との突き合わせ: 1ライン {k['total']} / 同期 {k['sync']} / "
                  f"irq4 @{k['irq4']}  -> {'一致' if same else '** 食い違い **'}")
            if not same: bad += 1
    print('\n' + ('すべて OK' if not bad else f'{bad} 件の問題'))
    return 1 if bad else 0

if __name__ == '__main__':
    sys.exit(main())
