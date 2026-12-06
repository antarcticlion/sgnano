#!/usr/bin/env python3
"""テキストエディタ（src/filer/fedit.c）と IME（src/filer/ime.c）をホストで確かめる（2026-10-10）。
ファイルを開き、キーを流し、F2 で保存した中身を照らす。読み込みは 7 バイト・保存の引き出しは 5 バイトずつ（境目で割れる場合も試す）。"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

BIG = ''.join(f'line {i}\n' for i in range(5000)).encode()
CASES = [
    # (名前, 中身（None = 新規）, キー, 保存した中身)
    ('CRLF を保つ', b'abc\r\ndef\r\n', '\\DX\\2', b'abc\r\nXdef\r\n'),
    ('LF を保つ', b'abc\ndef\n', '\\DX\\2', b'abc\nXdef\n'),
    ('BS で行をつなぐ', b'abc\ndef\n', '\\D\\b\\2', b'abcdef\n'),
    ('Del で行をつなぐ', b'abc\ndef\n', '\\E\\d\\2', b'abcdef\n'),
    ('Enter と字下げ', b'    a\n', '\\Eb\\nc\\2', b'    ab\n    c\n'),
    ('新しいファイル', None, 'hello\\nworld\\2', b'hello\nworld'),
    ('IME ひらがな', None, '\\Inihongo\\n\\I\\2', 'にほんご'.encode()),
    ('IME カタカナ（F7）', None, '\\I\\7konpyu-ta-\\n\\I\\2', 'コンピューター'.encode()),
    ('IME と英字', None, 'a\\Ika\\n\\Ib\\2', 'aかb'.encode()),
    ('IME の BS と ESC', None, '\\Ikya\\b\\nsa\\x\\I\\2', 'き'.encode()),
    ('IME の句読点', None, '\\Ikore,sore.\\n\\I\\2', 'これ、それ。'.encode()),
    ('IME 半角カタカナ', None, '\\I\\kgakkou-,pa\\n\\I\\2', 'ｶﾞｯｺｳｰ､ﾊﾟ'.encode()),
    ('IME 半角ひらがな', None, '\\I\\hgakkou\\n\\I\\2', '\uF776\uFF9E\uF76F\uF77A\uF773'.encode()),
    ('IME の空白', None, '\\I \\I\\2', b' '),
    ('IME 漢字変換', None, '\\Ikanji \\n\\I\\2', '漢字'.encode()),
    ('IME の言語 English', None, '\\I\\9\\D\\nth\\I\\2', b'th'),
    ('IME の言語 한국어', None, '\\I\\9\\D\\D\\ngksrmf \\I\\2', '한글'.encode()),
    ('Shift_JIS -> UTF-8', 'あいう\r\nかきく\r\n'.encode('cp932'), '\\DX\\2', 'あいう\r\nXかきく\r\n'.encode()),
    ('BOM を保つ', '﻿abc\n'.encode(), 'X\\2', '﻿Xabc\n'.encode()),
    ('上下で桁を保つ（全角）', 'あいう\nabcdef\n'.encode(), '\\R\\R\\DX\\2', 'あいう\nabcdXef\n'.encode()),
    ('上書き', b'abc\n', '\\iXY\\2', b'XYc\n'),
    ('タブ', b'ab\n', '\\R\\t\\2', b'a\tb\n'),
    ('遠くで編集（5000 行）', BIG, '\\BZ\\TA\\2', b'A' + BIG + b'Z'),
    ('最後の行の途中', BIG, '\\B\\U\\EZ\\2', BIG[:-1] + b'Z\n'),
]

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'edit')
        ime_dir = os.path.join(ROOT, 'src', 'sgnanoime')   # 2026-11-17 から本体の中。ソースから直接組む
        cmd = ['gcc', '-O1', '-Wall', '-Wextra', '-Werror', '-DSGNANO_HOST_TEST', '-DSGNANOIME_HOST=1',
               '-D__not_in_flash_func(f)=f', '-D__in_flash(x)=',
               '-I', os.path.join(HERE, 'host_edit'), '-I', os.path.join(ROOT, 'src'), '-I', os.path.join(ime_dir, 'include'),
               '-o', exe, os.path.join(HERE, 'host_edit', 'main.c'), os.path.join(ROOT, 'src', 'filer', 'sjis_tbl.c'),
               '-DSGIME_HOST=1', '-DSGIME_HAVE_MALLOC=1', '-Wno-unused-parameter', '-I', os.path.join(ime_dir, 'src')] + \
               sorted(os.path.join(ime_dir, 'src', f) for f in os.listdir(os.path.join(ime_dir, 'src')) if f.endswith('.c')) + ['-lm']
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print('failed:', ' '.join(cmd)); print(r.stderr); return 1
        bad = 0
        for name, data, keys, want in CASES:
            path = '-'
            if data is not None:
                path = os.path.join(d, 'in.txt')
                open(path, 'wb').write(data)
            out = subprocess.run([exe, path, keys], capture_output=True).stdout
            head, _, rest = out.partition(b'\n')
            n_line, _, body = rest.partition(b'\n')
            got = body[:int(n_line.split()[1])] if n_line.startswith(b'SAVED') else b'?'
            ok = got == want
            bad += not ok
            show = lambda b: (b[:60] + b'...') if len(b) > 60 else b
            print(f"  {'OK' if ok else 'NG'}  {name:24} {head.decode()}" + ('' if ok else f"\n       got  {show(got)!r}\n       want {show(want)!r}"))
        print('edit:', 'OK' if not bad else f'{bad} failed')
        return 1 if bad else 0

if __name__ == '__main__':
    sys.exit(main())
