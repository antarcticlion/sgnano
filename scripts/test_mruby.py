#!/usr/bin/env python3
"""mruby（4.0.0）のホスト試験（2026-10-16、mruby への差し替え）。

    python3 scripts/test_mruby.py

ホスト試験用のライブラリ（build_mruby/out/hosttest。tools/mruby/build.sh で組む）とファイル操作（src/ruby/mrb/rbfile_mrb.c）で
ホストの実行器を作り、samples/ruby/fs_compat.rb を走らせて CRuby の出力（build_mruby/fs_compat.cruby.txt。無ければここで作る）と 1 行ずつ比べる。
ほかに属性と日時（attr.rb を scripts/host_mruby/attr.expected と比べる）、Machine の試験（machine.rb・三角形とブロック転送の blit.rb）・デモ（demo.rb）・
ファイル操作の試験（fileio.rb）が最後まで走るか。
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
MR = os.path.join(ROOT, 'build_mruby')
SRC = os.path.join(MR, 'mruby-4.0.0')
OUT = os.path.join(MR, 'out', 'hosttest')     # tools/mruby/build.sh が組むホスト試験用のライブラリ（ファームと同じ gem・定義）
# tools/mruby/rp2350.rb の DEFINES と、gem が足す定義（mruby-task: MRB_USE_TASK_SCHEDULER）。構造体の形に効くので合わせる
DEFS = ['-DMRB_UTF8_STRING', '-DMRB_NO_BOXING', '-DMRB_NO_STDIO', '-DMRB_INT32', '-DMRB_USE_TASK_SCHEDULER', '-DMRB_USE_BIGINT', '-DMRB_USE_RATIONAL', '-DMRB_USE_COMPLEX']


def build():
    lib = os.path.join(OUT, 'lib', 'libmruby.a')
    if not os.path.exists(lib):
        print(f'NG  {lib} is missing (run tools/mruby/build.sh)')
        return None
    exe = os.path.join(MR, 'host_mruby')
    srcs = ['scripts/host_mruby/main.c', 'src/ruby/rbfh.c', 'src/ruby/rbpath.c', 'scripts/host_ruby/rbfs_host.c',
            'scripts/host_ruby/rbmach_host.c', 'src/ruby/mrb/rbmachine_mrb.c', 'src/ruby/mrb/rbmachine_fb_mrb.c',
            'src/ruby/mrb/rbmachine_bitmap_mrb.c', 'src/ruby/mrb/rbmachine_lowres_mrb.c', 'src/ruby/mrb/rbmachine_gfx_mrb.c',
            'src/gfx/gfx_core.c', 'src/gfx/gfx_path.c', 'src/gfx/gfx_raster.c', 'src/gfx/gfx_stroke.c', 'src/gfx/gfx_shape.c',
            'src/gfx/gfx_blt.c', 'src/gfx/gfx_image.c', 'src/gfx/gfx_tiff.c', 'src/gfx/gfx_text.c', 'src/gfx/gfx_font.c',
            'src/gfx/gfx_sys.c', 'src/gfx/gfx_exif.c', 'src/gfx/gfx_save.c', 'src/gfx/gfx_xform.c', 'src/gfx/gfx_webp.c',
            'scripts/host_gfx/font_rom_host.c', 'src/video/fonts/font128_set_normal.c',
            'third_party/miniz/miniz_tinfl.c',
            'src/ruby/mrb/rbkernel_mrb.c', 'src/ruby/mrb/rbfile_mrb.c',
            'src/ruby/mrb/rbtime_mrb.c', 'src/ruby/rbterm.c', 'scripts/host_mruby/text_host.c',
            'third_party/mrubyc/src/alloc.c',
            # POSIX IPC（2026-12-12）: Machine::SharedMemory など。下回りは pthread（scripts/host_ipc）
            'src/ruby/mrb/rbipc_mrb.c', 'src/ipc/ipc.c', 'scripts/host_ipc/ipc_port_host.c']
    inc = [os.path.join(OUT, 'include'), os.path.join(SRC, 'include'), os.path.join(SRC, 'mrbgems/mruby-task/include'),
           os.path.join(ROOT, 'src/ruby'), os.path.join(ROOT, 'src'),
           os.path.join(ROOT, 'third_party/mrubyc/src'), os.path.join(ROOT, 'src/ruby/hal'),
           os.path.join(ROOT, 'third_party'), os.path.join(ROOT, 'third_party/miniz'), os.path.join(ROOT, 'scripts/host_gfx/include'),
           os.path.join(ROOT, 'third_party/libwebp'), os.path.join(ROOT, 'sdk/sgx/include')]
    # libwebp（2026-12-05、gfx の WebP）は host_gfx/build.sh と同じ形で 1 回だけ組む
    webp = os.path.join(MR, 'webp')
    if not os.path.exists(os.path.join(webp, 'libwebp.a')):
        r = subprocess.run(['bash', os.path.join(ROOT, 'scripts/host_gfx/build.sh'), webp], capture_output=True, text=True)
        if not os.path.exists(os.path.join(webp, 'libwebp.a')):
            print(f'NG  libwebp build failed\n{r.stderr[-2000:]}')
            return None
    cmd = ['gcc', '-O1', '-g', '-w', '-DSGNANO_HOST_TEST', '-DIPC_HOST'] + DEFS + ['-I' + i for i in inc] + [os.path.join(ROOT, s) for s in srcs] + [lib, os.path.join(webp, 'libwebp.a'), '-lm', '-lpthread', '-o', exe]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print(f'NG  build failed\n{r.stderr[-3000:]}')
        return None
    return exe


def run(exe, script, td, env_extra=None, stdin=''):
    drv = os.path.join(td, 'drv')
    os.makedirs(os.path.join(drv, 'A'), exist_ok=True)
    env = dict(os.environ, RBFS_HOST_ROOT=drv, RBFS_HOST_CWD='A:/', **(env_extra or {}))
    return subprocess.run([exe, 'run', script], capture_output=True, text=True, timeout=120, env=env, cwd=td, input=stdin)


def cruby_ref():
    ref = os.path.join(MR, 'fs_compat.cruby.txt')
    if not os.path.exists(ref):
        with tempfile.TemporaryDirectory() as td:
            r = subprocess.run(['ruby', os.path.join(ROOT, 'samples/ruby/fs_compat.rb')], cwd=td, capture_output=True, text=True)
            open(ref, 'w').write(r.stdout)
    return open(ref).read().splitlines()


def main():
    ref = cruby_ref()
    exe = build()
    if not exe:
        sys.exit(1)
    bad = False
    with tempfile.TemporaryDirectory() as td:
        r = run(exe, os.path.join(ROOT, 'samples/ruby/fs_compat.rb'), td)
        got = r.stdout.splitlines()
        same = sum(1 for a, b in zip(ref, got) if a == b)
        ok = r.returncode == 0 and same == len(ref) == len(got)
        bad = bad or not ok
        print(('OK' if ok else 'NG') + f'  fs_compat.rb: {same}/{len(ref)} lines match CRuby (rc={r.returncode}, {len(got)} lines)')
        for i, (a, b) in enumerate(zip(ref + [''] * len(got), got + [''] * len(ref))):
            if a != b and (a or b):
                print(f'    {i + 1:3d} CRuby:  {a}\n        mruby:  {b}')
            if i > len(ref) + 2:
                break
        if r.stderr.strip():
            print('    stderr:', r.stderr.strip()[-500:])
    # 属性と日時（2026-10-16）: 時計を決めて走らせ、決まった出力（scripts/host_mruby/attr.expected）と比べる
    with tempfile.TemporaryDirectory() as td:
        r = run(exe, os.path.join(ROOT, 'samples/ruby/attr.rb'), td, {'RBM_UTC': '1792112524'})
        want = open(os.path.join(ROOT, 'scripts/host_mruby/attr.expected')).read()
        ok = r.returncode == 0 and r.stdout == want
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  attr.rb (attributes, read-only, Time)')
        if not ok:
            for a, b in zip(want.splitlines() + [''] * 40, r.stdout.splitlines() + [''] * 40):
                if a != b: print(f'    want: {a}\n    got:  {b}')
    # パッド（2026-10-18）: RBM_PAD_SEQ で 1 フレームずつ状態を進め、押した瞬間・離した瞬間・向き・スティックを padcheck.rb が確かめる
    with tempfile.TemporaryDirectory() as td:
        seq = '8,0,0,0,0,0;0,2,0,0,0,0;3,2,0,0,0,0;8,0,-127,0,64,-64'
        r = run(exe, os.path.join(ROOT, 'samples/ruby/padcheck.rb'), td, {'RBM_PAD_SEQ': seq})
        ok = r.returncode == 0 and 'padcheck: all ok' in r.stdout
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  padcheck.rb (pad edges, directions, sticks)')
        if not ok: print('    ' + (r.stdout + r.stderr).strip()[-800:].replace('\n', '\n    '))
    # キー入力（2026-10-16）: 標準入力（ホストの stdin を流し込む）と Machine.key（RBM_KEYS）・key_down?（RBM_DOWN）
    KEYIN_WANT = '''name? "Taro\\n"
hello, Taro
"second\\n"
"x"
"yz\\nrest\\n"
nil
[97, 144, nil]
["Up", "A", "Ctrl-C", "F5", "Enter"]
[true, true, false, false, true]
nil
done
'''
    with tempfile.TemporaryDirectory() as td:
        r = run(exe, os.path.join(ROOT, 'samples/ruby/keyin.rb'), td, {'RBM_KEYS': 'a\\x90', 'RBM_DOWN': 'a'}, stdin='Taro\nsecond\nxyz\nrest\n')
        ok = r.returncode == 0 and r.stdout == KEYIN_WANT
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  keyin.rb (gets, STDIN, Machine.key)')
        if not ok:
            for a, b in zip(KEYIN_WANT.splitlines() + [''] * 20, r.stdout.splitlines() + [''] * 20):
                if a != b: print(f'    want: {a}\n    got:  {b}')
    # require / load（2026-11-02）: いまのフォルダ・$LOAD_PATH・require_relative（読み込み中のファイルのフォルダ）・LoadError
    with tempfile.TemporaryDirectory() as td:
        drv = os.path.join(td, 'drv')
        os.makedirs(os.path.join(drv, 'A', 'sub'), exist_ok=True)
        open(os.path.join(drv, 'A', 'require_lib.rb'), 'w').write('def req_hello; "hello from lib"; end\n')
        open(os.path.join(drv, 'A', 'sub', 'helper.rb'), 'w').write('def helper_hello; "helper"; end\n')
        open(os.path.join(drv, 'A', 'sub', 'main_lib.rb'), 'w').write('require_relative "helper"\ndef sub_hello; helper_hello; end\n')
        main = os.path.join(td, 'req_main.rb')
        open(main, 'w').write('''require "require_lib"
raise "lib" unless req_hello == "hello from lib"
raise "loaded" unless require("require_lib") == false
raise "relative" unless require_relative("require_lib") == false
load "require_lib.rb"
require "sub/main_lib"
raise "sub" unless sub_hello == "helper"
begin
  require "no_such_file"
  raise "no LoadError"
rescue LoadError
end
puts "require: all ok"
''')
        r = run(exe, main, td)
        ok = r.returncode == 0 and 'require: all ok' in r.stdout
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  require / load / require_relative')
        if not ok: print('    ' + (r.stdout + r.stderr).strip()[-800:].replace('\n', '\n    '))
    for name, last in (('machine', 'all ok'), ('blit', 'all ok'), ('textattr', 'all ok'), ('mode3', 'all ok'), ('mode456', 'all ok'), ('mode7', 'MODE7 done'), ('gems', 'gems: all ok'), ('gems2', 'gems2: all ok'), ('system', 'system: all ok'), ('evaltest', 'eval: all ok'), ('demo', '          --- end of demo ---'), ('fileio', 'done'), ('regexp', 'regexp: all ok'), ('gfx', 'gfx: all ok')):
        with tempfile.TemporaryDirectory() as td:
            r = run(exe, os.path.join(ROOT, 'samples/ruby', name + '.rb'), td, {'RBM_PPM': os.path.join(td, 'x.ppm')})
            lines = r.stdout.splitlines()
            ok = r.returncode == 0 and lines and lines[-1] == last and not any(l.startswith('NG') for l in lines)
            bad = bad or not ok
            print(('OK' if ok else 'NG') + f'  {name}.rb' + ('' if ok else f'  rc={r.returncode} last={lines[-3:] if lines else None} err={r.stderr[-300:]!r}'))
    # POSIX IPC（2026-12-12）: Machine::SharedMemory・MessageQueue・Semaphore・Mutex・IPC
    with tempfile.TemporaryDirectory() as td:
        r = run(exe, os.path.join(ROOT, 'samples/ipc/ipctest.rb'), td)
        ok = (r.returncode == 0) and ('ipctest: all ok' in r.stdout)
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  ipctest.rb' + ('' if ok else f'  rc={r.returncode} out={r.stdout[-600:]!r} err={r.stderr[-300:]!r}'))
    # exec（2026-11-03）: コマンドの終了番号で mruby を終える（ホストは exit、実機は longjmp）
    with tempfile.TemporaryDirectory() as td:
        r = run(exe, os.path.join(ROOT, 'samples/ruby/exec.rb'), td)
        ok = r.returncode == 3 and 'exec-before' in r.stdout and 'exec-after' not in r.stdout
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  exec.rb' + ('' if ok else f'  rc={r.returncode} out={r.stdout[-300:]!r} err={r.stderr[-300:]!r}'))
    # Onigmo のセキュリティ修正（2026-10-28）: 大きいパターンを作るのでホストだけで回す
    with tempfile.TemporaryDirectory() as td:
        r = run(exe, os.path.join(ROOT, 'scripts/host_mruby/regexp_security.rb'), td)
        lines = r.stdout.splitlines()
        ok = r.returncode == 0 and lines and lines[-1] == 'regexp security: all ok'
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  regexp_security.rb' + ('' if ok else f'  rc={r.returncode} last={lines[-3:] if lines else None} err={r.stderr[-300:]!r}'))
    # ラスタオペレーションリスト（2026-10-28）: ローレゾのモード 5 で、480 ラインの背景色・CLUT・スクロールを設定して q で終わる
    with tempfile.TemporaryDirectory() as td:
        r = run(exe, os.path.join(ROOT, 'samples/ruby/raster.rb'), td, {'RBM_KEYS': 'boOvrq'})
        lines = r.stdout.splitlines()
        ok = r.returncode == 0 and lines and lines[-1] == 'bye'
        bad = bad or not ok
        print(('OK' if ok else 'NG') + '  raster.rb' + ('' if ok else f'  rc={r.returncode} last={lines[-3:] if lines else None} err={r.stderr[-300:]!r}'))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
