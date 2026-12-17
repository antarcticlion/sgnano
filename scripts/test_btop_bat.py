#!/usr/bin/env python3
"""btop.c と bat.c のホスト単体テスト (ASan + UBSan + -Wall -Wextra -Werror)。"""

import os
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CURSES_C = os.path.join(REPO, "sdk", "sgx", "sgx_curses.c")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
BTOP_C = os.path.join(REPO, "apps", "btop", "btop.c")
BAT_C = os.path.join(REPO, "apps", "bat", "bat.c")

BTOP_DRV = r'''
#include "btop.c"
int main(void) {
    int rc = run_btop(true);
    return rc;
}
'''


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

    with tempfile.TemporaryDirectory(prefix="btop_bat_test_") as td:
        # 1. btop ビルド & 実行
        btop_drv = os.path.join(td, "btop_drv.c")
        btop_bin = os.path.join(td, "btop_bin")
        with open(btop_drv, "w", encoding="utf-8") as f:
            f.write(BTOP_DRV)
        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-DBTOP_HOST_TEST", "-DSGX_HOST_TEST",
            f"-I{INC_DIR}", f"-I{os.path.dirname(BTOP_C)}",
            btop_drv, CURSES_C, "-o", btop_bin,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("BTOP COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1
        r = subprocess.run([btop_bin], capture_output=True, text=True)
        check(r.returncode == 0 and "btop: selftest OK" in r.stdout, "btop selftest OK")

        # 2. bat ビルド
        bat_bin = os.path.join(td, "bat_bin")
        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined",
            "-DBAT_HOST_TEST", "-DSGX_HOST_TEST",
            f"-I{INC_DIR}",
            BAT_C, CURSES_C, "-o", bat_bin,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("BAT COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        # テスト用ファイル群
        f_c = os.path.join(td, "sample.c")
        with open(f_c, "w", encoding="utf-8") as f:
            f.write('#include <stdio.h>\n/* multi\n   comment */\nint main(void) { return 42; }\n')

        f_py = os.path.join(td, "sample.py")
        with open(f_py, "w", encoding="utf-8") as f:
            f.write('def foo():\n    """doc\n    line2"""\n    return 123 # end\n')

        f_json = os.path.join(td, "data.json")
        with open(f_json, "w", encoding="utf-8") as f:
            f.write('{"name": "sgnano", "ok": true, "n": 42}\n')

        f_md = os.path.join(td, "readme.md")
        with open(f_md, "w", encoding="utf-8") as f:
            f.write('# Title\n- item `code`\n')

        # C ハイライト & ヘッダ
        r = subprocess.run([bat_bin, "--color=always", f_c], capture_output=True, text=True)
        check(r.returncode == 0, "bat C rc=0")
        check("(C/C++, 4 lines)" in r.stdout, "bat C header")
        check("\x1b[31m#include" in r.stdout, "bat C preproc color")
        check("\x1b[90m/* multi" in r.stdout and "\x1b[90m   comment */" in r.stdout, "bat C multiline comment")
        check("\x1b[1;36mint" in r.stdout and "\x1b[1;35mreturn" in r.stdout and "\x1b[33m42" in r.stdout, "bat C tokens")

        # Python 複数行文字列
        r = subprocess.run([bat_bin, "--color=always", f_py], capture_output=True, text=True)
        check(r.returncode == 0 and "(Python, 4 lines)" in r.stdout, "bat Python header")
        check('\x1b[32m"""doc' in r.stdout and '\x1b[32m    line2"""' in r.stdout, "bat Python multiline string")

        # JSON キー・真偽値
        r = subprocess.run([bat_bin, "--color=always", f_json], capture_output=True, text=True)
        check(r.returncode == 0 and "(JSON, 1 lines)" in r.stdout, "bat JSON header")
        check('\x1b[1;33m"name"' in r.stdout and '\x1b[1;35mtrue' in r.stdout, "bat JSON key & bool")

        # Markdown
        r = subprocess.run([bat_bin, "--color=always", f_md], capture_output=True, text=True)
        check(r.returncode == 0 and "\x1b[1;33m# Title" in r.stdout and "\x1b[32m`code`" in r.stdout, "bat Markdown")

        # -n (行番号のみ、ヘッダなし)
        r = subprocess.run([bat_bin, "-n", "--color=never", f_c], capture_output=True, text=True)
        check(r.returncode == 0 and "-------+" not in r.stdout and "     1 | #include" in r.stdout, "bat -n")

        # -p / -pp (プレーン)
        r = subprocess.run([bat_bin, "-pp", "--color=never", f_c], capture_output=True, text=True)
        check(r.returncode == 0 and r.stdout.startswith("#include <stdio.h>\n"), "bat -pp")

        # -r M:N (行範囲)
        r = subprocess.run([bat_bin, "-n", "-r", "2:3", "--color=never", f_c], capture_output=True, text=True)
        lines = r.stdout.splitlines()
        check(r.returncode == 0 and len(lines) == 2 and "     2 |" in lines[0] and "     3 |" in lines[1], "bat -r 2:3")

        # 標準入力パイプ + -l c
        r = subprocess.run([bat_bin, "-l", "c", "--color=always"], input="int x = 1;\n", capture_output=True, text=True)
        check(r.returncode == 0 and "<STDIN>" in r.stdout and "\x1b[1;36mint" in r.stdout, "bat stdin pipe")

        # エラー系
        r = subprocess.run([bat_bin, os.path.join(td, "no_such_file.c")], capture_output=True, text=True)
        check(r.returncode == 1, "bat missing file rc=1")

        r = subprocess.run([bat_bin, "-r", "abc", f_c], capture_output=True, text=True)
        check(r.returncode == 1, "bat bad range rc=1")

    print(f"test_btop_bat: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
