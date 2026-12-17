#!/usr/bin/env python3
"""全 SGX コマンドに対する意地悪テスト (ASan + UBSan + タイムアウト検出)"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

STANDALONE = [
    ("sed", "apps/sed/sed.c", []),
    ("awk", "apps/awk/awk.c", ["-lm"]),
    ("diff", "apps/diff/diff.c", []),
    ("df", "apps/df/df.c", []),
    ("find", "apps/find/find.c", []),
    ("grep", "apps/grep/grep.c", []),
    ("uuencode", "apps/uuencode/uuencode.c", []),
    ("uudecode", "apps/uudecode/uudecode.c", []),
]

SHUTILS = {
    "u_fs.c": ["basename", "dirname", "realpath", "cat", "cp", "mkdir", "mv", "rm", "rmdir", "touch", "ls", "du"],
    "u_text1.c": ["head", "tail", "tee", "wc", "sort", "uniq", "cut", "paste", "fold", "tr"],
    "u_text2.c": ["expand", "unexpand", "comm", "cmp", "cksum", "od", "dd", "split", "expr"],
    "u_sys.c": ["date", "sleep", "uname", "id", "logname", "who", "tty", "logger", "env", "timeout", "xargs", "sh"],
    "u_stub.c": ["chgrp", "chmod", "chown", "ln", "mkfifo", "readlink", "mesg", "nice", "nohup", "renice", "stty"],
}


def compile_one(src, out, extra):
    cmd = [
        "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
        "-DSGX_HOST_TEST", os.path.join(ROOT, src), "-o", out,
    ] + extra
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(f"COMPILE FAIL {out}:\n{r.stderr}", file=sys.stderr)
        sys.exit(1)


def main():
    passed = 0
    failed = 0
    failures = []

    with tempfile.TemporaryDirectory(prefix="sgnano_fuzz_") as tmp:
        bins = {}
        for name, src, extra in STANDALONE:
            b = os.path.join(tmp, name)
            compile_one(src, b, extra)
            bins[name] = b
        for src_name, cmds in SHUTILS.items():
            for c in cmds:
                b = os.path.join(tmp, c)
                compile_one(f"apps/shutils/{src_name}", b, [f"-DCMD_{c.upper()}=1"])
                bins[c] = b

        def fuzz(name, tool, args, inp=b"", exp_out=None, exp_rc=None, timeout=3):
            nonlocal passed, failed
            if isinstance(inp, str):
                inp = inp.encode("utf-8")
            try:
                r = subprocess.run(
                    [bins[tool]] + args,
                    input=inp,
                    capture_output=True,
                    timeout=timeout,
                )
            except subprocess.TimeoutExpired:
                failed += 1
                failures.append(f"TIMEOUT [{name}]: {tool} {args}")
                return
            err = r.stderr.decode("utf-8", "replace")
            if "Sanitizer" in err or "runtime error:" in err or r.returncode < 0:
                failed += 1
                failures.append(f"CRASH/SAN [{name}]: {tool} {args} rc={r.returncode}\n  {err[:400]}")
                return
            if exp_rc is not None and r.returncode != exp_rc:
                failed += 1
                failures.append(f"RC [{name}]: {tool} {args} got={r.returncode} exp={exp_rc} err={err[:200]!r}")
                return
            if exp_out is not None:
                want = exp_out.encode("utf-8") if isinstance(exp_out, str) else exp_out
                if r.stdout != want:
                    failed += 1
                    failures.append(f"OUT [{name}]: {tool} {args}\n  got={r.stdout!r}\n  exp={want!r}")
                    return
            passed += 1

        # ---- sed 意地悪 ----
        fuzz("sed_empty_script", "sed", [""], "abc\n", exp_out="abc\n", exp_rc=0)
        fuzz("sed_unclosed_s", "sed", ["s/a/b"], "a\n")
        fuzz("sed_s_zero_match_g", "sed", ["s/a*/X/g"], "bbb\n", exp_rc=0)
        fuzz("sed_s_empty_re", "sed", ["s//X/g"], "ab\n")
        fuzz("sed_s_nth_zero", "sed", ["s/a/X/0"], "aaa\n")
        fuzz("sed_bad_backref", "sed", [r"s/a/\9/"], "a\n", exp_out="\n", exp_rc=0)
        fuzz("sed_unclosed_class", "sed", ["s/[abc/X/"], "a\n")
        fuzz("sed_trailing_bs", "sed", ["s/a\\/X/"], "a\n")
        fuzz("sed_huge_line", "sed", ["s/a/b/g"], "a" * 65536 + "\n", exp_out="b" * 65536 + "\n", exp_rc=0)
        fuzz("sed_redos_guard", "sed", ["-E", "s/(a+)+b/X/"], "a" * 30 + "c\n", exp_rc=0)
        fuzz("sed_missing_e_arg", "sed", ["-e"], "", exp_rc=1)
        fuzz("sed_missing_f_file", "sed", ["-f", os.path.join(tmp, "no.sed")], "", exp_rc=1)
        fuzz("sed_nul_bytes", "sed", ["s/a/b/g"], b"a\x00a\n")
        fuzz("sed_unclosed_brace", "sed", ["{s/a/b/"], "a\n")

        # ---- awk 意地悪 ----
        fuzz("awk_div_zero", "awk", ["BEGIN { print 1/0 }"], "")
        fuzz("awk_mod_zero", "awk", ["BEGIN { print 1%0 }"], "")
        fuzz("awk_sqrt_neg", "awk", ["BEGIN { print sqrt(-1) }"], "")
        fuzz("awk_log_zero", "awk", ["BEGIN { print log(0) }"], "")
        fuzz("awk_field_neg", "awk", ["{ print $(-1), $99999 }"], "a b\n", exp_rc=0)
        fuzz("awk_many_fields", "awk", ["{ print NF, $1, $256 }"], " ".join(str(i) for i in range(1, 350)) + "\n", exp_rc=0)
        fuzz("awk_printf_noargs", "awk", ['BEGIN { printf "%s %d %.2f\\n" }'], "", exp_rc=0)
        fuzz("awk_printf_trail_pct", "awk", ['BEGIN { printf "abc%" }'], "", exp_rc=0)
        fuzz("awk_printf_huge_width", "awk", ['BEGIN { printf "%999999d\\n", 1 }'], "", exp_rc=0)
        fuzz("awk_substr_oob", "awk", ['BEGIN { print substr("abc", -5, 100), substr("abc", 10, 5) }'], "", exp_rc=0)
        fuzz("awk_gsub_zero_match", "awk", ['BEGIN { s="ab"; n=gsub(/x*/, "Y", s); print n, s }'], "", exp_rc=0)
        fuzz("awk_deep_regex_grp", "awk", ['BEGIN { print ("a" ~ "((((((((((a))))))))))") }'], "", exp_rc=0)
        fuzz("awk_syntax_err1", "awk", ["BEGIN {"], "", exp_rc=1)
        fuzz("awk_syntax_err2", "awk", ["if ("], "", exp_rc=1)
        fuzz("awk_syntax_err3", "awk", ["a["], "", exp_rc=1)
        fuzz("awk_empty_prog", "awk", [""], "a\n", exp_rc=0)

        # ---- grep 意地悪 ----
        fuzz("grep_empty_pat", "grep", [""], "a\nb\n", exp_out="a\nb\n", exp_rc=0)
        fuzz("grep_empty_pat_o", "grep", ["-o", ""], "a\nb\n", exp_rc=0)
        fuzz("grep_fixed_empty_o", "grep", ["-F", "-o", ""], "a\nb\n", exp_rc=0)
        fuzz("grep_unclosed_cls", "grep", ["[abc"], "a\n")
        fuzz("grep_unclosed_grp", "grep", ["(abc"], "abc\n")
        fuzz("grep_trail_bs", "grep", ["abc\\"], "abc\n")
        fuzz("grep_max_zero", "grep", ["-m", "0", "a"], "a\na\n")
        fuzz("grep_neg_ctx", "grep", ["-A", "-5", "-B", "-3", "a"], "a\nb\n", exp_rc=0)
        fuzz("grep_huge_ctx", "grep", ["-C", "100000", "b"], "a\nb\nc\n", exp_out="a\nb\nc\n", exp_rc=0)
        fuzz("grep_nul_input", "grep", ["abc"], b"xx\x00abc\n")

        # ---- diff 意地悪 ----
        fe1 = os.path.join(tmp, "e1")
        fe2 = os.path.join(tmp, "e2")
        open(fe1, "wb").write(b"")
        open(fe2, "wb").write(b"a\n")
        fuzz("diff_empty_same", "diff", [fe1, fe1], exp_out="", exp_rc=0)
        fuzz("diff_empty_vs_one", "diff", ["-u", fe1, fe2], exp_rc=1)
        fuzz("diff_neg_U", "diff", ["-U", "-5", fe1, fe2], exp_rc=1)
        fuzz("diff_no_nl", "diff", [fe1, fe2], exp_rc=1)
        fbig1 = os.path.join(tmp, "big1")
        fbig2 = os.path.join(tmp, "big2")
        open(fbig1, "w").write("".join(f"a{i}\n" for i in range(600)))
        open(fbig2, "w").write("".join(f"b{i}\n" for i in range(600)))
        fuzz("diff_large_all_diff", "diff", ["-q", fbig1, fbig2], exp_rc=1)

        # ---- find 意地悪 ----
        ft = os.path.join(tmp, "ft")
        os.makedirs(ft, exist_ok=True)
        open(os.path.join(ft, "x"), "w").write("1")
        fuzz("find_maxdepth_0", "find", [ft, "-maxdepth", "0"], exp_out=ft + "\n", exp_rc=0)
        fuzz("find_mindepth_big", "find", [ft, "-mindepth", "99"], exp_out="", exp_rc=0)
        fuzz("find_bad_size1", "find", [ft, "-size", "abc"], exp_rc=1)
        fuzz("find_bad_size2", "find", [ft, "-size", "+"], exp_rc=1)
        fuzz("find_unclosed_glob", "find", [ft, "-name", "[abc"], exp_rc=0)
        fuzz("find_double_not", "find", [ft, "-not", "-not", "-name", "x"], exp_out=os.path.join(ft, "x") + "\n", exp_rc=0)

        # ---- uuencode / uudecode 意地悪 ----
        for sz in (0, 1, 2, 3, 44, 45, 46, 57, 58, 100):
            data = bytes((i * 37) & 0xFF for i in range(sz))
            r1 = subprocess.run([bins["uuencode"], "t.bin"], input=data, capture_output=True, timeout=3)
            fuzz(f"uu_rt_{sz}", "uudecode", ["-p"], inp=r1.stdout, exp_out=data, exp_rc=0)
            r2 = subprocess.run([bins["uuencode"], "-m", "t.bin"], input=data, capture_output=True, timeout=3)
            fuzz(f"uub64_rt_{sz}", "uudecode", ["-p"], inp=r2.stdout, exp_out=data, exp_rc=0)
        fuzz("uudec_trunc", "uudecode", ["-p"], inp="begin 644 x\nMAAAA\n", exp_rc=1)
        fuzz("uudec_no_name", "uudecode", ["-p"], inp="begin 644\n`\nend\n", exp_rc=1)
        fuzz("uudec_huge_len_ch", "uudecode", ["-p"], inp="begin 644 x\n~AAAA\n`\nend\n", exp_rc=0)
        fuzz("uudec_b64_garbage", "uudecode", ["-p"], inp="begin-base64 644 x\n!!!!\n====\n", exp_rc=0)

        # ---- df 意地悪 ----
        fuzz("df_empty_arg", "df", [""], exp_rc=1)
        fuzz("df_dash", "df", ["-"], exp_rc=1)
        fuzz("df_bad_opt", "df", ["-Z"], exp_rc=1)
        fuzz("df_mixed_order", "df", ["a:", "-h", "-T", "s:"], exp_rc=0)

        # ---- shutils 54 意地悪 ----
        fuzz("basename_root", "basename", ["/"], exp_out="/\n", exp_rc=0)
        fuzz("basename_slashes", "basename", ["///"], exp_out="/\n", exp_rc=0)
        fuzz("basename_exact_suf", "basename", ["foo.txt", "foo.txt"], exp_out="foo.txt\n", exp_rc=0)
        fuzz("dirname_root", "dirname", ["/"], exp_out="/\n", exp_rc=0)
        fuzz("dirname_slashes", "dirname", ["///"], exp_out="/\n", exp_rc=0)
        fuzz("dirname_bare", "dirname", ["abc"], exp_out=".\n", exp_rc=0)
        fuzz("realpath_dots", "realpath", ["A:/../../x///./y/.."], exp_out="A:/x\n", exp_rc=0)
        fuzz("realpath_empty", "realpath", [""], exp_out=".\n", exp_rc=0)
        fuzz("head_zero", "head", ["-n", "0"], "a\nb\n", exp_out="", exp_rc=0)
        fuzz("head_neg", "head", ["-n", "-5"], "a\nb\n", exp_out="", exp_rc=0)
        fuzz("tail_zero", "tail", ["-n", "0"], "a\nb\n", exp_out="", exp_rc=0)
        fuzz("tail_no_nl", "tail", ["-n", "1"], "a\nb", exp_out="b", exp_rc=0)
        fuzz("cut_zero_field", "cut", ["-d", ",", "-f", "0"], "a,b\n", exp_rc=0)
        fuzz("cut_rev_range", "cut", ["-d", ",", "-f", "3-1"], "a,b,c\n", exp_rc=0)
        fuzz("cut_open_range", "cut", ["-d", ",", "-f", "2-"], "a,b,c\n", exp_out="b,c\n", exp_rc=0)
        fuzz("fold_zero_w", "fold", ["-w", "0"], "abcdef\n", exp_rc=0)
        fuzz("fold_neg_w", "fold", ["-w", "-3"], "abcdef\n", exp_rc=0)
        fuzz("tr_short_s2", "tr", ["a-z", "X"], "abc\n", exp_out="XXX\n", exp_rc=0)
        fuzz("tr_rev_range", "tr", ["z-a", "A-Z"], "abc\n", exp_rc=0)
        fuzz("tr_del_empty", "tr", ["-d", ""], "abc\n", exp_out="abc\n", exp_rc=0)
        fuzz("expand_zero_t", "expand", ["-t", "0"], "\tx\n", exp_rc=0)
        fuzz("unexpand_zero_t", "unexpand", ["-t", "0"], "    x\n", exp_rc=0)
        fuzz("cksum_empty", "cksum", [], b"", exp_out="4294967295 0\n", exp_rc=0)
        fuzz("od_empty", "od", [], b"", exp_out="0000000\n", exp_rc=0)
        fuzz("dd_bs_zero", "dd", ["bs=0", "count=1"], "abc", exp_rc=0)
        fuzz("dd_count_zero", "dd", ["bs=2", "count=0"], "abc", exp_out="", exp_rc=0)
        fuzz("dd_huge_skip", "dd", ["bs=1000000", "skip=1000000"], "abc", exp_out="", exp_rc=0)
        fuzz("split_l_zero", "split", ["-l", "0", "-", os.path.join(tmp, "slz_")], "a\nb\n")
        fuzz("split_b_zero", "split", ["-b", "0", "-", os.path.join(tmp, "sbz_")], "a\nb\n")
        fuzz("expr_div_zero", "expr", ["10", "/", "0"], exp_rc=2)
        fuzz("expr_mod_zero", "expr", ["10", "%", "0"], exp_rc=2)
        fuzz("expr_int64_min_div_m1", "expr", ["-9223372036854775808", "/", "-1"])
        fuzz("expr_int64_min_mod_m1", "expr", ["-9223372036854775808", "%", "-1"])
        fuzz("expr_add_overflow", "expr", ["9223372036854775807", "+", "1"])
        fuzz("expr_mul_overflow", "expr", ["9223372036854775807", "*", "2"])
        fuzz("expr_substr_zero", "expr", ["substr", "abc", "0", "2"], exp_rc=1)
        fuzz("sort_empty", "sort", [], "", exp_out="", exp_rc=0)
        fuzz("uniq_empty", "uniq", [], "", exp_out="", exp_rc=0)
        fuzz("wc_empty", "wc", ["-l", "-w", "-c"], "", exp_rc=0)
        fuzz("xargs_empty", "xargs", ["echo"], "", exp_out="", exp_rc=0)
        fuzz("xargs_n_zero", "xargs", ["-n", "0", "echo"], "a b c\n")
        fuzz("xargs_n_neg", "xargs", ["-n", "-2", "echo"], "a b c\n")
        fuzz("sleep_neg", "sleep", ["-1"], exp_rc=1)
        fuzz("sleep_zero", "sleep", ["0"], exp_rc=0)

    print(f"test_fuzz_cmds: {passed} OK, {failed} NG")
    for f in failures:
        print("  " + f, file=sys.stderr)
    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
