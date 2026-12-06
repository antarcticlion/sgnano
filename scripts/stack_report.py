#!/usr/bin/env python3
"""GCC の -fstack-usage が出す .su を集めて、関数ごとのスタック使用量を表にする。

  python3 scripts/stack_report.py [build] [-o build/reports/stack.md]

【なぜ見るか】core1 のスタックは SCRATCH_X の 2KB しかなく、描画経路がそこで動く。
core0 も 4KB（SCRATCH_Y）。深い関数が1つ紛れ込むと、静かに壊れる。
"""
import os, sys, argparse
from collections import defaultdict

CORE0_STACK = 4096      # SCRATCH_Y（USB ホストが深いので 2KB から広げてある）
CORE1_STACK = 2048      # SCRATCH_X（描画専用で浅い）

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('builddir', nargs='?', default='build')
    ap.add_argument('-o', '--out', default=None)
    ap.add_argument('--top', type=int, default=30)
    a = ap.parse_args()

    rows, per_file = [], defaultdict(int)
    for root, _dirs, files in os.walk(a.builddir):
        for f in files:
            if not f.endswith('.su'):
                continue
            for line in open(os.path.join(root, f), encoding='utf-8', errors='replace'):
                # 書式: ファイル:行:列:関数名<TAB>バイト数<TAB>種別
                parts = line.rstrip('\n').split('\t')
                if len(parts) < 3:
                    continue
                where, size, kind = parts[0], parts[1], parts[2]
                try:
                    size = int(size)
                except ValueError:
                    continue
                name = where.rsplit(':', 1)[-1]
                src  = where.split(':')[0]
                if '/pico-sdk/' in src or '/tinyusb/' in src:
                    continue                      # 自前のコードだけ見る
                rows.append((size, name, os.path.basename(src), kind))
                per_file[os.path.basename(src)] = max(per_file[os.path.basename(src)], size)

    rows.sort(reverse=True)
    L = ['# スタック使用量（1関数あたり）', '',
         f'`-fstack-usage` の出力より。core0 = {CORE0_STACK} B（SCRATCH_Y）、'
         f'core1 = {CORE1_STACK} B（SCRATCH_X）。',
         '',
         '**これは1関数ぶんの値で、呼び出しの深さは含まない。**'
         '合計を知るには呼び出し木をたどる必要がある（puncover 等）。',
         '']
    if not rows:
        L += ['`.su` が見つからなかった。`-DSGNANO_STACK_USAGE=ON` でビルドすること。', '']
    else:
        worst = rows[0][0]
        L += [f'- 最大の1関数: **{worst} B**（{rows[0][1]}）',
              f'- core1 のスタック {CORE1_STACK} B に対して {worst * 100 // CORE1_STACK}%', '',
              f'## 上位 {a.top} 件', '',
              '| 関数 | バイト | ファイル | 種別 |', '|---|---:|---|---|']
        for size, name, src, kind in rows[:a.top]:
            L.append(f'| `{name}` | {size} | {src} | {kind} |')
        L += ['', '## ファイル別の最大値', '', '| ファイル | 最大 |', '|---|---:|']
        for src, size in sorted(per_file.items(), key=lambda kv: -kv[1]):
            L.append(f'| {src} | {size} |')
        L.append('')

    text = '\n'.join(L) + '\n'
    if a.out:
        os.makedirs(os.path.dirname(a.out) or '.', exist_ok=True)
        open(a.out, 'w', encoding='utf-8').write(text)
        print(f'wrote {a.out}')
    else:
        sys.stdout.write(text)

if __name__ == '__main__':
    main()
