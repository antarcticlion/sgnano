#!/usr/bin/env python3
"""lizard の結果を Markdown にする（循環的複雑度と関数の長さ）。

  python3 scripts/lizard_report.py [src] [-o build/reports/lizard.md]
"""
import subprocess, sys, os, argparse, csv, io

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('srcdir', nargs='?', default='src')
    ap.add_argument('-o', '--out', default=None)
    ap.add_argument('--ccn', type=int, default=15, help='この複雑度を超えたら目立たせる')
    ap.add_argument('--top', type=int, default=30)
    a = ap.parse_args()

    # 組み立てた物（src/basic/build/ の bison・flex の出力など。2026-11-01）は数えない
    r = subprocess.run(['lizard', '--csv', '-l', 'c', '-x', '*/build/*', '-x', '*/build_*/*', a.srcdir],
                       capture_output=True, text=True)
    rows = []
    for c in csv.reader(io.StringIO(r.stdout)):
        # NLOC, CCN, token, param, length, location, file, name, args, row, col
        if len(c) < 8:
            continue
        try:
            nloc, ccn, _tok, _prm, length = int(c[0]), int(c[1]), c[2], c[3], int(c[4])
        except ValueError:
            continue
        rows.append((ccn, nloc, length, c[7], os.path.basename(c[6])))
    rows.sort(reverse=True)

    over = [x for x in rows if x[0] > a.ccn]
    L = ['# 複雑度と関数の長さ（lizard）', '',
         f'対象 `{a.srcdir}`、関数 {len(rows)} 個。CCN = 循環的複雑度（分岐の数 + 1）。', '',
         f'- CCN が {a.ccn} を超える関数: **{len(over)} 個**',
         f'- 最大 CCN: **{rows[0][0] if rows else 0}**',
         f'- 最長の関数: **{max((x[2] for x in rows), default=0)} 行**', '',
         f'## CCN の上位 {a.top} 件', '',
         '| 関数 | CCN | 実行行数 | 行数 | ファイル |', '|---|---:|---:|---:|---|']
    for ccn, nloc, length, name, f in rows[:a.top]:
        mark = ' ⚠' if ccn > a.ccn else ''
        L.append(f'| `{name}`{mark} | {ccn} | {nloc} | {length} | {f} |')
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
