#!/usr/bin/env python3
"""diff / df / find / grep / uuencode / uudecode のホスト試験 (ASan + UBSan)"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def compile_host(src, out):
    cmd = [
        "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-DSGX_HOST_TEST",
        os.path.join(ROOT, src), "-o", out,
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(f"COMPILE FAILED ({src}):\n{r.stderr}", file=sys.stderr)
        sys.exit(1)


def main():
    passed = 0
    failed = 0

    with tempfile.TemporaryDirectory(prefix="sgnano_shutils_") as tmp:
        bins = {}
        for name in ("diff", "df", "find", "grep", "uuencode", "uudecode"):
            b = os.path.join(tmp, f"{name}_host")
            compile_host(f"apps/{name}/{name}.c", b)
            bins[name] = b

        def check(name, tool, args, stdin_data="", expect_out=None, expect_rc=0,
                  contains=None, binary=False):
            nonlocal passed, failed
            r = subprocess.run(
                [bins[tool]] + args,
                input=stdin_data,
                capture_output=True,
                text=(not binary),
                timeout=10,
            )
            ok = (r.returncode == expect_rc)
            if ok and expect_out is not None:
                ok = (r.stdout == expect_out)
            if ok and contains is not None:
                for sub in contains:
                    if sub not in r.stdout:
                        ok = False
                        break
            if ok:
                passed += 1
            else:
                failed += 1
                print(f"FAIL [{name}]: rc={r.returncode} (exp {expect_rc})", file=sys.stderr)
                print(f"  out={r.stdout!r}", file=sys.stderr)
                if expect_out is not None:
                    print(f"  exp={expect_out!r}", file=sys.stderr)
                if r.stderr:
                    print(f"  err={r.stderr!r}", file=sys.stderr)

        # ---- uuencode / uudecode ----
        raw = bytes(range(256)) + b"Hello sgnano!\x00\xff\x7f\n"
        raw_path = os.path.join(tmp, "sample.bin")
        with open(raw_path, "wb") as f:
            f.write(raw)
        # standard uuencode -> uudecode -p roundtrip
        r_enc = subprocess.run([bins["uuencode"], raw_path, "out.bin"], capture_output=True, timeout=10)
        if r_enc.returncode == 0 and b"begin 644 out.bin\n" in r_enc.stdout and b"\nend\n" in r_enc.stdout:
            passed += 1
        else:
            failed += 1
            print(f"FAIL [uuencode_std]: rc={r_enc.returncode}", file=sys.stderr)
        check("uudecode_std_pipe", "uudecode", ["-p"], stdin_data=r_enc.stdout, expect_out=raw, binary=True)

        # base64 (-m) roundtrip to file (-o)
        r_b64 = subprocess.run([bins["uuencode"], "-m", raw_path, "out.bin"], capture_output=True, timeout=10)
        if r_b64.returncode == 0 and b"begin-base64 644 out.bin\n" in r_b64.stdout:
            passed += 1
        else:
            failed += 1
            print(f"FAIL [uuencode_b64]: rc={r_b64.returncode}", file=sys.stderr)
        dec_path = os.path.join(tmp, "decoded.bin")
        check("uudecode_b64_file", "uudecode", ["-o", dec_path], stdin_data=r_b64.stdout, binary=True)
        if os.path.exists(dec_path) and open(dec_path, "rb").read() == raw:
            passed += 1
        else:
            failed += 1
            print("FAIL [uudecode_b64_verify]", file=sys.stderr)

        # empty input roundtrip
        r_emp = subprocess.run([bins["uuencode"], "empty.bin"], input=b"", capture_output=True, timeout=10)
        check("uudecode_empty", "uudecode", ["-p"], stdin_data=r_emp.stdout, expect_out=b"", binary=True)
        check("uudecode_invalid", "uudecode", ["-p"], stdin_data="garbage\n", expect_rc=1)

        # ---- df ----
        check("df_default", "df", [], contains=["Drive", "A:/", "B:/", "S:/", "50%", "SYSDISK"])
        check("df_human_type", "df", ["-h", "-T"], contains=["Type", "exFAT", "FAT32", "FAT12", "320G", "160G"])
        check("df_single", "df", ["-m", "S:"], contains=["S:/", "10", "6", "4", "60%"])
        check("df_opt_after_arg", "df", ["a:", "-h"], contains=["Size", "A:/", "320G", "160G", "50%"])
        check("df_opt_before_arg", "df", ["-h", "a:"], contains=["Size", "A:/", "320G", "160G", "50%"])
        check("df_missing", "df", ["Z:"], expect_rc=1)

        # ---- find ----
        ftree = os.path.join(tmp, "ftree")
        os.makedirs(os.path.join(ftree, "sub", "deep"))
        os.makedirs(os.path.join(ftree, "emptydir"))
        with open(os.path.join(ftree, "a.txt"), "w") as f: f.write("hello")
        with open(os.path.join(ftree, "B.TXT"), "w") as f: f.write("")
        with open(os.path.join(ftree, "sub", "c.c"), "w") as f: f.write("x" * 2048)
        with open(os.path.join(ftree, "sub", "deep", "d.txt"), "w") as f: f.write("deep")

        check("find_name", "find", [ftree, "-name", "*.txt"], contains=["a.txt", "d.txt"])
        check("find_iname", "find", [ftree, "-iname", "*.txt"], contains=["a.txt", "B.TXT", "d.txt"])
        check("find_type_d", "find", [ftree, "-type", "d"], contains=["sub", "deep", "emptydir"])
        check("find_maxdepth", "find", [ftree, "-maxdepth", "1", "-type", "f"], contains=["a.txt", "B.TXT"])
        # verify deep/d.txt is NOT in maxdepth 1
        r_md = subprocess.run([bins["find"], ftree, "-maxdepth", "1", "-name", "*.txt"],
                              capture_output=True, text=True, timeout=10)
        if "d.txt" not in r_md.stdout and "a.txt" in r_md.stdout:
            passed += 1
        else:
            failed += 1
            print(f"FAIL [find_maxdepth_excl]: {r_md.stdout!r}", file=sys.stderr)
        check("find_empty", "find", [ftree, "-empty"], contains=["B.TXT", "emptydir"])
        check("find_size", "find", [ftree, "-type", "f", "-size", "+1k"], contains=["c.c"])
        check("find_or", "find", [ftree, "-name", "*.c", "-o", "-name", "B.TXT"], contains=["c.c", "B.TXT"])
        check("find_not", "find", [ftree, "-type", "f", "-not", "-name", "*.txt"], contains=["B.TXT", "c.c"])
        check("find_missing", "find", [os.path.join(tmp, "no_such_dir")], expect_rc=1)

        # ---- diff ----
        fa = os.path.join(tmp, "a.txt")
        fb = os.path.join(tmp, "b.txt")
        with open(fa, "w") as f: f.write("one\ntwo\nthree\nfour\n")
        with open(fb, "w") as f: f.write("one\nTWO\nthree\nfour\nfive\n")
        check("diff_same", "diff", [fa, fa], expect_out="", expect_rc=0)
        check("diff_normal", "diff", [fa, fb], expect_rc=1, contains=["2c2", "< two", "> TWO", "4a5", "> five"])
        check("diff_unified", "diff", ["-u", fa, fb], expect_rc=1, contains=["--- ", "+++ ", "@@ ", "-two", "+TWO", "+five"])
        check("diff_brief", "diff", ["-q", fa, fb], expect_rc=1, contains=["differ"])
        check("diff_icase", "diff", ["-i", fa, fb], expect_rc=1, contains=["4a5", "> five"])
        # whitespace -b / -w
        fw1 = os.path.join(tmp, "w1.txt")
        fw2 = os.path.join(tmp, "w2.txt")
        with open(fw1, "w") as f: f.write("a   b\n")
        with open(fw2, "w") as f: f.write("a b\n")
        check("diff_b_same", "diff", ["-b", fw1, fw2], expect_out="", expect_rc=0)
        with open(fw2, "w") as f: f.write("ab\n")
        check("diff_w_same", "diff", ["-w", fw1, fw2], expect_out="", expect_rc=0)
        check("diff_missing", "diff", [fa, os.path.join(tmp, "nope")], expect_rc=2)

        # ---- grep ----
        txt = "apple 10\nBanana 20\ncherry 30\napricot 40\nfoo bar baz\n"
        check("grep_basic", "grep", ["apple"], stdin_data=txt, expect_out="apple 10\n")
        check("grep_icase", "grep", ["-i", "banana"], stdin_data=txt, expect_out="Banana 20\n")
        check("grep_invert", "grep", ["-v", "a"], stdin_data="cat\ndog\nbat\n", expect_out="dog\n")
        check("grep_linenum", "grep", ["-n", "cherry"], stdin_data=txt, expect_out="3:cherry 30\n")
        check("grep_count", "grep", ["-c", "^a"], stdin_data=txt, expect_out="2\n")
        check("grep_ere_group", "grep", ["-E", "^(apple|cherry) [0-9]+$"], stdin_data=txt,
              expect_out="apple 10\ncherry 30\n")
        check("grep_fixed", "grep", ["-F", "a.b"], stdin_data="axb\na.b\n", expect_out="a.b\n")
        check("grep_word", "grep", ["-w", "bar"], stdin_data="foobar\nfoo bar baz\nbarista\n",
              expect_out="foo bar baz\n")
        check("grep_only", "grep", ["-o", "[0-9]+"], stdin_data="x=12 y=345\n", expect_out="12\n345\n")
        check("grep_quiet_hit", "grep", ["-q", "cherry"], stdin_data=txt, expect_out="", expect_rc=0)
        check("grep_quiet_miss", "grep", ["-q", "zzz"], stdin_data=txt, expect_out="", expect_rc=1)
        check("grep_max", "grep", ["-m", "1", "a"], stdin_data="a1\na2\na3\n", expect_out="a1\n")
        check("grep_multi_e", "grep", ["-e", "apple", "-e", "cherry"], stdin_data=txt,
              expect_out="apple 10\ncherry 30\n")
        check("grep_ctx", "grep", ["-C", "1", "cherry"], stdin_data=txt,
              expect_out="Banana 20\ncherry 30\napricot 40\n")
        check("grep_recursive", "grep", ["-r", "deep", ftree], contains=["d.txt:deep"])
        check("grep_files_with", "grep", ["-r", "-l", "hello", ftree], contains=["a.txt"])
        check("grep_missing", "grep", ["x", os.path.join(tmp, "nope")], expect_rc=2)

    print(f"test_shell_utils: {passed} OK, {failed} NG")
    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
