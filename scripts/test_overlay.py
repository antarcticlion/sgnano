#!/usr/bin/env python3
"""SGX のオーバーレイ（SDK の部品 sdk/sgx/sgx_overlay.c、2026-11-06）を QEMU mps2-an505（Cortex-M33）で確かめる。

    python3 scripts/test_overlay.py                    # モジュールを作って組み、QEMU で走らせる
    python3 scripts/test_overlay.py --pack build/sgx/ovltest.ovl   # CMake で組んだパックを QEMU で走らせる
    python3 scripts/test_overlay.py --check-log LOG    # 実機（ovltest.sgx）の UART のログを照らし合わせる（QEMU は使わない）

- 大きな定数の表を持つモジュール 14 個（合わせて約 1.1MB、最大 120KB）を apps/ovltest/gen_modules.py で作り、
  sdk/sgx/sgx_ovl.ld で番地 0 に結び、sdk/sgx/sgx_ovl_pack.py でパックにする
- QEMU の中で、128KB のスロット 2 つに 300 回入れ替えながら呼ぶ（apps/ovltest/ovl_driver.c。パックはセミホスティングでホストのファイルから読む）
- 出力を Python の計算（gen_modules.py の同じ値）と 1 行ずつ照らし合わせる: 読み込み直したときの checksum（像が全部正しく、.bss が 0）、
  apply の値（関数ポインタの表・定数・.data・常駐への呼び戻し）、回数（.bss）、常駐の数え、わざと起こした誤りの番号、数え
- パックの道具の断り: 常駐のシンボルに結んだモジュール・MOVW / MOVT の絶対番地・見出しの無いモジュール
arm-none-eabi-gcc か QEMU が無ければ飛ばす
"""
import os, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'scripts'))
sys.path.insert(0, os.path.join(ROOT, 'apps', 'ovltest'))
import test_rtos      # noqa: E402  QEMU の取り出しを使い回す
import gen_modules as G   # noqa: E402

SDK = os.path.join(ROOT, 'sdk', 'sgx')
OVT = os.path.join(ROOT, 'apps', 'ovltest')
QD = os.path.join(ROOT, 'scripts', 'qemu_ovl')
ARCH = ['-mcpu=cortex-m33', '-mthumb', '-mfloat-abi=softfp']
MODFLAGS = ARCH + ['-O2', '-ffunction-sections', '-fdata-sections', '-fno-common', '-Wall', '-Wextra', '-Werror',
                   '-I', os.path.join(SDK, 'include'), '-I', OVT,
                   '-nostartfiles', '-nostdlib', '-T', os.path.join(SDK, 'sgx_ovl.ld'), '-Wl,-q', '-Wl,--gc-sections']
EXP = {'huge': '-12', 'bigbss': '-12', 'loaded-after-fail': '-1 -1', 'reload': '0', 'pin': '0', 'pinned-load': '-14',
       'pinned-same': '0', 'unload-pinned': '-14', 'unpin': '0', 'unpin-twice': '-11', 'bad-magic': '-11 -1',
       'bad-reloc': '-11 -1', 'bad-entry': '-11 -1', 'good-again': '0 1', 'bad-slot': '-11', 'bad-module': '-11'}
errors = 0


def ng(msg):
    global errors
    errors += 1
    print('  NG  ' + msg)


def build_module(gcc, src, elf, extra=()):
    r = subprocess.run([gcc] + MODFLAGS + list(extra) + ['-o', elf, src, '-lgcc'], capture_output=True, text=True)
    return r.returncode == 0, r.stdout + r.stderr


def pack(out, mods):
    r = subprocess.run([sys.executable, os.path.join(SDK, 'sgx_ovl_pack.py'), out] + ['%s=%s' % m for m in mods], capture_output=True, text=True)
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def check_packer(gcc, tmp):
    """パックの道具が断るもの"""
    cases = {
        'extern': ('extern uint32_t resident_value;\nstatic const uint32_t *const p = &resident_value;\n'
                   'static int init(const sgx_ovl_ctx_t *c, void *f, uint32_t s) { (void)c; (void)f; (void)s; return (int)*p; }\nSGX_OVL_MODULE(init);\n',
                   ['-Wl,--unresolved-symbols=ignore-all'], 'outside the module'),
        'movw': ('static const uint32_t t[4] = { 1, 2, 3, 4 };\n'
                 'static int init(const sgx_ovl_ctx_t *c, void *f, uint32_t s) { (void)c; (void)f; return (int)t[s & 3]; }\nSGX_OVL_MODULE(init);\n',
                 ['-mpure-code'], 'MOVW'),
        'noheader': ('int f(int x) { return x + 1; }\nconst sgx_ovl_module_header_t sgx_ovl_header __attribute__((section(".sgx_ovl_header"), used)) = { 0 };\n',
                     [], 'module header'),
    }
    for name, (body, extra, want) in cases.items():
        src = os.path.join(tmp, 'bad_%s.c' % name)
        open(src, 'w').write('#include "sgx_overlay.h"\n' + body)
        ok, msg = build_module(gcc, src, src[:-2] + '.elf', extra)
        if not ok:
            ng('packer case %s did not build: %s' % (name, msg[-300:])); continue
        ok, msg = pack(os.path.join(tmp, 'bad.ovl'), [('bad', src[:-2] + '.elf')])
        if ok or want not in msg:
            ng('packer case %s: want a refusal with "%s", got: %s' % (name, want, msg[-200:]))
        else:
            print('  ok  packer refuses %s (%s)' % (name, msg.split(': ', 2)[-1][:70]))


def check_output(out):
    tabs = {k: G.table(k, n) for k, (name, n, b) in enumerate(G.MODULES)}
    normal = [k for k, m in enumerate(G.MODULES) if m[0].startswith('mod')]
    slots = [None, None]          # (module, calls)
    notes, nsum = 0, 0
    lines = [l.strip() for l in out.split('\n') if l.strip()]
    pend_c = None
    abi = False
    seen_e = {}
    n_s = n_c = 0
    end = None
    for l in lines:
        t = l.split()
        if t[0] == 'P':
            if int(t[1]) != len(G.MODULES): ng('pack count %s' % t[1])
        elif t[0] == 'C':
            step, m, s, cs = int(t[1]), int(t[2]), int(t[3]), int(t[4], 16)
            if m not in normal: ng('C line with module %d' % m)
            want = G.expected_checksum(m, tabs[m])
            if cs != want: ng('step %d module %d slot %d: checksum %08x, want %08x' % (step, m, s, cs, want))
            pend_c = (step, m, s)
            n_c += 1
        elif t[0] == 'S':
            step, m, s, x, y, cnt = int(t[1]), int(t[2]), int(t[3]), int(t[4], 16), int(t[5], 16), int(t[6])
            cur = slots[s]
            if cur is None or cur[0] != m:            # 入れ替えが要った: 直前に C の行があるはず
                if pend_c != (step, m, s): ng('step %d: module %d was loaded into slot %d without a C line' % (step, m, s))
                cur = (m, 0)
            elif pend_c and pend_c[0] == step:
                ng('step %d: reloaded module %d that was already in slot %d' % (step, m, s))
            note, want = G.expected_apply(m, tabs[m], x, cur[1])
            if y != want: ng('step %d module %d: apply(%08x) = %08x, want %08x' % (step, m, x, y, want))
            cur = (m, cur[1] + 1)
            if cnt != cur[1]: ng('step %d module %d: count %d, want %d' % (step, m, cnt, cur[1]))
            slots[s] = cur
            notes += 1; nsum = (nsum * 31 + note) & G.M32
            n_s += 1
        elif t[0] == 'MODE':
            abi = t[1] == 'abi'
        elif t[0] == 'E':
            seen_e[t[1]] = ' '.join(t[2:])
        elif t[0] == 'H':
            if int(t[1]) != notes or int(t[2], 16) != nsum: ng('host notes %s %s, want %d %08x' % (t[1], t[2], notes, nsum))
        elif t[0] == 'T':
            loads, hits, nbytes, relocs, fails = map(int, t[1:6])
            if loads != n_c + 2: ng('loads %d, want %d' % (loads, n_c + 2))
            want_f = 2 if abi else 5             # ABI の道ではわざと壊す読み出しを差し込めない（大きすぎる 2 つだけ）
            if fails != want_f: ng('failures %d, want %d' % (fails, want_f))
            if relocs < n_c * 10: ng('relocations %d look too few' % relocs)
            print('  ok  stats: %d loads (%d hits), %d KB read, %d relocations, %d failures' % (loads, hits, nbytes // 1024, relocs, fails))
        elif t[0] == 'END':
            end = t[1]
    for k, v in EXP.items():
        if abi and k in ('bad-magic', 'bad-reloc', 'bad-entry'): continue
        if seen_e.get(k) != v: ng('error case %s: %s, want %s' % (k, seen_e.get(k), v))
    extra = set(seen_e) - set(EXP)
    if extra: ng('unexpected error lines: %s' % ', '.join('%s=%s' % (k, seen_e[k]) for k in sorted(extra)))
    if end != 'ok': ng('the driver ended with %s' % end)
    if n_s < 300: ng('only %d steps ran' % n_s)
    return n_s, n_c


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--check-log':
        # ovltest.sgx は "RUN sdk" と "RUN abi" の 2 回を出す。回ごとに分けて照らし合わせる
        runs, cur = [], None
        for l in open(sys.argv[2], encoding='utf-8', errors='replace').read().replace('\r', '').split('\n'):
            l = l.strip()
            if l.startswith('RUN '): cur = [l[4:], []]; runs.append(cur); continue
            if cur and (l[:2] in ('P ', 'C ', 'S ', 'E ', 'H ', 'T ') or l.startswith('END') or l.startswith('MODE ')): cur[1].append(l)
        if not runs: runs = [['log', [l for l in open(sys.argv[2], encoding='utf-8', errors='replace').read().split('\n')]]]
        for name, ls in runs:
            before = errors
            n_s, n_c = check_output('\n'.join(ls))
            print('overlay log (%s): %s (%d calls, %d loads)' % (name, 'OK' if errors == before else 'NG', n_s, n_c))
        return 1 if errors else 0
    given = sys.argv[2] if len(sys.argv) == 3 and sys.argv[1] == '--pack' else None
    gcc = shutil.which('arm-none-eabi-gcc')
    q = test_rtos.qemu_bin() if gcc else None
    if not gcc or not q:
        print('skip: arm-none-eabi-gcc or QEMU is missing'); return 0
    with tempfile.TemporaryDirectory(prefix='sgx_ovl_') as tmp:
        subprocess.run([sys.executable, os.path.join(OVT, 'gen_modules.py'), tmp], check=True)
        mods = []
        for name, n, b in G.MODULES:
            elf = os.path.join(tmp, name + '.elf')
            ok, msg = build_module(gcc, os.path.join(tmp, name + '.c'), elf)
            if not ok: print(msg); return 1
            mods.append((name, elf))
        ok, msg = pack(os.path.join(tmp, 'test.ovl'), mods)
        print('  ' + msg)
        if not ok: return 1
        if given:                                   # CMake で組んだもの（中身は同じはず）
            shutil.copy(given, os.path.join(tmp, 'test.ovl'))
            print('  using %s' % given)
        normal = sum(n * 4 for name, n, b in G.MODULES if name.startswith('mod'))
        print('  ok  %d normal modules, %d KB in all, through 2 slots of %d KB' % (len([m for m in G.MODULES if m[0].startswith('mod')]),
              normal // 1024, G.SLOT_BYTES // 1024))
        check_packer(gcc, tmp)
        elf = os.path.join(tmp, 'ovl_qemu.elf')
        cf = ARCH + ['-O2', '-g', '-Wall', '-Wextra', '-Werror', '-I', os.path.join(SDK, 'include'), '-I', OVT,
                     '-nostartfiles', '--specs=nosys.specs', '-T', os.path.join(QD, 'an505.ld'),
                     '-DOVL_PATH="%s"' % os.path.join(tmp, 'test.ovl')]
        r = subprocess.run([gcc] + cf + ['-o', elf, os.path.join(ROOT, 'scripts', 'qemu_dsp', 'start.c'), os.path.join(QD, 'main.c'),
                            os.path.join(OVT, 'ovl_driver.c'), os.path.join(SDK, 'sgx_overlay.c')], capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); return 1
        lib = os.path.join(test_rtos.QDIR, 'root', 'usr', 'lib', 'x86_64-linux-gnu') + ':' + \
              os.path.join(test_rtos.QDIR, 'root', 'lib', 'x86_64-linux-gnu')
        r = subprocess.run([q, '-machine', 'mps2-an505', '-cpu', 'cortex-m33', '-nographic', '-semihosting', '-kernel', elf],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=600, env=dict(os.environ, LD_LIBRARY_PATH=lib))
        if 'END' not in r.stdout or 'HARDFAULT' in r.stdout:
            print(r.stdout[-3000:]); ng('QEMU run did not finish'); 
        else:
            n_s, n_c = check_output(r.stdout)
            print('  %s  %d calls, %d module loads into 2 slots, results match the Python model' % ('ok' if not errors else 'NG', n_s, n_c))
    print('overlay: %s' % ('OK' if not errors else 'NG (%d)' % errors))
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
