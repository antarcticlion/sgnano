#!/usr/bin/env python3
"""sgcc の意地悪テストの実行器（2026-12-16、docs/notes/sgcc_adversarial.md）。

    python3 scripts/sgcc_adv/run_adv.py [--only 名前の一部] [--targets m33,x86,...]
        [--validate] [--sgcc パス] [--csmith 本数] [--fuzz 本数] [--report 出力.md]

項目の種類:
  run     自分で答え合わせをするプログラム（adv.h）。各ターゲットで組んで走らせ、
          "END n NG 0" で終わること。期待値の正しさはホストの gcc（int 32 ビット、
          char の符号を両方、UBSan/ASan、-O0/-O2）と ia16-elf-gcc（int 16 ビット）で
          先に確かめる（--validate はそれだけ行う）。
  diag    C99 が診断を求める誤り。sgcc が失敗で終わり、誤りの行番号が "@diag-line" と
          同じこと。ホストの gcc -pedantic-errors も拒むことで項目の正しさを確かめる。
  robust  コンパイラ自身の堅牢さ。ASan/UBSan つきで組んだホストの sgcc に通して、
          落ちず・止まらず（時間切れなし）・終了状態 0 か 1 で終わること（成功か誤り）。

結果の記号: o 一致 / x 不一致・組めない / ! コンパイラか実行が落ちた・止まった /
            - 項目がそのターゲットを対象にしていない（@limit、理由つき）

sgcc の本体（apps/sgcc）は読むだけで変えない。別の置き場で組んだ sgcc を使うなら --sgcc。
"""
import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
SGCC_DIR = os.path.join(REPO, "apps", "sgcc")
INC_DIR = os.path.join(REPO, "sdk", "sgx", "include")
CPU_DIR = os.path.join(REPO, "apps", "lib", "cpu")
QEMU = os.path.join(REPO, "build_tools", "qemu", "root")
HARNESS = os.path.join(REPO, "scripts", "sgcc_c99_harness")
CASES = [os.path.join(HERE, "cases"), os.path.join(HERE, "diag")]

SGCC_SRCS = [
    "sgcc_main.c", "sgcc_pp.c", "sgcc_lex.c", "sgcc_type.c", "sgcc_parse.c",
    "sgcc_soft.c", "sgcc_target.c", "sgcc_link.c", "target_m33.c", "target_x86.c",
    "target_6502.c", "target_z80.c", "target_68000.c",
]
COMRUN_SRCS = [
    "apps/comrun/comrun.c", "apps/comrun/m68krun.c", "apps/lib/cpu/cpu6502.c",
    "apps/lib/cpu/cpu386.c", "apps/lib/cpu/cpu_z80.c",
    "apps/lib/cpu/cpu68000.c", "src/sgx/cpu_guess.c",
    "scripts/host_cpu/comrun_host.c",
]

# (名前, sgcc の引数, 拡張子, int のビット数)
TARGETS = [
    ("m33", ["--target=m33-sgx"], ".sgx", 32),
    ("x86", ["--target=x86", "--cpu=8086", "--fpu=none"], ".COM", 16),
    ("x87", ["--target=x86", "--cpu=286", "--fpu=287"], ".COM", 16),
    ("6502", ["--target=6502", "--cpu=6502"], ".COM", 16),
    ("65c02", ["--target=6502", "--cpu=65c02"], ".COM", 16),
    ("z80", ["--target=z80", "--cpu=z80"], ".COM", 16),
    ("68k", ["--target=68000"], ".BIN", 32),
    ("68k-hu", ["--target=68000-human"], ".X", 32),
    ("68k-cpm", ["--target=68000-cpm"], ".68K", 32),
    ("68k-os9", ["--target=68000-os9"], ".OS9", 32),
]

RUN_TIMEOUT = 60
CC_TIMEOUT = 60


def sh(cmd, timeout=CC_TIMEOUT, **kw):
    """外のコマンド。時間切れは returncode=-999 にする"""
    try:
        return subprocess.run(cmd, capture_output=True, timeout=timeout, **kw)
    except subprocess.TimeoutExpired as e:
        r = subprocess.CompletedProcess(cmd, -999)
        r.stdout = e.stdout or b""
        r.stderr = (e.stderr or b"") + b"\n[timeout]"
        return r


def parse_meta(path):
    """先頭の // @key: value を読む"""
    meta = {"kind": "run", "item": "", "limit": {}, "needs": "", "ll": False,
            "diag-line": None, "host": "c99", "no-ia16": "", "args": ""}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = re.match(r"\s*//\s*@([\w-]+)\s*:?\s*(.*)$", line)
            if not m:
                if line.strip() and not line.lstrip().startswith("//"):
                    break
                continue
            k, v = m.group(1), m.group(2).strip()
            if k == "limit":
                # 例: @limit: 6502,65c02,z80: TPA に入らない
                tl, _, why = v.partition(":")
                for t in tl.split(","):
                    meta["limit"][t.strip()] = why.strip()
            elif k == "ll":
                meta["ll"] = True
            elif k == "diag-line":
                meta["diag-line"] = int(v)
            else:
                meta[k] = v
    return meta


class Env:
    def __init__(self, td, args):
        self.td = td
        self.args = args
        self.sgcc = args.sgcc
        self.sgcc_asan = None
        self.comrun = None
        self.run_o = None
        self.ia16 = shutil.which("ia16-elf-gcc")
        self.clang = shutil.which("clang")

    def build(self):
        if not self.sgcc:
            self.sgcc = os.path.join(self.td, "sgcc")
            # -m32: API 表の offsetof を 32 ビットで計算させる（64 ビットだと M33 の .sgx が
            # 誤った API の位置を呼ぶ。docs/notes/sgcc_c99.md の「調べ方」）
            r = sh(["gcc", "-m32", "-O1", "-g", "-DSGCC_HOST_TEST",
                    "-I" + INC_DIR, "-I" + SGCC_DIR,
                    "-I" + os.path.join(REPO, "src")]
                   + [os.path.join(SGCC_DIR, s) for s in SGCC_SRCS]
                   + [os.path.join(REPO, "src", "filer", "fdisasm.c")]
                   + ["-o", self.sgcc, "-lm"], timeout=300)
            if r.returncode != 0:
                sys.exit("sgcc build failed:\n" + r.stderr.decode(errors="replace"))
        # SGCC_ADV_CACHE=フォルダ なら、組んだ走らせ役を使い回す（sgcc は毎回組む）
        cache = os.environ.get("SGCC_ADV_CACHE")
        if cache:
            self.comrun = os.path.join(cache, "comrun_host")
            self.run_o = os.path.join(cache, "run.o")
            if os.path.exists(self.comrun) and os.path.exists(self.run_o):
                return
            os.makedirs(cache, exist_ok=True)
        tdir = cache or self.td
        self.comrun = os.path.join(tdir, "comrun_host")
        r = sh(["gcc", "-O2", "-w", "-I", INC_DIR, "-I",
                os.path.join(REPO, "src", "sgx"), "-I", CPU_DIR]
               + [os.path.join(REPO, s) for s in COMRUN_SRCS]
               + ["-lm", "-o", self.comrun], timeout=300)
        if r.returncode != 0:
            sys.exit("comrun_host build failed:\n" + r.stderr.decode(errors="replace"))
        self.run_o = os.path.join(tdir, "run.o")
        r = sh(["arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb",
                "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16", "-O1", "-w",
                "-I", INC_DIR, "-c", os.path.join(HARNESS, "run.c"),
                "-o", self.run_o])
        if r.returncode != 0:
            sys.exit("run.o build failed:\n" + r.stderr.decode(errors="replace"))

    def build_asan_sgcc(self):
        if self.sgcc_asan is None:
            p = os.path.join(self.td, "sgcc_asan")
            r = sh(["gcc", "-m32", "-O1", "-g", "-DSGCC_HOST_TEST",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-I" + INC_DIR, "-I" + SGCC_DIR,
                    "-I" + os.path.join(REPO, "src")]
                   + [os.path.join(SGCC_DIR, s) for s in SGCC_SRCS]
                   + [os.path.join(REPO, "src", "filer", "fdisasm.c")]
                   + ["-o", p, "-lm"], timeout=600)
            if r.returncode != 0:
                sys.exit("sgcc (asan) build failed:\n" + r.stderr.decode(errors="replace"))
            self.sgcc_asan = p
        return self.sgcc_asan


END_RE = re.compile(rb"END (\d+) NG (\d+)\r?\n?$")


def ref_run(env, path, meta, work):
    """期待値を作る側でこの項目を確かめる。戻り: (問題の文字列のリスト, {16: 出力, 32: 出力})"""
    probs = []
    outs = {}
    defs = ["-DADV_LL"] if meta["ll"] else []
    std = "-std=c99" if meta["host"] == "c99" else "-std=gnu99"
    ped = ["-pedantic-errors"] if meta["host"] == "c99" else []
    base = os.path.splitext(os.path.basename(path))[0]
    cfgs = [
        ("gcc-O0-uchar-san", ["-O0", "-funsigned-char",
                              "-fsanitize=undefined,address",
                              "-fno-sanitize-recover=all"]),
        ("gcc-O2-schar", ["-O2", "-fsigned-char"]),
    ]
    for name, extra in cfgs:
        exe = os.path.join(work, base + "." + name)
        r = sh(["gcc", "-m32", std, *ped, "-trigraphs", "-w", "-I", HERE,
                *defs, *extra, path, "-o", exe, "-lm"])
        if r.returncode != 0:
            probs.append(f"{name}: build: " + r.stderr.decode(errors="replace")[-300:])
            continue
        x = sh([exe] + meta["args"].split(), timeout=RUN_TIMEOUT)
        m = END_RE.search(x.stdout)
        if x.returncode != 0 or not m or m.group(2) != b"0" or x.stderr.strip():
            probs.append(f"{name}: rc={x.returncode} out={x.stdout[-300:]!r} "
                         f"err={x.stderr[-300:]!r}")
        else:
            outs.setdefault(32, x.stdout)
            if outs[32] != x.stdout:
                probs.append(f"{name}: output differs between gcc configs")
    if env.ia16 and not meta["no-ia16"]:
        com = os.path.join(work, base + ".ia16.com")
        r = sh([env.ia16, std, "-trigraphs", "-w", "-mcmodel=tiny", "-O1",
                "-I", HERE, *defs, path, "-o", com])
        if r.returncode != 0:
            probs.append("ia16: build: " + r.stderr.decode(errors="replace")[-300:])
        else:
            x = sh([env.comrun, com] + meta["args"].split(), timeout=RUN_TIMEOUT,
                   input=b"")
            m = END_RE.search(x.stdout)
            if x.returncode != 0 or not m or m.group(2) != b"0":
                probs.append(f"ia16: rc={x.returncode} out={x.stdout[-300:]!r}")
            else:
                outs[16] = x.stdout
    return probs, outs


def run_m33(env, exe_sgx, work, args):
    so = exe_sgx + ".S"
    with open(so, "w") as f:
        f.write('.section .rodata\n.balign 16\n.global sgx_bin\nsgx_bin:\n'
                '.incbin "%s"\n' % exe_sgx)
    elf = exe_sgx + ".elf"
    r = sh(["arm-none-eabi-gcc", "-mcpu=cortex-m33", "-mthumb",
            "-mfloat-abi=softfp", "-mfpu=fpv5-sp-d16", "-nostartfiles",
            "--specs=nosys.specs", "-T", os.path.join(HARNESS, "an505.ld"),
            env.run_o, so, "-lm", "-o", elf])
    if r.returncode != 0:
        return None, None, "link: " + r.stderr.decode(errors="replace")[-200:]
    e = dict(os.environ)
    e["LD_LIBRARY_PATH"] = (os.path.join(QEMU, "usr/lib/x86_64-linux-gnu") + ":"
                            + os.path.join(QEMU, "lib/x86_64-linux-gnu"))
    x = sh([os.path.join(QEMU, "usr/bin/qemu-system-arm"), "-machine",
            "mps2-an505", "-cpu", "cortex-m33", "-nographic", "-semihosting",
            "-kernel", elf], timeout=RUN_TIMEOUT, env=e)
    out = x.stdout + x.stderr
    if x.returncode == -999:
        return None, out, "timeout"
    m = re.search(rb"\n?@@EXIT (-?\d+)", out)
    if not m:
        return None, out, "no exit (fault?)"
    body = out[:m.start()]
    return int(m.group(1)), body, None


def run_target(env, path, meta, tgt, work, refs):
    """1 つのターゲットで組んで走らせる。戻り: (記号, 説明)"""
    name, flags, ext, ibits = tgt
    if name in meta["limit"]:
        return "-", meta["limit"][name]
    base = os.path.splitext(os.path.basename(path))[0]
    out = os.path.join(work, f"{base}_{name}{ext}")
    defs = ["-DADV_LL"] if meta["ll"] else []
    r = sh([env.sgcc, *flags, "-I", HERE, *defs, "-o", out, path])
    if r.returncode == -999 or r.returncode < 0:
        return "!", "sgcc crashed/hung: " + r.stderr.decode(errors="replace")[-200:]
    if meta["kind"] == "diag":
        if r.returncode == 0:
            return "x", "accepted (no diagnostic)"
        msg = r.stderr.decode(errors="replace")
        want = meta["diag-line"]
        m = re.search(r":(\d+):", msg)
        if want is not None and (not m or int(m.group(1)) != want):
            return "x", f"diagnosed at wrong line (want {want}): {msg.strip()[:160]}"
        return "o", ""
    if r.returncode != 0:
        return "x", "compile: " + r.stderr.decode(errors="replace").strip()[:200]
    if meta["kind"] == "compile":
        return "o", ""
    if name == "m33":
        rc, body, err = run_m33(env, out, work, meta["args"])
        if err:
            return "!", err
    else:
        x = sh([env.comrun, out] + meta["args"].split(), timeout=RUN_TIMEOUT,
               input=b"")
        if x.returncode == -999:
            return "!", "timeout"
        rc, body = x.returncode, x.stdout
    want = refs.get(ibits)
    m = END_RE.search(body or b"")
    if rc != 0 or not m or m.group(2) != b"0":
        tail = (body or b"")[-240:].decode(errors="replace").replace("\r\n", " | ")
        return "x", f"rc={rc} {tail}"
    if want is not None and body != want:
        return "x", "output differs from reference: " + body[-120:].decode(errors="replace")
    return "o", ""


def robust_one(env, path, meta, work):
    """ASan つきの sgcc に通す。M33 と 6502（16 ビット）の 2 つのバックエンドで"""
    sg = env.build_asan_sgcc()
    res = []
    for flags in (["--target=m33-sgx"], ["--target=6502"]):
        out = os.path.join(work, os.path.basename(path) + ".out")
        r = sh([sg, *flags, "-o", out, path], timeout=60)
        err = r.stderr.decode(errors="replace")
        if r.returncode == -999:
            res.append("!" + flags[0] + " hang")
        elif r.returncode not in (0, 1) or "Sanitizer" in err or "runtime error" in err:
            res.append("!" + flags[0] + f" rc={r.returncode} " + err[-200:])
        elif r.returncode == 1 and not err.strip():
            res.append("x" + flags[0] + " failed without a message")
    if not res:
        return "o", ""
    return res[0][0], "; ".join(x[1:] for x in res)


def collect(args, gen_dir):
    files = []
    for d in CASES + [gen_dir]:
        if not os.path.isdir(d):
            continue
        for fn in sorted(os.listdir(d)):
            if fn.endswith(".c"):
                files.append(os.path.join(d, fn))
    if args.only:
        files = [f for f in files if args.only in os.path.basename(f)]
    return files


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    ap.add_argument("--targets", default="")
    ap.add_argument("--validate", action="store_true",
                    help="期待値の側の確かめだけ（sgcc で組まない）")
    ap.add_argument("--sgcc", default="")
    ap.add_argument("--csmith", type=int, default=0, help="Csmith の本数（0 で行わない）")
    ap.add_argument("--fuzz", type=int, default=0, help="変異の本数（0 で行わない）")
    ap.add_argument("--report", default=os.path.join(REPO, "build", "reports", "sgcc_adv.md"))
    ap.add_argument("-j", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()

    tg = TARGETS
    if args.targets:
        want = args.targets.split(",")
        tg = [t for t in TARGETS if t[0] in want]

    with tempfile.TemporaryDirectory(prefix="sgcc_adv_") as td:
        env = Env(td, args)
        env.build()
        if not env.ia16:
            print("warning: ia16-elf-gcc not found; 16-bit int references are not checked")
        gen_dir = os.path.join(td, "gen")
        os.makedirs(gen_dir)
        sys.path.insert(0, HERE)
        import gen_limits  # noqa: E402
        gen_limits.generate(gen_dir)
        if args.fuzz:
            import fuzz  # noqa: E402
            fuzz.generate(gen_dir, [p for p in collect(args, "") if "/cases/" in p],
                          args.fuzz)
        files = collect(args, gen_dir)
        rows = []
        bad_cases = []

        def do_case(path):
            meta = parse_meta(path)
            work = tempfile.mkdtemp(dir=td)
            name = os.path.basename(path)
            if meta["kind"] == "robust":
                if args.validate:
                    return name, meta, {}, []
                return name, meta, {"robust": robust_one(env, path, meta, work)}, []
            probs, refs = [], {}
            if meta["kind"] == "run":
                probs, refs = ref_run(env, path, meta, work)
            elif meta["kind"] == "diag":
                r = sh(["gcc", "-m32", "-std=c99", "-pedantic-errors", "-fsyntax-only",
                        "-I", HERE, path])
                if r.returncode == 0:
                    probs.append("host gcc -pedantic-errors accepts this diag case")
            res = {}
            if not args.validate:
                for t in tg:
                    res[t[0]] = run_target(env, path, meta, t, work, refs)
            return name, meta, res, probs

        with concurrent.futures.ThreadPoolExecutor(args.j) as ex:
            for name, meta, res, probs in ex.map(do_case, files):
                rows.append((name, meta, res))
                if probs:
                    bad_cases.append((name, probs))
                line = name.ljust(34) + " ".join(
                    (res[k][0] if k in res else " ").ljust(2) for k in
                    (["robust"] if meta["kind"] == "robust" else [t[0] for t in tg]))
                print(line, flush=True)
                if probs:
                    for p in probs:
                        print("   CASE PROBLEM: " + p[:400])

        if args.csmith and not args.validate:
            import csmith_run  # noqa: E402
            rows.extend(csmith_run.run(env, tg, args.csmith, td))

        write_report(args.report, rows, tg, bad_cases)
        n_bad = sum(1 for _, _, res in rows for v in res.values() if v[0] in "x!")
        print(f"\nsgcc_adv: {len(rows)} items, {n_bad} failures, "
              f"{len(bad_cases)} case problems; report {args.report}")
        return 1 if (n_bad or bad_cases) else 0


def write_report(path, rows, tg, bad_cases):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    cols = [t[0] for t in tg]
    with open(path, "w", encoding="utf-8") as f:
        f.write("# sgcc の意地悪テストの結果\n\n")
        f.write("記号: o 一致 / x 不一致・組めない / ! 落ちた・止まった / - 対象外（理由は下）\n\n")
        f.write("| 項目 | 種類 | " + " | ".join(cols) + " |\n")
        f.write("|---|---|" + "---|" * len(cols) + "\n")
        for name, meta, res in rows:
            if "robust" in res:
                cells = [res["robust"][0]] + [""] * (len(cols) - 1)
            else:
                cells = [res.get(c, (" ", ""))[0] for c in cols]
            f.write(f"| {name} | {meta['kind']} | " + " | ".join(cells) + " |\n")
        f.write("\n## 詳細\n\n")
        for name, meta, res in rows:
            for k, (sym, why) in res.items():
                if sym != "o" and why:
                    why = why.replace("\n", " ").replace("|", "/")
                    f.write(f"- `{name}` {k} {sym}: {why}\n")
        if bad_cases:
            f.write("\n## 項目そのものの問題（期待値の側で通らない。項目を直す）\n\n")
            for name, probs in bad_cases:
                for p in probs:
                    f.write(f"- `{name}`: {p[:400]}\n")


if __name__ == "__main__":
    sys.exit(main())
