#!/usr/bin/env python3
"""scripts/check_style.py の試験（2026-11-30）。

コーディングルールの検査器そのものを、小さな C の断片で試す。
  - 括弧の規則（firmware_codingrule.md §5）の良い例・悪い例
  - 1 行 1 文、中括弧、タブ、行末の空白、80 桁
  - #if とマクロの本体は対象外
  - 宣言（関数ポインタ・配列）を式と間違えない
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CHECK = os.path.join(HERE, 'check_style.py')
fails = 0


def check(ok, name):
    global fails
    print(('  OK  ' if ok else '  NG  ') + name)
    if not ok:
        fails += 1


def run(src, *args):
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, 't.c')
        with open(path, 'w', encoding='utf-8') as f:
            f.write(src)
        r = subprocess.run(
            [sys.executable, CHECK, path, *args],
            capture_output=True, text=True,
        )
        return r


def expect_ok(name, src):
    r = run(src)
    check(r.returncode == 0, name + ('\n' + r.stdout + r.stderr if r.returncode else ''))


def expect_ng(name, src, *needles):
    r = run(src)
    out = r.stdout + r.stderr
    ok = r.returncode == 1 and all(n in out for n in needles)
    check(ok, name + ('' if ok else '\n' + out))


def main():
    # 良い例
    expect_ok('括弧の規則に合う関数', '''\
static int f(int a, int b) {
    int x = ((a + b));
    if ((a > 0)) {
        x = ((x + 1));
    }
    for ((x = 0); (x < a); (x++)) {
        x = ((x + b));
    }
    return ((x + 1));
}
''')
    expect_ok('負の定数と単項の括弧', '''\
static int f(int a) {
    if ((a < 0)) {
        return -1;
    }
    if ((a == 0)) {
        return -ENOMEM;
    }
    return (-a);
}
''')
    expect_ok('#if とマクロは対象外', '''\
#define FOO(a, b) ((a) + (b))
#if (A && B)
#endif
static int x = ((a + b));
''')
    expect_ok('宣言の配列は添字と間違えない', '''\
static int a[N + 1];
static foo_t b[N + 1];
struct foo c[N + 1];
''')
    expect_ok('関数の宣言・関数ポインタは呼び出しと間違えない', '''\
static void f(void) {
    g((a + b));
}
typedef void (*fn_t)(void *p);
static int h(int a) {
    return ((a + 1));
}
''')

    # 括弧
    expect_ng('代入の右辺に演算の括弧がない', '''\
static void f(int a, int b) {
    int x = a + b;
}
''', 'paren.op', '+')
    expect_ng('代入の右辺の式全体の括弧がない', '''\
static void f(int a, int b) {
    int x = (a + b);
}
''', 'paren.whole')
    expect_ng('単項の括弧がない', '''\
static void f(int a) {
    int x = -a;
}
''', 'paren.op', '-')
    expect_ng('単項だけの式を二重に囲んでいる', '''\
static void f(int a) {
    int x = ((-a));
}
''', 'paren.extra')
    expect_ng('if の条件に演算の括弧がない', '''\
static void f(int a) {
    if (a > 0) {
        g();
    }
}
''', 'paren.op', '>')
    expect_ng('if の条件を二重に囲んでいる', '''\
static void f(int a) {
    if (((a > 0))) {
        g();
    }
}
''', 'paren.extra')
    expect_ok('if の && と各比較の括弧', '''\
static void f(int a, int b) {
    if (((a > 0) && (b < 10))) {
        g();
    }
}
''')
    expect_ng('if の && の括弧がない', '''\
static void f(int a, int b) {
    if ((a > 0) && (b < 10)) {
        g();
    }
}
''', 'paren.op', '&&')
    expect_ng('引数に演算の括弧がない', '''\
static void f(int a, int b) {
    g(a + b);
}
''', 'paren.op', '+')
    expect_ng('引数を二重に囲んでいる', '''\
static void f(int a, int b) {
    g(((a + b)));
}
''', 'paren.extra')
    expect_ng('添字に演算の括弧がない', '''\
static void f(int i) {
    g(a[i + 1]);
}
''', 'paren.op', '+')
    expect_ng('添字を二重に囲んでいる', '''\
static void f(int i) {
    g(a[((i + 1))]);
}
''', 'paren.extra')
    expect_ng('for の節の代入に括弧がない', '''\
static void f(int n) {
    int i;
    for (i = 0; (i < n); (i++)) {
        g(i);
    }
}
''', 'paren.op', '=')
    expect_ng('sizeof のオペランドの演算に括弧がない', '''\
static void f(int a, int b) {
    int x = sizeof(a + b);
}
''', 'paren.op', '+')
    expect_ng('sizeof の単項を二重に囲んでいる', '''\
static void f(int a) {
    int x = sizeof((*p));
}
''', 'paren.extra')
    expect_ng('キャストのオペランドの単項に括弧がない', '''\
static void f(int a) {
    int x = (uint32_t)-a;
}
''', 'paren.op', '-')
    expect_ok('sizeof の単項・演算とキャスト', '''\
static void f(int a, int b) {
    int x = sizeof(*p);
    int y = sizeof((a + b));
    int z = (uint32_t)(a + b);
}
''')
    expect_ok('case の式全体の括弧', '''\
static void f(int x) {
    switch (x) {
    case ((A + B)):
        break;
    }
}
''')
    expect_ng('case の式全体の括弧がない', '''\
static void f(int x) {
    switch (x) {
    case (A + B):
        break;
    }
}
''', 'paren.whole')
    expect_ok('初期化子の式全体の括弧', '''\
static struct foo x = {
    .a = ((a + b)),
};
''')
    expect_ng('初期化子の式全体の括弧がない', '''\
static struct foo x = {
    .a = (a + b),
};
''', 'paren.whole')

    # 見た目
    expect_ng('中括弧のない if の本体', '''\
static void f(int x, int a, int b) {
    if (x)
        g(a + b);
}
''', 'paren.op', '+')
    expect_ok('中括弧のない if の本体（括弧あり）', '''\
static void f(int x, int a, int b) {
    if (x)
        g((a + b));
}
''')
    expect_ng('1 行の if', '''\
static void f(int x) {
    if (x) return;
}
''', 'style.one_line')
    expect_ng('1 行に複数の文', '''\
static void f(void) {
    a = 1; b = 2;
}
''', 'style.multi_stmt')
    expect_ng('関数の開き括弧が次の行', '''\
static void f(void)
{
    g();
}
''', 'style.brace')
    expect_ng('else が次の行', '''\
static void f(int x) {
    if (x) {
        g();
    }
    else {
        g();
    }
}
''', 'style.else')
    expect_ok('do-while', '''\
static void f(int x) {
    do {
        g();
    } while ((x > 0));
}
''')
    expect_ng('do-while の while が次の行', '''\
static void f(int x) {
    do {
        g();
    }
    while ((x > 0));
}
''', 'style.while')

    r = run('int x;\t\nint y;   \n' + 'a' * 90 + '\n')
    out = r.stdout + r.stderr
    check(r.returncode == 1 and 'style.tab' in out and 'style.trailing' in out
          and 'style.long' in out, 'タブ・行末の空白・80 桁超過')

    r = run('// style:allow-long-line\n' + 'a' * 90 + '\n')
    check(r.returncode == 0, 'style:allow-long-line で長い行を許す')

    # 使い方
    r = subprocess.run([sys.executable, CHECK], capture_output=True, text=True)
    check(r.returncode == 2 and '--all' in r.stderr, '引数なしは使い方を出して終わる')

    print()
    if fails:
        print(f'NG ({fails})')
        return 1
    print('OK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
