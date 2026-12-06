#!/usr/bin/env python3
"""docs/notes を公開用に写す（2026-12-06、ユーザー指示: notes はプライバシー・セキュリティにかかわる所を除いて公開する）。

  python3 scripts/make_public_notes.py <出力のフォルダ>     例: ~/Project/sgnano-github/docs/notes

決まった置き換えをしてから、残っていないかを検査する（残っていれば失敗で止まり、何も書かない）。
  - 手元の USB メモリにあった私的なファイル名
  - ホームのパス（/home/<名前>/ -> ~/）、手元の Windows の作業用のパス（C:\\Temp\\...）
  - 内部の呼び名「SG-9」、まだ公開していないアプリの名前
内部の文書（SPEC_*・PLAN_*・HANDOFF_*・CLAUDE.md）への参照はそのまま残す（公開しない内部の文書。README に一言）。
LAN の中のアドレス（192.168.x.x、RFC 1918）は残す（外からは意味が無い）。
"""
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(os.path.dirname(HERE), 'docs', 'notes')

# (正規表現, 置き換え)。上から順に当てる
RULES = [
    (r'`antarcticlion_Three_Japanese_girls[^`]*`', '長い名前の画像ファイル'),
    (r'/home/antarcticlion/', '~/'),
    (r'`?[Cc]:[\\/]Temp[\\/][^`）)\s]*`?', '手元のファイル'),
    (r'## (\S+ )SG-9 ', r'## \1'),
    (r'将来の OS-9 風 OS「SG-9」の土台として、', ''),
    (r'（SG-9 基盤）', '（基盤）'),
    (r'SG-9 動的', '動的'),
    (r'内部の言葉（SG-9 など）は無かった', '内部の言葉は無かった'),
    (r'`hitomi2` からの依頼（`HANDOFF_hitomi2_[^`]*`）', '別のアプリからの依頼'),
    (r'`hitomi2\.sgx` 本体側での', 'そのアプリの側での'),
]
# 公開物に残ってはいけないもの（置き換えのあとで検査する）
FORBID = [r'SG-9', r'hitomi', r'Three_Japanese', r'/home/', r'[Cc]:[\\/]Temp', r'@gmail', r'antarcticlion_']


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    out = os.path.expanduser(sys.argv[1])
    done = {}
    bad = []
    for p in sorted(glob.glob(os.path.join(SRC, '*.md'))):
        s = open(p, encoding='utf-8').read()
        for a, b in RULES:
            s = re.sub(a, b, s)
        for f in FORBID:
            for m in re.finditer(f, s):
                ln = s.count('\n', 0, m.start()) + 1
                bad.append('%s:%d: %s' % (os.path.basename(p), ln, s.splitlines()[ln - 1][:120]))
        done[os.path.basename(p)] = s
    if bad:
        print('NG: 公開物に残ってはいけないものがある（RULES に足す）:')
        print('\n'.join(bad))
        return 1
    os.makedirs(out, exist_ok=True)
    for n, s in done.items():
        open(os.path.join(out, n), 'w', encoding='utf-8').write(s)
    print('ok: %d files -> %s' % (len(done), out))
    return 0


if __name__ == '__main__':
    sys.exit(main())
