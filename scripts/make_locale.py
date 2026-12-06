#!/usr/bin/env python3
"""ファイラーの表示の言語の文字列（2026-10-25、src/filer/fstr.c）を集めて確かめる。

    python3 scripts/make_locale.py            訳すべき文の一覧を resources/locale/template.txt に書き、en.txt・ko.txt などを確かめる
    python3 scripts/make_locale.py --strict   抜け・誤りがあれば終了の値 1

- ui: ファイラーのソース（FILES）の日本語の文字列（コメントの外）。L("…") の鍵（gettext と同じく、日本語の文がそのまま鍵）
- msg: src/filer/fja.c の 4 つの表（phrase・prefix・pattern・word）の英語の文
- 確かめること: 訳の欠け、% の並び（%d %s など）が元と違う、pattern の訳に %s が 1 つだけ、知らない鍵（ソースから消えた文）
"""
import os, re, sys, unicodedata

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOC = os.path.join(ROOT, 'resources', 'locale')
FILES = ['filer', 'fedit', 'imecand', 'ftext', 'fjob', 'ftree', 'fsmf', 'flicense', 'fshot', 'fchrome', 'frender', 'farc']
# ファイラーの外で L() を呼ぶファイル（ROOT からの道）。こちらは L("...") の引数だけを集める（2026-11-21: 走らせた時間の表示）
L_FILES = ['src/ruby/rbrun.c', 'src/sgx/sgx.c']   # 2026-11-22: SGX の進み具合の窓の文も
L_CALL = re.compile(r'\bL\("((?:[^"\\]|\\.)*)"\)')
JP = re.compile(r'[\u3000-\u9fff\uff00-\uffef]')
# 訳さない日本語（字形の見本・入力の印など）
SKIP = {'AbQ あい漢', 'Ab漢', 'A漢', 'A b Q あ い 漢', 'A b 漢', 'A 漢', 'あ', 'カ', 'sgnano  ABCabc012  ｱｲｳｴｵ  あいう漢字ＡＢＣ'}
KINDS = ['phrase', 'prefix', 'pattern', 'word']


def c_strings(src):
    """C のソースから、コメントの外の文字列の中身（隣り合う文字列はつなぐ）を順に"""
    out, i, n = [], 0, len(src)
    pending = None
    while i < n:
        c = src[i]
        if src.startswith('//', i):
            i = src.find('\n', i); i = n if i < 0 else i; continue
        if src.startswith('/*', i):
            i = src.find('*/', i) + 2; continue
        if c == "'":
            i += 1
            while i < n and src[i] != "'":
                i += 2 if src[i] == '\\' else 1
            i += 1; continue
        if c == '"':
            j = i + 1; buf = []
            while j < n and src[j] != '"':
                if src[j] == '\\':
                    buf.append(src[j:j + 2]); j += 2
                else:
                    buf.append(src[j]); j += 1
            s = ''.join(buf)
            pending = s if pending is None else pending + s
            i = j + 1
            k = i
            while k < n and src[k] in ' \t\r\n': k += 1     # 隣の文字列とつなぐ
            if k < n and src[k] == '"': i = k; continue
            out.append(pending); pending = None
            continue
        i += 1
    return out


def unesc(s):
    return s.encode('utf-8').decode('unicode_escape').encode('latin-1').decode('utf-8')


def ui_keys():
    keys = []
    for f in FILES:
        for s in c_strings(open(os.path.join(ROOT, 'src/filer/%s.c' % f), encoding='utf-8').read()):
            s = unesc(s)
            if JP.search(s) and s not in SKIP and s not in keys:
                keys.append(s)
    for f in L_FILES:
        for s in L_CALL.findall(open(os.path.join(ROOT, f), encoding='utf-8').read()):
            s = unesc(s)
            if s not in keys: keys.append(s)
    return keys


def msg_keys():
    src = open(os.path.join(ROOT, 'src/filer/fja.c'), encoding='utf-8').read()
    out = {}
    for kind, name in (('phrase', 'phrase'), ('prefix', 'prefix'), ('pattern', 'pattern'), ('word', 'words')):
        m = re.search(r'static const pair_t (?:__in_flash\("[^"]*"\) )?%s\[\] = \{(.*?)\n\};' % name, src, re.S)
        pairs = re.findall(r'\{\s*"((?:[^"\\]|\\.)*)",\s*"((?:[^"\\]|\\.)*)"\s*\}', m.group(1))
        out[kind] = [(unesc(a), unesc(b)) for a, b in pairs]
    return out


def specs(s):
    return re.findall(r'%[-+ #0-9.*]*([hlzjt]{0,2}[a-zA-Z%])', s.replace('%%', ''))


FORBIDDEN_CHARS = re.compile(r'[\u200b-\u200f\u202a-\u202e\ufeff\ufffd]')


def has_combining(s):
    return any(unicodedata.category(ch) in ('Mn', 'Mc', 'Me') for ch in s)


def esc(s):
    return s.replace('\\', '\\\\').replace('\t', '\\t').replace('\n', '\\n')


def read_file(p):
    ui, msg, meta = {}, {k: {} for k in KINDS}, {}
    for ln, line in enumerate(open(p, encoding='utf-8').read().split('\n'), 1):
        if not line or line.startswith('#'): continue
        if line.startswith('@'):
            k, _, v = line[1:].partition(' '); meta[k] = v; continue
        f = line.split('\t')
        if len(f) != 3: raise SystemExit('%s:%d: needs 3 fields separated by tabs' % (p, ln))
        a, b = unesc(f[1].replace('\\t', '\t').replace('\\n', '\n')), f[2].replace('\\t', '\t').replace('\\n', '\n')
        a = f[1].replace('\\t', '\t').replace('\\n', '\n').replace('\\\\', '\\')
        b = f[2].replace('\\t', '\t').replace('\\n', '\n').replace('\\\\', '\\')
        if f[0] == 'ui': ui[a] = b
        elif f[0].startswith('msg.') and f[0][4:] in KINDS: msg[f[0][4:]][a] = b
        else: raise SystemExit('%s:%d: unknown kind %s' % (p, ln, f[0]))
    return meta, ui, msg


def main():
    strict = '--strict' in sys.argv
    ui, msg = ui_keys(), msg_keys()
    os.makedirs(LOC, exist_ok=True)
    with open(os.path.join(LOC, 'template.txt'), 'w', encoding='utf-8') as f:
        f.write('# 訳すべき文の一覧（scripts/make_locale.py が作る。手で直さない）。3 つ目の欄は日本語の訳（ファームに入っているもの）\n')
        f.write('@lang xx\n@name (name)\n')
        for k in ui: f.write('ui\t%s\t%s\n' % (esc(k), esc(k)))
        for kind in KINDS:
            for a, b in msg[kind]: f.write('msg.%s\t%s\t%s\n' % (kind, esc(a), esc(b)))
    print('template: %d ui strings, %d messages' % (len(ui), sum(len(v) for v in msg.values())))
    bad = 0
    for fn in sorted(os.listdir(LOC)):
        if not fn.endswith('.txt') or fn == 'template.txt': continue
        meta, fu, fm = read_file(os.path.join(LOC, fn))
        miss = [k for k in ui if k not in fu]
        extra = [k for k in fu if k not in ui]
        wrong = [k for k in fu if k in ui and specs(k) != specs(fu[k])]
        nldiff = [k for k in fu if k in ui and k.count('\n') != fu[k].count('\n')]
        badch = [k for k in fu if FORBIDDEN_CHARS.search(fu[k]) or has_combining(fu[k])]
        badch += [a for kind in KINDS for a, b in fm[kind].items() if FORBIDDEN_CHARS.search(b) or has_combining(b)]
        mmiss = {kind: [a for a, _ in msg[kind] if a not in fm[kind]] for kind in KINDS}
        mwrong = [a for a, b in fm['pattern'].items() if b.count('%s') != 1 or b.replace('%s', '').count('%')]
        mwrong += [a for kind in ('phrase', 'prefix') for a, b in fm[kind].items() if specs(a) != specs(b)]   # word は書式ではない
        nm = sum(len(v) for v in mmiss.values())
        lang_en = meta.get('lang') == 'en'
        print('%s (%s): ui %d/%d, missing %d, unknown %d, %% mismatch %d, nl %d, badch %d; messages missing %d%s, wrong %d' % (
            fn, meta.get('name', '?'), len(ui) - len(miss), len(ui), len(miss), len(extra), len(wrong), len(nldiff), len(badch), nm,
            ' (English: not needed)' if lang_en else '', len(mwrong)))
        for k in miss[:20]: print('   missing:', repr(k))
        for k in extra[:20]: print('   unknown:', repr(k))
        for k in wrong[:20]: print('   %% differs:', repr(k), '->', repr(fu[k]))
        for k in nldiff[:20]: print('   newline differs:', repr(k), '->', repr(fu[k]))
        for k in badch[:20]: print('   forbidden/combining char:', repr(k))
        for k in mwrong[:20]: print('   msg % wrong:', repr(k))
        if not lang_en:
            for kind in KINDS:
                for k in mmiss[kind][:10]: print('   msg.%s missing:' % kind, repr(k))
        if miss or wrong or nldiff or badch or mwrong or (nm and not lang_en): bad += 1
    if strict and bad: sys.exit(1)


if __name__ == '__main__':
    main()
