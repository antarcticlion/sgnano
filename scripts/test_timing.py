#!/usr/bin/env python3
"""`src/video/timing.c` をホストでコンパイルして、表の全行を検査する。

  python3 scripts/test_timing.py

**実機に載せる前にここで弾く**のがねらい（プロジェクトの決まり）。
検査の論理は書き写さず、**実機とまったく同じ `vga_timing_validate()` を呼ぶ**ので、
片方だけ直して食い違う、ということが起きない。
"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

MAIN = r'''
#include <stdio.h>
#include "video/timing.h"

int main(void) {
    unsigned bad = 0, n = vga_timing_count();
    printf("表の行数: %u\n", n);
    for (unsigned i = 0; i < n; i++) {
        const vga_timing_t *t = vga_timing_get(i);
        const char *e = vga_timing_validate(t);
        printf("  %-22s H %4u/%-4u V %3u/%-4u ring %u/%u  app %u..%u  %s%s\n",
               t->name, vga_timing_h_active(t), vga_timing_h_total(t),
               vga_timing_v_active(t), vga_timing_v_total(t),
               t->ring_lines, t->ring_lead,
               t->app_done_line, t->app_deadline_line,
               e ? "NG: " : "OK", e ? e : "");
        if (e) bad++;
        /* 導出値の辻褄。ここが合わないと表の書き間違い */
        if (vga_timing_h_active(t) !=
            t->h_margin_left + t->src_w * t->h_repeat + t->h_margin_right) {
            printf("    ** h_active の導出が合わない\n"); bad++;
        }
        if (vga_timing_first_start_line(t) <= vga_timing_v_active(t)) {
            printf("    ** 次フレームの着手が表示期間に食い込む\n"); bad++;
        }
    }
    printf(bad ? "\n%u 件の問題\n" : "\nすべて OK\n", bad);
    return bad ? 1 : 0;
}
'''

def main():
    with tempfile.TemporaryDirectory() as td:
        main_c = os.path.join(td, 'main.c')
        open(main_c, 'w').write(MAIN)
        exe = os.path.join(td, 'test')
        cmd = ['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
               '-DSGNANO_HOST_TEST=1',
               '-I', os.path.join(ROOT, 'src'),
               '-I', os.path.join(HERE, 'host_lowres'),
               main_c, os.path.join(ROOT, 'src', 'video', 'timing.c'),
               os.path.join(ROOT, 'src', 'video', 'vga_pio_gen.c'),
               '-o', exe, '-lm']
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print('コンパイルに失敗:', file=sys.stderr)
            print(r.stderr[:4000], file=sys.stderr)
            return 2
        r = subprocess.run([exe], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr)
        return r.returncode

if __name__ == '__main__':
    sys.exit(main())
