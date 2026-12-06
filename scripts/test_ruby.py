#!/usr/bin/env python3
"""mruby/c とコンパイラのホスト試験（2026-10-11、SPEC_mruby.md）。
src/ruby/rbcore.c と third_party/ をホストでビルドし、ソース -> バイトコード -> 実行の出力を期待値と比べる。
.mrb（ホストでコンパイルして書き出したもの）を読んで走らせる経路も試す。"""
import os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TP = os.path.join(ROOT, 'third_party')
OUT = os.path.join(ROOT, 'build_host_ruby')

def defines(name='defines.txt'):
    d = []
    for line in open(os.path.join(ROOT, 'src/ruby', name), encoding='utf-8'):
        line = line.split('#', 1)[0].strip()
        if line: d.append('-D' + line)
    return d

def build():
    os.makedirs(OUT, exist_ok=True)
    exe = os.path.join(OUT, 'host_ruby')
    own = [os.path.join(ROOT, 'scripts/host_ruby/main.c'), os.path.join(ROOT, 'src/ruby/rbcore.c'), os.path.join(ROOT, 'src/ruby/rblibc.c'),
           os.path.join(ROOT, 'src/ruby/rbfile.c'), os.path.join(ROOT, 'src/ruby/rbpath.c'), os.path.join(ROOT, 'scripts/host_ruby/rbfs_host.c'),
           os.path.join(ROOT, 'src/ruby/rbmachine.c'), os.path.join(ROOT, 'scripts/host_ruby/rbmach_host.c')]
    tp = []
    for d in ('mrubyc/src', 'mruby-compiler2/src'):
        p = os.path.join(TP, d); tp += [os.path.join(p, f) for f in sorted(os.listdir(p)) if f.endswith('.c')]
    for dp, _, fs in os.walk(os.path.join(TP, 'prism/src')):
        tp += [os.path.join(dp, f) for f in sorted(fs) if f.endswith('.c')]
    srcs = own + tp
    inc = ['-I' + os.path.join(ROOT, 'scripts/host_ruby/hal'), '-I' + os.path.join(ROOT, 'src/ruby'), '-I' + os.path.join(ROOT, 'src'),
           '-I' + os.path.join(TP, 'mrubyc/src'), '-I' + os.path.join(TP, 'mruby-compiler2/include'),
           '-I' + os.path.join(TP, 'prism/include')]
    newest = max(os.path.getmtime(s) for s in srcs + [os.path.join(ROOT, 'src/ruby', f) for f in ('defines.txt', 'defines_tp.txt')])
    if os.path.exists(exe) and os.path.getmtime(exe) > newest: return exe
    # 本体と同じく、取り込んだソースだけ libc の関数を rblibc.c へ付け替える（自前の strtod などをここでも試す）
    objdir = os.path.join(OUT, 'obj'); os.makedirs(objdir, exist_ok=True)
    base = ['gcc', '-O1', '-g', '-w', '-DMRBC_NO_TIMER'] + defines() + inc
    objs = []
    for i, src in enumerate(srcs):
        o = os.path.join(objdir, f'{i}.o')
        extra = defines('defines_tp.txt') if src in tp else []
        r = subprocess.run(base + extra + ['-c', src, '-o', o], capture_output=True, text=True)
        if r.returncode: print(src, r.stderr[-3000:]); sys.exit('build failed')
        objs.append(o)
    r = subprocess.run(['gcc', '-o', exe] + objs + ['-lm'], capture_output=True, text=True)
    if r.returncode: print(r.stderr[-3000:]); sys.exit('link failed')
    return exe

CASES = [
    ("puts 'hello'", "hello\n"),
    ("p 1 + 2 * 3", "7\n"),
    ("a = [3, 1, 2].sort.map { |x| x * 10 }\np a", "[10, 20, 30]\n"),
    ("h = {a: 1, 'b' => 2}\np h[:a], h['b']", "1\n2\n"),
    ("def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)\nputs fib(20)", "6765\n"),
    ("class Foo\n  def initialize(x) = @x = x\n  def to_s = \"Foo(#{@x})\"\nend\nputs Foo.new(42).to_s", "Foo(42)\n"),
    ("s = ''\n5.times { |i| s << i.to_s }\nputs s", "01234\n"),
    ("puts 'あいう'.size\nputs 'あいう'.reverse", "3\nういあ\n"),
    ("puts 10.0 / 4\nputs Math.sqrt(16.0)", "2.5\n4.0\n"),
    ("begin\n  raise 'boom'\nrescue => e\n  puts \"rescued #{e.message}\"\nend", "rescued boom\n"),
    ("x = 0\n(1..5).each { |i| x += i }\nputs x", "15\n"),   # mruby/c の Range に reduce は無い
    ("puts [1, 2, 3].sum rescue puts 'no sum'", None),
    # 自前の strtod（src/ruby/rblibc.c）: 浮動小数点のリテラルと String#to_f
    ("p 1.5e3, 0.1 + 0.2 == 0.30000000000000004, 1e-5, -2.5", "1500.0\ntrue\n1e-05\n-2.5\n"),
    ("p '3.25'.to_f, '12abc'.to_i, '1F'.to_i(16), ' -7'.to_i", "3.25\n12\n31\n-7\n"),     # 入っているかどうかだけ（落ちないこと）
]

def run(exe, *args):
    return subprocess.run([exe] + list(args), capture_output=True, text=True, timeout=60)

def main():
    exe = build()
    ok = 0
    with tempfile.TemporaryDirectory() as td:
        for i, (src, want) in enumerate(CASES):
            rb = os.path.join(td, f't{i}.rb'); open(rb, 'w', encoding='utf-8').write(src + '\n')
            r = run(exe, 'run', rb)
            if r.returncode != 0 or (want is not None and r.stdout != want):
                print(f'NG case {i}: {src!r}\n  want {want!r}\n  got  {r.stdout!r} rc={r.returncode} {r.stderr.strip()}'); continue
            # 同じものを .mrb に書き出して、バイトコードから走らせる経路も
            mrb = os.path.join(td, f't{i}.mrb')
            r2 = run(exe, 'mrbc', rb, mrb)
            r3 = run(exe, 'run', mrb)
            if r2.returncode or r3.stdout != r.stdout:
                print(f'NG case {i} (.mrb): {r3.stdout!r} rc={r2.returncode}/{r3.returncode}'); continue
            ok += 1
        # 構文の誤りは理由を返す
        bad = os.path.join(td, 'bad.rb'); open(bad, 'w').write('def x(\n  puts 1\n')
        r = run(exe, 'run', bad)
        syn = r.stdout.startswith('SyntaxError:')
        print(('OK' if syn else 'NG') + f'  syntax error is reported: {r.stdout.strip()[:100]}')
        # 深すぎる入れ子は断る（スタックを食い尽くさない）
        deep = os.path.join(td, 'deep.rb'); open(deep, 'w').write('x = ' + '[' * 200 + ']' * 200 + '\n')
        r = run(exe, 'run', deep)
        deep_ok = r.returncode in (0, 1) and r.returncode != -11
        print(('OK' if deep_ok else 'NG') + f'  deep nesting refused: rc={r.returncode} {r.stdout.strip()[:80]}')
        # ファイル操作（SPEC_rubyfile.md）: samples/ruby/fileio.rb をホストのフォルダ（ドライブ A）で走らせ、期待した出力と比べる
        os.makedirs(os.path.join(td, 'drv', 'A')); os.makedirs(os.path.join(td, 'drv', 'R'))
        open(os.path.join(td, 'drv', 'R', 'ro.txt'), 'w').write('read only\n')
        env = dict(os.environ, RBFS_HOST_ROOT=os.path.join(td, 'drv'), RBFS_HOST_CWD='A:/')
        r = subprocess.run([exe, 'run', os.path.join(ROOT, 'samples/ruby/fileio.rb')], capture_output=True, text=True, timeout=60, env=env)
        want = open(os.path.join(ROOT, 'scripts/host_ruby/fileio.expected'), encoding='utf-8').read()
        fio_ok = r.returncode == 0 and r.stdout == want and not os.listdir(os.path.join(td, 'drv', 'A'))
        if not fio_ok:
            import difflib
            print(''.join(difflib.unified_diff(want.splitlines(True), r.stdout.splitlines(True), 'want', 'got')), r.stderr[-500:])
        print(('OK' if fio_ok else 'NG') + '  file I/O (samples/ruby/fileio.rb)')
        # 読み出し専用のドライブ（R:）へ書くと EROFS
        ro = os.path.join(td, 'ro.rb')
        open(ro, 'w').write('p File.read("R:/ro.txt")\nbegin\n  File.write("R:/x.txt", "x")\nrescue Errno::EROFS\n  puts "EROFS ok"\nend\n')
        r = subprocess.run([exe, 'run', ro], capture_output=True, text=True, timeout=60, env=env)
        ro_ok = r.stdout == '"read only\\n"\nEROFS ok\n'
        print(('OK' if ro_ok else 'NG') + f'  read-only drive: {r.stdout!r}')
        # Machine・Machine::FrameBuffer（2026-10-11）: 全メソッドを試すサンプルが all ok、絵のサンプルが最後まで走る（FB は PPM に書き出す）
        mach_ok = True
        for name, last in (('machine', 'all ok'), ('mandel640', 'done'), ('hat', 'done'), ('demo', '          --- end of demo ---'), ('flip', None)):
            env2 = dict(env, RBM_PPM=os.path.join(td, name + '.ppm'))
            r = subprocess.run([exe, 'run', os.path.join(ROOT, 'samples/ruby', name + '.rb')], capture_output=True, text=True, timeout=120, env=env2)
            lines = [l for l in r.stdout.splitlines() if not l.startswith('[heap]')]
            good = r.returncode == 0 and lines and (lines[-1] == last if last else lines[-1].endswith('frames in 15 s')) and not any(l.startswith('NG') for l in lines) and os.path.getsize(env2['RBM_PPM']) > 900000
            mach_ok = mach_ok and good
            print(('OK' if good else 'NG') + f'  Machine sample {name}.rb' + ('' if good else f': {r.stdout[-300:]!r} {r.stderr[-300:]!r}'))
    print(f'{ok}/{len(CASES)} cases')
    if ok != len(CASES) or not syn or not deep_ok or not fio_ok or not ro_ok or not mach_ok: sys.exit(1)
    print('OK')

if __name__ == '__main__':
    main()
