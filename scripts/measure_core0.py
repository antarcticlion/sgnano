#!/usr/bin/env python3
"""Measure and quantify Core 0 idle margin and rendering utilization across screen modes and audio workloads.

Usage:
  python3 scripts/measure_core0.py [--port /dev/ttyACM0] [--repeat 3]
"""
import argparse, os, re, sys, time, serial
import testapp_dev

def send_cmd(s, c, wait=0.8):
    s.reset_input_buffer()
    s.write(b'\x1e' + c.encode() + b'\n')
    end = time.time() + wait
    buf = b''
    while time.time() < end:
        b = s.read(65536)
        if b: buf += b
    return buf.decode('utf-8', 'replace').replace('\r', '')

def get_counts(s):
    t = send_cmd(s, 'COUNTS', 0.4)
    res = {}
    for l in t.split('\n'):
        if l.startswith('@SG\tCOUNTS\t'):
            parts = l.split('\t')[2].split()
            for p in parts:
                if '=' in p:
                    k, v = p.split('=', 1)
                    try: res[k] = int(v)
                    except ValueError: pass
    return res

def get_corestat(s):
    t = send_cmd(s, 'CORESTAT', 0.4)
    res = {}
    for l in t.split('\n'):
        if l.startswith('@SG\tCORESTAT\t'):
            parts = l.split('\t')[2:]
            for p in parts:
                if '=' in p:
                    k, v = p.split('=', 1)
                    try:
                        if '.' in v: res[k] = float(v)
                        else: res[k] = int(v)
                    except ValueError:
                        res[k] = v
    return res

def wait_filer_ready(s, timeout=15):
    end = time.time() + timeout
    while time.time() < end:
        t = send_cmd(s, 'FSTATE', 0.3)
        for l in t.split('\n'):
            if l.startswith('@SG\tFSTATE'):
                d = dict(p.split('=', 1) for p in l.split('\t')[2].split() if '=' in p)
                if d.get('view') == '0' and d.get('ftask') == '1' and d.get('busy') == '0':
                    return True
        time.sleep(0.4)
    return False

def stop_running_app(s):
    send_cmd(s, 'RSTOP', 0.5)
    time.sleep(0.5)
    r = send_cmd(s, 'RSTAT', 0.3)
    if '@SG\tRSTAT\t1' in r:
        s.write(b' ')
        send_cmd(s, 'RSTOP', 0.5)
        time.sleep(0.5)

def sample_corestat(s, num_samples=3):
    samples = []
    for _ in range(num_samples):
        time.sleep(1.05)  # wait for 1-second periodic report snapshot
        st = get_corestat(s)
        if st and 'idle_pct' in st:
            samples.append(st)
    if not samples:
        return {}
    avg = {}
    for k in samples[0].keys():
        if isinstance(samples[0][k], (int, float)):
            avg[k] = sum(x.get(k, 0) for x in samples) / len(samples)
        else:
            avg[k] = samples[-1].get(k, '')
    return avg

def list_testapps(s):
    t = send_cmd(s, 'LIST S:/testapp/sgx', 2.0)
    apps = []
    for l in t.split('\n'):
        f = l.split('\t')
        if len(f) >= 7 and f[0] == '@SG' and f[1] == 'LIST' and f[2] == 'F':
            name = f[-1]
            if name.lower().startswith('mode') and name.lower().endswith('.sgx'):
                apps.append(name)
    apps.sort()
    return apps

def main():
    p = argparse.ArgumentParser()
    p.add_argument('--port', default='/dev/ttyACM0')
    p.add_argument('--baud', type=int, default=921600)
    args = p.parse_args()
    testapp_dev.ensure(('sgx',))

    try:
        s = serial.Serial(args.port, args.baud, timeout=0.1)
    except Exception as e:
        print(f"Error opening {args.port}: {e}")
        return 1

    print("Checking connection to sgnano...")
    send_cmd(s, 'PING', 0.2)
    if not wait_filer_ready(s, 5):
        stop_running_app(s)
        if not wait_filer_ready(s, 10):
            print("Failed to reach filer ready state")
            return 1

    apps = list_testapps(s)
    print(f"Discovered {len(apps)} testapp files in S:/testapp: {apps}\n")

    results = []

    # 1. Baseline: Filer idle
    print("Testing: Filer Baseline (Idle, No App) ... ", end='', flush=True)
    stat = sample_corestat(s, 3)
    cnt = get_counts(s)
    print(f"Core0 Idle={stat.get('idle_pct', 0.0):5.1f}% | Busy={stat.get('busy_pct', 0.0):5.1f}% | PairMax={stat.get('pair_max', 0):2.0f}µs | Ready={stat.get('min_ready', 0):2.0f}")
    results.append({
        'name': 'Filer Baseline',
        'sound': 'None',
        'mode': stat.get('mode', 'NONE'),
        'idle_pct': stat.get('idle_pct', 0.0),
        'busy_pct': stat.get('busy_pct', 0.0),
        'pair_max': stat.get('pair_max', 0),
        'pairs0': stat.get('pairs0', 0),
        'pairs1': stat.get('pairs1', 0),
        'ready': stat.get('min_ready', 0),
        'ur': cnt.get('underrun', 0),
        'st': cnt.get('fifo_stall', 0),
    })

    # 2. Run each mode app
    for i, app in enumerate(apps, 1):
        path = f"S:/testapp/sgx/{app}"
        sound = "VGM (YM2151)" if "_vgm" in app else ("MP3" if "_mp3" in app else "None")
        print(f"[{i:2d}/{len(apps)}] {app:<16} ({sound}) ... ", end='', flush=True)

        if not wait_filer_ready(s, 10):
            stop_running_app(s)
            wait_filer_ready(s, 5)

        r = send_cmd(s, f"RBRUN {path}", 2.0)
        if '@SG\tOK\t' not in r:
            print(f"FAILED to start: {r.strip()}")
            continue

        time.sleep(2.5)  # stabilize

        stat = sample_corestat(s, num_samples=3)
        cnt = get_counts(s)

        stop_running_app(s)
        time.sleep(0.5)

        idle_pct = stat.get('idle_pct', 0.0)
        busy_pct = stat.get('busy_pct', 0.0)
        pair_max = stat.get('pair_max', 0)
        p0 = stat.get('pairs0', 0)
        p1 = stat.get('pairs1', 0)
        ready = stat.get('min_ready', 0)
        mode = stat.get('mode', '')
        ur = cnt.get('underrun', 0)
        st = cnt.get('fifo_stall', 0)

        print(f"Core0 Idle={idle_pct:5.1f}% | Busy={busy_pct:5.1f}% | PairMax={pair_max:2.0f}µs | Ready={ready:2.0f} | p0/p1={p0:.0f}/{p1:.0f} (ur={ur},st={st})")
        results.append({
            'name': app,
            'sound': sound,
            'mode': mode,
            'idle_pct': idle_pct,
            'busy_pct': busy_pct,
            'pair_max': pair_max,
            'pairs0': p0,
            'pairs1': p1,
            'ready': ready,
            'ur': ur,
            'st': st,
        })

    s.close()

    print("\n" + "=" * 105)
    print(f"{'Application / Screen Mode':<22} | {'Sound':<14} | {'Core Mode':<12} | {'Idle% (Margin)':<14} | {'Busy%':<7} | {'PairMax':<8} | {'Ready':<5} | {'p0 / p1'}")
    print("-" * 105)
    for r in results:
        print(f"{r['name']:<22} | {r['sound']:<14} | {r['mode']:<12} | {r['idle_pct']:>12.1f} % | {r['busy_pct']:>5.1f}% | {r['pair_max']:>6.0f}µs | {r['ready']:>5.0f} | {r['pairs0']:.0f} / {r['pairs1']:.0f}")
    print("=" * 105)

    return 0

if __name__ == '__main__':
    sys.exit(main())
