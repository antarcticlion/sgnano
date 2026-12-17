#!/usr/bin/env python3
"""vdiff.c のホスト単体テスト (ASan + UBSan + -Wall -Wextra -Werror)。"""

import os
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CURSES_C = os.path.join(REPO, "sdk", "sgx", "sgx_curses.c")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
VDIFF_C = os.path.join(REPO, "apps", "vdiff", "vdiff.c")


def main():
    ok = 0
    ng = 0

    def check(cond, name):
        nonlocal ok, ng
        if cond:
            ok += 1
        else:
            sys.stderr.write(f"FAIL: {name}\n")
            ng += 1

    with tempfile.TemporaryDirectory(prefix="vdiff_test_") as td:
        exe = os.path.join(td, "vdiff_bin")
        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-DVDIFF_HOST_TEST", "-DSGX_HOST_TEST",
            f"-I{INC_DIR}",
            VDIFF_C, CURSES_C, "-o", exe,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("VDIFF COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        f1 = os.path.join(td, "a.txt")
        f2 = os.path.join(td, "b.txt")
        with open(f1, "w", encoding="utf-8") as f:
            f.write("line1\nhello world\nold_only\nline4\n")
        with open(f2, "w", encoding="utf-8") as f:
            f.write("line1\nhello sgnano\nline4\nnew_added\n")

        # 1. --selftest (sgcurses 2-pane 描画 + 統計検証)
        r = subprocess.run([exe, "--selftest", f1, f2], capture_output=True, text=True)
        check(r.returncode == 0 and "vdiff: selftest OK (same=2 mod=1 add=1 del=1)" in r.stdout,
              f"selftest stats: {r.stdout.strip()}")

        # 2. -u (unified 出力、差分ありで rc=1)
        r = subprocess.run([exe, "-u", f1, f2], capture_output=True, text=True)
        check(r.returncode == 1, "unified rc=1 when different")
        check("-hello world" in r.stdout and "+hello sgnano" in r.stdout, "unified mod lines")
        check("-old_only" in r.stdout and "+new_added" in r.stdout, "unified del/add lines")

        # 3. 同一ファイル (-u で rc=0)
        r = subprocess.run([exe, "-u", f1, f1], capture_output=True, text=True)
        check(r.returncode == 0, "identical files rc=0")

        # 4. -i (大文字小文字無視) & -w (空白無視)
        fc1 = os.path.join(td, "c1.txt")
        fc2 = os.path.join(td, "c2.txt")
        with open(fc1, "w", encoding="utf-8") as f:
            f.write("Hello   World\nFoo Bar\n")
        with open(fc2, "w", encoding="utf-8") as f:
            f.write("hello world\nFOO   BAR\n")

        r = subprocess.run([exe, "--selftest", fc1, fc2], capture_output=True, text=True)
        check("same=0 mod=2" in r.stdout, "case/space sensitive detects 2 mods")

        r = subprocess.run([exe, "--selftest", "-i", "-w", fc1, fc2], capture_output=True, text=True)
        check("same=2 mod=0 add=0 del=0" in r.stdout, "-i -w treats as identical")

        # 5. 大規模ファイル（貪欲照合フォールバック経路: 500 行超）
        fl1 = os.path.join(td, "big1.txt")
        fl2 = os.path.join(td, "big2.txt")
        with open(fl1, "w", encoding="utf-8") as f:
            for i in range(500):
                f.write(f"row_{i}\n")
        with open(fl2, "w", encoding="utf-8") as f:
            for i in range(500):
                if i == 100:
                    f.write("row_100_MODIFIED\n")
                elif i == 250:
                    continue
                else:
                    f.write(f"row_{i}\n")
            f.write("row_extra\n")

        r = subprocess.run([exe, "--selftest", fl1, fl2], capture_output=True, text=True)
        check(r.returncode == 0 and "vdiff: selftest OK" in r.stdout and "mod=1" in r.stdout,
              f"large file fallback: {r.stdout.strip()}")

        # 6. エラー系（引数不足・存在しないファイル）
        r = subprocess.run([exe, f1], capture_output=True, text=True)
        check(r.returncode == 2, "missing arg rc=2")
        r = subprocess.run([exe, f1, os.path.join(td, "none.txt")], capture_output=True, text=True)
        check(r.returncode == 2, "missing file rc=2")

    print(f"test_vdiff: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
