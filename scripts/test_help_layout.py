#!/usr/bin/env python3
# F1 ヘルプの頁が入りきるかを、filer.c の表から数える（2026-11-19）。
# 描く側（draw_help）は 25 行のうち、見出しの下の 22 項目までしか出さない。キーの欄は 20 桁、
# 説明の欄は 55 桁で切る。ここを越えたものは画面から消えるので、頁分けか文言の短縮が要る。
import os, re, sys, unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '..', 'src', 'filer', 'filer.c')
MAX_LINES = 22       # HELP_ROWS 25 - 見出し 1 - 下の案内 1 - 余白 1
KEY_COLS = 20        # dx - kx - 1 = 24 - 3 - 1
DESC_COLS = 55       # x + TEXT_COLS - 1 - dx = 0 + 80 - 1 - 24

def cells(s):
    return sum(2 if unicodedata.east_asian_width(c) in 'WF' else 1 for c in s)

def unquote(s):
    return '' if s == 'NULL' else s[1:-1]

def main():
    src = open(SRC, encoding='utf-8').read()
    pages = re.findall(r'static const help_line_t (help_p\d+)\[\] = \{(.*?)\n\};', src, re.S)
    if not pages:
        print('NG no help pages in filer.c'); return 1
    fails = 0
    for name, body in pages:
        rows = re.findall(r'^\s*\{', body, re.M)
        if len(rows) > MAX_LINES:
            print(f'NG {name}: {len(rows)} lines (the screen shows {MAX_LINES})'); fails += 1
        for m in re.finditer(r'\{\s*("(?:[^"\\]|\\.)*"|NULL)\s*,\s*("(?:[^"\\]|\\.)*"|NULL)\s*\}', body):
            k = unquote(m.group(1)); d = unquote(m.group(2))
            if k and cells(k) > KEY_COLS:
                print(f'NG {name}: key {cells(k)} > {KEY_COLS} cells: {k}'); fails += 1
            if d and cells(d) > DESC_COLS:
                print(f'NG {name}: description {cells(d)} > {DESC_COLS} cells: {d}'); fails += 1
    if fails:
        print(f'{fails} item(s) would be cut off'); return 1
    print(f'help layout ok ({len(pages)} pages)')
    return 0

if __name__ == '__main__':
    sys.exit(main())
