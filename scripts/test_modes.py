#!/usr/bin/env python3
"""Run S:/testapp/mode*.sgx and verify there is no crash, underrun, or fifo_stall."""
import os, sys, time, serial
import testapp_dev

PORT = '/dev/ttyACM0'

def cmd(s, c, wait=1.0):
    s.reset_input_buffer()
    s.write(b'\x1e' + c.encode() + b'\n')
    end = time.time() + wait
    buf = b''
    while time.time() < end:
        b = s.read(65536)
        if b: buf += b
    return buf.decode('utf-8', 'replace').replace('\r', '')

def get_counts(s):
    t = cmd(s, 'COUNTS', 0.5)
    counts = {}
    for l in t.split('\n'):
        if l.startswith('@SG\tCOUNTS\t'):
            parts = l.split('\t')[2].split()
            for p in parts:
                if '=' in p:
                    k, v = p.split('=', 1)
                    try:
                        counts[k] = int(v)
                    except ValueError:
                        pass
    return counts

def wait_ready(s, timeout=20):
    end = time.time() + timeout
    while time.time() < end:
        t = cmd(s, 'FSTATE', 0.4)
        for l in t.split('\n'):
            if l.startswith('@SG\tFSTATE'):
                d = dict(p.split('=', 1) for p in l.split('\t')[2].split() if '=' in p)
                if d.get('view') == '0' and d.get('ftask') == '1' and d.get('busy') == '0':
                    return True
        time.sleep(0.5)
    return False

def main():
    testapp_dev.ensure(('sgx',))
    s = serial.Serial(PORT, 921600, timeout=0.05)
    if not wait_ready(s):
        print("Filer not ready", flush=True)
        return 1

    # List S:/testapp files
    t = cmd(s, 'LIST S:/testapp/sgx', 2.0)
    mode_sgx = []
    for l in t.split('\n'):
        f = l.split('\t')
        if len(f) >= 7 and f[0] == '@SG' and f[1] == 'LIST' and f[2] == 'F':
            name = f[-1]
            if name.lower().startswith('mode') and name.lower().endswith('.sgx'):
                mode_sgx.append(name)
    mode_sgx.sort()
    print(f"Found {len(mode_sgx)} mode*.sgx files: {mode_sgx}", flush=True)

    c_init = get_counts(s)
    print(f"Initial counts: {c_init}", flush=True)

    results = []
    for i, name in enumerate(mode_sgx, 1):
        path = f"S:/testapp/sgx/{name}"
        if not wait_ready(s, 10):
            print(f"[{i}/{len(mode_sgx)}] {name}: NOT READY before start", flush=True)
            results.append((name, "FAIL_NOT_READY"))
            continue

        c_before = get_counts(s)
        # Launch app
        res = cmd(s, f"RBRUN {path}", 5.0)
        if '@SG\tOK\t' not in res:
            print(f"[{i}/{len(mode_sgx)}] {name}: RBRUN failed: {res.strip()}", flush=True)
            results.append((name, "FAIL_START"))
            continue

        # Let it run and render for 3 seconds
        time.sleep(3.0)

        # Check counts during rendering
        c_mid = get_counts(s)

        # Stop app
        cmd(s, "RSTOP", 0.8)
        time.sleep(1.0)
        r = cmd(s, "RSTAT", 0.5)
        if '@SG\tRSTAT\t1' in r:
            # Try again or send space
            s.write(b' ')
            cmd(s, "RSTOP", 0.5)
            time.sleep(1.0)

        c_after = get_counts(s)
        du = c_after.get('underrun', 0) - c_before.get('underrun', 0)
        df = c_after.get('fifo_stall', 0) - c_before.get('fifo_stall', 0)
        dr = c_after.get('recover', 0) - c_before.get('recover', 0)

        status = "PASS"
        if du > 0 or df > 0 or dr > 0:
            status = f"WARN(du={du},df={df},dr={dr})"

        print(f"[{i}/{len(mode_sgx)}] {name:<16}: {status} (underrun={c_after.get('underrun', 0)}, fifo_stall={c_after.get('fifo_stall', 0)})", flush=True)
        results.append((name, status))

    s.close()
    print("\nSummary:", flush=True)
    for name, st in results:
        print(f"  {name:<16}: {st}", flush=True)

    passed = all(st == "PASS" for _, st in results)
    print(f"\nOverall: {'ALL PASS' if passed else 'FAIL'}", flush=True)
    return 0 if passed else 1

if __name__ == '__main__':
    sys.exit(main())
