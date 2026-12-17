#!/usr/bin/env python3
"""make.c のホスト単体テスト + sgcc との統合ビルドテスト (ASan + UBSan + -Wall -Wextra -Werror)。"""

import os
import subprocess
import sys
import tempfile
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MAKE_C = os.path.join(REPO, "apps", "make", "make.c")
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")

SGCC_SRCS = [
    os.path.join(SGCC_DIR, f) for f in (
        "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c",
        "sgcc_parse.c", "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c", "target_6502.c", "target_z80.c", "target_68000.c",
    )
]
SGCC_SRCS.append(os.path.join(REPO, "src", "filer", "fdisasm.c"))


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

    with tempfile.TemporaryDirectory(prefix="make_test_") as td:
        make_bin = os.path.join(td, "make_host")
        sgcc_bin = os.path.join(td, "sgcc_host")

        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DMAKE_HOST_TEST",
            MAKE_C, "-o", make_bin,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("MAKE COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGCC_HOST_TEST",
            f"-I{INC_DIR}", f"-I{SGCC_DIR}", f"-I{os.path.join(REPO, 'src')}", *SGCC_SRCS, "-o", sgcc_bin,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write("SGCC COMPILE FAILED:\n" + r.stdout + r.stderr)
            return 1

        proj = os.path.join(td, "proj")
        os.makedirs(proj)
        with open(os.path.join(proj, "hello.c"), "w", encoding="utf-8") as f:
            f.write('int main(void) { puts("Built by make + sgcc!"); return 0; }\n')

        with open(os.path.join(proj, "Makefile"), "w", encoding="utf-8") as f:
            f.write(f"""# Test Makefile
CC = {sgcc_bin}
SRCS := hello.c
BINS := $(patsubst %.c,%.sgx,$(SRCS))
MODE ?= release

ifeq ($(MODE),debug)
  MSG = DEBUG_BUILD
else
  MSG = RELEASE_BUILD
endif

.PHONY: all clean info

all: $(BINS)

%.sgx: %.c
\t@echo "building $@ from $< (stem=$*)"
\t$(CC) $< -o $@

info:
\t@echo $(MSG) $(notdir a/b/hello.c) $(basename hello.c)

clean:
\t-rm -f $(BINS)
""")

        # 1. make -C proj info (条件分岐・関数展開・?=)
        r = subprocess.run([make_bin, "-C", proj, "info"], capture_output=True, text=True)
        check(r.returncode == 0 and "RELEASE_BUILD hello.c hello" in r.stdout, f"info release: {r.stdout.strip()}")

        # 2. コマンドライン変数上書き MODE=debug
        r = subprocess.run([make_bin, "-C", proj, "MODE=debug", "info"], capture_output=True, text=True)
        check(r.returncode == 0 and "DEBUG_BUILD" in r.stdout, f"info debug override: {r.stdout.strip()}")

        # 3. make -C proj -n (dry run では hello.sgx を作らない)
        r = subprocess.run([make_bin, "-C", proj, "-n"], capture_output=True, text=True)
        check(r.returncode == 0 and not os.path.exists(os.path.join(proj, "hello.sgx")), "dry run does not create target")

        # 4. make -C proj (パターンルール + 自動変数 + sgcc による .sgx 生成)
        r = subprocess.run([make_bin, "-C", proj], capture_output=True, text=True)
        sgx_out = os.path.join(proj, "hello.sgx")
        check(r.returncode == 0 and os.path.exists(sgx_out), f"build hello.sgx: {r.stdout}{r.stderr}")
        check("building hello.sgx from hello.c (stem=hello)" in r.stdout, "auto vars $@ $< $*")

        # 5. 再実行: 最新なので再ビルドされない
        r = subprocess.run([make_bin, "-C", proj], capture_output=True, text=True)
        check(r.returncode == 0 and "building hello.sgx" not in r.stdout, "up-to-date skips rebuild")

        # 6. -B で強制再ビルド
        r = subprocess.run([make_bin, "-C", proj, "-B"], capture_output=True, text=True)
        check(r.returncode == 0 and "building hello.sgx" in r.stdout, "-B forces rebuild")

        # 7. ソース更新で再ビルド
        time.sleep(1.1)
        os.utime(os.path.join(proj, "hello.c"), None)
        r = subprocess.run([make_bin, "-C", proj], capture_output=True, text=True)
        check(r.returncode == 0 and "building hello.sgx" in r.stdout, "newer dep triggers rebuild")

        # 8. make clean (.PHONY)
        r = subprocess.run([make_bin, "-C", proj, "clean"], capture_output=True, text=True)
        check(r.returncode == 0 and not os.path.exists(sgx_out), "make clean removes hello.sgx")

        # 9. 循環依存検出
        cyc = os.path.join(td, "cyc.mk")
        with open(cyc, "w", encoding="utf-8") as f:
            f.write("a: b\nb: a\n")
        r = subprocess.run([make_bin, "-f", cyc, "a"], capture_output=True, text=True)
        check(r.returncode != 0 and "circular dependency" in r.stderr, "circular dependency detected")

    print(f"test_make: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
