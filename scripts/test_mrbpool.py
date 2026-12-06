#!/usr/bin/env python3
# 2 つの mruby を、それぞれ別の 512KB のヒープから動かすホスト試験（2026-10-29）。
# mruby 4.0 の mrb_basic_alloc_func は呼び手を渡さないので、ポインタの番地で持ち主のプールを選ぶ。
# TLSF のプールは mrbc_alloc_pool / mrbc_alloc_set_pool で切り替える（mruby/c の alloc.c に足した口）。
# ここで確かめるのは VM と割り当て器の共存まで。Machine / File などの C の束ね（グローバル）はまだ 1 つ。
import os, subprocess, sys
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
MR = os.path.join(ROOT, 'build_mruby')
SRC = os.path.join(MR, 'mruby-4.0.0')
OUT = os.path.join(MR, 'out', 'hosttest')
DEFS = ['-DMRB_UTF8_STRING', '-DMRB_NO_BOXING', '-DMRB_NO_STDIO', '-DMRB_INT32', '-DMRB_USE_TASK_SCHEDULER']


def main():
    lib = os.path.join(OUT, 'lib', 'libmruby.a')
    if not os.path.exists(lib):
        print(f'NG  {lib} is missing (run tools/mruby/build.sh)')
        sys.exit(1)
    exe = os.path.join(MR, 'host_mrbpool')
    inc = [os.path.join(OUT, 'include'), os.path.join(SRC, 'include'),
           os.path.join(SRC, 'mrbgems/mruby-task/include'), os.path.join(ROOT, 'src/ruby/hal'),
           os.path.join(ROOT, 'third_party/mrubyc/src')]
    cmd = ['gcc', '-O1', '-g', '-w'] + DEFS + ['-I' + i for i in inc] + [
        os.path.join(ROOT, 'scripts/host_mrbpool/main.c'),
        os.path.join(ROOT, 'third_party/mrubyc/src/alloc.c'), lib, '-lm', '-o', exe]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print(r.stdout + r.stderr)
        sys.exit(1)
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    print(r.stdout, end='')
    if r.stderr.strip():
        print(r.stderr, end='')
    ok = r.returncode == 0 and 'errors 0' in r.stdout
    print('OK' if ok else 'NG')
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
