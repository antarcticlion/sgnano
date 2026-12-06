#!/usr/bin/env python3
# ファイルの分割と結合（src/filer/fsplit.c、2026-10-24。7-Zip の無圧縮の分割の形）をホストで検査する。usbfat.c と fsplit.c を
# scripts/host_fat/main.c でディスクイメージにつなぐ（流し書きの引き取りの中で元のセクタを直に読む仕組みも、そのまま通る）。
#   1. 10MB のファイルを 4MB ずつに分け（.001〜.003）、それぞれが元の該当の所と一致
#   2. 元を消して .001 から結合し、元と一致（別の FAT の読み手 test_fat_write.Fat で確かめる）、fsck.fat
#   3. 大きさが 512 の倍数でない部分（7-Zip は好きな大きさで切れる）もつなげる
#   4. .001 でない名前の結合は断る、続きの番号が抜けていればそこまで
#   5. 64 個を超える部品（101 個）を分けて結合する（2026-11-16: 以前は 64 個で黙って止まった）
# FAT16（クラスタ 2KB）と FAT32（4KB・32KB）で
import importlib.util, os, subprocess, sys, tempfile, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
HOST_CFLAGS = os.environ.get('SGNANO_HOST_CFLAGS', '').split()
spec = importlib.util.spec_from_file_location("tfw", os.path.join(HERE, "test_fat_write.py"))
tfw = importlib.util.module_from_spec(spec); spec.loader.exec_module(tfw)
pattern = tfw.pattern

fails = 0
def ng(msg):
    global fails
    fails += 1
    print("NG " + msg)

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "fat")
        r = subprocess.run(["gcc", *HOST_CFLAGS, "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(HERE, "host_fat"),
                            "-I", os.path.join(HERE, "..", "src"), "-o", exe, os.path.join(HERE, "host_fat", "main.c")], capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
        for bits, spc, mb in ((16, 4, 64), (32, 8, 300), (16, 64, 300)):
            img = os.path.join(d, f"f{bits}_{spc}.img")
            tfw.make_image(img, mb, spc, 0, bits)
            tag = f"FAT{bits} spc={spc}"
            size, seed, part = 10 * 1024 * 1024 + 12345, 7, 4 * 1024 * 1024
            want = pattern(size, seed)
            r = tfw.run(exe, img, ["m", "DOOM", "w", "DOOM/BIG.WAD", size, seed, "SPL", "DOOM/BIG.WAD", part])
            if r.returncode or "SPLITJOIN ok 3" not in r.stdout: ng(f"{tag}: split: {r.stdout[-300:]} {r.stderr[-300:]}"); continue
            f = tfw.Fat(img, 0); got = f.files()
            for k in range(3):
                n = f"DOOM/BIG.WAD.{k + 1:03d}"
                if n not in got: ng(f"{tag}: {n} is missing"); continue
                c, sz, _ = got[n]
                if f.read(c, sz) != want[k * part:(k + 1) * part]: ng(f"{tag}: {n} does not match the original")
            r = tfw.run(exe, img, ["d", "DOOM/BIG.WAD", "JOI", "DOOM/BIG.WAD.001", "r", "DOOM/BIG.WAD"])
            if r.returncode or "SPLITJOIN ok 3" not in r.stdout or f"READ {size} {zlib.crc32(want):08x}" not in r.stdout:
                ng(f"{tag}: join: {r.stdout[-300:]}")
            if "linking 3 parts in place" not in r.stdout: ng(f"{tag}: the 4MB parts should be joined by linking the clusters (2026-11-20)")
            f = tfw.Fat(img, 0); got = f.files()
            if "DOOM/BIG.WAD" not in got or f.read(got["DOOM/BIG.WAD"][0], size) != want: ng(f"{tag}: the joined file does not match (other reader)")
            if any(n.startswith("DOOM/BIG.WAD.") for n in got): ng(f"{tag}: parts are left after the join: {sorted(n for n in got if n.startswith('DOOM/BIG.WAD.'))}")
            fs = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
            if fs.returncode: ng(f"{tag}: fsck after the linked join\n{fs.stdout}")
            # 512 の倍数でない部分
            sizes = [(1000, 1), (70001, 2), (333, 3), (513, 4)]
            args = []
            for k, (sz, sd) in enumerate(sizes): args += ["w", f"ODD.BIN.{k + 1:03d}", sz, sd]
            args += ["JOI", "ODD.BIN.001", "r", "ODD.BIN"]
            cat = b"".join(pattern(sz, sd) for sz, sd in sizes)
            r = tfw.run(exe, img, args)
            if r.returncode or "SPLITJOIN ok 4" not in r.stdout or f"READ {len(cat)} {zlib.crc32(cat):08x}" not in r.stdout:
                ng(f"{tag}: join of odd-sized parts: {r.stdout[-300:]}")
            if "in place" in r.stdout: ng(f"{tag}: odd-sized parts must be copied, not linked")
            # 断る・抜け
            r = tfw.run(exe, img, ["JOI", "ODD.BIN.002"])
            if "SPLITJOIN failed" not in r.stdout: ng(f"{tag}: joining from .002 should be refused: {r.stdout[-200:]}")
            r = tfw.run(exe, img, ["d", "ODD.BIN.003", "JOI", "ODD.BIN.001", "r", "ODD.BIN"])
            two = pattern(*sizes[0]) + pattern(*sizes[1])
            if "SPLITJOIN ok 2" not in r.stdout or f"READ {len(two)} {zlib.crc32(two):08x}" not in r.stdout: ng(f"{tag}: a missing .003 should end the join at .002: {r.stdout[-300:]}")
            # 64 個を超える部品（2026-11-16: 結合が 64 個で黙って止まり「成功」と返していた）
            msz, msd = 100 * 1024 + 77, 9
            mwant = pattern(msz, msd)
            r = tfw.run(exe, img, ["m", "MANY", "w", "MANY/M.BIN", msz, msd, "SPL", "MANY/M.BIN", 1024])
            if r.returncode or "SPLITJOIN ok 101" not in r.stdout: ng(f"{tag}: split into 101 parts: {r.stdout[-300:]}")
            else:
                r = tfw.run(exe, img, ["d", "MANY/M.BIN", "JOI", "MANY/M.BIN.001", "r", "MANY/M.BIN"])
                if r.returncode or "SPLITJOIN ok 101" not in r.stdout or f"READ {msz} {zlib.crc32(mwant):08x}" not in r.stdout:
                    ng(f"{tag}: join of 101 parts: {r.stdout[-300:]}")
            # 鎖つなぎで 101 個（64KB ずつ。元を消さずに結合 = 同じ名前を退避して置き換える道も。2026-11-20）
            csz, csd, cpart = 101 * 65536 - 4321, 11, 65536
            cwant = pattern(csz, csd)
            r = tfw.run(exe, img, ["m", "CHAIN", "w", "CHAIN/C.BIN", csz, csd, "SPL", "CHAIN/C.BIN", cpart])
            if r.returncode or "SPLITJOIN ok 101" not in r.stdout: ng(f"{tag}: split into 101 parts of 64KB: {r.stdout[-300:]}")
            else:
                r = tfw.run(exe, img, ["JOI", "CHAIN/C.BIN.001", "r", "CHAIN/C.BIN"])
                if r.returncode or "SPLITJOIN ok 101" not in r.stdout or f"READ {csz} {zlib.crc32(cwant):08x}" not in r.stdout:
                    ng(f"{tag}: linked join of 101 parts: {r.stdout[-300:]}")
                if "linking 101 parts in place" not in r.stdout: ng(f"{tag}: 64KB parts should be linked")
                f = tfw.Fat(img, 0); got = f.files()
                if any(n.startswith("CHAIN/C.BIN.") or n.startswith("CHAIN/~") for n in got): ng(f"{tag}: leftovers after the linked join: {sorted(n for n in got if n.startswith('CHAIN/'))}")
                if "CHAIN/C.BIN" not in got or f.read(got["CHAIN/C.BIN"][0], csz) != cwant: ng(f"{tag}: the linked file does not match (other reader)")
            # 読み出し専用の部品があれば鎖つなぎにせず写す（項目を消せないので。部品はそのまま残る。2026-11-20）
            rsz, rsd = 3 * 65536, 13
            rwant = pattern(rsz, rsd)
            r = tfw.run(exe, img, ["w", "RO.BIN", rsz, rsd, "SPL", "RO.BIN", 65536, "d", "RO.BIN", "a", "RO.BIN.003", 1, "JOI", "RO.BIN.001", "r", "RO.BIN"])
            if r.returncode or "SPLITJOIN ok 3" not in r.stdout or f"READ {rsz} {zlib.crc32(rwant):08x}" not in r.stdout:
                ng(f"{tag}: join with a read-only part: {r.stdout[-300:]}")
            if "in place" in r.stdout: ng(f"{tag}: a read-only part must not be linked")
            f = tfw.Fat(img, 0); got = f.files()
            if not all(f"RO.BIN.{k:03d}" in got for k in (1, 2, 3)): ng(f"{tag}: the copied join should keep the parts")
            fs = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
            if fs.returncode: ng(f"{tag}: fsck\n{fs.stdout}")
            print(f"{tag}: split 10MB into 3, linked back, odd-sized parts copied, 101 parts joined, 101 parts linked")
    print("OK" if not fails else f"NG ({fails})")
    sys.exit(1 if fails else 0)

if __name__ == "__main__":
    main()
