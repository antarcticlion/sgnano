#!/usr/bin/env python3
"""Regression tests for SG BASIC, a POSIX Microsoft BASIC 6502 port.

Expected output is given as exact Python strings so that MS BASIC's
significant trailing spaces are visible and tested.
"""
import os
import pty
import re
import select
import signal
import socket as pysocket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.environ.get("BIN", os.path.join(ROOT, "sgbasic"))

CASES = [
    ("hello", '''\
10 PRINT "HELLO, WORLD!"
RUN
''', "HELLO, WORLD!\n"),

    ("numbers", '''\
PRINT 1
PRINT -1
PRINT 1/3
PRINT 0.5
PRINT 1E9
PRINT 1E-3
PRINT 123456789
PRINT 0
''', " 1 \n-1 \n .3333333 \n .5 \n 1E+09 \n 1E-03 \n 123456800 \n 0 \n"),

    ("operator precedence", '''\
PRINT 1+2*3
PRINT (1+2)*3
PRINT -2^2
PRINT 2^-3
PRINT 2^3^2
PRINT 7/2
PRINT NOT 0
PRINT 5 AND 3
PRINT 5 OR 3
PRINT 1=1
PRINT 2<>3
''', " 7 \n 9 \n-4 \n .125 \n 64 \n 3.5 \n-1 \n 1 \n 7 \n-1 \n-1 \n"),

    ("string functions", '''\
PRINT "AB"+"CD"
PRINT LEN("HELLO")
PRINT LEFT$("HELLO",2)
PRINT RIGHT$("HELLO",2)
PRINT MID$("HELLO",2,3)
PRINT ASC("A")
PRINT CHR$(66)
PRINT VAL("12.5XYZ")
PRINT STR$(42)
''', "ABCD\n 5 \nHE\nLO\nELL\n 65 \nB\n 12.5 \n 42\n"),

    ("control flow", '''\
10 FOR I=1 TO 3
20 IF I=2 THEN PRINT "TWO";:GOTO 40
30 PRINT I;
40 NEXT I
50 PRINT
60 GOSUB 100
70 ON 2 GOTO 80,90
80 PRINT "BAD"
90 PRINT "DONE"
95 END
100 RETURN
RUN
''', " 1 TWO 3 \nDONE\n"),

    ("arrays and data", '''\
10 DIM A(3),B$(2)
20 FOR I=0 TO 3:A(I)=I*2:NEXT I
30 B$(1)="X":B$(2)="Y"
40 DATA 10,20,"Z"
50 READ P,Q,R$
60 PRINT A(2);B$(1)+B$(2);P;Q;R$
RUN
''', " 4 XY 10  20 Z\n"),

    ("errors", '''\
10 PRINT 1/0
20 PRINT 1
RUN
NEXT I
PRINT 1+"A"
''', "?/0 ERROR IN 10\n?NF ERROR\n?TM ERROR\n"),

    ("DEF FN", '''\
10 DEF FNSQ(X)=X*X
20 PRINT FNSQ(5)
30 DEF FNADD(X)=X+1
40 PRINT FNADD(FNSQ(2))
RUN
''', " 25 \n 5 \n"),

    ("listing and crunching", '''\
10 A=1:IF A>=1 THEN PRINT "OK"
20 REM Hello
30 DATA 1,2
LIST
''', '10 A=1:IF A>=1 THEN PRINT "OK"\n20 REM Hello\n30 DATA 1,2\n'),

    ("INPUT", '''\
10 INPUT "NAME";N$
20 INPUT A,B
30 PRINT N$;A+B
RUN
ALICE
3,4
''', "NAME? ALICE\n? 3,4\nALICE 7 \n"),

    ("line editing", '''\
10 PRINT "A"
20 PRINT "B"
10
LIST
RUN
''', '20 PRINT "B"\nB\n'),

    ("STOP / CONT", '''\
10 FOR I=1 TO 3
20 PRINT I;
30 STOP
40 NEXT I
RUN
CONT
CONT
CONT
''', " 1 \nBREAK IN 30\n 2 \nBREAK IN 30\n 3 \nBREAK IN 30\n"),

    ("INKEY$ / INPUT$", '''\
10 PRINT "[";INKEY$;"]"
20 PRINT "[";INPUT$(3);"]"
RUN
ZABC
''', "[Z]\n[ABC]\n"),

    ("numeric output", '''\
PRINT 100000000.5
PRINT 999999999
PRINT 999999999.6
PRINT .01
PRINT .009999999
PRINT 1.23E+10
PRINT 100
PRINT 123.456
''', " 100000000 \n 1E+09 \n 1E+09 \n .01 \n 9.999999E-03 \n 1.23E+10 \n 100 \n 123.456 \n"),

    ("TAB / SPC / semicolon", '''\
PRINT TAB(5);"X"
PRINT "A";TAB(5);"B"
PRINT "A";SPC(3);"B"
PRINT "NO NEWLINE";
PRINT "AFTER"
''', "     X\nA    B\nA   B\nNO NEWLINEAFTER\n"),

    ("overflow", '''\
PRINT 2E38
PRINT "STILL ALIVE"
''', "?OV ERROR\nSTILL ALIVE\n"),

    ("direct mode and RUN", '''\
A=5
B=A+1
PRINT B
10 PRINT A
RUN
''', " 6 \n 0 \n"),

    ("SCREEN modes", '''\
SCREEN 0
SCREEN 1
SCREEN 2
PRINT "OK"
''', "OK\n"),

    ("token table round trip", '''\
10 IF A>=1 AND B<>2 THEN PRINT "X";:GOTO 10
20 REM lower Case: keep
30 DATA 1,Test,"A:B"
LIST
''', '10 IF A>=1 AND B<>2 THEN PRINT "X";:GOTO 10\n20 REM lower Case: keep\n30 DATA 1,Test,"A:B"\n'),

    ("R03 whole-word keywords", '''\
10 SCORE=5:TOTAL=2:PRINTX=1:FORMAT=3:ENDING=4
20 PRINT SCORE;TOTAL;PRINTX;FORMAT;ENDING
30 FOR I=1 TO 2:PRINT I;:NEXT I:PRINT
40 X#=2.5:PRINT X#
50 DEF FNSQ(X)=X*X:PRINT FNSQ(3); FN SQ(2)
60 PRINT "A";TAB(3);"B" ' a comment
RUN
''', " 5  2  1  3  4 \n 1  2 \n 2.5 \n 9  4 \nA  B\n"),

    ("R03 EXIT FUNCTION before ELSE", '''\
10 FUNCTION SIGN(BYVAL V)
20 IF V < 0 THEN SIGN = -1: EXIT FUNCTION ELSE SIGN = 1: EXIT FUNCTION
30 END FUNCTION
40 PRINT SIGN(-5); SIGN(5)
RUN
''', "-1  1 \n"),

    ("R03 a FUNCTION call inside a SUB argument", '''\
10 FUNCTION DS(BYVAL V) AS STRING
20 DS = "x" + MID$(STR$(V), 2)
30 END FUNCTION
40 SUB T(BYVAL S$, BYVAL N)
50 PRINT S$; N
60 END SUB
70 SUB P(BYVAL K)
80 T "p" + DS(K), 7
90 END SUB
100 P 2
RUN
''', "px2 7 \n"),

    ("R03 crunched forms are no longer keywords", '''\
10 FORI=1TO3
RUN
''', "?SN ERROR IN 10\n"),

    ("R03 ELSE goes to the nearest IF", '''\
10 A=1:B=0
20 IF A THEN IF B THEN PRINT "X" ELSE PRINT "Y" ELSE PRINT "Z"
30 A=0:IF A THEN IF B THEN PRINT "X" ELSE PRINT "Y" ELSE PRINT "Z"
40 print "lower" : rem keep Case
LIST 40
RUN
''', '40 PRINT "lower" : REM keep Case\nY\nZ\nlower\n'),

    ("IF false skips whole line", '''\
IF 0 THEN PRINT "BAD":PRINT "ALSO BAD"
PRINT "OK"
''', "OK\n"),

    ("string comparison", '''\
10 IF "ABC"<"ABD" THEN PRINT "LT"
20 IF "AB"<>"AB" THEN PRINT "BAD"
30 PRINT "END"
RUN
''', "LT\nEND\n"),

    ("negative STEP", '''\
10 FOR I=3 TO 1 STEP -1
20 PRINT I;
30 NEXT I
40 PRINT
RUN
''', " 3  2  1 \n"),

    ("ELSE and nested IF", '''\
10 A=0
20 IF A=1 THEN PRINT "YES" ELSE PRINT "NO"
30 IF A=0 THEN PRINT "ZERO"
40 IF A=1 THEN PRINT "A" ELSE IF A=0 THEN PRINT "B" ELSE PRINT "C"
50 IF 0 THEN 100 ELSE 200
60 PRINT "BAD"
70 END
100 PRINT "NO"
110 END
200 PRINT "TARGET"
RUN
''', "NO\nZERO\nB\nTARGET\n"),

    ("WHILE / WEND", '''\
10 I=0
20 WHILE I<3
30 J=0
40 WHILE J<2
50 PRINT I;J
60 J=J+1
70 WEND
80 I=I+1
90 WEND
100 WHILE 0
110 PRINT "BAD"
120 WEND
130 PRINT "OK"
RUN
''', " 0  0 \n 0  1 \n 1  0 \n 1  1 \n 2  0 \n 2  1 \nOK\n"),

    ("GW functions", '''\
PRINT FIX(-1.8);CINT(2.4)
PRINT "[";SPACE$(3);"]"
PRINT STRING$(3,"*")
PRINT HEX$(255);" ";OCT$(8)
PRINT INSTR("ABCABC","BC");INSTR(2,"ABCABC","BC")
''', "-1  2 \n[   ]\n***\nFF 10\n 2  2 \n"),

    ("SWAP / ERASE", '''\
10 DIM A(2),B$(2)
20 A(0)=1:A(1)=2:B$(0)="X":B$(1)="Y"
30 SWAP A(0),A(1)
40 SWAP B$(0),B$(1)
50 PRINT A(0);A(1);B$(0);B$(1)
60 ERASE A,B$
70 DIM A(1):PRINT A(0)
RUN
''', " 2  1 YX\n 0 \n"),

    ("OPTION BASE", '''\
10 OPTION BASE 1
20 DIM A(3)
30 A(1)=10:A(3)=30
40 PRINT A(1);A(3)
50 ERASE A
60 DIM A(2)
70 PRINT A(1);A(2)
RUN
''', " 10  30 \n 0  0 \n"),

    ("LINE INPUT", '''\
10 LINE INPUT "P";A$
20 PRINT "[";A$;"]"
RUN
hello, world
''', "P[hello, world]\n"),

    ("WRITE", '''\
10 WRITE "A",1,-2,3.5
20 WRITE
30 WRITE "X";"Y"
RUN
''', '"A", 1 ,-2 , 3.5 \n\n"X","Y"\n'),

    ("TRON / TROFF", '''\
10 TRON
20 A=1
30 PRINT A
40 TROFF
50 PRINT "END"
RUN
''', "[20][30] 1 \n[40]END\n"),

    ("RETURN / RESTORE line", '''\
10 GOSUB 100
20 RESTORE 200
30 READ A
40 PRINT A
50 END
100 PRINT "SUB"
110 RETURN 20
200 DATA 42
RUN
''', "SUB\n 42 \n"),

    ("CLEAR arguments / RANDOMIZE", '''\
CLEAR ,,1000
RANDOMIZE 123
A=RND(1)
RANDOMIZE 123
PRINT A=RND(1)
''', "-1 \n"),

    ("GW variable names", '''\
ABCDE=1:ABCDF=2:TOTAL=3
PRINT ABCDE;ABCDF;TOTAL
''', " 1  2  3 \n"),

    ("GW numeric types", '''\
A!=1/3:B#=1/3#:C%=2.7
PRINT A!;B#;C%
PRINT &H10;&O10
PRINT CSNG(1/3);CDBL(1/3)
DEFINT I:I=2.7:PRINT I
DEFDBL D:D=1/3#:PRINT D
DEFSTR S:S="A"+STR$(1):PRINT S
''', " .3333333  .3333333333333333  3 \n 16  8 \n .3333333  .3333333333721385 \n 3 \n .3333333333333333 \nA 1\n"),

    ("GW operators and relations", '''\
PRINT 7\\2;7 MOD 2
PRINT 5 XOR 3;5 EQV 3;5 IMP 3
PRINT 1=1;2<>3
''', " 3  1 \n 6 -7 -5 \n-1 -1 \n"),

    ("GW line number limit", '''\
65529 PRINT "MAX"
RUN
''', "MAX\n"),

    ("PRINT USING", '''\
PRINT USING "###.##";3.14159
PRINT USING "$$###.##";12.5
PRINT USING "##.##";-1.2
PRINT USING "**###.##";12.5
''', "  3.14\n  $12.50\n-1.20\n***12.50\n"),

    ("ON ERROR / ERR / ERL / RESUME", '''\
10 ON ERROR GOTO 100
20 PRINT 1/0
30 PRINT "AFTER"
40 END
100 PRINT ERR;ERL
110 RESUME NEXT
RUN
''', " 11  20 \nAFTER\n"),

    ("RESUME target and VARPTR", '''\
10 DIM A(2)
20 PRINT LEN(VARPTR$(A));VARPTR(A)>=0
30 ON ERROR GOTO 100
40 PRINT 1/0
50 PRINT "BAD"
60 END
100 PRINT ERR
110 RESUME 60
RUN
''', " 3 -1 \n 11 \n"),

    ("Type / Class / Sub / Function", '''\
10 Type Point
20 X As Integer
30 Y As Integer
40 Label As String
50 End Type
60 Class Counter
70 Public Value As Integer
80 Private Sub Class_Initialize()
90 Value = 10
100 End Sub
110 Public Sub Add(ByVal n As Integer)
120 Value = Value + n
130 End Sub
140 Public Function Get() As Integer
150 Get = Value
160 End Function
170 End Class
180 Dim P As Point
190 P.X = 3
200 P.Y = 4
210 P.Label = "P"
220 PRINT P.Label; P.X; P.Y
230 Dim C As New Counter
240 C.Add 5
250 PRINT C.Get(); C.Value
260 Dim A() As Integer
270 ReDim A(3)
280 A(1) = 7
290 ReDim Preserve A(5)
300 PRINT LBound(A); UBound(A); A(1)
310 Sub Inc(ByRef x As Integer)
320 x = x + 1
330 End Sub
340 Inc P.X
350 PRINT P.X
RUN
''', "P 3  4 \n 15  15 \n 0  5  7 \n 4 \n"),

    ("Machine class and modes 3-7", '''\
5 PRINT TypeName(Machine); VarType(Machine)
10 PRINT Machine.Mode; Machine.Width; Machine.Height; Machine.Bits
20 Machine.Mode = 3
30 PRINT Machine.Mode; Machine.Width; Machine.Height; Machine.Bits; Machine.Pages
40 Machine.PSet 1,1,7
50 PRINT Machine.PGet(1,1)
60 Machine.Mode = 7
70 PRINT Machine.Width; Machine.Height; Machine.Bits
80 Machine.PSet 5,5,42
90 PRINT Machine.PGet(5,5)
100 PRINT Machine.PadCount; Machine.PadConnected(0); Machine.MouseConnected; Machine.TabletConnected
110 PRINT Machine.TextCols; Machine.TextRows
120 Machine.LrPattern 0,1,1,5
130 PRINT Machine.LrReady; Machine.LrPattern(0,1,1)
RUN
''', "MACHINE 9 \n 1  640  480  16 \n 3  640  480  8  4 \n 7 \n 320  200  8 \n 42 \n 0  0  0  0 \n 80  25 \n 0 -1 \n"),

    ("Sound class", '''\
10 PRINT Sound.Channels; Sound.Opened
20 PRINT Sound.Open()
30 Sound.Wave 0, 3
40 Sound.Adsr 0, 0, 40, 100, 40
50 Sound.Volume 0, 100
60 Sound.NoteOn 0, 69, 110
70 PRINT Sound.Mode(0); Sound.Level(0); Sound.Phase(0)
80 Sound.SetMode 0, 3
90 PRINT Sound.Mode(0)
100 Sound.NoteOff 0
110 PRINT Sound.Playing; Sound.Paused; Sound.Position; Sound.Length
120 PRINT Sound.PcmOpen(22050, 1)
130 PRINT Sound.PcmPlay(0, "/no/such/file.raw")
140 PRINT Sound.PcmPlaying(0)
150 PRINT Sound.LastError
160 PRINT Sound.Sfx("/no/such/file.mid", 1)
170 PRINT Sound.LastError
RUN
''', " 4  0 \n-1 \n 0  0  0 \n 3 \n 0  0  0  1000 \n-1 \n 0 \n 0 \nsound file not found\n 0 \nsound file not found\n"),
]


def run_case(name, data, expected, args=None):
    cmd = [BIN, "-q"]
    if args:
        cmd += args
    try:
        p = subprocess.run(cmd, input=data.encode(), stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=5)
    except subprocess.TimeoutExpired:
        print(f"FAIL {name}: timeout")
        return False
    got = p.stdout.decode(errors="replace")
    if got != expected:
        print(f"FAIL {name}")
        print("  expected:", repr(expected))
        print("  got     :", repr(got))
        return False
    print(f"ok   {name}")
    return True


def file_io_case():
    name = "SAVE / LOAD"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "roundtrip.bas")
        data = f'''\
10 PRINT "FILE OK"
SAVE "{path}"
NEW
LOAD "{path}"
RUN
'''
        ok = run_case(name, data, "FILE OK\n")
        try:
            saved = open(path, "r", encoding="utf-8").read()
        except OSError:
            print("FAIL SAVE wrote no file")
            return False
        if saved != '10 PRINT "FILE OK"\n':
            print("FAIL saved text:", repr(saved))
            ok = False
        # missing file produces the host error but keeps BASIC alive
        data2 = 'LOAD "/no/such/basic-file"\nPRINT "ALIVE"\n'
        ok = run_case("LOAD missing file", data2,
                      "?FILE ERROR\nALIVE\n") and ok
        # RUN "file" loads and starts another program
        data3 = f'10 RUN "{path}"\n20 PRINT "BAD"\nRUN\n'
        ok = run_case("RUN file", data3, "FILE OK\n") and ok
        return ok


def long_error_case():
    return run_case("long error names", '10 PRINT 1/0\nRUN\n',
                    "?DIVISION BY ZERO ERROR IN 10\n",
                    args=["--long-errors"])


TIMING_RE = re.compile(r"EXECUTION TIME: [0-9]+\.[0-9]{3} SEC\n")


def run_startup_file(path, extra_args=None):
    cmd = [BIN, "-q"] + (extra_args or []) + [path]
    return subprocess.run(cmd, input=b"", stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, timeout=10)


def command_case():
    name = "COMMAND$ / SYSTEM"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "cmd.bas")
        with open(path, "w", encoding="utf-8") as f:
            f.write('10 PRINT COMMAND$: SYSTEM\n')
        p = subprocess.run([BIN, "-q", path, "hello", "world"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=10)
        if p.returncode != 0 or p.stdout != b"hello world\n":
            print(f"FAIL {name}: file args {p.returncode} {p.stdout!r}")
            return False
        p = subprocess.run([BIN, "-q", "-e", "PRINT COMMAND$: SYSTEM", "a", "b"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=10)
        if p.returncode != 0 or p.stdout != b"a b\n":
            print(f"FAIL {name}: -e args {p.returncode} {p.stdout!r}")
            return False
        with open(path, "w", encoding="utf-8") as f:
            f.write('10 SYSTEM 3\n')
        p = subprocess.run([BIN, "-q", path], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=10)
        if p.returncode != 3:
            print(f"FAIL {name}: SYSTEM 3 -> {p.returncode}")
            return False
        print(f"ok   {name}")
        return True


def bytecode_case():
    name = "bytecode -C / .sgb"
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "prog.bas")
        out = os.path.join(d, "prog.sgb")
        with open(src, "w", encoding="utf-8") as f:
            f.write('10 PRINT "BYTECODE"\n20 END\n')
        p = subprocess.run([BIN, "-C", "-o", out, src],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=10)
        if p.returncode != 0:
            print(f"FAIL {name}: compiler exit {p.returncode}")
            return False
        try:
            data = open(out, "rb").read()
        except OSError:
            print(f"FAIL {name}: no output file")
            return False
        if data[:8] != b"SGB03001":
            print(f"FAIL {name}: bad magic {data[:8]!r}")
            return False
        if len(data) < 32 or int.from_bytes(data[8:10], "little") != 32:
            print(f"FAIL {name}: bad header")
            return False
        try:
            q = run_startup_file(out)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: timeout")
            return False
        got = q.stdout.decode(errors="replace")
        if not got.startswith("BYTECODE\n") or not TIMING_RE.fullmatch(
                got[len("BYTECODE\n"):]):
            print(f"FAIL {name}: got {got!r}")
            return False

        # Functions, arrays, FOR/NEXT, ON ... GOSUB and DATA survive the
        # bytecode round trip.
        src2 = os.path.join(d, "complex.bas")
        out2 = os.path.join(d, "complex.sgb")
        with open(src2, "w", encoding="utf-8") as f:
            f.write('''\
10 DEF FNSQ(X)=X*X
20 DIM A(3)
30 FOR I=0 TO 2
40 A(I)=FNSQ(I)
50 NEXT I
60 ON 1 GOSUB 100
70 PRINT A(0);A(1);A(2)
80 END
100 PRINT "SUB"
110 RETURN
''')
        p = subprocess.run([BIN, "-C", "-o", out2, src2],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=10)
        if p.returncode != 0:
            print(f"FAIL {name}: complex compile failed")
            return False
        try:
            q = run_startup_file(out2)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: complex timeout")
            return False
        got = q.stdout.decode(errors="replace")
        expected = "SUB\n 0  1  4 \n"
        if not got.startswith(expected) or not TIMING_RE.fullmatch(
                got[len(expected):]):
            print(f"FAIL {name}: complex got {got!r}")
            return False

        # The built-in Machine class and OP_MACHINE survive the round trip.
        src3 = os.path.join(d, "machine.bas")
        out3 = os.path.join(d, "machine.sgb")
        with open(src3, "w", encoding="utf-8") as f:
            f.write('10 Machine.Mode = 3\n20 PRINT Machine.Mode; Machine.Width\n')
        p = subprocess.run([BIN, "-C", "-o", out3, src3],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=10)
        if p.returncode != 0:
            print(f"FAIL {name}: machine compile failed")
            return False
        try:
            q = run_startup_file(out3)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: machine timeout")
            return False
        got = q.stdout.decode(errors="replace")
        expected = " 3  640 \n"
        if not got.startswith(expected) or not TIMING_RE.fullmatch(
                got[len(expected):]):
            print(f"FAIL {name}: machine got {got!r}")
            return False

        # The Sound class and OP_SOUNDOBJ survive the round trip.
        src4 = os.path.join(d, "sound.bas")
        out4 = os.path.join(d, "sound.sgb")
        with open(src4, "w", encoding="utf-8") as f:
            f.write('10 Sound.Open\n20 PRINT Sound.Channels\n'
                    '30 Sound.Wave 0, 3\n40 Sound.NoteOn 0, 69, 100\n'
                    '50 PRINT Sound.Mode(0)\n')
        p = subprocess.run([BIN, "-C", "-o", out4, src4],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=10)
        if p.returncode != 0:
            print(f"FAIL {name}: sound compile failed")
            return False
        try:
            q = run_startup_file(out4)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: sound timeout")
            return False
        got = q.stdout.decode(errors="replace")
        expected = " 4 \n 0 \n"
        if not got.startswith(expected) or not TIMING_RE.fullmatch(
                got[len(expected):]):
            print(f"FAIL {name}: sound got {got!r}")
            return False

        # The Socket class and OP_SOCKETOBJ survive the round trip.
        src5 = os.path.join(d, "socket.bas")
        out5 = os.path.join(d, "socket.sgb")
        with open(src5, "w", encoding="utf-8") as f:
            f.write('10 Dim S As New Socket\n20 S.Timeout = 1500\n'
                    '30 PRINT TypeName(S)\n'
                    '40 PRINT S.Closed; S.Timeout\n')
        p = subprocess.run([BIN, "-C", "-o", out5, src5],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=10)
        if p.returncode != 0:
            print(f"FAIL {name}: socket compile failed")
            return False
        try:
            q = run_startup_file(out5)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: socket timeout")
            return False
        got = q.stdout.decode(errors="replace")
        expected = "SOCKET\n-1  1500 \n"
        if not got.startswith(expected) or not TIMING_RE.fullmatch(
                got[len(expected):]):
            print(f"FAIL {name}: socket got {got!r}")
            return False
        print(f"ok   {name}")
        return True


def sound_file_case():
    name = "Sound file playback"
    with tempfile.TemporaryDirectory() as d:
        mid = os.path.join(d, "x.mid")
        raw = os.path.join(d, "x.raw")
        with open(mid, "wb") as f:
            f.write(b"MThd\x00\x00\x00\x06\x00\x00\x00\x01\x00\x60")
        with open(raw, "wb") as f:
            f.write(b"\x01\x02\x03\x04")
        src = os.path.join(d, "sound.bas")
        with open(src, "w", encoding="utf-8") as f:
            f.write(f'10 PRINT Sound.Play("{mid}")\n'
                    f'20 PRINT Sound.Playing; Sound.Length\n'
                    '30 PRINT Sound.PcmOpen(22050, 1)\n'
                    f'40 PRINT Sound.PcmPlay(0, "{raw}", 0, 22050, 255, 255)\n'
                    '50 PRINT Sound.PcmPlaying(0)\n'
                    '60 Sound.PcmStop 0\n'
                    '70 PRINT Sound.PcmPlaying(0)\n')
        try:
            p = run_startup_file(src)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: timeout")
            return False
        got = p.stdout.decode(errors="replace")
        expected = "-1 \n-1  107 \n-1 \n-1 \n-1 \n 0 \n"
        if not got.startswith(expected) or not TIMING_RE.fullmatch(
                got[len(expected):]):
            print(f"FAIL {name}: got {got!r}")
            return False
        print(f"ok   {name}")
        return True


def socket_case():
    name = "Socket class"
    srv = pysocket.socket()
    srv.setsockopt(pysocket.SOL_SOCKET, pysocket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    port = srv.getsockname()[1]

    def serve():
        try:
            conn, _ = srv.accept()
            conn.sendall(b"hello\n")
            data = b""
            while b"\n" not in data:
                chunk = conn.recv(100)
                if not chunk:
                    break
                data += chunk
            conn.sendall(b"bye\n")
            conn.close()
        except OSError:
            pass
        finally:
            srv.close()

    th = threading.Thread(target=serve, daemon=True)
    th.start()
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "socket.bas")
        with open(path, "w", encoding="utf-8") as f:
            f.write(f'''\
10 Dim S As New Socket
20 S.Timeout = 3000
30 R = S.Connect("127.0.0.1", {port})
40 IF R = 0 THEN PRINT "FAIL"
50 PRINT S.Connected; S.PeerIP
60 PRINT S.ReadLine()
70 PRINT S.WriteLine("ping")
80 PRINT S.ReadLine()
90 S.Close
100 PRINT S.Closed
''')
        try:
            p = run_startup_file(path)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: timeout")
            return False
        finally:
            th.join(5)
    got = p.stdout.decode(errors="replace")
    expected = "-1 127.0.0.1\nhello\n 5 \nbye\n-1 \n"
    if not got.startswith(expected) or not TIMING_RE.fullmatch(
            got[len(expected):]):
        print(f"FAIL {name}: got {got!r}")
        return False
    print(f"ok   {name}")
    return True


def sgnano_examples_case():
    name = "sgnano BASIC samples"
    with tempfile.TemporaryDirectory() as d:
        for base in ("mandel", "hat", "m640", "machine", "lowres", "sound", "socket"):
            src = os.path.join(ROOT, "examples", "sgnano", base + ".bas")
            out = os.path.join(d, base + ".sgb")
            p = subprocess.run([BIN, "-C", "-o", out, src],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               timeout=30)
            if p.returncode != 0:
                print(f"FAIL {name}: {base} compile exit {p.returncode}")
                return False
            data = open(out, "rb").read(8) if os.path.exists(out) else b""
            if data != b"SGB03001":
                print(f"FAIL {name}: {base} bad magic {data!r}")
                return False
        print(f"ok   {name}")
        return True


def startup_expected(name, source, expected):
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "case.bas")
        with open(path, "w", encoding="utf-8") as f:
            f.write(source)
            f.flush()
        try:
            p = run_startup_file(path)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name}: timeout")
            return False
    got = p.stdout.decode(errors="replace")
    if not got.startswith(expected) or not TIMING_RE.fullmatch(
            got[len(expected):]):
        print(f"FAIL {name}: got {got!r}")
        return False
    print(f"ok   {name}")
    return True


def labels_case():
    source = '''\
start:
  x = 1
  if x = 1 then yes
  print "bad"
  goto done
yes:
  print "yes"
  gosub sub1
  goto done
sub1:
  print "sub"
  return
done:
  print "done"
'''
    return startup_expected("line-numberless labels", source,
                             "yes\nsub\ndone\n")


def mixed_number_case():
    source = '''\
10 PRINT "TEN"
PRINT "UNNUM"
20 GOTO 40
PRINT "BAD"
40 PRINT "FORTY"
'''
    return startup_expected("mixed numbered and unnumbered lines", source,
                             "TEN\nUNNUM\nFORTY\n")


def sequential_file_case():
    name = "sequential file I/O"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "seq.txt")
        source = f'''\
10 OPEN "O", #1, "{path}"
20 PRINT #1, "HELLO"; "WORLD"
30 WRITE #1, "A, B", 42, -3.5
40 CLOSE #1
50 OPEN "I", #1, "{path}"
60 INPUT #1, A$, B$
70 PRINT A$; "|"; B$
80 LINE INPUT #1, C$
90 PRINT C$
100 CLOSE #1
'''
        if not startup_expected(name, source,
                                'HELLOWORLD|\n"A, B", 42,-3.5\n'):
            return False
        try:
            with open(path, "r", encoding="utf-8") as f:
                saved = f.read()
        except OSError:
            print(f"FAIL {name}: no output file")
            return False
        if saved != 'HELLOWORLD\n"A, B", 42,-3.5\n':
            print(f"FAIL {name}: file content {saved!r}")
            return False
        print(f"ok   {name} content")
        return True


def editing_case():
    name = "AUTO / RENUM / DELETE / EDIT"
    data = '''\
AUTO 100,10
PRINT "A"
PRINT "B"

LIST
RENUM 200,100,10
LIST
DELETE 210
LIST
EDIT 200
PRINT "C"
LIST
'''
    expected = (
        '100 PRINT "A"\n'
        '110 PRINT "B"\n'
        '120 \n'
        '100 PRINT "A"\n'
        '110 PRINT "B"\n'
        '200 PRINT "A"\n'
        '210 PRINT "B"\n'
        '200 PRINT "A"\n'
        '200 PRINT "A"\n'
        '200 PRINT "C"\n'
    )
    return run_case(name, data, expected)


def renum_target_case():
    data = '''\
10 GOTO 30
20 PRINT "NO"
30 PRINT "YES"
RENUM 100,10,10
RUN
'''
    return run_case("RENUM rewrites targets", data, "YES\n")


def merge_case():
    name = "MERGE"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "merge.bas")
        with open(path, "w", encoding="utf-8") as f:
            f.write('15 PRINT "FIFTEEN"\n25 PRINT "TWENTYFIVE"\n')
        data = f'''\
10 PRINT "TEN"
20 PRINT "TWENTY"
MERGE "{path}"
LIST
RUN
'''
        expected = (
            '10 PRINT "TEN"\n'
            '15 PRINT "FIFTEEN"\n'
            '20 PRINT "TWENTY"\n'
            '25 PRINT "TWENTYFIVE"\n'
            'TEN\nFIFTEEN\nTWENTY\nTWENTYFIVE\n'
        )
        return run_case(name, data, expected)


def chain_case():
    name = "CHAIN / COMMON"
    with tempfile.TemporaryDirectory() as d:
        bpath = os.path.join(d, "next.bas")
        with open(bpath, "w", encoding="utf-8") as f:
            f.write('10 PRINT "B SEES X="; X\n20 END\n')
        source = f'''\
10 COMMON X
20 X = 77
30 CHAIN "{bpath}"
'''
        if not startup_expected(name, source, "B SEES X= 77 \n"):
            return False

        source2 = f'''\
10 X = 77
20 CHAIN "{bpath}"
'''
        if not startup_expected(name + " (no COMMON)", source2,
                                "B SEES X= 0 \n"):
            return False
        return True


def variant_case():
    data = '''\
DIM V AS VARIANT
PRINT TYPENAME(V); VARTYPE(V); ISEMPTY(V); ISNULL(V)
V = 42
PRINT TYPENAME(V); VARTYPE(V); V + 1
V = "HELLO"
PRINT TYPENAME(V); VARTYPE(V); V + "!"
V = Empty
PRINT ISEMPTY(V)
V = Null
PRINT TYPENAME(V); VARTYPE(V); ISNULL(V)
PRINT ISNULL(V + 1)
DIM A(2) AS VARIANT
A(0) = 7
A(1) = "S"
PRINT TYPENAME(A(0)); A(0); TYPENAME(A(1)); A(1); TYPENAME(A(2))
DEFVAR Z
PRINT TYPENAME(Z); Z
'''
    expected = (
        "Empty 0 -1  0 \n"
        "Single 4  43 \n"
        "String 8 HELLO!\n"
        "-1 \n"
        "Null 1 -1 \n"
        "-1 \n"
        "Single 7 StringSEmpty\n"
        "Empty 0 \n"
    )
    return run_case("Variant", data, expected)


def platform_case():
    data = '''\
PRINT LEN(ENVIRON$("PATH"))>0
PRINT LEN(DATE$)=10
PRINT TIMER>=0
PRINT CSRLIN
PRINT LPOS(0)
'''
    expected = "-1 \n-1 \n-1 \n 1 \n 0 \n"
    return run_case("platform functions", data, expected)


def platform_file_case():
    name = "platform file statements"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "sub")
        data = f'''\
MKDIR "{path}"
CHDIR "{path}"
OPEN "O", #1, "X.TXT"
PRINT #1, "Y"
CLOSE #1
FILES
KILL "X.TXT"
CHDIR ".."
RMDIR "{os.path.basename(path)}"
PRINT "PLATFORM OK"
'''
        if not run_case(name, data, "X.TXT\nPLATFORM OK\n"):
            return False
        return not os.path.exists(path)


def autorun_case():
    name = "automatic file run and timing"
    with tempfile.TemporaryDirectory() as d:
        cases = [
            ("natural end", '10 PRINT "AUTO"\n', "AUTO\n"),
            ("END", '10 PRINT "AUTO"\n20 END\n', "AUTO\n"),
            ("open line", '10 PRINT "AUTO";\n', "AUTO\n"),
        ]
        for label, source, expected in cases:
            path = os.path.join(d, label.replace(" ", "_") + ".bas")
            with open(path, "w", encoding="utf-8") as f:
                f.write(source)
            try:
                p = run_startup_file(path)
            except subprocess.TimeoutExpired:
                print(f"FAIL {name} ({label}): timeout")
                return False
            got = p.stdout.decode()
            if not got.startswith(expected) or not TIMING_RE.fullmatch(
                    got[len(expected):]):
                print(f"FAIL {name} ({label}): got {got!r}")
                return False

        # -r is still accepted for compatibility.
        path = os.path.join(d, "compat.bas")
        with open(path, "w", encoding="utf-8") as f:
            f.write('10 PRINT "AUTO"\n')
        try:
            p = run_startup_file(path, ["-r"])
        except subprocess.TimeoutExpired:
            print(f"FAIL {name} (-r): timeout")
            return False
        got = p.stdout.decode()
        if not got.startswith("AUTO\n") or not TIMING_RE.fullmatch(
                got[len("AUTO\n"):]):
            print(f"FAIL {name} (-r): got {got!r}")
            return False

        # STOP is not a normal end, so no timing line is printed.
        path = os.path.join(d, "stop.bas")
        with open(path, "w", encoding="utf-8") as f:
            f.write('10 PRINT "STOPPED"\n20 STOP\n')
        try:
            p = run_startup_file(path)
        except subprocess.TimeoutExpired:
            print(f"FAIL {name} (STOP): timeout")
            return False
        got = p.stdout.decode()
        if got != "STOPPED\nBREAK IN 20\n":
            print(f"FAIL {name} (STOP): got {got!r}")
            return False

        print(f"ok   {name}")
        return True


def banner_case():
    name = "startup banner"
    pid, fd = pty.fork()
    if pid == 0:
        os.execv(BIN, [BIN])

    got = b""
    exited = False
    deadline = time.time() + 5
    try:
        while time.time() < deadline:
            r, _, _ = select.select([fd], [], [], 0.1)
            if not r:
                continue
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            got += chunk
            if b"OK\n" in got or b"OK\r\n" in got:
                break

        try:
            os.write(fd, b"\x04")
        except OSError:
            pass

        for _ in range(50):
            done, _ = os.waitpid(pid, os.WNOHANG)
            if done == pid:
                exited = True
                break
            time.sleep(0.02)
    finally:
        if not exited:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            try:
                os.waitpid(pid, 0)
            except ChildProcessError:
                pass
        os.close(fd)

    text = got.decode(errors="replace").replace("\r\n", "\n")
    expected = ("SG BASIC Rev03.001\n"
                "Copyright (C) antarcticlion. 2026\n"
                " Copyright (C) Microsoft 1978, 1983\n"
                "OK\n")
    if not text.startswith(expected):
        print(f"FAIL {name}: got {text!r}")
        return False
    print(f"ok   {name}")
    return True


def random_file_case():
    name = "random file I/O"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "random.dat")
        data = f'''\
10 OPEN "{path}" FOR RANDOM AS #1 LEN=16
20 FIELD #1, 4 AS A$, 4 AS B$
30 LSET A$="ABC":RSET B$="XYZ"
40 PUT #1,1
50 LSET A$="DEF":LSET B$="123"
60 GET #1,1
70 PRINT "[";A$;"]";"[";B$;"]"
80 CLOSE #1
RUN
'''
        ok = run_case(name, data, "[ABC ][ XYZ]\n")
        path2 = os.path.join(d, "random2.dat")
        data2 = f'''\
10 OPEN "{path2}" FOR RANDOM AS #1 LEN=8
20 FIELD #1, 2 AS I$, 4 AS S$
30 LSET I$=MKI$(1234):LSET S$="TEST"
40 PUT #1,1
50 LSET I$=MKI$(0):LSET S$=""
60 GET #1,1
70 PRINT CVI(I$);S$;LOC(1);LOF(1);EOF(1)
80 GET #1,2
90 PRINT EOF(1)
100 CLOSE #1
RUN
'''
        return run_case("random field/MBF", data2,
                        " 1234 TEST 1  8  0 \n-1 \n") and ok


def tty_exit_case():
    name = "file run exits without REPL"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "tty.bas")
        with open(path, "w", encoding="utf-8") as f:
            f.write('10 PRINT "TTY"\n')

        pid, fd = pty.fork()
        if pid == 0:
            os.execv(BIN, [BIN, "-q", path])

        got = b""
        exited = False
        deadline = time.time() + 5
        try:
            while time.time() < deadline:
                done, _ = os.waitpid(pid, os.WNOHANG)
                if done == pid:
                    exited = True
                    break
                r, _, _ = select.select([fd], [], [], 0.1)
                if not r:
                    continue
                try:
                    chunk = os.read(fd, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                got += chunk

            # The pty can report EOF just before waitpid() notices the exit.
            for _ in range(50):
                if exited:
                    break
                done, _ = os.waitpid(pid, os.WNOHANG)
                if done == pid:
                    exited = True
                    break
                time.sleep(0.02)

            # Drain output that may still be buffered in the pty.
            while True:
                r, _, _ = select.select([fd], [], [], 0.05)
                if not r:
                    break
                try:
                    chunk = os.read(fd, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                got += chunk
        finally:
            if not exited:
                try:
                    os.kill(pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                try:
                    os.waitpid(pid, 0)
                except ChildProcessError:
                    pass
            os.close(fd)

        if not exited:
            print(f"FAIL {name}: interpreter did not exit")
            return False

        text = got.decode(errors="replace").replace("\r\n", "\n")
        if not text.startswith("TTY\n") or "EXECUTION TIME:" not in text:
            print(f"FAIL {name}: got {text!r}")
            return False
        print(f"ok   {name}")
        return True


def mandel_case():
    name = "Mandelbrot benchmark"
    path = os.path.join(ROOT, "examples", "mandel.bas")
    try:
        p = run_startup_file(path)
    except subprocess.TimeoutExpired:
        print(f"FAIL {name}: timeout")
        return False
    got = p.stdout.decode()
    lines = got.splitlines()
    timing = lines[-1] if lines else ""
    if not TIMING_RE.fullmatch(timing + "\n"):
        print(f"FAIL {name}: missing timing line: {got[-80:]!r}")
        return False
    pattern = lines[:-1]
    if len(pattern) != 22 or any(len(line) != 64 for line in pattern):
        print(f"FAIL {name}: unexpected output shape")
        return False
    print(f"ok   {name}")
    return True


def main():
    if not os.access(BIN, os.X_OK):
        print(f"binary not found: {BIN}")
        return 1
    ok = True
    for name, data, expected in CASES:
        ok = run_case(name, data, expected) and ok
    ok = file_io_case() and ok
    ok = random_file_case() and ok
    ok = labels_case() and ok
    ok = mixed_number_case() and ok
    ok = sequential_file_case() and ok
    ok = editing_case() and ok
    ok = renum_target_case() and ok
    ok = merge_case() and ok
    ok = chain_case() and ok
    ok = variant_case() and ok
    ok = platform_case() and ok
    ok = platform_file_case() and ok
    ok = command_case() and ok
    ok = bytecode_case() and ok
    ok = sound_file_case() and ok
    ok = socket_case() and ok
    ok = sgnano_examples_case() and ok
    ok = long_error_case() and ok
    ok = autorun_case() and ok
    ok = banner_case() and ok
    ok = tty_exit_case() and ok
    ok = mandel_case() and ok
    print("PASS" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
