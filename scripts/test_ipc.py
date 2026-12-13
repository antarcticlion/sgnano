#!/usr/bin/env python3
"""POSIX IPC に倣う層（src/ipc/ipc.c）をホストで確かめる（2026-12-12）。

下回りは pthread（scripts/host_ipc/main.c）。ASan + UBSan と TSan の 2 通りで組む。
"""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def build_run(d, name, san):
    exe = os.path.join(d, name)
    cmd = ['gcc', '-O1', '-g', '-Wall', '-Wextra', '-DIPC_HOST', san,
           '-I', os.path.join(ROOT, 'src'),
           '-I', os.path.join(ROOT, 'sdk/sgx/include'), '-o', exe,
           os.path.join(ROOT, 'src/ipc/ipc.c'),
           os.path.join(HERE, 'host_ipc/main.c'), os.path.join(HERE, 'host_ipc/ipc_port_host.c'), '-lpthread']
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode or 'warning' in r.stderr:
        print(r.stderr[-3000:])
        return False
    run = [exe]
    if 'thread' in san:  # 新しいカーネルの番地の散らし方では TSan が起動しない
        run = ['setarch', os.uname().machine, '-R', exe]
    r = subprocess.run(run, capture_output=True, text=True, timeout=600)
    print(r.stdout, end='')
    if r.returncode:
        print(r.stderr[-3000:])
        return False
    return True


def abuse(d):
    # 意地悪な試しの SGX（apps/abitest/ipcabuse.c）を ipc.c の上でそのまま走らせる。実機の前に期待を確かめる
    exe = os.path.join(d, 'ipcabuse')
    cmd = ['gcc', '-O1', '-g', '-Wall', '-Wextra', '-DIPC_HOST', '-fsanitize=address,undefined',
           '-I', os.path.join(ROOT, 'src'), '-I', os.path.join(ROOT, 'sdk/sgx/include'), '-o', exe,
           os.path.join(ROOT, 'apps/abitest/ipcabuse.c'), os.path.join(HERE, 'host_ipc/sgxshim.c'),
           os.path.join(ROOT, 'src/ipc/ipc.c'), os.path.join(HERE, 'host_ipc/ipc_port_host.c'), '-lpthread']
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode or 'warning' in r.stderr:
        print(r.stderr[-3000:])
        return False
    good = True
    for args in (['names'], ['sizes'], ['handles', '100000'], ['table'], ['nest'], ['timeout'], ['all']):
        r = subprocess.run([exe, *args], capture_output=True, text=True, timeout=600)
        ok = (r.returncode == 0) and (f'IPCABUSE {args[0]} OK' in r.stdout) and ('SHIM names left 0' in r.stdout)
        print(('ok   ' if ok else 'NG   ') + 'ipcabuse ' + ' '.join(args))
        if not ok:
            print(r.stdout[-2000:] + r.stderr[-2000:])
            good = False
    return good


def main():
    with tempfile.TemporaryDirectory() as d:
        print('-- ASan + UBSan')
        if not build_run(d, 'ipc_asan', '-fsanitize=address,undefined'):
            return 1
        print('-- TSan')
        if not build_run(d, 'ipc_tsan', '-fsanitize=thread'):
            return 1
        print('-- ipcabuse.sgx on the host (scripts/host_ipc/sgxshim.c)')
        if not abuse(d):
            return 1
    print('ipc: OK')
    return 0


if __name__ == '__main__':
    sys.exit(main())
