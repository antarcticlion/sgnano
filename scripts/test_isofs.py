#!/usr/bin/env python3
# ISO9660 の一覧・ストリーム読み出し（src/input/isofs.c）をホストで検査する（2026-10-05、ファイラー）。
# pycdlib で ISO イメージを作り（Joliet あり・なし）、isofs.c をそのまま gcc でコンパイルして（scripts/host_iso/）、
# 全フォルダの一覧（名前・種類・大きさ）と、ファイルの中身（CRC32、2回に1回止めて再開・止める予約の段階での再開）を突き合わせる。
# pycdlib が無ければ飛ばす（pip install --user pycdlib）。
import io, os, subprocess, sys, tempfile, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
try:
    import pycdlib
except ImportError:
    print("isofs: pycdlib is not installed -- skipped (pip install --user pycdlib)")
    sys.exit(0)

def pattern(size, seed):
    return bytes(((k * seed + (k >> 11) + seed) & 255) for k in range(size))

# (ISO9660 のパス, Joliet のパス, 大きさ, seed, 隠し属性)。None はフォルダ
TREE = [
    ("/DOCS", "/Docs", None, 0, False),
    ("/DOCS/SUB", "/Docs/Sub folder", None, 0, False),
    ("/SECRET", "/Secret Dir", None, 0, True),
    ("/EMPTY.BIN;1", "/empty.bin", 0, 1, False),
    ("/ONE.TXT;1", "/one.txt", 1, 2, False),
    ("/S2047.BIN;1", "/s2047.bin", 2047, 3, False),
    ("/S2048.BIN;1", "/s2048.bin", 2048, 4, False),
    ("/S2049.BIN;1", "/s2049.bin", 2049, 5, False),
    ("/BIG.PNG;1", "/Big picture.png", 100000, 6, False),
    ("/DOCS/README.TXT;1", "/Docs/readme.txt", 5000, 7, False),
    ("/DOCS/JP.TXT;1", "/Docs/日本語の名前.txt", 3000, 8, False),
    ("/DOCS/SUB/DEEP.DAT;1", "/Docs/Sub folder/deep data.dat", 40000, 9, False),
    ("/NOEXT.;1", "/noext", 10, 10, False),      # 拡張子の無い名前は "NOEXT." と記録される
    ("/HIDDEN.TXT;1", "/hidden.txt", 1234, 11, True),
    ("/SECRET/INNER.DAT;1", "/Secret Dir/inner.dat", 4096, 12, True),
]

def set_hidden_flags(iso, joliet):
    """ISO9660 ディレクトリレコードの file_flags bit0 (Existence/Hidden) を立てる"""
    for p9660, pj, _, _, hidden in TREE:
        if not hidden:
            continue
        rec = iso.get_record(iso_path=p9660)
        rec.file_flags |= 0x01
        if joliet:
            jrec = iso.get_record(joliet_path=pj)
            jrec.file_flags |= 0x01

def make_iso(path, joliet):
    iso = pycdlib.PyCdlib()
    iso.new(interchange_level=1, joliet=3 if joliet else None)
    for p9660, pj, size, seed, _ in TREE:
        if size is None:
            if joliet: iso.add_directory(p9660, joliet_path=pj)
            else: iso.add_directory(p9660)
        else:
            data = pattern(size, seed)
            if joliet: iso.add_fp(io.BytesIO(data), size, p9660, joliet_path=pj)
            else: iso.add_fp(io.BytesIO(data), size, p9660)
    set_hidden_flags(iso, joliet)
    iso.write(path)
    iso.close()

def shown(p9660, pj, joliet):
    """isofs が見せる名前のパス（Joliet ならその名前、無ければ ;1 と末尾の . を外した 8.3）"""
    if joliet: return pj.lstrip("/")
    out = []
    for c in p9660.lstrip("/").split("/"):
        c = c.split(";")[0]
        out.append(c[:-1] if c.endswith(".") else c)
    return "/".join(out)

def main():
    fails = 0
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "iso")
        r = subprocess.run(["gcc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(HERE, "host_iso"),
                            "-I", os.path.join(HERE, "host_fat"), "-I", os.path.join(HERE, "..", "src"), "-o", exe,
                            os.path.join(HERE, "host_iso", "main.c")], capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
        for joliet in (True, False):
            img = os.path.join(d, "j.iso" if joliet else "p.iso")
            make_iso(img, joliet)
            files = {shown(a, b, joliet): (size, seed, hid) for a, b, size, seed, hid in TREE}
            dirs = [""] + [k for k, (size, _, _) in files.items() if size is None]
            for dpath in dirs:
                exp = set()
                for k, (size, _, hid) in files.items():
                    parent = k.rsplit("/", 1)[0] if "/" in k else ""
                    if parent == dpath:
                        tag = ("D" if size is None else "F") + ("H" if hid else "")
                        exp.add((k.rsplit("/", 1)[-1], tag, 0 if size is None else size))
                r = subprocess.run([exe, img, "L", dpath or "/"], capture_output=True, text=True)
                got = {(ln.split(" ", 3)[3], ln.split(" ", 3)[1], int(ln.split(" ", 3)[2])) for ln in r.stdout.splitlines() if ln.startswith("ENT ")}
                if r.returncode or got != exp:
                    fails += 1; print(f"NG joliet={joliet}: list {dpath or '/'}: missing {sorted(exp - got)}, extra {sorted(got - exp)} {r.stderr.strip()}")
            for k, (size, seed, _) in files.items():
                if size is None: continue
                want = f"STREAM {size} {zlib.crc32(pattern(size, seed)):08x}"
                for mode, path in (("S", k), ("E", k), ("S", k.upper() if joliet else k.lower())):   # 大文字小文字を区別しない
                    r = subprocess.run([exe, img, mode, path], capture_output=True, text=True)
                    if r.returncode or want not in r.stdout:
                        fails += 1; print(f"NG joliet={joliet}: {mode} {path}: {r.stdout.strip()[-60:]} {r.stderr.strip()} (want {want})")
            # 無いもの・フォルダを読もうとする
            for mode, path in (("S", "NOPE.TXT"), ("S", "DOCS" if not joliet else "Docs"), ("L", "nodir")):
                r = subprocess.run([exe, img, mode, path], capture_output=True, text=True)
                if not r.returncode: fails += 1; print(f"NG joliet={joliet}: {mode} {path} should fail: {r.stdout.strip()[-60:]}")
            print(f"isofs joliet={joliet}: {len(dirs)} directories, {sum(1 for v in files.values() if v[0] is not None)} files checked")
    print("OK" if not fails else f"NG ({fails})")
    sys.exit(1 if fails else 0)

if __name__ == "__main__":
    main()
