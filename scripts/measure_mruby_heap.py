#!/usr/bin/env python3
# mruby のヒープの最高水位をホストで測る（2026-10-29）。本体と同じ TLSF の割り当て器を、
# ホストの配列の上で使う（scripts/host_mruby/main.c の HEAP_KB）。ヒープの初期サイズを決めるための道具で、
# 試験ではない（scripts/test_all.sh には入れない）。
#   python3 scripts/measure_mruby_heap.py [--kb 1024] [script.rb ...]
import importlib.util, os, re, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DEFAULT = ['hello', 'demo', 'bench', 'fs_compat', 'fileio', 'regexp', 'mode3', 'mode456', 'mode7']


def build():
    spec = importlib.util.spec_from_file_location('test_mruby', os.path.join(HERE, 'test_mruby.py'))
    tm = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tm)
    return tm.build()


def run(exe, script, kb, td):
    drv = os.path.join(td, 'drv')
    os.makedirs(os.path.join(drv, 'A'), exist_ok=True)
    env = dict(os.environ, RBFS_HOST_ROOT=drv, RBFS_HOST_CWD='A:/', HEAP_KB=str(kb))
    return subprocess.run([exe, 'run', script], capture_output=True, text=True, timeout=120, env=env, cwd=td)


def main():
    args = sys.argv[1:]
    kb = 1024
    if args[:1] == ['--kb']:
        kb = int(args[1]); args = args[2:]
    names = args or DEFAULT
    exe = build()
    if not exe:
        sys.exit(1)
    print(f'heap {kb} KB, peak in bytes (used at the end in parentheses)')
    for name in names:
        script = name if os.path.exists(name) else os.path.join(ROOT, 'samples/ruby', name + '.rb')
        with tempfile.TemporaryDirectory() as td:
            r = run(exe, script, kb, td)
        m = re.search(r'\[heap\] total (\d+) used (\d+) free (\d+) frags (\d+) peak (\d+)', r.stderr)
        ab = re.search(r'\[heap\] ABORT .* used (\d+) free (\d+) peak (\d+)', r.stderr)
        label = os.path.basename(script)
        if ab:
            print(f'  {label:16s} ABORT free={int(ab.group(2)):7d} peak={int(ab.group(3)):7d}')
        elif m:
            print(f'  {label:16s} peak={int(m.group(5)):7d} (used={int(m.group(2)):7d}, free={int(m.group(3)):7d}, frags={int(m.group(4)):3d})')
        else:
            last = (r.stdout.strip().splitlines() or [''])[-1]
            print(f'  {label:16s} rc={r.returncode} no heap line: {last[:60]!r}')


if __name__ == '__main__':
    main()
