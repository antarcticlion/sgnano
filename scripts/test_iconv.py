#!/usr/bin/env python3
"""iconv（FreeBSD 由来のシェルコマンドと C ライブラリ）のホスト試験（2026-12-18）。

  python3 scripts/test_iconv.py

- C API 単体試験（scripts/host_iconv/test_iconv.c、ASan + UBSan）
- CLI の変換・オプション・エラー・ストリーム境界・全変換表の往復
- 生成物 apps/sgcc/sgcc_iconv.inc が最新であること
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
SDK = os.path.join(REPO, "sdk", "sgx")
INC = os.path.join(SDK, "include")
ICONV_C = os.path.join(SDK, "sgx_iconv.c")
CLI_C = os.path.join(REPO, "apps", "iconv", "iconv.c")
API_TEST = os.path.join(HERE, "host_iconv", "test_iconv.c")


def main():
    ok = 0
    ng = 0

    def check(cond, name):
        nonlocal ok, ng
        if cond:
            ok += 1
        else:
            ng += 1
            sys.stderr.write(f"FAIL: {name}\n")

    r = subprocess.run([sys.executable,
                        os.path.join(HERE, "gen_sgcc_iconv.py"), "--check"],
                       capture_output=True, text=True)
    check(r.returncode == 0,
          "gen_sgcc_iconv.py --check: " + (r.stderr or r.stdout).strip())

    with tempfile.TemporaryDirectory(prefix="iconv_test_") as td:
        api_exe = os.path.join(td, "test_iconv_api")
        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", f"-I{INC}", ICONV_C, API_TEST,
            "-o", api_exe,
        ], capture_output=True, text=True)
        check(r.returncode == 0, "compile API test: " + r.stderr[:300])
        if r.returncode == 0:
            rr = subprocess.run([api_exe], capture_output=True, text=True,
                                timeout=30)
            check(rr.returncode == 0,
                  f"API test: {rr.stdout.strip()} {rr.stderr[:300]}")

        cli = os.path.join(td, "iconv_host")
        r = subprocess.run([
            "gcc", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-DSGX_HOST_TEST",
            f"-I{INC}", ICONV_C, CLI_C, "-o", cli,
        ], capture_output=True, text=True)
        check(r.returncode == 0, "compile CLI: " + r.stderr[:300])
        if r.returncode != 0:
            print(f"test_iconv: {ok} OK, {ng} NG")
            return 1

        env = dict(os.environ)
        env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1"

        def run(args, data=b"", timeout=20):
            return subprocess.run([cli] + args, input=data,
                                  capture_output=True, timeout=timeout,
                                  env=env)

        # ---- 符号化の組（Python のコーデック名）----
        pycodec = {
            "UTF-8": "utf-8",
            "ASCII": "ascii",
            "Shift_JIS": "shift_jis",
            "EUC-JP": "euc_jp",
            "ISO-2022-JP": "iso2022_jp",
            "UTF-16LE": "utf-16-le",
            "UTF-16BE": "utf-16-be",
        }
        texts = [
            "Hello, world!\n",
            "日本語のテキスト 123",
            "あいうえおカキクケコ漢字",
            "漢字かなカナABC123!?",
        ]
        for src, pys in pycodec.items():
            for dst, pyd in pycodec.items():
                for text in texts:
                    try:
                        inp = text.encode(pys)
                        exp = text.encode(pyd)
                    except UnicodeEncodeError:
                        continue
                    r = run(["-f", src, "-t", dst], inp)
                    good = (r.returncode == 0 and r.stdout == exp and
                            r.stderr == b"")
                    if not good:
                        print(f"  src={src} dst={dst} text={text!r} "
                              f"rc={r.returncode} out={r.stdout.hex()} "
                              f"exp={exp.hex()} err={r.stderr!r}",
                              file=sys.stderr)
                    check(good, f"convert {src}->{dst} {text!r}")

        # ---- ファイル入力・複数ファイル・-入力・オプション形 ----
        f1 = os.path.join(td, "a.txt")
        f2 = os.path.join(td, "b.txt")
        text1 = "日本語のファイル\n"
        text2 = "second file\n"
        with open(f1, "wb") as f:
            f.write(text1.encode("utf-8"))
        with open(f2, "wb") as f:
            f.write(text2.encode("utf-8"))
        r = run(["-f", "UTF-8", "-t", "EUC-JP", f1])
        check(r.returncode == 0 and r.stdout == text1.encode("euc_jp"),
              "file argument")
        r = run(["-f", "UTF-8", "-t", "ISO-2022-JP", f1, f2])
        exp = (text1.encode("iso2022_jp") + text2.encode("iso2022_jp"))
        check(r.returncode == 0 and r.stdout == exp,
              "multiple files each flushed")
        r = run(["-f", "UTF-8", "-t", "UTF-16LE", "-"],
                text1.encode("utf-8"))
        check(r.returncode == 0 and r.stdout == text1.encode("utf-16-le"),
              "dash means stdin")
        r = run(["-fUTF-8", "-tEUC-JP"], text1.encode("utf-8"))
        check(r.returncode == 0 and r.stdout == text1.encode("euc_jp"),
              "attached -f/-t values")
        r = run(["--from-code=UTF-8", "--to-code=EUC-JP"],
                text1.encode("utf-8"))
        check(r.returncode == 0 and r.stdout == text1.encode("euc_jp"),
              "long options with =")
        r = run(["--from-code", "UTF-8", "--to-code", "EUC-JP"],
                text1.encode("utf-8"))
        check(r.returncode == 0 and r.stdout == text1.encode("euc_jp"),
              "long options separate")
        r = run([], text1.encode("utf-8"))
        check(r.returncode == 0 and r.stdout == text1.encode("utf-8"),
              "default UTF-8 to UTF-8")
        r = run(["-t", "UTF-16BE"], text1.encode("utf-8"))
        check(r.returncode == 0 and r.stdout == text1.encode("utf-16-be"),
              "default source UTF-8")
        r = run(["-f", "UTF-16LE"], text1.encode("utf-16-le"))
        check(r.returncode == 0 and r.stdout == text1.encode("utf-8"),
              "default destination UTF-8")
        r = run(["-cs", "-f", "UTF-8", "-t", "UTF-8"], b"A\xffB")
        check(r.returncode == 0 and r.stdout == b"AB" and r.stderr == b"",
              "-cs combined short options")

        # ---- -l / ヘルプ / オプションの誤り ----
        r = run(["-l"])
        names = ["UTF-8", "ASCII", "Shift_JIS", "ISO-2022-JP", "EUC-JP",
                 "UTF-16LE", "UTF-16BE"]
        check(r.returncode == 0 and
              all(n in r.stdout.decode() for n in names),
              "iconv -l lists supported encodings")
        r = run(["--help"])
        check(r.returncode == 0 and b"usage: iconv" in r.stdout,
              "--help")
        r = run(["-f"])
        check(r.returncode != 0 and b"usage:" in r.stderr, "-f without arg")
        r = run(["-z"])
        check(r.returncode != 0 and b"usage:" in r.stderr,
              "unknown short option")
        r = run(["--bogus"])
        check(r.returncode != 0 and b"usage:" in r.stderr,
              "unknown long option")
        r = run(["-f", "NOPE"], b"")
        check(r.returncode != 0 and b"unsupported encoding" in r.stderr,
              "unknown encoding")
        r = run([os.path.join(td, "missing.bin")])
        check(r.returncode != 0 and b"cannot open" in r.stderr,
              "missing input file")
        r = run(["-l", "extra"])
        check(r.returncode != 0 and b"usage:" in r.stderr,
              "-l with argument rejected")

        # ---- エラー・-c・-s・不完全 ----
        r = run(["-f", "UTF-8", "-t", "UTF-8"], b"A\xffB")
        check(r.returncode != 0 and r.stdout == b"A" and r.stderr != b"",
              "invalid UTF-8 stops with error")
        r = run(["-f", "UTF-8", "-t", "UTF-8"], b"A\xe3\x81")
        check(r.returncode != 0 and r.stdout == b"A" and
              b"incomplete" in r.stderr,
              "incomplete UTF-8 at EOF")
        r = run(["-c", "-f", "UTF-8", "-t", "UTF-8"], b"A\xe3\x81")
        check(r.returncode != 0 and r.stdout == b"A" and
              b"incomplete" in r.stderr,
              "-c still reports incomplete EOF")
        r = run(["-c", "-f", "UTF-8", "-t", "UTF-8"], b"A\xffB")
        check(r.returncode == 0 and r.stdout == b"AB" and r.stderr == b"",
              "-c skips invalid byte")
        r = run(["-c", "-f", "UTF-8", "-t", "ASCII"], "AéB".encode())
        check(r.returncode == 0 and r.stdout == b"AB",
              "-c skips unconvertible char")
        r = run(["-s", "-f", "UTF-8", "-t", "ASCII"], "AéB".encode())
        check(r.returncode != 0 and r.stdout == b"A" and r.stderr == b"",
              "-s suppresses diagnostics")

        # ---- BOM と単バイトの約束 ----
        r = run(["-f", "UTF-16LE", "-t", "UTF-8"], b"\xff\xfeA\x00")
        check(r.returncode == 0 and r.stdout == b"A",
              "UTF-16LE BOM is skipped")
        r = run(["-f", "UTF-16BE", "-t", "UTF-8"], b"\xfe\xff\x00A")
        check(r.returncode == 0 and r.stdout == b"A",
              "UTF-16BE BOM is skipped")
        r = run(["-f", "UTF-8", "-t", "UTF-16LE"], b"A")
        check(r.returncode == 0 and r.stdout == b"A\x00",
              "UTF-16LE emits no BOM")
        r = run(["-f", "UTF-8", "-t", "UTF-16BE"], b"A")
        check(r.returncode == 0 and r.stdout == b"\x00A",
              "UTF-16BE emits no BOM")
        r = run(["-f", "Shift_JIS", "-t", "UTF-8"], b"\x5c\x7e")
        check(r.returncode == 0 and r.stdout == b"\xc2\xa5\xe2\x80\xbe",
              "Shift_JIS 5C/7E -> yen/overline")
        r = run(["-f", "EUC-JP", "-t", "UTF-8"], b"\x5c\x7e")
        check(r.returncode == 0 and r.stdout == b"\xc2\xa5\xe2\x80\xbe",
              "EUC-JP 5C/7E -> yen/overline")
        r = run(["-f", "UTF-8", "-t", "ISO-2022-JP"],
                "¥‾\\~".encode("utf-8"))
        check(r.returncode == 0 and
              r.stdout == b"\x1b(J\\~\x1b(B\\~".replace(b"\\", b"\x5c"),
              "ISO-2022-JP Roman/ASCII switch")
        r = run(["-f", "ISO-2022-JP", "-t", "UTF-8"],
                b"\x1b(J\x5c\x7e\x1b(B\x5c\x7e")
        check(r.returncode == 0 and
              r.stdout == b"\xc2\xa5\xe2\x80\xbe\x5c\x7e",
              "ISO-2022-JP Roman/ASCII decode")

        # ---- FreeBSD の変換表（JIS X 0208:1990 の 0x213D など）----
        r = run(["-f", "EUC-JP", "-t", "UTF-8"], b"\xa1\xbd")
        check(r.returncode == 0 and r.stdout == b"\xe2\x80\x94",
              "FreeBSD JIS 0x213D decodes to U+2014")
        r = run(["-f", "Shift_JIS", "-t", "UTF-8"], b"\x81\x5c")
        check(r.returncode == 0 and r.stdout == b"\xe2\x80\x94",
              "Shift_JIS 0x815C decodes to U+2014")
        for enc, expbytes in (("EUC-JP", b"\xa1\xbd"),
                              ("Shift_JIS", b"\x81\x5c"),
                              ("ISO-2022-JP", b"\x1b$B\x21\x3d\x1b(B")):
            r = run(["-f", "UTF-8", "-t", enc],
                    b"\xe2\x80\x95")  # U+2015
            check(r.returncode == 0 and r.stdout == expbytes,
                  f"U+2015 -> {enc} 0x213D")
        r = run(["-f", "ISO-2022-JP", "-t", "UTF-8"],
                b"\x1b$@\x30\x22\x1b$B\x30\x22")
        check(r.returncode == 0 and
              r.stdout == b"\xe5\x95\x9e\xe5\x94\x96",
              "ISO-2022-JP JIS1978 and JIS1990 differ")
        r = run(["-f", "EUC-JP", "-t", "UTF-8"], b"\x8f\xa2\xaf")
        check(r.returncode == 0 and r.stdout == b"\xcb\x98",
              "EUC-JP JIS X 0212")
        r = run(["-f", "UTF-8", "-t", "EUC-JP"], b"\xcb\x98")
        check(r.returncode == 0 and r.stdout == b"\x8f\xa2\xaf",
              "UTF-8 -> EUC-JP JIS X 0212")

        # ---- 4KB の入力の境目に多重バイト文字・シフト列を置く ----
        big = b"A" * 4095 + "あ".encode("utf-8") + b"B" * 10
        r = run(["-f", "UTF-8", "-t", "EUC-JP"], big)
        exp = b"A" * 4095 + "あ".encode("euc_jp") + b"B" * 10
        check(r.returncode == 0 and r.stdout == exp,
              "UTF-8 multibyte split at 4096 boundary")
        r = run(["-f", "UTF-8", "-t", "ISO-2022-JP"], big)
        exp = (b"A" * 4095 + "\u3042".encode("iso2022_jp") + b"B" * 10)
        check(r.returncode == 0 and r.stdout == exp,
              "ISO-2022-JP output split at 4096 boundary")
        big_in = b"A" * 4095 + b"\x1b$B\x21\x21"
        r = run(["-f", "ISO-2022-JP", "-t", "UTF-8"], big_in)
        check(r.returncode == 0 and
              r.stdout == b"A" * 4095 + "\u3000".encode("utf-8"),
              "ISO-2022-JP escape split at 4096 boundary")

        # ---- 全変換表の往復（Python の復号結果を UTF-8 にして戻す）----
        # EUC-JP の JIS X 0208 と半角カナ
        euc_bytes = bytearray()
        euc_chars = []
        for a in range(0xA1, 0xFF):
            for b in range(0xA1, 0xFF):
                try:
                    s = bytes([a, b]).decode("euc_jp")
                except UnicodeDecodeError:
                    continue
                if len(s) == 1:
                    euc_bytes += bytes([a, b])
                    # FreeBSD の 0x213D は U+2014（Python は U+2015）
                    if (a, b) == (0xA1, 0xBD):
                        s = "\u2014"
                    euc_chars.append(s)
        for b in range(0xA1, 0xE0):
            try:
                s = bytes([0x8E, b]).decode("euc_jp")
            except UnicodeDecodeError:
                continue
            if len(s) == 1:
                euc_bytes += bytes([0x8E, b])
                euc_chars.append(s)
        u8 = "".join(euc_chars).encode("utf-8")
        r = run(["-f", "UTF-8", "-t", "EUC-JP"], u8)
        check(r.returncode == 0 and r.stdout == bytes(euc_bytes),
              "all EUC-JP JIS0208+kana chars round-trip")
        r = run(["-f", "EUC-JP", "-t", "UTF-8"], bytes(euc_bytes))
        # JIS 0x213D decode is U+2014, handled above; compare direct text.
        check(r.returncode == 0 and r.stdout == u8,
              "all EUC-JP JIS0208+kana bytes decode")
        # EUC-JP の JIS X 0212
        e212 = bytearray()
        c212 = []
        for a in range(0xA1, 0xFF):
            for b in range(0xA1, 0xFF):
                try:
                    s = bytes([0x8F, a, b]).decode("euc_jp")
                except UnicodeDecodeError:
                    continue
                if len(s) == 1:
                    e212 += bytes([0x8F, a, b])
                    c212.append(s)
        u212 = "".join(c212).encode("utf-8")
        # U+007E (tilde) is also in JIS X 0212 0x2237, but ASCII 0x7E is
        # preferred by iconv (and Python euc_jp), so expect Python's choice.
        exp212 = b"".join(s.encode("euc_jp") for s in c212)
        r = run(["-f", "UTF-8", "-t", "EUC-JP"], u212)
        check(r.returncode == 0 and r.stdout == exp212,
              "all EUC-JP JIS0212 chars round-trip")
        r = run(["-f", "EUC-JP", "-t", "UTF-8"], bytes(e212))
        check(r.returncode == 0 and r.stdout == u212,
              "all EUC-JP JIS0212 bytes decode")
        # Shift_JIS の 2 バイトと半角カナ
        sj = bytearray()
        sjchars = []
        for a in list(range(0x81, 0xA0)) + list(range(0xE0, 0xFD)):
            for b in list(range(0x40, 0x7F)) + list(range(0x80, 0xFD)):
                try:
                    s = bytes([a, b]).decode("shift_jis")
                except UnicodeDecodeError:
                    continue
                if len(s) == 1:
                    if (a, b) == (0x81, 0x5C):
                        s = "\u2014"
                    sj += bytes([a, b])
                    sjchars.append(s)
        for b in range(0xA1, 0xE0):
            s = chr(0xFF61 + (b - 0xA1))
            sj.append(b)
            sjchars.append(s)
        usj = "".join(sjchars).encode("utf-8")
        r = run(["-f", "UTF-8", "-t", "Shift_JIS"], usj)
        check(r.returncode == 0 and r.stdout == bytes(sj),
              "all Shift_JIS chars round-trip")
        r = run(["-f", "Shift_JIS", "-t", "UTF-8"], bytes(sj))
        check(r.returncode == 0 and r.stdout == usj,
              "all Shift_JIS bytes decode")
        # ISO-2022-JP の JIS X 0208:1990
        pairs = bytearray()
        for a in range(0x21, 0x7F):
            for b in range(0x21, 0x7F):
                try:
                    s = bytes([0x1B, 0x24, 0x42, a, b, 0x1B, 0x28, 0x42]) \
                        .decode("iso2022_jp")
                except UnicodeDecodeError:
                    continue
                if len(s) == 1:
                    pairs += bytes([a, b])
        expected_u8 = bytearray()
        for i in range(0, len(pairs), 2):
            a, b = pairs[i], pairs[i + 1]
            if (a, b) == (0x21, 0x3D):
                ch = "\u2014"
            else:
                ch = bytes([a | 0x80, b | 0x80]).decode("euc_jp")
            expected_u8 += ch.encode("utf-8")
        r = run(["-f", "ISO-2022-JP", "-t", "UTF-8"],
                b"\x1b$B" + bytes(pairs) + b"\x1b(B")
        check(r.returncode == 0 and r.stdout == bytes(expected_u8),
              "all ISO-2022-JP JIS0208 bytes decode")
        r = run(["-f", "UTF-8", "-t", "ISO-2022-JP"], bytes(expected_u8))
        check(r.returncode == 0 and
              r.stdout == b"\x1b$B" + bytes(pairs) + b"\x1b(B",
              "all ISO-2022-JP JIS0208 chars round-trip")

        # ---- sgcc の内蔵 <iconv.h> ----
        sys.path.insert(0, HERE)
        import test_sgcc_headers as tsh
        sgcc = tsh.build_sgcc(td, None)
        decl_src = r'''
#include <iconv.h>
static void *a = (void *)&iconv_open;
static void *b = (void *)&iconv;
static void *c = (void *)&iconv_close;
int main(void) { return (a == b) || (b == c); }
'''
        decl_c = os.path.join(td, "iconv_decl.c")
        with open(decl_c, "w", encoding="utf-8") as f:
            f.write(decl_src)
        for tgt in ("x86", "6502", "z80", "68000"):
            obj = os.path.join(td, f"iconv_decl_{tgt}.o")
            rr = subprocess.run([sgcc, f"--target={tgt}", "-c", decl_c,
                                 "-o", obj], capture_output=True, text=True)
            check(rr.returncode == 0,
                  f"sgcc built-in iconv.h declarations ({tgt}): "
                  f"{rr.stderr.strip()[:200]}")
        # M33 でコンパイルして QEMU で実行
        qemu = os.path.join(HERE, "..", "build_tools", "qemu", "root",
                            "usr", "bin", "qemu-system-arm")
        if shutil.which("arm-none-eabi-gcc") and os.path.exists(qemu):
            sgcc_src = r'''
#include <iconv.h>
#include <stdio.h>
#include <string.h>
static char inb[64], outb[64];
int main(void) {
    static const unsigned char ja[9] = {
        0xE6, 0x97, 0xA5, 0xE6, 0x9C, 0xAC, 0xE8, 0xAA, 0x9E};
    static const unsigned char sj[6] = {
        0x93, 0xFA, 0x96, 0x7B, 0x8C, 0xEA};
    char *ip;
    char *op;
    size_t il;
    size_t ol;
    iconv_t cd = iconv_open("Shift_JIS", "UTF-8");
    if (cd == (iconv_t)-1) {
        puts("ICONV_OPEN_FAIL");
        return 1;
    }
    memcpy(inb, (const void *)ja, sizeof ja);
    ip = inb;
    il = sizeof ja;
    op = outb;
    ol = sizeof outb;
    if (iconv(cd, &ip, &il, &op, &ol) == (size_t)-1) {
        puts("ICONV_CONV_FAIL");
        return 2;
    }
    if (((size_t)(op - outb) != sizeof sj) ||
        (memcmp(outb, (const void *)sj, sizeof sj) != 0)) {
        puts("ICONV_BYTES_FAIL");
        return 3;
    }
    if (iconv_close(cd) != 0) {
        puts("ICONV_CLOSE_FAIL");
        return 4;
    }
    puts("ICONV_OK");
    return 0;
}
'''
            try:
                run_o = tsh.build_m33_loader(td)
                res = tsh.run_m33_sgx(sgcc, td, run_o, sgcc_src,
                                      "iconv_sgcc")
                check(res is not None and res[0] == 0 and
                      b"ICONV_OK" in res[1],
                      f"sgcc built-in iconv.h (m33 QEMU): {res}")
            except Exception as e:
                check(False, f"sgcc built-in iconv.h: {e}")

    print(f"test_iconv: {ok} OK, {ng} NG")
    return 0 if ng == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
