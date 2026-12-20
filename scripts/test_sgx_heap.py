#!/usr/bin/env python3
# SG BASIC の PSRAM ヒープ（src/basic/src/target/sgnano/sgx_heap.c）のホスト試験（2026-11-03）。
# 64KB から始まる・32KB を切ったら 64KB 増える・128KB で 64KB 返す・sgx_heap_reserve で最小値を上げる。
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..'))

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, 'sgx_heap')
        cmd = ['gcc', '-O2', '-Wall', '-Wextra', '-Werror',
               '-I', os.path.join(ROOT, 'sdk', 'sgx', 'include'),
               '-I', os.path.join(ROOT, 'src', 'basic', 'src', 'target', 'sgnano'),
               '-o', exe,
               os.path.join(HERE, 'host_sgx_heap', 'main.c'),
               os.path.join(ROOT, 'src', 'basic', 'src', 'target', 'sgnano', 'sgx_heap.c')]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            sys.exit(1)
        r = subprocess.run([exe], capture_output=True, text=True, timeout=30)
        print(r.stdout, end='')
        if r.stderr.strip():
            print(r.stderr, end='')
        ok = r.returncode == 0 and 'host_sgx_heap: ok' in r.stdout
        # ファームの SGX のヒープ（ABI 5.49、2026-12-19）
        exe = os.path.join(d, 'fw')
        r = subprocess.run(['gcc', '-m32', '-O1', '-g', '-Wall', '-Wextra', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=undefined',
                            '-I', os.path.join(ROOT, 'sdk', 'sgx', 'include'), '-o', exe,
                            os.path.join(HERE, 'host_sgx_heap', 'fw.c'),
                            os.path.join(ROOT, 'src', 'sgx', 'sgx_heap_fw.c')], capture_output=True, text=True)
        print((r.stdout + r.stderr)[-3000:], end='')
        if r.returncode == 0:
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            print(r.stdout + r.stderr[-3000:], end='')
        ok = ok and r.returncode == 0 and 'host_sgx_heap_fw: ok' in r.stdout
        print('OK' if ok else 'NG')
        sys.exit(0 if ok else 1)

if __name__ == '__main__':
    main()
