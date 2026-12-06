# ほかの言語のトラッカーの訳の形を、日本語で決めた形にそろえる（2026-11-21）。--apply で書き換える。何度走らせてもよい
import re, glob, os, sys
ROOT = os.path.expanduser('~/Project/sgnano')
lit = re.compile(r'"((?:[^"\\]|\\.)*)"'); used = set()
for f in glob.glob(ROOT + '/apps/tracker/*.c'):
    for line in open(f, encoding='utf-8'): used.update(m.group(1) for m in lit.finditer(line.split('//')[0]))
ja = {}
for l in open(ROOT + '/resources/locale/ja.txt', encoding='utf-8'):
    q = l.rstrip('\n').split('\t')
    if len(q) >= 3 and q[0] == 'msg.phrase': ja.setdefault(q[1], q[2])
keep = {e for e in used if e in ja and ja[e] == e}             # 英語のまま
KEYLINE = re.compile(r'^(\s+\S.*?\s{2,})(\S.*)$')               # 「  F5          説明」: 頭の空白 + キーの欄 + 説明
def fix(e, t):
    if e in keep: return e
    if e.startswith('#') and not t.startswith('#'): t = '#' + t.lstrip('#').strip()
    m = KEYLINE.match(e)
    if m and e.startswith('  '):
        pre = m.group(1); key = pre.strip(); s = t.strip()
        if s.startswith(key): s = s[len(key):].strip()
        return pre + s
    if e.startswith(' ') and not t.startswith(' '):
        lead = len(e) - len(e.lstrip(' ')); t = ' ' * lead + t
    return t
apply = '--apply' in sys.argv; tot = 0; per = {}
for p in sorted(glob.glob(ROOT + '/resources/locale/*.txt')):
    code = os.path.basename(p)[:-4]
    if code in ('ja', 'template'): continue
    out = []; n = 0
    for l in open(p, encoding='utf-8'):
        q = l.rstrip('\n').split('\t')
        if len(q) >= 3 and q[0] == 'msg.phrase' and q[1] in used:
            nt = fix(q[1], q[2])
            if nt != q[2]: n += 1; q[2] = nt; l = '\t'.join(q) + '\n'
        out.append(l)
    per[code] = n; tot += n
    if apply and n: open(p, 'w', encoding='utf-8').writelines(out)
print('changes', tot, 'in', sum(1 for v in per.values() if v), 'languages; e.g.', dict(list(per.items())[:6]))
