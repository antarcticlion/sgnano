#!/usr/bin/env python3
"""apps/shutils/ の全 54 コマンドのホスト試験 (ASan + UBSan)"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

GROUPS = {
    "u_fs.c": ["basename", "dirname", "realpath", "cat", "cp", "mkdir", "mv", "rm", "rmdir", "touch", "ls", "du"],
    "u_text1.c": ["head", "tail", "tee", "wc", "sort", "uniq", "cut", "paste", "fold", "tr"],
    "u_text2.c": ["expand", "unexpand", "comm", "cmp", "cksum", "od", "dd", "split", "expr"],
    "u_sys.c": ["date", "sleep", "uname", "id", "logname", "who", "tty", "logger", "env", "timeout", "xargs", "sh"],
    "u_stub.c": ["chgrp", "chmod", "chown", "ln", "mkfifo", "readlink", "mesg", "nice", "nohup", "renice", "stty"],
}


def main():
    passed = 0
    failed = 0
    bins = {}

    with tempfile.TemporaryDirectory(prefix="sgnano_sh54_") as tmp:
        for src_name, cmds in GROUPS.items():
            src = os.path.join(ROOT, "apps", "shutils", src_name)
            for c in cmds:
                out = os.path.join(tmp, c)
                r = subprocess.run(
                    ["gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                     "-fsanitize=address,undefined", "-DSGX_HOST_TEST",
                     f"-DCMD_{c.upper()}=1", src, "-o", out],
                    capture_output=True, text=True,
                )
                if r.returncode != 0:
                    print(f"COMPILE FAILED [{c}]:\n{r.stderr}", file=sys.stderr)
                    sys.exit(1)
                bins[c] = out

        def chk(name, cmd, args, inp="", exp=None, rc=0, has=None):
            nonlocal passed, failed
            r = subprocess.run([bins[cmd]] + args, input=inp, capture_output=True, text=True, timeout=10)
            ok = (r.returncode == rc)
            if ok and exp is not None:
                ok = (r.stdout == exp)
            if ok and has is not None:
                for sub in has:
                    if sub not in r.stdout:
                        ok = False
                        break
            if ok:
                passed += 1
            else:
                failed += 1
                print(f"FAIL [{name}]: rc={r.returncode}(exp {rc}) out={r.stdout!r} err={r.stderr!r}", file=sys.stderr)

        # u_fs
        chk("basename", "basename", ["A:/dir/foo.txt", ".txt"], exp="foo\n")
        chk("dirname", "dirname", ["A:/dir/foo.txt"], exp="A:/dir\n")
        chk("realpath", "realpath", ["A:/dir/../sub/./x.txt"], exp="A:/sub/x.txt\n")
        f1 = os.path.join(tmp, "f1.txt")
        f2 = os.path.join(tmp, "f2.txt")
        d1 = os.path.join(tmp, "d1")
        chk("touch", "touch", [f1], exp="")
        chk("mkdir", "mkdir", ["-p", os.path.join(d1, "sub")], exp="")
        with open(f1, "w") as f:
            f.write("a\nb\nc\n")
        chk("cat", "cat", ["-n", f1], exp="     1\ta\n     2\tb\n     3\tc\n")
        chk("cp", "cp", [f1, f2], exp="")
        # 大きいファイル（2026-12-19: 少しずつ写す）。あるものへの上書き・自分自身へも
        big, big2 = os.path.join(tmp, "big"), os.path.join(tmp, "big2")
        blob = os.urandom(5 * 1024 * 1024 + 321)
        with open(big, "wb") as f:
            f.write(blob)
        for nm, src, dst in (("cp_big", big, big2), ("cp_big_over", big, big2),
                             ("cp_big_self", big, big)):
            chk(nm, "cp", [src, dst], exp="")
            same = (open(dst, "rb").read() == blob) and not os.path.exists(dst + ".~new")
            chk(nm + "_data", "basename", ["ok" if same else "bad"], exp="ok\n")
        r = subprocess.run([bins["cat"], big, f1], capture_output=True, timeout=10)
        chk("cat_big", "basename", ["ok" if r.stdout == blob + b"a\nb\nc\n" else "bad"], exp="ok\n")
        r = subprocess.run([bins["cat"]], input=blob, capture_output=True, timeout=10)
        chk("cat_stdin_big", "basename", ["ok" if r.stdout == blob else "bad"], exp="ok\n")
        # cmp: 同じ・5,000,000 バイト目だけ違う・長さだけ違う・無いファイル
        with open(big2, "wb") as f:
            f.write(blob)
        chk("cmp_big_eq", "cmp", [big, big2], exp="", rc=0)
        with open(big2, "r+b") as f:
            f.seek(5000000)
            f.write(bytes([blob[5000000] ^ 1]))
        line = blob[:5000000].count(b"\n") + 1
        chk("cmp_big_ne", "cmp", [big, big2],
            exp=f"{big} {big2} differ: byte 5000001, line {line}\n", rc=1)
        with open(big2, "wb") as f:
            f.write(blob[:-7])
        chk("cmp_big_short", "cmp", [big, big2], exp="", rc=1)
        chk("cmp_big_small", "cmp", ["-s", big, f1], exp="", rc=1)
        r = subprocess.run([bins["cmp"], f1, big + ".none"], capture_output=True, text=True)
        chk("cmp_missing", "basename",
            ["ok" if (r.returncode == 2 and "cannot read" in r.stderr) else "bad"], exp="ok\n")
        os.remove(big)
        os.remove(big2)
        chk("ls", "ls", ["-1", d1], exp="sub\n")
        chk("du", "du", ["-s", d1], has=[d1])
        chk("mv", "mv", [f2, os.path.join(d1, "sub", "m.txt")], exp="")
        chk("rm", "rm", ["-r", os.path.join(d1, "sub", "m.txt")], exp="")
        chk("rmdir", "rmdir", [os.path.join(d1, "sub")], exp="")
        # 多い名前（2026-12-19: 実機は 46 件で黙って切れた。確保は malloc なのでホストでは数だけ）
        many = os.path.join(tmp, "many")
        os.makedirs(os.path.join(many, "in"))
        for k in range(300):
            open(os.path.join(many, "in", f"f{k:03d}"), "w").close()
        chk("cp_many", "cp", ["-r", many, many + "2"], exp="")
        chk("ls_many", "ls", ["-1", os.path.join(many + "2", "in")],
            exp="".join(f"f{k:03d}\n" for k in range(300)))
        chk("rm_many", "rm", ["-rf", many + "2"], exp="")
        chk("rm_gone", "rm", ["-f", many + "2"], exp="")
        # 行き先がフォルダでなければ断る（次々に上書きして失わない）
        three = [os.path.join(many, f"m{k}") for k in range(3)]
        for q in three:
            with open(q, "w") as fh:
                fh.write(q)
        chk("mv_notdir", "mv", three, rc=1)
        if not all(open(q).read() == q for q in three if os.path.exists(q)) or not all(map(os.path.exists, three)):
            failed += 1
            print("FAIL [mv_notdir]: a file was lost", file=sys.stderr)
        # 長すぎるパス: 切れた名前で別のものを触らず、-f でも失敗を返す
        deep = os.path.join(tmp, "deep")
        os.makedirs(os.path.join(deep, "a" * 150, "b" * 150))
        keep = os.path.join(deep, "a" * 150, "b" * 150, "c" * 60)
        open(keep, "w").close()
        chk("rm_long", "rm", ["-rf", deep], rc=1)
        chk("cp_long", "cp", ["-r", deep, deep + "2"], rc=1)
        if not os.path.exists(keep):
            failed += 1
            print("FAIL [rm_long]: removed something", file=sys.stderr)

        # u_text1
        chk("head", "head", ["-n", "2"], inp="1\n2\n3\n", exp="1\n2\n")
        chk("tail", "tail", ["-n", "2"], inp="1\n2\n3\n", exp="2\n3\n")
        ftee = os.path.join(tmp, "tee.txt")
        chk("tee", "tee", [ftee], inp="hi\n", exp="hi\n")
        chk("wc", "wc", ["-l", "-w", "-c"], inp="a b\nc\n", has=["2", "3", "6"])
        chk("sort", "sort", ["-n"], inp="10\n2\n1\n", exp="1\n2\n10\n")
        chk("uniq", "uniq", ["-c"], inp="a\na\nb\n", has=["2 a", "1 b"])
        chk("cut", "cut", ["-d", ",", "-f", "1,3"], inp="x,y,z\n", exp="x,z\n")
        fp1, fp2 = os.path.join(tmp, "p1"), os.path.join(tmp, "p2")
        open(fp1, "w").write("a\nb\n")
        open(fp2, "w").write("1\n2\n")
        chk("paste", "paste", ["-d", ":", fp1, fp2], exp="a:1\nb:2\n")
        chk("fold", "fold", ["-w", "3"], inp="abcdef\n", exp="abc\ndef\n")
        chk("tr", "tr", ["a-z", "A-Z"], inp="abc\n", exp="ABC\n")

        # u_text2
        chk("expand", "expand", ["-t", "4"], inp="\tx\n", exp="    x\n")
        chk("unexpand", "unexpand", ["-t", "4"], inp="    x\n", exp="\tx\n")
        fc1, fc2 = os.path.join(tmp, "c1"), os.path.join(tmp, "c2")
        open(fc1, "w").write("a\nb\n")
        open(fc2, "w").write("b\nc\n")
        chk("comm", "comm", ["-12", fc1, fc2], exp="b\n")
        chk("cmp_eq", "cmp", [fc1, fc1], exp="", rc=0)
        chk("cmp_ne", "cmp", ["-s", fc1, fc2], exp="", rc=1)
        chk("cksum", "cksum", [], inp="hello\n", exp="3015617425 6\n")
        chk("od", "od", ["-t", "x"], inp="AB", has=["41 42"])
        chk("dd", "dd", ["bs=2", "count=2", "conv=ucase"], inp="abcdef", exp="ABCD")
        sp_pfx = os.path.join(tmp, "sp_")
        chk("split", "split", ["-b", "2", f1, sp_pfx], exp="")
        chk("expr_add", "expr", ["3", "+", "4"], exp="7\n")
        chk("expr_len", "expr", ["length", "sgnano"], exp="6\n")

        # u_sys
        chk("date", "date", ["+%Y"], has=["20"])
        chk("sleep", "sleep", ["0.01"], exp="")
        chk("uname", "uname", ["-a"], has=["sgnano", "RP2350B"])
        chk("id", "id", ["-un"], exp="sgnano\n")
        chk("logname", "logname", [], exp="sgnano\n")
        chk("who", "who", [], has=["sgnano", "tty0"])
        chk("tty", "tty", ["-s"], exp="", rc=1)  # piped stdout is not a tty
        chk("logger", "logger", ["-t", "test", "hello"], exp="")
        chk("env", "env", [], has=["OS=sgnano"])
        chk("timeout", "timeout", ["1", "true"], exp="")
        chk("xargs", "xargs", ["-n", "2", "echo"], inp="a b c\n", exp="a b\nc\n")
        chk("xargs_many", "xargs", ["-n", "1", "echo"], inp="ab " * 3000, exp="ab\n" * 3000)
        chk("sh", "sh", ["-c", "echo hi"], exp="hi\n")

        # u_stub
        chk("chgrp", "chgrp", ["0", f1], exp="")
        chk("chmod", "chmod", ["644", f1], exp="")
        chk("chown", "chown", ["0", f1], exp="")
        chk("ln", "ln", [f1, f2], rc=1)
        chk("mkfifo", "mkfifo", [f2], rc=1)
        chk("readlink_f", "readlink", ["-f", "A:/x/../y"], exp="A:/y\n")
        chk("readlink_bare", "readlink", [f1], rc=1)
        chk("mesg", "mesg", [], exp="is y\n")
        chk("nice", "nice", [], exp="0\n")
        chk("nohup", "nohup", ["true"], exp="")
        chk("renice", "renice", ["0", "1"], exp="")
        chk("stty", "stty", ["size"], exp="30 80\n")

    print(f"test_shutils_54: {passed} OK, {failed} NG (compiled {len(bins)} commands)")
    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
