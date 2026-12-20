#!/usr/bin/env python3
"""apps/sed/sed.c と apps/awk/awk.c のホスト試験 (ASan + UBSan)"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def compile_host(src, out, extra_flags=None):
    cmd = [
        "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-DSGX_HOST_TEST",
        os.path.join(ROOT, src), "-o", out,
    ]
    if extra_flags:
        cmd.extend(extra_flags)
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print(f"COMPILE FAILED ({src}):\n{r.stderr}", file=sys.stderr)
        sys.exit(1)


def main():
    passed = 0
    failed = 0

    with tempfile.TemporaryDirectory(prefix="sgnano_sed_awk_") as tmp:
        sed_bin = os.path.join(tmp, "sed_host")
        awk_bin = os.path.join(tmp, "awk_host")
        compile_host("apps/sed/sed.c", sed_bin)
        compile_host("apps/awk/awk.c", awk_bin, ["-lm"])

        def check(name, bin_path, args, stdin_data, expect_out, expect_rc=0):
            nonlocal passed, failed
            r = subprocess.run(
                [bin_path] + args,
                input=stdin_data,
                capture_output=True,
                text=True,
                timeout=10,
            )
            ok = (r.returncode == expect_rc) and (expect_out is None or r.stdout == expect_out)
            if ok:
                passed += 1
            else:
                failed += 1
                print(f"FAIL [{name}]:", file=sys.stderr)
                print(f"  args: {args}", file=sys.stderr)
                print(f"  rc:   got={r.returncode} expect={expect_rc}", file=sys.stderr)
                if expect_out is not None and r.stdout != expect_out:
                    print(f"  out:  got={r.stdout!r}\n        exp={expect_out!r}", file=sys.stderr)
                if r.stderr:
                    print(f"  err:  {r.stderr}", file=sys.stderr)

        # ---- sed tests ----
        check("sed_s_basic", sed_bin, ["s/foo/bar/"], "foo foo\nbaz\n", "bar foo\nbaz\n")
        check("sed_s_global", sed_bin, ["s/foo/bar/g"], "foo foo\nbaz\n", "bar bar\nbaz\n")
        check("sed_s_nth", sed_bin, ["s/a/X/2"], "a a a\n", "a X a\n")
        check("sed_s_icase", sed_bin, ["s/FOO/bar/gi"], "Foo fOo\n", "bar bar\n")
        check("sed_s_altdelim", sed_bin, ["s#a/b#c/d#g"], "a/b x a/b\n", "c/d x c/d\n")
        check("sed_s_amp", sed_bin, ["s/[0-9][0-9]*/[&]/g"], "x12 y345\n", "x[12] y[345]\n")
        check("sed_s_bre_group", sed_bin, [r"s/\([a-z]*\)=\([0-9]*\)/\2:\1/"], "key=42\n", "42:key\n")
        check("sed_s_ere_group", sed_bin, ["-E", r"s/([a-z]+)=([0-9]+)/\2:\1/"], "key=42\n", "42:key\n")
        check("sed_n_p", sed_bin, ["-n", "2,3p"], "1\n2\n3\n4\n", "2\n3\n")
        check("sed_n_sp", sed_bin, ["-n", "s/ok/OK/p"], "no\nok\nno\n", "OK\n")
        check("sed_d_line", sed_bin, ["2d"], "a\nb\nc\n", "a\nc\n")
        check("sed_d_last", sed_bin, ["$d"], "a\nb\nc\n", "a\nb\n")
        check("sed_d_range", sed_bin, ["2,3d"], "1\n2\n3\n4\n", "1\n4\n")
        check("sed_d_negate", sed_bin, ["2,3!d"], "1\n2\n3\n4\n", "2\n3\n")
        check("sed_regex_range", sed_bin, ["-n", "/START/,/END/p"], "a\nSTART\nb\nEND\nc\n", "START\nb\nEND\n")
        check("sed_q", sed_bin, ["2q"], "a\nb\nc\n", "a\nb\n")
        check("sed_eq", sed_bin, ["="], "a\nb\n", "1\na\n2\nb\n")
        check("sed_y", sed_bin, ["y/abc/XYZ/"], "abracadabra\n", "XYrXZXdXYrX\n")
        check("sed_hold_reverse", sed_bin, ["-n", "1!G;h;$p"], "1\n2\n3\n", "3\n2\n1\n")
        check("sed_a_i_c", sed_bin, ["2i\\INS\n2a\\APP\n3c\\CHG"], "1\n2\n3\n", "1\nINS\n2\nAPP\nCHG\n")
        check("sed_multi_e", sed_bin, ["-e", "s/a/A/g", "-e", "s/b/B/g"], "ab\n", "AB\n")
        check("sed_block", sed_bin, ["/x/{s/x/X/;s/y/Y/;}"], "xy\nzz\n", "XY\nzz\n")
        check("sed_N_join", sed_bin, ["N;s/\\n/ /"], "a\nb\nc\nd\n", "a b\nc d\n")
        check("sed_empty_input", sed_bin, ["s/a/b/"], "", "")
        check("sed_no_trailing_nl", sed_bin, ["s/a/b/"], "abc", "bbc\n")

        # sed -f and file input
        sed_scr = os.path.join(tmp, "t.sed")
        sed_in = os.path.join(tmp, "in.txt")
        with open(sed_scr, "w") as f:
            f.write("# comment\ns/hello/HELLO/\n")
        with open(sed_in, "w") as f:
            f.write("hello world\n")
        check("sed_file_f", sed_bin, ["-f", sed_scr, sed_in], "", "HELLO world\n")
        # s コマンド 60 個（実機では 1 本 48 個の確保の上限を越えて壊れていた。2026-12-18）
        check("sed_many_commands", sed_bin,
              [";".join(["s/a/b/", "s/b/a/"] * 30)], "a\n", "a\n")
        check("sed_missing_file", sed_bin, ["s/a/b/", os.path.join(tmp, "nope.txt")], "", None, expect_rc=1)

        # ---- awk tests ----
        check("awk_begin_only", awk_bin, ["BEGIN { print 1+2*3, 2^10 }"], "", "7 1024\n")
        check("awk_default_print", awk_bin, ["NR==2"], "a\nb\nc\n", "b\n")
        check("awk_fields", awk_bin, ["{ print NR, NF, $1, $NF }"], "one two three\nfour\n", "1 3 one three\n2 1 four four\n")
        check("awk_fs_csv", awk_bin, ["-F", ",", "{ print $2, $1 }"], "a,b,c\n1,2,3\n", "b a\n2 1\n")
        check("awk_var_v", awk_bin, ["-v", "k=10", "{ print $1 + k }"], "5\n20\n", "15\n30\n")
        check("awk_sum_end", awk_bin, ["{ s += $1 } END { print s, s/NR }"], "10\n20\n30\n", "60 20\n")
        check("awk_field_assign", awk_bin, ['BEGIN{OFS=":"} { $2="X"; print $0 }'], "a b c\n", "a:X:c\n")
        check("awk_dollar0_resplit", awk_bin, ['{ $0="p q r"; print NF, $2 }'], "x\n", "3 q\n")
        check("awk_assoc_array", awk_bin, [
            '{ c[$1]++ } END { print ("a" in c), ("z" in c), c["a"], c["b"]; delete c["b"]; print ("b" in c) }'
        ], "a\nb\na\na\n", "1 0 3 1\n0\n")
        check("awk_for_in", awk_bin, [
            'BEGIN { a["x"]=1; a["y"]=2; a["z"]=3; s=0; for (k in a) s += a[k]; print s }'
        ], "", "6\n")
        check("awk_multidim", awk_bin, [
            'BEGIN { m[1,2]=42; print m[1,2] }'
        ], "", "42\n")
        check("awk_control_flow", awk_bin, [
            'BEGIN { s=0; for (i=1; i<=10; i++) { if (i%2==0) continue; if (i>7) break; s+=i } print s }'
        ], "", "16\n")
        check("awk_while_do", awk_bin, [
            'BEGIN { i=0; s=0; while (i<5) { i++; s+=i } do { s-=1 } while (s>10); print s }'
        ], "", "10\n")
        check("awk_next_exit", awk_bin, [
            '/skip/ { next } /stop/ { exit 0 } { print }'
        ], "ok1\nskip\nok2\nstop\nok3\n", "ok1\nok2\n")
        check("awk_regex_match", awk_bin, [
            '$1 ~ /^(foo|bar)$/ { print $2 }'
        ], "foo 1\nbaz 2\nbar 3\n", "1\n3\n")
        check("awk_regex_notmatch", awk_bin, [
            '$1 !~ /[0-9]+/ { print $1 }'
        ], "abc\n123\ndef\n", "abc\ndef\n")
        check("awk_range_pat", awk_bin, [
            '/S/,/E/ { print }'
        ], "0\nS\n1\nE\n2\n", "S\n1\nE\n")
        check("awk_printf_sprintf", awk_bin, [
            'BEGIN { s = sprintf("%s=%04d %.2f%%", "n", 7, 3.14159); printf "[%-18s]\n", s }'
        ], "", "[n=0007 3.14%      ]\n")
        check("awk_str_funcs", awk_bin, [
            'BEGIN { s="Hello World"; print length(s), substr(s,7,5), index(s,"Wor"), tolower(s), toupper("ab") }'
        ], "", "11 World 7 hello world AB\n")
        check("awk_split", awk_bin, [
            'BEGIN { n = split("a:b:c", arr, ":"); print n, arr[1], arr[2], arr[3] }'
        ], "", "3 a b c\n")
        check("awk_sub_gsub", awk_bin, [
            'BEGIN { s="foo bar foo"; n1=sub(/foo/, "X", s); print n1, s; n2=gsub(/o/, "O", s); print n2, s }'
        ], "", "1 X bar foo\n2 X bar fOO\n")
        check("awk_math", awk_bin, [
            'BEGIN { print int(3.9), int(-3.9), sqrt(9), int(cos(0)), int(exp(0)) }'
        ], "", "3 -3 3 1 1\n")
        check("awk_ternary_incdec", awk_bin, [
            'BEGIN { a=1; b=a++; c=++a; print a, b, c, (a==3 ? "yes" : "no") }'
        ], "", "3 1 3 yes\n")

        # awk multiple files: NR vs FNR
        f1 = os.path.join(tmp, "f1.txt")
        f2 = os.path.join(tmp, "f2.txt")
        with open(f1, "w") as f:
            f.write("a\nb\n")
        with open(f2, "w") as f:
            f.write("c\n")
        check("awk_multi_file_fnr", awk_bin, [
            "{ print NR, FNR, $1 }"
        ], "", "1 1 a\n2 2 b\n3 1 c\n") if False else check(
            "awk_multi_file_fnr", awk_bin,
            ["{ print NR, FNR, $1 }", f1, f2], "", "1 1 a\n2 2 b\n3 1 c\n"
        )

        # awk -f program file
        awk_scr = os.path.join(tmp, "p.awk")
        with open(awk_scr, "w") as f:
            f.write("BEGIN { total = 0 }\n{ total += $2 }\nEND { print total }\n")
        check("awk_file_f", awk_bin, ["-f", awk_scr], "a 10\nb 25\n", "35\n")
        check("awk_missing_file", awk_bin, ["{print}", os.path.join(tmp, "nope.txt")], "", None, expect_rc=1)
        # print(...) / printf(...) の括弧つきの形（2026-12-18）と、括弧で始まる式との見分け
        check("awk_printf_paren", awk_bin, ['BEGIN { printf("%d-%s\\n", 3, "a"); print "ok" }'], "", "3-a\nok\n")
        check("awk_print_paren_list", awk_bin, ['BEGIN { print("x", "y") }'], "", "x y\n")
        check("awk_print_paren_concat", awk_bin, ['BEGIN { a = "p"; b = "q"; print (a)(b) }'], "", "pq\n")
        check("awk_print_paren_expr", awk_bin, ['BEGIN { print (1 + 2) * 3 }'], "", "9\n")
        check("awk_printf_paren_fields", awk_bin, ['{ printf("%s|%s\\n", $2, $1) }'], "a b\nc d\n", "b|a\nd|c\n")

    print(f"test_sed_awk: {passed} OK, {failed} NG")
    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
