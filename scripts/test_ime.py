#!/usr/bin/env python3
"""IME（src/filer/ime.c、日本語・英語・ハングル）をホストで確かめる（2026-10-10、2026-11-03）。"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
CASES = [
    # (モード, キー, 確定した文字列, 未確定の文字列)
    ('h', 'aiueo\\n', 'あいうえお', ''),
    ('h', 'nihongo\\n', 'にほんご', ''),
    ('h', 'konnnichiha\\n', 'こんにちは', ''),
    ('h', 'konnichiha\\n', 'こんいちは', ''),            # MS-IME と同じ: nn で「ん」
    ('h', 'kannji\\n', 'かんじ', ''),
    ('h', 'shinbun\\n', 'しんぶん', ''),
    ('h', 'gakkou\\n', 'がっこう', ''),
    ('h', 'kitte\\n', 'きって', ''),
    ('h', 'chotto\\n', 'ちょっと', ''),
    ('h', 'kyouha\\n', 'きょうは', ''),
    ('h', 'fairu\\n', 'ふぁいる', ''),
    ('h', 'tsukue\\n', 'つくえ', ''),
    ('h', 'xtu\\n', 'っ', ''),
    ('h', 'ltsu\\n', 'っ', ''),
    ('h', 'n\'a\\n', 'んあ', ''),
    ('h', 'kon', '', 'こn'),
    ('h', 'kon\\n', 'こん', ''),
    ('h', 'ka-do\\n', 'かーど', ''),
    ('h', 'kore,sore.\\n', 'これ、それ。', ''),
    ('h', '[a]\\n', '「あ」', ''),
    ('h', 'ky', '', 'ky'),
    ('h', 'kya\\b\\n', 'き', ''),
    ('h', 'ka\\eki\\n', 'き', ''),
    ('h', 'q\\n', 'q', ''),
    ('h', 'xyz\\n', 'xyz', ''),
    ('h', 'vu\\n', 'ゔ', ''),
    ('k', 'konpyu-ta-\\n', 'コンピューター', ''),
    ('k', 'vaiorin\\n', 'ヴァイオリン', ''),
    ('h', 'sakura\\7\\n', 'サクラ', ''),
    ('k', 'sakura\\6\\n', 'さくら', ''),
    ('h', 'a\n', 'あ', ''),
    ('h', ' ', ' ', ''),                      # 未確定が無いときの空白はそのまま
    ('h', 'ab\\r\\n', 'あb', ''),             # 矢印は組成を残してエディタへ
    # 韓国語（2 ボル式）
    ('ko', 'h', 'gksrmf\\n', '한글', ''),
    ('ko', 'h', 'dkssud\\n', '안녕', ''),
    ('ko', 'h', 'rk\\n', '가', ''),
    ('ko', 'h', 'rksk\\n', '가나', ''),
    ('ko', 'h', 'Rk\\n', '까', ''),
    ('ko', 'h', 'dhk\\n', '와', ''),
    ('ko', 'h', 'gksrmf', '', '한글'),
    ('ko', 'h', 'gksrmf\\b\\n', '한그', ''),
    ('ko', 'h', 'gksrmf \\n', '한글', ''),     # Space は確定（区切りの空白は入れない）
    ('ko', 'h', 'gksrmf,\\n', '한글,', ''),     # 句読点は確定してから入る
    # 日本語の漢字変換（辞書は textsim の sd/）
    ('h', 'kanji \n', '漢字', ''),
    # 英語（予測補完）
    ('en', 'h', 'th', '', 'th'),
    ('en', 'h', 'hello world', 'hello ', 'world'),
    ('en', 'h', 'th\\n', 'th', ''),
]

# 53 かなの文。変換すると 135 バイトになり、Fumit の 128 バイトの受け場で字の途中から切れた（2026-12-11）
LONG = ('kyouhatotemotenkigayoinodeminnnadeisshonikouenmadearuitesokodeobentouwotaberukotonisimasita')

def check_long(exe):
    """長い文の確定: 受け場が大きければ全部、小さければ字の境目まで。"""
    def commit(n, keys):
        env = dict(os.environ, IME_COMMIT_N=str(n))
        out = subprocess.run([exe, 'ja', 'h', keys], capture_output=True, env=env).stdout
        return out.partition(b'|')[0]
    bad = 0
    for keys in (LONG + '\\n', LONG + ' \\n'):   # かなのまま / 変換して
        full = commit(1024, keys)
        ok = len(full) > 128 and full.decode().endswith('した')
        for n in range(1, len(full) + 3):
            got = commit(n, keys) if n < 8 or n > 100 else None
            if got is None:
                continue
            want = full[:n - 1].decode(errors='ignore').encode()
            ok = ok and got == want
        bad += not ok
        print(f"  {'OK' if ok else 'NG'}  long commit {len(full)} bytes {full.decode()!r}")
    return bad

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'ime')
        ime_dir = os.path.join(ROOT, 'src', 'sgnanoime')   # 2026-11-17 から本体の中。ソースから直接組む
        cmd = ['gcc', '-O1', '-Wall', '-Wextra', '-Werror', '-DSGNANOIME_HOST=1',
               '-I', os.path.join(HERE, '../src'), '-I', os.path.join(ime_dir, 'include'), '-o', exe,
               os.path.join(HERE, 'host_ime/main.c'), '-DSGIME_HOST=1', '-DSGIME_HAVE_MALLOC=1', '-Wno-unused-parameter', '-I', os.path.join(ime_dir, 'src')] + \
               sorted(os.path.join(ime_dir, 'src', f) for f in os.listdir(os.path.join(ime_dir, 'src')) if f.endswith('.c')) + ['-lm']
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print('failed:', ' '.join(cmd)); print(r.stderr); return 1
        bad = 0
        for case in CASES:
            if len(case) == 4:
                lang, mode, keys, commit, pre = 'ja', *case
            else:
                lang, mode, keys, commit, pre = case
            out = subprocess.run([exe, lang, mode, keys], capture_output=True, text=True).stdout.rstrip('\n')
            got_c, _, got_p = out.partition('|')
            ok = got_c == commit and got_p == pre
            bad += not ok
            print(f"  {'OK' if ok else 'NG'}  {lang}/{mode} {keys!r:24} -> {got_c!r} / {got_p!r}" + ('' if ok else f"   (want {commit!r} / {pre!r})"))
        bad += check_long(exe)
        print('ime:', 'OK' if not bad else f'{bad} failed')
        return 1 if bad else 0

if __name__ == '__main__':
    sys.exit(main())
