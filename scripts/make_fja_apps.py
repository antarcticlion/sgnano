#!/usr/bin/env python3
"""組み込みアプリ（SGCALC・トラッカーなど、SGX_F_LOCALIZE のプログラム）の UI の日本語の表を、ファームへ組み込む形にする（2026-11-21）。

日本語の表示では、ファームは言語ファイルを読まず組み込みの表（src/filer/fja.c、ファイラーの知らせ）だけを引くので、
アプリの UI が英語のままだった。resources/locale/ja.txt の msg.phrase のうち、fja.c の phrase の表に無いものを
src/filer/fja_apps.inc（フラッシュに置く表）へ書き出す。訳を直したら ja.txt を直して、これを走らせ直す。

使い方: python3 scripts/make_fja_apps.py
"""
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
JA = os.path.join(ROOT, 'resources', 'locale', 'ja.txt')
FJA = os.path.join(ROOT, 'src', 'filer', 'fja.c')
OUT = os.path.join(ROOT, 'src', 'filer', 'fja_apps.inc')
# 表に入れるアプリのソース（訳を見直したものだけ。2026-11-21 に SGCALC とトラッカーを見直した）
APP_SOURCES = ['apps/sgcalc/src/app', 'apps/tracker']
PCT = re.compile(r'%[-+ #0-9.*]*(?:l|ll|z)?[diouxXcspfeg%]')


def c_str(s):
    # ja.txt の欄は \\ \t \n を逃がしてある（C の書き方と同じ）。" だけ逃がせば C の文字列になる
    return '"' + s.replace('"', '\\"') + '"'


def main():
    src = open(FJA, encoding='utf-8').read()
    body = src[src.index('phrase[] = {'):src.index('};', src.index('phrase[] = {'))]
    have = set(re.findall(r'\{\s*"((?:[^"\\]|\\.)*)"\s*,', body))
    lit = re.compile(r'"((?:[^"\\]|\\.)*)"')
    used = set()
    for d in APP_SOURCES:
        for fn in sorted(os.listdir(os.path.join(ROOT, d))):
            if fn.endswith('.c'):
                for line in open(os.path.join(ROOT, d, fn), encoding='utf-8'):
                    used.update(m.group(1) for m in lit.finditer(line))
    rows, seen = [], set()
    for line in open(JA, encoding='utf-8'):
        p = line.rstrip('\n').split('\t')
        if len(p) < 3 or p[0] != 'msg.phrase':
            continue
        en, ja = p[1], p[2]
        if en not in used or en in have or en in seen or en == ja:
            continue
        if PCT.findall(en) != PCT.findall(ja):
            print('skip (%% differs): %s' % en)
            continue
        seen.add(en)
        rows.append((en, ja))
    # 二分探索は実行時の文字列（逃がしを戻したもの）のバイトの順で比べるので、その順に並べる
    def raw(e):
        return re.sub(r'\\(.)', lambda m: {'n': '\n', 't': '\t'}.get(m.group(1), m.group(1)), e).encode('utf-8')
    rows.sort(key=lambda r: raw(r[0]))
    with open(OUT, 'w', encoding='utf-8') as f:
        f.write('// scripts/make_fja_apps.py が resources/locale/ja.txt から作る（手で直さない）。組み込みアプリの UI の日本語\n')
        f.write('// （fja.c の phrase に無い msg.phrase。英語の順に並べ、二分探索で引く）\n')
        f.write('static const pair_t __in_flash("fja") app_phrase[] = {\n')
        for en, ja in rows:
            f.write('    { %s, %s },\n' % (c_str(en), c_str(ja)))
        f.write('};\n')
    print('%s: %d entries' % (OUT, len(rows)))


if __name__ == '__main__':
    main()
