#!/usr/bin/env python3
# システムのドライブ S:（src/storage/sysdisk.c、2026-10-24）をホストで検査する。usbfat.c（scripts/host_fat/main.c）に sysdisk.c をつなぎ、
# フラッシュは 4MB の配列（消すと 0xFF、書くと 1 -> 0 だけ）。確かめること:
#   1. 消した状態のフラッシュから起動するとフォーマットされ、ルートにシステムのフォルダ 3 つ（属性 フォルダ + システム）があり、fsck.fat が通る
#   2. ファイルを書く・読む・名前を変える・消す、システムのフォルダの中にも書ける。中身は別に書いた FAT の読み手（test_fat_write.Fat）で一致
#   3. システムのフォルダ 3 つは、消す・名前を変えるのを断る（大文字小文字・末尾の / を変えても）。中のファイルは消せる
#   4. 起動し直してもフォーマットしない（中身が残る）、満杯で書き込みが失敗しても fsck が通る
#   5. 消さずに 0 -> 1 に書こうとしたことが無い
#   6. 4KB クラスタ（128 項目）を超えるフォルダ: 65 個目で 2 クラスタ目に伸び、一覧と読み書きが最後まで届く（2026-11-02）
#   7. デフラグと空きの 0 クリア（2026-11-02）
#   8. エンフラグ（2 クラスタ以上のファイルをランダムに切り裂く）と、そのあとのデフラグ（2026-11-02）
import importlib.util, os, shutil, subprocess, sys, tempfile, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
# 動的サイズ（sgcore）は SGNANO_HOST_CFLAGS=-DSGNANO_SYSDISK_DYNAMIC と SYSDISK_TEST_BYTES で
_cflags_str = os.environ.get("SGNANO_HOST_CFLAGS", "")
if "SGNANO_SYSDISK_DYNAMIC" in _cflags_str:
    _sbytes = int(os.environ.get("SYSDISK_TEST_BYTES", str(15 * 1024 * 1024)), 0)
    _blks = _sbytes // 4096
    _fblks = 1 if (_blks - 3) <= 2728 else 2
    CLUSTERS = min(_blks - (2 + _fblks), 4084)
elif "SGNANO_SYSDISK_8M" in _cflags_str:
    CLUSTERS = 2045
else:
    CLUSTERS = 1021
HOST_CFLAGS = _cflags_str.split()
spec = importlib.util.spec_from_file_location("tfw", os.path.join(HERE, "test_fat_write.py"))
tfw = importlib.util.module_from_spec(spec); spec.loader.exec_module(tfw)
pattern = tfw.pattern

fails = 0
def ng(msg):
    global fails
    fails += 1
    print("NG " + msg)

def run(exe, flash, args):
    return subprocess.run([exe, "-S", flash] + [str(a) for a in args], capture_output=True, text=True)

def stats(out):
    for l in out.splitlines():
        if l.startswith("SYSSTATS"):
            w = l.split()[1:]
            return {w[i]: int(w[i + 1]) for i in range(0, len(w), 2)}
    return {}

def fsck(img, what):
    r = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
    if r.returncode: ng(f"fsck after {what}:\n{r.stdout}{r.stderr}")

def main():
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "fat")
        r = subprocess.run(["gcc", *HOST_CFLAGS, "-O1", "-Wall", "-Wextra", "-Werror", "-DHOST_SYSDISK", "-DSGNANO_HOST_TEST",
                            "-I", os.path.join(HERE, "host_fat"), "-I", os.path.join(HERE, "..", "src"), "-o", exe,
                            os.path.join(HERE, "host_fat", "main.c"), os.path.join(HERE, "..", "src", "storage", "sysdisk.c")],
                           capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
        fl = os.path.join(d, "flash.bin")
        # 1. フォーマット
        r = run(exe, fl, ["LT", "/"])
        st = stats(r.stdout)
        if r.returncode or st.get("formats") != 1: ng(f"format: rc={r.returncode} {st} {r.stderr[-200:]}")
        ents = {l.split()[-1]: l.split() for l in r.stdout.splitlines() if l.startswith("ENTT")}
        for n in ("SystemSettings", "SystemFiles", "SystemLogs"):
            e = ents.get(n)
            if not e or e[1] != "D" or int(e[3], 16) & 0x14 != 0x14: ng(f"format: {n} is missing or not a system folder: {e}")
        for n in ("bin", "sbin"):
            e = ents.get(n)
            if not e or e[1] != "D" or not (int(e[3], 16) & 0x10): ng(f"format: {n} is missing or not a folder: {e}")
        for n in ("BIN", "SBIN"):
            if n in ents: ng(f"format: {n} is still uppercase")
        fsck(fl, "format")
        f = tfw.Fat(fl, 0)
        if not f.is12 or f.spc != 8 or f.clusters != CLUSTERS: ng(f"format: FAT12 with 4 KB clusters x CLUSTERS expected (is12={f.is12} spc={f.spc} clusters={f.clusters})")
        # 2. 書く・読む（大きさはクラスタの境目・ブロックの境目をまたぐもの）
        files = {"a.txt": (0, 1), "b.bin": (100, 2), "c.bin": (4096, 3), "d.bin": (5000, 4), "e.bin": (70000, 5),
                 "SystemSettings/conf.ini": (321, 6), "SystemLogs/boot.log": (9000, 7), "長い名前のファイル.txt": (1234, 8)}
        args = ["m", "work"]
        for n, (sz, sd) in files.items(): args += ["w", n, sz, sd]
        args += ["w", "work/x.bin", 20000, 9]
        r = run(exe, fl, args)
        st = stats(r.stdout)
        if r.returncode or r.stdout.count(" ok") != len(files) + 2 or st.get("formats") != 0:
            ng(f"write: rc={r.returncode} {r.stdout[-300:]} {r.stderr[-200:]}")
        files["work/x.bin"] = (20000, 9)
        fsck(fl, "writing")
        # 2026-12-18: 古いルート（BIN/SBIN の短い名前だけ・長い名前なし）を起動時に小文字へ直す。
        # 作り直したルートで SYSFSCK が通り、ファイルの中身も残ること。
        flm = os.path.join(d, "migrate.bin")
        shutil.copyfile(fl, flm)
        imgm = bytearray(open(flm, "rb").read())
        roff = f.root_lba * 512
        arr = [bytes(imgm[roff + k * 32:roff + k * 32 + 32]) for k in range(128)]
        out = []; k = 0
        while k < 128 and arr[k][0] != 0:
            e = arr[k]
            if e[11] == 0x0F and k + 1 < 128 and arr[k + 1][0:11] in (b"BIN        ", b"SBIN       "):
                k += 1
                continue
            out.append(e); k += 1
        imgm[roff:roff + 4096] = b"".join(out) + b"\0" * (4096 - len(out) * 32)
        open(flm, "wb").write(imgm)
        r = run(exe, flm, ["LT", "/"])
        namesm = [l.split()[-1] for l in r.stdout.splitlines() if l.startswith("ENTT ")]
        if "bin" not in namesm or "sbin" not in namesm or "BIN" in namesm or "SBIN" in namesm:
            ng(f"migrate: root names are not lowercase: {namesm}")
        r = run(exe, flm, ["r", "b.bin"])
        if "READ 100 " not in r.stdout: ng(f"migrate: b.bin read failed: {r.stdout[-200:]}")
        fsck(flm, "migrating root bin/sbin")
        f = tfw.Fat(fl, 0); bad = []
        got = f.files(0, "", bad)
        for b in bad: ng("layout: " + b)
        for n, (sz, sd) in files.items():
            if n not in got: ng(f"{n} is not on the disk"); continue
            c, size, _ = got[n]
            if size != sz or f.read(c, size) != pattern(sz, sd): ng(f"{n}: the contents do not match")
        # 3. 読む（usbfat の名前での読み込み）・消す・名前を変える・システムのフォルダは断る
        args = []
        for n in ("e.bin", "SystemLogs/boot.log"): args += ["r", n]
        args += ["n", "b.bin", "b2.bin", "d", "c.bin", "d", "SystemSettings/conf.ini"]
        for p in ("SystemSettings", "systemfiles", "/SystemLogs", "SYSTEMLOGS/", "bin", "/BIN", "sbin", "SBIN/"): args += ["d", p, "f"]
        for p in ("SystemSettings", "SystemFiles", "bin", "sbin"): args += ["n", p, "Other", "f"]
        r = run(exe, fl, args)
        for n in ("e.bin", "SystemLogs/boot.log"):
            sz, sd = files[n]
            if f"READ {sz} {zlib.crc32(pattern(sz, sd)):08x}" not in r.stdout: ng(f"read {n}: {r.stdout[-200:]}")
        if r.returncode: ng(f"delete / rename / refusals: rc={r.returncode} {r.stdout[-400:]}")
        rx = run(exe, fl, ["X", "e.bin", "X", "SystemLogs/boot.log"])    # 置き場の一覧で読む（2026-10-24）
        for n in ("e.bin", "SystemLogs/boot.log"):
            sz, sd = files[n]
            if not any(l.startswith(f"EXT {sz} ") and l.endswith(f"{zlib.crc32(pattern(sz, sd)):08x}") for l in rx.stdout.splitlines()): ng(f"extents {n}: {rx.stdout[-200:]}")
        if r.stdout.count("refused --") != 12: ng(f"the 12 refusals were not all seen: {r.stdout.count('refused --')}")
        fsck(fl, "delete and rename")
        got = tfw.Fat(fl, 0).files()
        for n in ("SystemSettings/", "SystemFiles/", "SystemLogs/", "bin/", "sbin/", "b2.bin"):
            if n not in got: ng(f"{n} should be there")
        for n in ("b.bin", "c.bin", "SystemSettings/conf.ini"):
            if n in got: ng(f"{n} should be gone")
        # 4. 起動し直し（フォーマットしない）・満杯
        r = run(exe, fl, ["F"])
        st = stats(r.stdout)
        if r.returncode or st.get("formats") != 0: ng(f"restart: formatted again {st}")
        free = int(r.stdout.split("FREE ")[1].split()[0]) if "FREE " in r.stdout else 0
        if free <= 0 or free > CLUSTERS * 4096: ng(f"free space {free}")
        r = run(exe, fl, ["DS"])
        ds = [l.split() for l in r.stdout.splitlines() if l.startswith("DRIVE ")]
        if not ds or len(ds[0]) != 4: ng(f"sysdisk free: {r.stdout[-200:]}")
        else:
            db, dc, dcl = int(ds[0][1]), int(ds[0][2]), int(ds[0][3])
            if dcl != CLUSTERS or dc * 4096 != db or dc != tfw.Fat(fl, 0).free_count(): ng(f"sysdisk free: {db} bytes / {dc} of {dcl} clusters")
        args = []
        for k in range(8): args += ["w", f"big{k}.bin", 300000, 20 + k]
        r = run(exe, fl, args)
        nok = r.stdout.count(" ok")
        if nok < 1 or nok > 8: ng(f"filling: {nok} of 8 x 300KB were written (the disk holds about 4 MB)")
        fsck(fl, "filling the disk")
        f = tfw.Fat(fl, 0); got = f.files()
        for k in range(nok):
            n = f"big{k}.bin"
            if n not in got or f.read(got[n][0], 300000) != pattern(300000, 20 + k): ng(f"{n} does not match after filling")
        # 5. 書き方
        st = stats(r.stdout)
        if st.get("bad"): ng(f"programmed 0 -> 1 without erasing: {st}")
        r = run(exe, fl, ["d", "big0.bin", "w", "small.bin", 3000, 1, "d", "small.bin"])
        st2 = stats(r.stdout)
        if r.returncode or st2.get("bad"): ng(f"delete / write / delete after filling: {st2} {r.stdout[-200:]}")
        fsck(fl, "the last run")
        print(f"S: formatted, {len(files)} files and the refusals checked, filled with {nok} x 300KB, last run {st}")
        # 6. 128 項目（4KB クラスタ 1 つ）を超えるフォルダ（2026-11-02）
        #    小文字の名前は長い名前の項目も使うので、64 個で 128 項目。65 個目でディレクトリが 2 クラスタ目に伸びる。
        #    S: を読むだけのときは buf / fatc などが NULL なので、FAT の読み先の役割をポインタで見分けると
        #    鎖が最初のクラスタで切れ、伸びた先の新しいファイルが見えなくなる（実機の S:/testapp で起きた）。
        fl2 = os.path.join(d, "many.bin")
        r = run(exe, fl2, ["LT", "/"])
        args = ["m", "many"]
        many = [f"many{k:02d}.txt" for k in range(70)]
        for k, n in enumerate(many): args += ["w", f"many/{n}", 8, 30 + k]
        r = run(exe, fl2, args)
        if r.returncode or r.stdout.count("WRITE ") != len(many): ng(f"many: writing {len(many)} files: rc={r.returncode} {r.stdout[-300:]}")
        r = run(exe, fl2, ["L", "many"])
        got = [l.split()[-1] for l in r.stdout.splitlines() if l.startswith("ENT ")]
        if sorted(got) != sorted(many): ng(f"many: the list has {len(got)} of {len(many)} names")
        # 伸びたあとに作ったファイルも、一覧・名前での読み込みの両方で見えること
        r = run(exe, fl2, ["w", "many/after.txt", 8, 123, "L", "many", "r", "many/after.txt", "r", f"many/{many[-1]}"])
        got = [l.split()[-1] for l in r.stdout.splitlines() if l.startswith("ENT ")]
        if "after.txt" not in got or len(got) != len(many) + 1: ng(f"many: after.txt is not in the list ({len(got)} names)")
        for n, sd in (("many/after.txt", 123), (f"many/{many[-1]}", 30 + len(many) - 1)):
            if f"READ 8 {zlib.crc32(pattern(8, sd)):08x}" not in r.stdout: ng(f"many: could not read {n}")
        f2 = tfw.Fat(fl2, 0); bad = []
        root = {e[0]: e for e in f2.entries(0, bad)}
        m = root.get("many")
        if not m or not m[1]: ng("many: the folder is missing")
        elif len(f2.chain(f2.fat(), m[2])) < 2: ng("many: the folder did not grow to a second cluster")
        else:
            names = [e[0] for e in f2.entries(m[2], bad) if e[0] not in (".", "..")]
            if sorted(names) != sorted(many + ["after.txt"]): ng(f"many: the disk holds {len(names)} names, expected {len(many) + 1}")
        for b in bad: ng("many layout: " + b)
        fsck(fl2, "a folder over one cluster")
        # 7. デフラグと空きの 0 クリア（2026-11-02）。a と c を消して穴をあけ、b と d を低い所へ寄せる
        fl3 = os.path.join(d, "defrag.bin")
        r = run(exe, fl3, ["LT", "/"])
        args = []
        for k, n in enumerate(("a.bin", "b.bin", "c.bin", "d.bin")): args += ["w", n, 100000, k + 1]
        args += ["m", "nest", "w", "nest/x.bin", 50000, 11, "w", "nest/y.bin", 50000, 12, "w", "nest/z.bin", 50000, 13]
        r = run(exe, fl3, args)
        if r.returncode or r.stdout.count("WRITE ") != 7: ng(f"defrag: writing 7 files: {r.stdout[-200:]}")
        r = run(exe, fl3, ["d", "a.bin", "d", "c.bin", "d", "nest/x.bin", "DF"])
        if r.returncode or "DEFRAG " not in r.stdout: ng(f"defrag: could not defragment: {r.stdout[-300:]}")
        fsck(fl3, "defragmenting")
        f3 = tfw.Fat(fl3, 0); got3 = f3.files(); bad = []
        for n, sd, sz in (("b.bin", 2, 100000), ("d.bin", 4, 100000), ("nest/y.bin", 12, 50000), ("nest/z.bin", 13, 50000)):
            if n not in got3: ng(f"defrag: {n} is missing"); continue
            c, size, _ = got3[n]
            if size != sz or f3.read(c, size) != pattern(sz, sd): ng(f"defrag: {n} does not match")
        bstart = got3.get("b.bin", (None,))[0]; dstart = got3.get("d.bin", (None,))[0]
        # ルートのフォルダ（SystemSettings・SystemFiles・SystemLogs・bin・sbin）がクラスタ 2〜6 を使うので、b は 7、d は 32 へ
        if bstart != 7 or dstart != 32: ng(f"defrag: the files did not move down (b={bstart}, d={dstart}; expected 7, 32)")
        free3 = f3.free_count()
        r = run(exe, fl3, ["DZ"])
        if r.returncode or f"ZERO {free3} {free3}" not in r.stdout: ng(f"zero: {r.stdout[-200:]}")
        fsck(fl3, "zeroing the free space")
        f3 = tfw.Fat(fl3, 0); zero_bad = []
        for c in range(2, f3.clusters + 2):
            if f3.ent(f3.fat(), c) == 0 and f3.sec(f3.data_lba + (c - 2) * f3.spc, f3.spc) != b"\0" * (f3.spc * 512): zero_bad.append(c)
        if zero_bad: ng(f"zero: {len(zero_bad)} free clusters are not zero (first {zero_bad[:5]})")
        fsck(fl3, "zeroing the free space (again)")
        # 8. エンフラグ（2026-11-02）: 2 クラスタ以上のファイルをずたずたに切り裂き、デフラグで戻せること
        fl4 = os.path.join(d, "enfrag.bin")
        r = run(exe, fl4, ["LT", "/"])
        args = []
        for k, n in enumerate(("ea.bin", "eb.bin", "ec.bin", "ed.bin")): args += ["w", n, 100000, 41 + k]
        r = run(exe, fl4, args)
        if r.returncode or r.stdout.count("WRITE ") != 4: ng(f"enfrag: writing 4 files: {r.stdout[-200:]}")
        r = run(exe, fl4, ["EF"])
        if r.returncode or "ENFRAG " not in r.stdout: ng(f"enfrag: could not fragment: {r.stdout[-300:]}")
        fsck(fl4, "enfragmenting")
        f4 = tfw.Fat(fl4, 0); got4 = f4.files()
        for n, sd in (("ea.bin", 41), ("eb.bin", 42), ("ec.bin", 43), ("ed.bin", 44)):
            if n not in got4: ng(f"enfrag: {n} is missing"); continue
            c, size, _ = got4[n]; ch = f4.chain(f4.fat(), c)
            gaps = sum(1 for i in range(len(ch) - 1) if ch[i + 1] != ch[i] + 1)
            if len(ch) != 25 or gaps == 0: ng(f"enfrag: {n} is not fragmented (len={len(ch)} gaps={gaps})")
            if f4.read(c, size) != pattern(size, sd): ng(f"enfrag: {n} does not match")
        r = run(exe, fl4, ["DF"])
        if r.returncode or "DEFRAG " not in r.stdout: ng(f"defrag after enfrag: {r.stdout[-300:]}")
        fsck(fl4, "defragmenting after enfrag")
        f4 = tfw.Fat(fl4, 0); got4 = f4.files()
        for n, sd in (("ea.bin", 41), ("eb.bin", 42), ("ec.bin", 43), ("ed.bin", 44)):
            if n not in got4: ng(f"defrag after enfrag: {n} is missing"); continue
            c, size, _ = got4[n]; ch = f4.chain(f4.fat(), c)
            gaps = sum(1 for i in range(len(ch) - 1) if ch[i + 1] != ch[i] + 1)
            if gaps: ng(f"defrag after enfrag: {n} still fragmented ({gaps} gaps)")
            if f4.read(c, size) != pattern(size, sd): ng(f"defrag after enfrag: {n} does not match")
        # 9. 後ろ詰め（2026-11-03）: 高いクラスタ側へ寄せ、そのあと前詰めで戻せること
        fl5 = os.path.join(d, "defrag_back.bin")
        r = run(exe, fl5, ["LT", "/"])
        args = []
        for k, n in enumerate(("ba.bin", "bb.bin", "bc.bin", "bd.bin")): args += ["w", n, 100000, 51 + k]
        r = run(exe, fl5, args)
        if r.returncode or r.stdout.count("WRITE ") != 4: ng(f"defrag back: writing 4 files: {r.stdout[-200:]}")
        r = run(exe, fl5, ["DB"])
        if r.returncode or "DEFRAGB " not in r.stdout: ng(f"defrag back: could not defragment: {r.stdout[-300:]}")
        fsck(fl5, "defragmenting to the back")
        f5 = tfw.Fat(fl5, 0); got5 = f5.files()
        starts = []
        for n, sd in (("ba.bin", 51), ("bb.bin", 52), ("bc.bin", 53), ("bd.bin", 54)):
            if n not in got5: ng(f"defrag back: {n} is missing"); continue
            c, size, _ = got5[n]; starts.append(c); ch = f5.chain(f5.fat(), c)
            gaps = sum(1 for i in range(len(ch) - 1) if ch[i + 1] != ch[i] + 1)
            if gaps: ng(f"defrag back: {n} is not contiguous ({gaps} gaps)")
            if f5.read(c, size) != pattern(size, sd): ng(f"defrag back: {n} does not match")
        if starts and min(starts) < f5.clusters - 150: ng(f"defrag back: files did not move high (starts={starts}, clusters={f5.clusters})")
        r = run(exe, fl5, ["DF"])
        if r.returncode or "DEFRAG " not in r.stdout: ng(f"defrag after back: could not defragment: {r.stdout[-300:]}")
        fsck(fl5, "defragmenting back to the front")
        f5 = tfw.Fat(fl5, 0); got5 = f5.files(); starts = []
        for n in ("ba.bin", "bb.bin", "bc.bin", "bd.bin"):
            if n in got5: starts.append(got5[n][0])
        if starts and max(starts) > 120: ng(f"defrag after back: files did not move low (starts={starts})")
        # 9. 検査・修復（2026-11-13）: 余分な鎖は切って終端にする・大きさ 0 なのに鎖があれば始まりも 0 にする
        fl6 = os.path.join(d, "check.bin")
        r = run(exe, fl6, ["LT", "/"])
        r = run(exe, fl6, ["w", "long.bin", 5000, 61, "w", "zero.bin", 1, 62, "w", "keep.bin", 9000, 63])
        if r.returncode or r.stdout.count("WRITE ") != 3: ng(f"check: writing 3 files: {r.stdout[-200:]}")
        f6 = tfw.Fat(fl6, 0); got6 = f6.files(); fat6 = f6.fat()
        img = bytearray(open(fl6, "rb").read())
        FAT = f6.fat_lba * 512
        def set12(c, v):
            bases = [FAT] if f6.nfats == 1 else [FAT, FAT + f6.fatsz * 512]
            for base in bases:
                o = base + c * 3 // 2
                if c & 1: img[o] = (img[o] & 0x0F) | ((v << 4) & 0xF0); img[o + 1] = (v >> 4) & 0xFF
                else: img[o] = v & 0xFF; img[o + 1] = (img[o + 1] & 0xF0) | ((v >> 8) & 0x0F)
        used = set()
        for n, (c, size, _) in got6.items():
            if c: used.update(f6.chain(fat6, c))
        free = [c for c in range(2, f6.clusters + 2) if c not in used]
        lc = f6.chain(fat6, got6["long.bin"][0])
        set12(lc[-1], free[0]); set12(free[0], free[1]); set12(free[1], 0xFFF)   # long.bin の鎖を 2 つ伸ばす（大きさは 2 クラスタのまま）
        zc = got6["zero.bin"][0]
        def dirent(name83):
            root = f6.root_lba * 512
            for k in range(128):
                e = root + k * 32
                if bytes(img[e:e + 11]) == name83: return e
            return None
        ez = dirent(b"ZERO    BIN")
        if ez is None: ng("check: zero.bin entry not found")
        else: img[ez + 28:ez + 32] = b"\0\0\0\0"                                # 大きさだけ 0 に（鎖は残る）
        open(fl6, "wb").write(img)
        r = run(exe, fl6, ["CKR"])
        if r.returncode or "SYSFSCK REPAIR" not in r.stdout: ng(f"check: repair failed: {r.stdout[-300:]}")
        fsck(fl6, "check and repair")
        f6 = tfw.Fat(fl6, 0); got6 = f6.files(); fat6 = f6.fat()
        if len(f6.chain(fat6, got6["long.bin"][0])) != 2: ng(f"check: long.bin chain is {len(f6.chain(fat6, got6['long.bin'][0]))} clusters (2 expected)")
        if f6.read(got6["long.bin"][0], 5000) != pattern(5000, 61): ng("check: long.bin does not match")
        if got6["zero.bin"][0] != 0: ng(f"check: zero.bin still starts at cluster {got6['zero.bin'][0]}")
        if f6.ent(fat6, zc) != 0 or f6.ent(fat6, free[0]) != 0 or f6.ent(fat6, free[1]) != 0: ng("check: the extra clusters are not free")
        if f6.read(got6["keep.bin"][0], 9000) != pattern(9000, 63): ng("check: keep.bin does not match")
        r = run(exe, fl6, ["CK"])
        if "size_fixed 0 freed 0 cross 0 bad 0" not in r.stdout: ng(f"check: second check is not clean: {r.stdout[-200:]}")
        # 10. クラスタ 2 消失問題の再現と修復（2026-11-23、α1 で発生した SystemSettings クラスタ 2 の 0xFF 化）
        fl7 = os.path.join(d, "cluster2_fix.bin")
        r = run(exe, fl7, ["LT", "/"])
        r = run(exe, fl7, ["w", "SystemSettings/test.cfg", 256, 71])
        if r.returncode or " ok" not in r.stdout: ng(f"c2 test write: {r.stdout[-200:]}")
        # クラスタ 2（データ先頭ブロック）をわざと全域 0xFF（消去状態）にする
        f7 = tfw.Fat(fl7, 0)
        c2_off = f7.data_lba * 512
        img7 = bytearray(open(fl7, "rb").read())
        img7[c2_off:c2_off + 4096] = b"\xFF" * 4096
        open(fl7, "wb").write(img7)
        # 修復前の fsck.fat はエラーになることを確認
        r_fsck_pre = subprocess.run(["fsck.fat", "-n", fl7], capture_output=True, text=True)
        if r_fsck_pre.returncode == 0: ng("corrupted cluster 2 unexpectedly passed fsck")
        # SYSFSCK 修復を実行
        r = run(exe, fl7, ["CKR"])
        if r.returncode or "SYSFSCK REPAIR" not in r.stdout: ng(f"c2 repair: failed: {r.stdout[-300:]}")
        fsck(fl7, "cluster 2 repair")
        # 再度 CK で検査がクリーンであることを確認
        r = run(exe, fl7, ["CK"])
        if "bad 0" not in r.stdout: ng(f"c2 repair: not clean after repair: {r.stdout[-200:]}")
    print("OK" if not fails else f"NG ({fails})")
    sys.exit(1 if fails else 0)

if __name__ == "__main__":
    main()
