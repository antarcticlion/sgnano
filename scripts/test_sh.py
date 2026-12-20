#!/usr/bin/env python3
"""シェル sgsh（src/shell/）の文の解釈をホストで確かめる（2026-12-13）。

scripts/host_sh/main.c の台（Ruby の system() と同じ画面なしの口）に台本を
source で走らせ、出力を期待の文字列と比べる。ファイル操作はホストの一時フォルダ
（S: = 一時フォルダの S）。ASan / UBSan つきで組み、サニタイザの誤りも失敗にする。
言語のサブタスク・SGX・書庫はホストには無い（台が失敗を返す）。
後半は対話のシェルをキーの列で動かし、行の編集（edit_line）の画面を比べる。
"""
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# (名前, 台本, 期待する出力)
SCENES = [
    ('echo', 'echo hi there\n', 'hi there\n'),
    ('PATH default', 'echo $PATH\n', 'S:/bin;S:/sbin;A:/bin\n'),
    ('vars', 'set x = (a b c)\necho $x[2] $#x $?x $?nope\n', 'b 3 1 0\n'),
    ('glob dirs only', 'mkdir S:/g\nmkdir S:/g/h\necho > S:/g/m.txt\n'
     'echo S:/g/*/\necho S:/g/*\n', 'S:/g/h/\nS:/g/h S:/g/m.txt\n'),
    ('subscripts', 'set x = (a b c d)\necho $x[2-3] $x[3-] $x[-2] $x[*]\n'
     'echo x$x[4-2]y\n', 'b c c d a b a b c d\nxy\n'),
    ('subscript out of range', 'set x = (a b)\necho $x[4294967297]\n',
     'x: Subscript out of range.\n'),
    ('var forms', 'set a = 5\necho ${a} $#a $?a $?zz $?\n', '5 1 1 0 0\n'),
    ('history in scripts', 'echo one\necho !!\n', 'one\n!!\n'),
    ('run .csh directly', 'S:/sub.csh\n', 'direct\n'),
    ('at', '@ n = 3 + 4 * 2\necho $n\n@ n++\n@ n -= 5\n@ n *= 2\n'
     '@ n /= 3\n@ n %= 3\necho $n\n', '11\n1\n'),
    ('at div0', '@ n = 1\n@ n /= 0\necho no\n', 'Divide by 0.\n'),
    ('at mod0', '@ n = 1\n@ n %= 0\necho no\n', 'Mod by 0.\n'),
    ('at no eq', '@ n 1\necho no\n', '@: Missing =.\n'),
    ('at bad name', '@ = 1\n', '@: Variable name must begin with a letter.\n'),
    ('at wrap', '@ n = 0 - -9223372036854775808\necho $n\n'
     '@ n = 9223372036854775807 + 1\necho $n\n'
     '@ n = -9223372036854775808 / -1\necho $n\n'
     '@ n = -9223372036854775808 % -1\necho $n\n'
     '@ n = -9223372036854775808\n@ n--\necho $n\n'
     '@ n = 1 << 65\necho $n\n',
     '-9223372036854775808\n-9223372036854775808\n'
     '-9223372036854775808\n0\n9223372036854775807\n2\n'),
    ('if then else', 'set n = 11\nif ($n > 10) then\n  echo big\nelse\n'
     '  echo small\nendif\n', 'big\n'),
    ('else if', 'set n = 5\nif ($n > 10) then\n echo a\nelse if ($n > 3) then\n'
     ' echo b\nelse\n echo c\nendif\n', 'b\n'),
    ('one line if', 'if (1) echo yes\nif (0) echo no\n', 'yes\n'),
    ('empty if', 'if (1)\n', 'if: Empty if.\n'),
    ('foreach', 'foreach i (1 2 3)\n  echo item $i\nend\n',
     'item 1\nitem 2\nitem 3\n'),
    ('foreach break continue',
     'foreach i (1 2 3 4)\n if ($i == 2) continue\n if ($i == 4) break\n'
     ' echo $i\nend\n', '1\n3\n'),
    ('foreach bad', 'foreach (1)\nend\n', 'foreach: bad variable name.\n'),
    ('while', 'set i = 0\nwhile ($i < 3)\n  @ i++\n  echo w $i\nend\n',
     'w 1\nw 2\nw 3\n'),
    ('while break', 'set i = 0\nwhile (1)\n @ i++\n if ($i > 2) break\nend\n'
     'echo $i\n', '3\n'),
    ('nested loops', 'foreach a (x y)\n set i = 0\n while ($i < 2)\n'
     '  @ i++\n  echo $a$i\n end\nend\n', 'x1\nx2\ny1\ny2\n'),
    ('switch', 'switch (abc)\ncase x:\n echo x\n breaksw\ncase a*:\n'
     ' echo matched\n breaksw\ndefault:\n echo nope\nendsw\n', 'matched\n'),
    ('switch fall', 'switch (q)\ncase a:\n echo a\ndefault:\n echo d\n'
     'case z:\n echo z\nendsw\n', 'd\nz\n'),
    ('breaksw outside', 'breaksw\n', 'breaksw: Not in a switch.\n'),
    ('block word', 'endif\n', 'endif: Not in a block.\n'),
    ('repeat', 'repeat 2 echo rep\nrepeat 0 echo no\nrepeat -1 echo no\n',
     'rep\nrep\n'),
    ('repeat at', 'set n = 0\nrepeat 5 @ n++\necho $n\n', '5\n'),
    ('time', 'time echo t\n', 't\n0.003 s\n'),
    ('goto', 'set i = 0\nL1:\n@ i++\nif ($i < 3) goto L1\necho $i\n', '3\n'),
    ('goto missing', 'goto nowhere\necho after\n',
     'goto: nowhere: label not found.\n'),
    ('goto bad', 'goto\n', 'goto: bad label.\n'),
    ('and or', 'true && echo ok1 || echo ng1\nfalse && echo ng2 || echo ok2\n',
     'ok1\nok2\n'),
    ('semicolon', 'echo a; echo b\n', 'a\nb\n'),
    ('status', 'nosuchcmd\necho status $status\n',
     'nosuchcmd: Command not found.\nstatus 1\n'),
    ('comrun usage', 'comrun\n', 'usage: comrun file [args...]\n'),
    ('cpuguess x86', 'cpuguess S:/bin/x86.com\n', 'x86\n'),
    ('cpuguess 6502', 'cpuguess S:/bin/6502.com\n', '6502\n'),
    ('cpuguess z80', 'cpuguess S:/bin/z80.com\n', 'z80\n'),
    ('cpuguess 68000', 'cpuguess S:/bin/m68k.68k\n', '68000\n'),
    ('cpuguess many', 'cpuguess S:/bin/x86.com S:/bin/6502.com\n',
     'S:/bin/x86.com: x86\nS:/bin/6502.com: 6502\n'),
    ('backquote', 'echo `echo inner` x\n', 'inner x\n'),
    ('alias', "alias ll 'echo LL \\!*'\nll x y\n", 'LL x y\n'),
    ('setenv', 'setenv FOO bar\necho $FOO\n', 'bar\n'),
    ('redirect', 'echo foo > S:/b.txt\necho bar >> S:/b.txt\ncat S:/b.txt\n',
     'foo\nbar\n'),
    ('pipe', 'echo p q | cat\n', 'p q\n'),
    ('ls', 'ls S:/\n', 'a.txt\nbin\nsub.csh\nt.csh\n'),
    ('cat', 'cat S:/a.txt\n', 'hello\nworld\n'),
    ('comment and label', '# c\nL2:\necho x\n', 'x\n'),
    ('umask', 'umask\numask -S\numask 027\numask\numask -S\n',
     '0022\nu=rwx,g=rx,o=rx\n0027\nu=rwx,g=rx,o=\n'),
    ('hash', 'hash -r\nhash\n', 'hash: hash table empty\n'),
    ('kill list', 'kill -l\n',
     '1) HUP  2) INT  3) QUIT  9) KILL  15) TERM  18) CONT  19) STOP  20) TSTP\n'),
    ('command', "alias echo 'echo ALIAS'\ncommand echo raw\ncommand -v echo\ncommand -V echo\n",
     "raw\necho\necho is aliased to `echo ALIAS'\n"),
    ('read', 'echo alpha beta gamma > S:/r.txt\nread a b < S:/r.txt\necho "$a:$b"\n',
     'alpha:beta gamma\n'),
    ('test and bracket',
     'test -f S:/a.txt && echo f\n'
     'test -d S:/bin && echo d\n'
     '[ 10 -gt 2 -a "x" = "x" ] && echo ok\n'
     '[ ! -z "" ] || echo empty\n',
     'f\nd\nok\nempty\n'),
    ('getopts',
     'set OPTIND = 1\n'
     'getopts "ab:c" opt -a -b val -c\necho $opt\n'
     'getopts "ab:c" opt -a -b val -c\necho $opt=$OPTARG\n'
     'getopts "ab:c" opt -a -b val -c\necho $opt\n'
     'getopts "ab:c" opt -a -b val -c\necho st=$status\n',
     'a\nb=val\nc\nst=1\n'),
    ('posix builtins edge',
     'test\necho t0=$status\n'
     '[ 1 -eq 1\necho t1=$status\n'
     'test abc -eq 1\necho t2=$status\n'
     'umask 999\necho u1=$status\n'
     'umask 1000\necho u2=$status\n'
     'kill -NOPE 1\necho k1=$status\n'
     'set OPTIND = 1\n'
     'getopts ":ab:" o -abval -- -a\necho $o\n'
     'getopts ":ab:" o -abval -- -a\necho $o=$OPTARG\n'
     'getopts ":ab:" o -abval -- -a\necho end=$status\n',
     't0=1\n[: missing \']\'\nt1=2\ntest: integer expression expected\nt2=2\n'
     'umask: invalid octal mode: 999\nu1=1\n'
     'umask: mode out of range: 1000\nu2=1\n'
     'kill: unknown signal: NOPE\nk1=1\n'
     'a\nb=val\nend=1\n'),
]


BANNER = ['sgsh 1.0 - a csh subset for sgnano.  \'help\' lists the commands.  '
          'exit / Ctrl-D:', 'back to the filer']

# 対話のシェルをキーの列で動かす場面（行の編集 edit_line）。キーは '|' で区切り、
# '#数' は 10 進のキーの番号、ほかはその字を 1 つずつ打つ。期待は画面の空でない
# 行（頭の 2 行の案内は BANNER）
KEY_SCENES = [
    ('insert in the middle', 'echo abc|#2|#2|X|#13',
     BANNER + ['S:/% echo aXbc', 'aXbc', 'S:/%']),
    ('history up', 'echo one|#13|echo two|#13|#144|#144|#13',
     BANNER + ['S:/% echo one', 'one', 'S:/% echo two', 'two',
               'S:/% echo one', 'one', 'S:/%']),
    ('kill word and yank', 'echo a b c|#23|#13|#25|#25|#13',
     BANNER + ['S:/% echo a b', 'a b', 'S:/% cc', 'cc: Command not found.',
               'S:/%']),
    ('home right del end bs', 'echo xyz|#1|#6|#127|#5|#8|Q|#13',
     BANNER + ['S:/% eho xyQ', 'eho: Command not found.', 'S:/%']),
    ('esc clears the line', 'echo junk|#27|echo ok|#13',
     BANNER + ['S:/% echo ok', 'ok', 'S:/%']),
    ('tab completes', 'echo hi|#21|ec|#9|#9| t|#13',
     BANNER + ['S:/% echo', 'SystemSettings/  a.txt            bin/'
               '             sbin/', 'S:/% echo  t', 't', 'S:/%']),
    ('continuation lines', 'if (1) then|#13|echo in|#144|#13|endif|#13',
     BANNER + ['S:/% if (1) then', 'if? echo in', 'if? endif', 'in',
               'S:/%']),
    ('ctrl-l', 'echo abc|#12|#13', ['S:/% echo abc', 'abc', 'S:/%']),
]


def build(work):
    exe = os.path.join(work, 'shhost')
    srcs = [os.path.join(ROOT, 'scripts/host_sh/main.c'),
            os.path.join(ROOT, 'src/ipc/ipc.c'),
            os.path.join(ROOT, 'src/sgx/cpu_guess.c'),
            os.path.join(ROOT, 'scripts/host_ipc/ipc_port_host.c')]
    srcs += sorted(os.path.join(ROOT, 'src/shell', f)
                   for f in os.listdir(os.path.join(ROOT, 'src/shell'))
                   if f.startswith('sh_') and f.endswith('.c'))
    flags = ['-O1', '-g', '-fsanitize=address,undefined',
             '-fno-sanitize-recover=undefined', '-w', '-DSGNANO_HOST_TEST',
             '-DIPC_HOST', '-I' + os.path.join(ROOT, 'src'),
             '-I' + os.path.join(ROOT, 'src/shell'),
             '-I' + os.path.join(ROOT, 'sdk/sgx/include')]

    def obj(src):  # 1 本にまとめると 26 秒かかるので、3 本ずつ並べて組む
        o = os.path.join(work, os.path.basename(src) + '.o')
        subprocess.run(['gcc'] + flags + ['-c', src, '-o', o], check=True)
        return o

    with ThreadPoolExecutor(3) as ex:
        objs = list(ex.map(obj, srcs))
    cmd = ['gcc'] + flags + objs + ['-o', exe, '-lpthread']
    subprocess.run(cmd, check=True)
    return exe


def run_keys(exe, work, spec, files=None, starve=200):
    root = os.path.join(work, 'kroot')
    subprocess.run(['rm', '-rf', root], check=True)
    os.makedirs(os.path.join(root, 'S', 'SystemSettings'))
    os.makedirs(os.path.join(root, 'S', 'bin'))
    with open(os.path.join(root, 'S', 'a.txt'), 'w') as f:
        f.write('hello\n')
    for name, data in (files or {}).items():
        os.makedirs(os.path.join(root, 'A'), exist_ok=True)
        with open(os.path.join(root, 'A', name), 'wb') as f:
            f.write(data)
    keys = []
    for tok in spec.split('|'):
        if tok.startswith('#'):
            keys.append(tok[1:])
        else:
            keys += [str(ord(c)) for c in tok]
    kf = os.path.join(work, 'k.keys')
    with open(kf, 'w') as f:
        f.write(' '.join(keys) + '\n')
    env = dict(os.environ, SHROOT=root, SHSTARVE=str(starve),
               ASAN_OPTIONS='detect_leaks=0')
    r = subprocess.run([exe, '-i', kf], cwd=root, env=env, timeout=30,
                       capture_output=True, text=True)
    rows = [ln[7:] for ln in r.stdout.splitlines()
            if ln.startswith('ROW ') and ln[7:].strip()]
    return rows, r.stderr


def run_big(exe, top):
    """`>`・`>>` の大きい出力（2026-12-19）。以前は約 1MB で out of memory"""
    blob = b''.join(b'%07d line\n' % i for i in range(30000))  # 390,000 B
    n8 = ' '.join(['A:/b'] * 8)
    cases = [
            ('> 3MB', ['cat %s > A:/o' % n8], {'o': blob * 8}),
            ('>> onto a big file', ['cat A:/b A:/b > A:/o', 'cat A:/c >> A:/o',
                                    'cat A:/b A:/b >> A:/o'],
             {'o': blob * 2 + b'xyz\n' + blob * 2}),
            ('small after big', ['cat %s > A:/o' % n8, 'cat A:/c > A:/o'],
             {'o': b'xyz\n'}),
            ('S: stays in memory', ['cat A:/b A:/b > S:/o'], {}),
            ('pipe of 1.5MB', ['cat A:/b A:/b A:/b A:/b | cat > A:/o'],
             {'o': blob * 4}),
            # 置き場（2MB）を越えるパイプ（2026-12-19）。一時のファイルは残さない
            ('pipe of 3MB, 3 stages', ['cat %s | cat | cat > A:/o' % n8],
             {'o': blob * 8}),
            ('pipe of 3MB into a source', ['cat %s | source A:/s > A:/o' % n8],
             {'o': blob * 8}),
            ('TMPDIR', ['setenv TMPDIR A:/', 'cd A:/', 'cat %s | cat > o' % n8],
             {'o': blob * 8}),
            ('pipe, no place for the parts',
             ['setenv TMPDIR A:/none', 'cat A:/b A:/b | cat > A:/o'],
             {'o': blob * 2}),
            ('error in a pipe', ['cat %s | cat $nope | cat > A:/o' % n8,
                                 'cat A:/c | cat > A:/o'], {'o': b'xyz\n'}),
            ('error in the middle', ['cat %s $nope > A:/o' % n8,
                                     'foreach i (1 2)|#13|cat %s $nope|#13|end' % n8,
                                     'cat A:/c > A:/o'], {'o': b'xyz\n'})]

    def one(k):
        name, cmds, files = cases[k]
        work = os.path.join(top, 'big%d' % k)  # 並べて走らせるので場所を分ける
        os.makedirs(work)
        # | は run_keys の区切り。パイプは字の番号で送る（2026-12-19 まで、ここの
        # パイプの試しは | が消えて cat の引数になっていた）
        spec = '|#13|'.join(c.replace(' | ', ' |#124| ') for c in cmds) + '|#13'
        rows, err = run_keys(exe, work, spec, {'b': blob, 'c': b'xyz\n',
                                                's': b'cat\n'}, 20000)
        d = os.path.join(work, 'kroot', 'A')
        left = sorted(set(os.listdir(d)) - {'b', 'c', 'o', 's'})
        why = ('sanitizer ' + err[:1500]) if ('ERROR:' in err or
                                              'runtime error' in err) else ''
        for f, want in files.items():
            p = os.path.join(d, f)
            got = open(p, 'rb').read() if os.path.exists(p) else b''
            if got != want:
                why += ' %s: %d bytes, want %d' % (f, len(got), len(want))
        if left:
            why += ' left over: %s' % left
        if name.startswith('S:') and os.path.getsize(
                os.path.join(work, 'kroot', 'S', 'o')) != 2 * len(blob):
            why += ' S:/o size'
        return ('%s:%s\n%s' % (name, why, '\n'.join(rows[-6:]))) if why else ''

    with ThreadPoolExecutor(3) as ex:
        return [b for b in ex.map(one, range(len(cases))) if b]


def run(exe, work, script):
    root = os.path.join(work, 'root')
    subprocess.run(['rm', '-rf', root], check=True)
    os.makedirs(os.path.join(root, 'S', 'bin'))
    with open(os.path.join(root, 'S', 'a.txt'), 'w') as f:
        f.write('hello\nworld\n')
    with open(os.path.join(root, 'S', 'bin', 'x86.com'), 'wb') as f:
        # mov dx,offset msg; mov ah,9; int 21h; mov ax,4c00h; int 21h; msg: "hi$"
        f.write(bytes.fromhex('ba0e01b409cd21b8004ccd2124686924'))
    with open(os.path.join(root, 'S', 'bin', '6502.com'), 'wb') as f:
        # LDX #0; loop: LDA $0214,X; BEQ done; JSR $FFD2; INX; BNE loop; done: RTS
        # CP/M-65 .COM (header: zp=0, 1 page, reloc at 0x21, 4C 00 00) + 6502 hello
        f.write(bytes.fromhex('000121004c0000a911a200a0092004006048656c6c6f2c20776f726c64210d0a00f0f0'))
    with open(os.path.join(root, 'S', 'bin', 'z80.com'), 'wb') as f:
        # CP/M-80 sgcc-like: JP 0x0123, 32-byte work area, SBC HL,DE; RET
        f.write(bytes.fromhex('c32301' + '00' * 32 + 'ed52c9'))
    with open(os.path.join(root, 'S', 'bin', 'm68k.68k'), 'wb') as f:
        # CP/M-68K: 601A header, text=2 bytes (RTS), start=0x500, no relocation
        f.write(bytes.fromhex('601a000000020000000000000000000000000000000000000500ffff4e75'))
    with open(os.path.join(root, 'S', 'sub.csh'), 'w') as f:
        f.write('echo direct\n')
    with open(os.path.join(root, 'S', 't.csh'), 'w') as f:
        f.write(script)
    run_file = os.path.join(root, 'run.csh')
    with open(run_file, 'w') as f:
        f.write('source S:/t.csh')
    env = dict(os.environ, SHROOT=root, ASAN_OPTIONS='detect_leaks=0')
    r = subprocess.run([exe, run_file], cwd=root, env=env, timeout=30,
                       capture_output=True, text=True)
    out = r.stdout
    tail = out.rfind('\nSHHOST ')
    if tail >= 0:
        out = out[:tail]
    return out.rstrip('\n') + '\n', r.stderr


def main():
    bad = 0
    with tempfile.TemporaryDirectory() as work:
        exe = build(work)
        for name, script, want in SCENES:
            got, err = run(exe, work, script)
            if ('ERROR:' in err) or ('runtime error' in err):
                print('NG %s: sanitizer\n%s' % (name, err[:2000]))
                bad += 1
            elif got != want:
                print('NG %s:\n--- want\n%s--- got\n%s' % (name, want, got))
                bad += 1
        for name, spec, want in KEY_SCENES:
            got, err = run_keys(exe, work, spec)
            if ('ERROR:' in err) or ('runtime error' in err):
                print('NG %s: sanitizer\n%s' % (name, err[:2000]))
                bad += 1
            elif got != want:
                print('NG %s:\n--- want\n%s\n--- got\n%s' %
                      (name, '\n'.join(want), '\n'.join(got)))
                bad += 1
        big = run_big(exe, work)
        for b in big:
            print('NG big output, ' + b)
        bad += len(big)
    print('%d scenes, %d NG' % ((len(SCENES) + len(KEY_SCENES) + 6), bad))
    print('OK' if bad == 0 else 'FAIL')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
