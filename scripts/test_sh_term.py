#!/usr/bin/env python3
# シェルの端末（src/shell/sh_term.c、VT220 の上位互換）のホストの試し（2026-12-12）。
# scripts/host_shterm/main.c で sh_term.c を組み、テキスト面をまねたセルに描かせて、場面ごとに
# 画面の字・属性・カーソル・端末の答え（DA・DSR）・バックログを VT220 の決まりと照らし合わせる。
# あわせて、同じ入力を 1 バイトずつ・乱数の大きさに切って流しても、丸ごと流したときと同じになることを見る
# （UTF-8 とエスケープ列の途中で切れても続きから読めること）。
import os, re, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
fails = 0

T_REVERSE, T_BLINK, T_UNDER, T_STRIKE, T_OVER, T_BOLD = 0x800, 0x1000, 0x2000, 0x4000, 0x8000, 0x10000
T_DH, T_DW, T_LEFT, T_RIGHT = 0x80000, 0x100000, 0x800000, 0x1000000
T_ROT = 0x60000
T_FG_TRANS, T_BG_TRANS = 0x200, 0x400


def ng(msg):
    global fails
    fails += 1
    print('NG ' + msg)


def build(out):
    exe = os.path.join(out, 'shterm')
    cflags = os.environ.get('SGNANO_HOST_CFLAGS', '').split()
    subprocess.run(['gcc', *cflags, '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Werror',
                    '-DSGNANO_HOST_TEST', '-I', os.path.join(ROOT, 'src'), '-I', os.path.join(ROOT, 'src/shell'),
                    '-I', os.path.join(ROOT, 'sdk/sgx/include'), '-o', exe,
                    os.path.join(HERE, 'host_shterm/main.c'), os.path.join(ROOT, 'src/shell/sh_term.c')],
                   check=True)
    return exe


class Screen:
    def __init__(self, out):
        self.raw = out
        self.rows = {}
        self.attr = {}
        for l in out.splitlines():
            m = re.match(r'CURSOR (\d+) (\d+) HINT (-?\d+) (-?\d+) BACKLOG (\d+) VIEW (\d)', l)
            if m:
                self.cursor = (int(m.group(1)), int(m.group(2)))
                self.backlog = int(m.group(5))
                self.view = int(m.group(6))
            elif l.startswith('REPLY'):
                self.reply = l[5:].strip()
            elif l.startswith('ROW '):
                self.rows[int(l[4:6])] = l[8:-1]
            elif l.startswith('ATTR '):
                r = int(l[5:7])
                seg = [(int(a), int(b, 16)) for a, b in (x.split(':') for x in l[8:].split())]
                self.attr[r] = seg

    def row(self, r):
        return self.rows.get(r, '')

    def a(self, r, c):  # 桁 c の属性
        v = None
        for col, at in self.attr.get(r, []):
            if col <= c:
                v = at
        return v


def run(exe, data, *args):
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(data)
        path = f.name
    try:
        env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
        r = subprocess.run([exe, path, *map(str, args)], capture_output=True, env=env)
    finally:
        os.unlink(path)
    err = r.stderr.decode('utf-8', 'replace')
    if r.returncode or 'runtime error' in err or 'AddressSanitizer' in err:
        ng('the harness failed (rc %d): %s' % (r.returncode, err[-400:]))
    return Screen(r.stdout.decode('utf-8', 'replace'))


E = b'\x1b'
CSI = b'\x1b['
HIDE = CSI + b'?25l'


def cases():
    # (名前, 入力, 確かめる関数)。確かめる関数は誤りの文を返す（無ければ None）
    c = []

    def rows(*want):
        def f(s):
            for r, w in want:
                if s.row(r) != w:
                    return 'row %d is %r (want %r)' % (r, s.row(r), w)
        return f

    def cur(r, col):
        def f(s):
            if s.cursor != (r, col):
                return 'cursor %r (want %r)' % (s.cursor, (r, col))
        return f

    def reply(want):
        def f(s):
            if s.reply != want:
                return 'reply %r (want %r)' % (s.reply, want)
        return f

    def both(*fs):
        def f(s):
            for g in fs:
                e = g(s)
                if e:
                    return e
        return f

    c.append(('text and CR LF', b'hello\r\nworld', both(rows((0, 'hello'), (1, 'world')), cur(1, 5))))
    c.append(('BS and CR', b'abc\x08\x08X\rY', rows((0, 'YXc'))))
    c.append(('CUP CUU CUD CUF CUB', b'\x1b[5;10HA\x1b[2AB\x1b[3BC\x1b[4CD\x1b[10DE',
              rows((2, '          B'), (4, '         A'), (5, '       E   C    D'))))
    c.append(('CUP is clamped', b'\x1b[99;99HZ\x1b[0;0HA', both(rows((0, 'A'), (27, ' ' * 79 + 'Z')))))
    c.append(('CHA VPA HVP', b'\x1b[3dX\x1b[7GY\x1b[1;1fZ', rows((0, 'Z'), (2, 'X     Y'))))
    c.append(('CNL CPL', b'\x1b[3;5Hx\x1b[2Ey\x1b[3Fz', rows((1, 'z'), (2, '    x'), (4, 'y'))))
    c.append(('HT and CHT CBT', b'x\ty\tz\x1b[2Ia\x1b[3Zb', rows((0, 'x       y       b               a'))))
    c.append(('HTS TBC', b'\x1b[3g\x1b[1;5H\x1bH\r\tA\x1b[1;20H\x1bH\r\t\tB',
              rows((0, '    A              B'))))
    c.append(('ICH', b'abcdef\x1b[3D\x1b[2@XY', both(rows((0, 'abcXYdef')), cur(0, 5))))
    c.append(('DCH', b'abcdef\x1b[1;2H\x1b[2P', rows((0, 'adef'))))
    c.append(('ECH', b'abcdef\x1b[1;2H\x1b[3X', rows((0, 'a   ef'))))
    c.append(('IL', b'a\r\nb\r\nc\r\nd\x1b[2;1H\x1b[L', rows((0, 'a'), (1, ''), (2, 'b'), (3, 'c'), (4, 'd'))))
    c.append(('DL', b'a\r\nb\r\nc\r\nd\x1b[2;1H\x1b[M', rows((0, 'a'), (1, 'c'), (2, 'd'), (3, ''))))
    c.append(('EL 0 1 2', b'abcdef\x1b[1;3H\x1b[K\r\nabcdef\x1b[2;3H\x1b[1K\r\nabcdef\x1b[2K',
              rows((0, 'ab'), (1, '   def'), (2, ''))))
    c.append(('ED 0', b'L1\r\nL2\r\nL3\x1b[2;2H\x1b[J', rows((0, 'L1'), (1, 'L'), (2, ''))))
    c.append(('ED 1', b'L1\r\nL2\r\nL3\x1b[2;1H\x1b[1J', rows((0, ''), (1, ' 2'), (2, 'L3'))))
    c.append(('ED 2 keeps the cursor', b'L1\r\nL2\x1b[2J', both(rows((0, ''), (1, '')), cur(1, 2))))
    c.append(('DECSTBM and LF scroll in the region', b'ab\x1b[3;5r\x1b[5;1H1\n2\n3\n4',
              both(rows((0, 'ab'), (2, ' 2'), (3, '  3'), (4, '   4')), cur(4, 4))))
    c.append(('RI at the top margin', b'a\r\nb\r\nc\x1b[2;3r\x1b[2;1H\x1bMX',
              rows((0, 'a'), (1, 'X'), (2, 'b'), (3, ''))))
    c.append(('SU SD', b'a\r\nb\r\nc\x1b[1S', rows((0, 'b'), (1, 'c'))))
    c.append(('SD', b'a\r\nb\x1b[2T', rows((0, ''), (1, ''), (2, 'a'), (3, 'b'))))
    c.append(('IND NEL', b'ab\x1bDc\x1bEd', rows((0, 'ab'), (1, '  c'), (2, 'd'))))
    c.append(('DECSC DECRC', b'\x1b[3;4H\x1b7\x1b[1;1HA\x1b8B', rows((0, 'A'), (2, '   B'))))
    c.append(('SCOSC SCORC', b'\x1b[3;4H\x1b[s\x1b[1;1HA\x1b[uB', rows((0, 'A'), (2, '   B'))))
    # REP（CSI n b）は前の字を持たないので受けて捨てる作り（sh_term.c の csi_final）
    c.append(('REP is accepted and ignored', b'x\x1b[4by', rows((0, 'xy'))))
    c.append(('DEC line drawing', b'\x1b(0lqqk\r\nx  x\r\nmqqj\x1b(B',
              rows((0, '┌──┐'), (1, '│  │'), (2, '└──┘'))))
    c.append(('SO SI with G1', b'\x1b)0a\x0eq\x0fq', rows((0, 'a─q'))))
    c.append(('UTF-8 and wide', 'aあb'.encode(), rows((0, 'aあ b'))))
    c.append(('C1 CSI in UTF-8', 'x'.encode() + '\u009b'.encode() + b'3Cy', rows((0, 'x   y'))))
    c.append(('autowrap at 80', b'A' * 85, both(rows((0, 'A' * 80), (1, 'AAAAA')), cur(1, 5))))
    c.append(('DECAWM off', b'\x1b[?7l' + b'A' * 82 + b'B', both(rows((0, 'A' * 79 + 'B'), (1, '')))))
    c.append(('scrolling into the backlog', b''.join(b'line%d\r\n' % i for i in range(40)),
              lambda s: (None if (s.row(0) == 'line13' and s.row(26) == 'line39' and s.backlog == 13)
                         else 'rows %r / %r backlog %d' % (s.row(0), s.row(26), s.backlog))))
    c.append(('view the backlog', b''.join(b'line%d\r\n' % i for i in range(40)) + b'\x01V3',
              lambda s: (None if (s.row(0) == 'line10' and s.row(3) == 'line13' and s.view == 1
                                  and s.row(28).startswith(' backlog 3 / 13'))
                         else 'rows %r %r view %d status %r' % (s.row(0), s.row(3), s.view, s.row(28)))))
    c.append(('view reset', b''.join(b'line%d\r\n' % i for i in range(40)) + b'\x01V3\x01F\x01R',
              lambda s: (None if (s.row(0) == 'line13' and s.view == 0 and s.row(28) == '')
                         else 'rows %r view %d status %r' % (s.row(0), s.view, s.row(28)))))
    c.append(('clear to backlog', b'a\r\nb\x01C', lambda s: (None if (s.row(0) == '' and s.backlog == 2)
                                                         else 'row %r backlog %d' % (s.row(0), s.backlog))))
    c.append(('DA', b'\x1b[c', reply('1B [ ? 6 2 ; 1 ; 2 ; 6 ; 7 ; 8 ; 9 c')))
    c.append(('DA2', b'\x1b[>c', reply('1B [ > 1 ; 1 0 ; 0 c')))
    c.append(('DSR 5 6 ?6', b'\x1b[5n\x1b[3;7H\x1b[6n\x1b[?6n',
              reply('1B [ 0 n 1B [ 3 ; 7 R 1B [ ? 3 ; 7 R')))
    c.append(('ESC Z (DECID)', b'\x1bZ', reply('1B [ ? 6 2 ; 1 ; 2 ; 6 ; 7 ; 8 ; 9 c')))
    c.append(('RIS', b'abc\x1b[1m\x1bc', both(rows((0, '')), cur(0, 0))))
    # 大きな引数は 65535 で頭打ち。前は top + n があふれて行が画面の外へ出た（2026-12-13）
    c.append(('huge count with a top margin', b'\x1b[4r\x1b[49E\x1b[4294967295Fe', cur(3, 1)))
    c.append(('huge counts everywhere', b'\x1b[3;9r\x1b[5;5H' + b''.join(
        b'\x1b[4294967295' + f for f in (b'A', b'B', b'C', b'D', b'E', b'F', b'G', b'd', b'@', b'P', b'X', b'L', b'M'))
        , lambda s: None if (0 <= s.cursor[0] < 28 and 0 <= s.cursor[1] < 80) else 'cursor %r' % (s.cursor,)))
    c.append(('DECALN', b'\x1b#8', rows((0, 'E' * 80), (27, 'E' * 80))))

    def attr(r, col, must, mustnot=0, fg=None, bg=None):
        def f(s):
            a = s.a(r, col)
            if a is None:
                return 'no attribute at %d,%d' % (r, col)
            if (a & must) != must or (a & mustnot):
                return 'attr %08X at %d,%d (must %08X, must not %08X)' % (a, r, col, must, mustnot)
            if fg is not None and (a & 15) != fg:
                return 'fg %d at %d,%d (want %d)' % (a & 15, r, col, fg)
            if bg is not None and ((a >> 4) & 15) != bg:
                return 'bg %d at %d,%d (want %d)' % ((a >> 4) & 15, r, col, bg)
        return f

    c.append(('SGR bold red', b'\x1b[1;31mR\x1b[0mn' + HIDE,
              both(attr(0, 0, T_BOLD, fg=2), attr(0, 1, 0, T_BOLD, fg=15))))  # 既定の文字色は 15
    c.append(('SGR underline blink reverse strike', b'\x1b[4ma\x1b[5mb\x1b[7mc\x1b[9md\x1b[m' + HIDE,
              both(attr(0, 0, T_UNDER), attr(0, 1, T_UNDER | T_BLINK), attr(0, 2, T_UNDER | T_BLINK | T_REVERSE),
                   attr(0, 3, T_UNDER | T_BLINK | T_REVERSE | T_STRIKE))))
    c.append(('SGR resets 22 24 25 27 29', b'\x1b[1;4;5;7;9ma\x1b[22;24;25;27;29mb' + HIDE,
              attr(0, 1, 0, T_BOLD | T_UNDER | T_BLINK | T_REVERSE | T_STRIKE)))
    c.append(('SGR background and bright', b'\x1b[44;93mx' + HIDE, attr(0, 0, 0, T_BG_TRANS, fg=14, bg=1)))
    c.append(('SGR 38;5 and 48;2', b'\x1b[38;5;196;48;2;0;0;255mx' + HIDE, attr(0, 0, 0, T_BG_TRANS)))
    c.append(('SGR 53 51 60 62', b'\x1b[53ma\x1b[55;51mb\x1b[54;60mc\x1b[65;62md' + HIDE,
              both(attr(0, 0, T_OVER), attr(0, 1, T_OVER | T_UNDER | T_LEFT | T_RIGHT),
                   attr(0, 2, T_RIGHT, T_OVER | T_LEFT), attr(0, 3, T_LEFT, T_RIGHT))))
    c.append(('SGR 66 67 68', b'\x1b[66ma\x1b[67mb\x1b[68mc' + HIDE,
              both(attr(0, 0, T_BG_TRANS), attr(0, 1, T_FG_TRANS)), ))
    c.append(('cursor is drawn reverse', b'ab', attr(0, 2, T_REVERSE)))
    c.append(('DECTCEM hides the cursor', b'ab\x1b[?25l', attr(0, 2, 0, T_REVERSE)))
    c.append(('SCO rotation', b'\x1b[2 eA\x1b[0 eB' + HIDE, both(attr(0, 0, 0x20000), attr(0, 1, 0, T_ROT))))
    c.append(('GSM double size', b'\x1b[200;200 BA\x1b[100;100 BB' + HIDE,
              both(attr(0, 0, T_DH | T_DW), attr(0, 2, 0, T_DH | T_DW))))
    c.append(('DECDWL', b'\x1b#6AB' + HIDE, both(rows((0, 'A B')), attr(0, 0, T_DW), attr(0, 2, T_DW))))
    c.append(('DECDHL', b'\x1b#3AB\r\n\x1b#4AB' + HIDE, both(rows((0, 'A B')), attr(0, 0, T_DH | T_DW))))
    return c


def main():
    with tempfile.TemporaryDirectory() as d:
        exe = build(d)
        n = 0
        for name, data, check in cases():
            n += 1
            s = run(exe, data)
            e = check(s)
            if e:
                ng('%s: %s' % (name, e))
            # 切って流しても同じ
            for args in ((1,), (3,), (0, 7), (0, 123)):
                s2 = run(exe, data, *args)
                if s2.raw != s.raw:
                    ng('%s: feeding in pieces %r gives a different screen' % (name, args))
        print('%d scenes, each also fed in 4 kinds of pieces' % n)
    print('OK' if fails == 0 else 'NG (%d)' % fails)
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
