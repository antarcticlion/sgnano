#!/usr/bin/env python3
# 訳の中でキーの名前（Enter・ESC・BS・Del・Tab・Ctrl・Shift・Alt・F1〜F12 など）が消えた・訳された文を言語ごとに数える（2026-11-21）。
# 使い方: python3 resources/locale/src/check_keynames.py（リポジトリの頭で）。Space は各国語の名前でよいので見ない
import glob, os, re, collections
KEYS = ['Enter','ESC','Esc','BS','Del','Tab','Ctrl','Shift','Alt','PgUp','PgDn','Home','End','Ins'] + ['F%d' % i for i in range(1,13)]
# 言語ごとにキーボードに刷られた名前があるもの（間違いではない）
LOCAL = {
    'Del': {'Entf', 'Supr', 'Canc', 'Suppr', 'Smazat', 'Törlés', 'Poista'},
    'Enter': {'Entrée', 'Invio', 'Intro', 'Eingabetaste', 'Entrer', 'Entrar'},
    'ESC': {'Échap'},
    'BS': {'RetArr'},
    'Shift': {'Umschalt', 'Maj', 'Mayús', 'Maiusc', 'Växla', 'Skift', 'Shift'},
    'Ctrl': {'Strg'},
    'Home': {'Inici', 'Pos1', 'Inicio', 'Pocitok', 'Domov'},
    'End': {'Final', 'Fin', 'Ende', 'Koniec'},
    'PgUp': {'PgAp', 'Bild↑', 'RePág'},
    'PgDn': {'PgAv', 'Bild↓', 'AvPág'},
    'Ins': {'Einfg', 'Inser'},
}
def keys_in(s):
    out=[]
    for k in KEYS:
        if re.search(r'(?<![A-Za-z])%s(?![A-Za-z0-9])' % re.escape(k), s): out.append(k)
    return out
res = collections.defaultdict(list)
for p in sorted(glob.glob('resources/locale/*.txt')):
    c = os.path.basename(p)[:-4]
    if c in ('template','ja','en'): continue
    for l in open(p, encoding='utf-8'):
        q = l.rstrip('\n').split('\t')
        if len(q) != 3 or q[0] != 'ui': continue
        ja, tr = q[1], q[2]
        for k in keys_in(ja):
            if k in keys_in(tr): continue
            if any(x in tr for x in LOCAL.get(k, ())): continue
            if k == 'Esc' and 'ESC' in tr: continue
            res[ja].append(c)
for ja, cs in sorted(res.items(), key=lambda x: -len(x[1])):
    print('%2d  %s  <- %s' % (len(cs), ja[:70], ' '.join(cs)))
print('strings:', len(res), 'hits:', sum(len(v) for v in res.values()))
