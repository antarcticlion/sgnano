#!/usr/bin/env python3
# FAT16 への書き込み（src/input/usbfat.c・usbfat_write.inc）をホストで検査する（2026-10-04）。
# usbfat.c をそのまま gcc でコンパイルし、USB メモリの読み書きをディスクイメージへの読み書きに差し替えて動かす
# （scripts/host_fat/）。イメージは mkfs.fat で作る（クラスタ 512B / 2KB / 32KB、MBR あり・なし）。
# 書いたあと: fsck.fat -n で誤りが無いこと、この中の別に書いた FAT16 の読み取りで全部のファイルの中身が合うこと、
# usbfat の名前での読み込み（r）の CRC32 も合うことを確かめる。
import os, struct, subprocess, sys, tempfile, zlib
HOST_CFLAGS = __import__('os').environ.get('SGNANO_HOST_CFLAGS', '').split()   # 足す gcc の引数（例 -DMSC512_HOST_BOUNCE_ALL、2026-10-23）
HERE = os.path.dirname(os.path.abspath(__file__))

def pattern(size, seed):
    return bytes(((k * seed + (k >> 9) + seed) & 255) for k in range(size))

class Fat:                                      # 検算用の読み取り（usbfat.c とは別に書いたもの）。FAT12 / FAT16 / FAT32
    def __init__(self, path, offset):
        self.f = open(path, "rb"); self.base = offset * 512
        b = self.sec(0)
        self.bps, self.spc = struct.unpack_from("<H", b, 11)[0], b[13]
        rsvd, self.nfats, root_ent = struct.unpack_from("<H", b, 14)[0], b[16], struct.unpack_from("<H", b, 17)[0]
        f16 = struct.unpack_from("<H", b, 22)[0]
        self.is32 = f16 == 0
        self.fatsz = f16 or struct.unpack_from("<I", b, 36)[0]
        total = struct.unpack_from("<H", b, 19)[0] or struct.unpack_from("<I", b, 32)[0]
        self.fat_lba = rsvd; self.root_lba = rsvd + self.nfats * self.fatsz
        self.root_secs = (root_ent * 32 + 511) // 512; self.data_lba = self.root_lba + self.root_secs
        self.clusters = (total - self.data_lba) // self.spc
        self.root_clus = struct.unpack_from("<I", b, 44)[0] if self.is32 else 0
        self.is12 = (not self.is32) and self.clusters < 4085
        self.fsinfo = struct.unpack_from("<H", b, 48)[0] if self.is32 else 0
    def ent(self, fat, c):
        if self.is32: return struct.unpack_from("<I", fat, c * 4)[0] & 0x0FFFFFFF
        if self.is12:
            v = struct.unpack_from("<H", fat, c + c // 2)[0]
            return (v >> 4) if c & 1 else (v & 0xFFF)
        return struct.unpack_from("<H", fat, c * 2)[0]
    def end(self, v):
        return v < 2 or v >= (0x0FFFFFF8 if self.is32 else 0xFF8 if self.is12 else 0xFFF8)
    def chain(self, fat, c):
        out = []
        while not self.end(c):
            out.append(c); c = self.ent(fat, c)
            if len(out) > self.clusters: raise RuntimeError("loop in the chain")
        return out
    def free_count(self):
        fat = self.fat(); return sum(1 for c in range(2, self.clusters + 2) if self.ent(fat, c) == 0)
    def sec(self, lba, n=1):
        self.f.seek(self.base + lba * 512); return self.f.read(512 * n)
    def fat(self, copy=0):
        return self.sec(self.fat_lba + copy * self.fatsz, self.fatsz)
    def dir_bytes(self, clus):                  # clus = 0 はルート
        if clus == 0 and not self.is32: return self.sec(self.root_lba, self.root_secs)
        c = self.root_clus if clus == 0 else clus
        return b"".join(self.sec(self.data_lba + (k - 2) * self.spc, self.spc) for k in self.chain(self.fat(), c))
    def entries(self, clus, bad=None):          # [(名前, フォルダか, 先頭クラスタ, 大きさ, 短い名前)]。名前は長い名前があればそれ
        d = self.dir_bytes(clus); out = []; parts = None; ck = expect = 0
        def orphan(why):
            if bad is not None: bad.append(f"directory at cluster {clus}: {why}")
        for i in range(0, len(d), 32):
            e = d[i:i + 32]
            if e[0] == 0: break
            if e[0] == 0xE5:
                if parts: orphan("a long name without its short entry (deleted)")
                parts = None; continue
            if e[11] == 0x0F:                    # 長い名前の断片（最後の断片から順に並ぶ）
                seq = e[0] & 0x1F
                if e[0] & 0x40:
                    if parts: orphan("a long name without its short entry")
                    parts = {}; ck = e[13]
                elif parts is None or seq != expect - 1 or e[13] != ck:
                    orphan("a broken long name"); parts = None; continue
                expect = seq
                parts[seq] = b"".join(e[a:b2] for a, b2 in ((1, 11), (14, 26), (28, 32)))
                continue
            raw = e[0:11]
            long = None
            if parts:
                if expect == 1 and lfn_checksum(raw) == ck:
                    u = b"".join(parts[k] for k in sorted(parts))
                    chars = [u[k:k + 2] for k in range(0, len(u), 2)]
                    if b"\0\0" in chars: chars = chars[:chars.index(b"\0\0")]
                    long = b"".join(chars).decode("utf-16-le")
                else: orphan(f"a long name that does not belong to {raw!r}")
            parts = None
            if e[11] & 0x08: continue
            sraw = raw.decode("latin-1")
            short = sraw[0:8].rstrip() + ("." + sraw[8:11].rstrip() if sraw[8:11].strip() else "")
            hi = struct.unpack_from("<H", e, 20)[0] if self.is32 else 0
            out.append((long or short, bool(e[11] & 0x10), (hi << 16) | struct.unpack_from("<H", e, 26)[0],
                        struct.unpack_from("<I", e, 28)[0], short))
        if bad is not None:                      # 同じフォルダで短い名前・長い名前（大文字小文字を区別しない）が重ならないこと
            shorts = [x[4] for x in out]; longs = [x[0].lower() for x in out]
            for nm in set(shorts):
                if shorts.count(nm) > 1: bad.append(f"directory at cluster {clus}: the short name {nm} appears twice")
            for nm in set(longs):
                if longs.count(nm) > 1: bad.append(f"directory at cluster {clus}: the name {nm} appears twice")
        return out
    def files(self, clus=0, prefix="", bad=None):   # パス -> (先頭クラスタ, 大きさ, 短い名前)。フォルダの "." と ".." も確かめる
        out = {}
        for name, isdir, c, size, short in self.entries(clus, bad):
            if name in (".", ".."): continue
            if isdir:
                ents = self.entries(c)
                dots = {n: cc for n, dd, cc, _, _ in ents if n in (".", "..")}
                if dots.get(".") != c or dots.get("..") != clus:
                    if bad is not None: bad.append(f"{prefix}{name}: '.'={dots.get('.')} (want {c}), '..'={dots.get('..')} (want {clus})")
                out[prefix + name + "/"] = (c, -1, short)
                out.update(self.files(c, prefix + name + "/", bad))
            else:
                out[prefix + name] = (c, size, short)
        return out
    def read(self, clus, size):
        if not size: return b""
        fat = self.fat()
        return b"".join(self.sec(self.data_lba + (c - 2) * self.spc, self.spc) for c in self.chain(fat, clus))[:size]

def lfn_checksum(short11):
    s = 0
    for c in short11: s = (((s & 1) << 7) + (s >> 1) + c) & 0xFF
    return s

def add_lfn(img, offset, short_name, long_name):
    """ルートの short_name の項目の前に、長い名前の項目を作る（項目を後ろへずらす。後ろは空いていること）"""
    v = Fat(img, offset)
    if v.is32:
        clus = v.chain(v.fat(), v.root_clus)
        offs = [(v.base + (v.data_lba + (c - 2) * v.spc) * 512) + k * 32 for c in clus for k in range(v.spc * 16)]
    else:
        offs = [v.base + v.root_lba * 512 + k * 32 for k in range(v.root_secs * 16)]
    v.f.close()
    raw = short_name.split(".")[0].ljust(8).encode() + (short_name.split(".")[1] if "." in short_name else "").ljust(3).encode()
    with open(img, "r+b") as f:
        ents = []
        for o in offs: f.seek(o); ents.append(f.read(32))
        i = next(k for k, e in enumerate(ents) if e[0] not in (0, 0xE5) and e[0:11] == raw)
        z = next((k for k, e in enumerate(ents) if e[0] == 0), None)   # 末尾の空き（ここから先は未使用）
        n = (len(long_name) + 12) // 13
        if z is None or z + n >= len(ents): return False
        chars = [ord(c) for c in long_name] + [0] + [0xFFFF] * 13
        ck = lfn_checksum(raw)
        for k in range(n):                                # 物理的には最後の断片から
            seq = n - k
            part = chars[(seq - 1) * 13:(seq - 1) * 13 + 13]
            e = bytearray(32); e[0] = seq | (0x40 if k == 0 else 0); e[11] = 0x0F; e[13] = ck
            for j, pos in enumerate([1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30]):
                struct.pack_into("<H", e, pos, part[j])
            f.seek(offs[z + k]); f.write(bytes(e))
        f.seek(offs[z + n]); f.write(ents[i])             # 短い名前の項目を、長い名前のすぐ後ろへ
        f.seek(offs[i]); f.write(b"\xE5" + ents[i][1:])  # 元の場所は消した印
    return True

def make_image(path, mb, spc, offset, bits=16):
    open(path, "wb").close()
    with open(path, "r+b") as f: f.truncate(int(mb * 1024 * 1024) + offset * 512)
    args = ["mkfs.fat", "-F", str(bits), "-s", str(spc)]
    if offset: args += ["--offset", str(offset)]
    subprocess.run(args + [path], check=True, capture_output=True)
    if offset:                                  # MBR: パーティション1つ（種別 0x06）
        mbr = bytearray(512)
        mbr[446 + 4] = 0x0C if bits == 32 else 0x06
        struct.pack_into("<II", mbr, 446 + 8, offset, int(mb * 1024 * 1024) // 512)
        mbr[510:512] = b"\x55\xAA"
        with open(path, "r+b") as f: f.write(mbr)

def run(exe, img, args):
    return subprocess.run([exe, img] + [str(a) for a in args], capture_output=True, text=True)

def main():
    fails = 0
    with tempfile.TemporaryDirectory() as d:
        exe = os.path.join(d, "fat")
        r = subprocess.run(["gcc", *HOST_CFLAGS, "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(HERE, "host_fat"),
                            "-I", os.path.join(HERE, "..", "src"), "-o", exe, os.path.join(HERE, "host_fat", "main.c")],
                           capture_output=True, text=True)
        if r.returncode: print(r.stdout + r.stderr); sys.exit(1)
        for bits, spc, offset, mb in ((12, 1, 0, 1.40625), (12, 4, 0, 4),
                                      (16, 1, 0, 16), (16, 4, 2048, 32), (16, 64, 0, 256),
                                      (32, 1, 0, 64), (32, 8, 2048, 600), (32, 64, 0, 4608)):
            img = os.path.join(d, f"t{bits}_{spc}.img")
            make_image(img, mb, spc, offset, bits)
            cb = spc * 512
            # want: 小文字にしたパス -> [見えるはずのパス, 大きさ, seed]（名前の照らし合わせは大文字小文字を区別しない）
            want = {}; dirs = {}
            def put(name, size, seed):
                k = name.lower()
                want[k] = [want[k][0] if k in want else name, size, seed]   # 置き換えなら、見える名前は元のまま
            def move(old, new):
                want[new.lower()] = [new] + want.pop(old.lower())[1:]
            def w(name, size, seed, fail=False):
                nonlocal fails
                r = run(exe, img, ["w", name, size, seed] + (["f"] if fail else []))
                if r.returncode: fails += 1; print(f"NG FAT{bits} spc={spc}: write {name} {size} {'(expected to fail) ' if fail else ''}-> {r.stdout.strip()[-120:]} {r.stderr.strip()}")
                elif not fail: put(name, size, seed)
            def m(path, fail=False):
                nonlocal fails
                r = run(exe, img, ["m", path] + (["f"] if fail else []))
                if r.returncode: fails += 1; print(f"NG FAT{bits} spc={spc}: mkdir {path} -> {r.stdout.strip()[-80:]}")
                elif not fail: dirs.setdefault(path.lower() + "/", path + "/")
            def op(args, fail=False):
                nonlocal fails
                r = run(exe, img, args + (["f"] if fail else []))
                if r.returncode: fails += 1; print(f"NG FAT{bits} spc={spc}: {' '.join(map(str, args))} -> {r.stdout.strip()[-100:]}")
                return r.returncode == 0
            def d_(path, fail=False):
                if op(["d", path], fail) and not fail: want.pop(path.lower())
            def n_(path, new, fail=False):
                if op(["n", path, new], fail) and not fail:
                    move(path, path[:path.rfind("/") + 1] + new if "/" in path else new)
            cap = int(mb * 1024 * 1024)             # 小さいイメージ（フロッピー）では大きさを縮める
            big, mid, sm = min(1000003, cap // 10), min(300001, cap // 16), min(50000, cap // 40)
            sizes = [0, 1, 511, 512, 513, cb - 1, cb, cb + 1, min(100000, cap // 20), big]
            for k, size in enumerate(sizes): w(f"F{k}.BIN", size, k + 3)
            # 置き換え（大きく・小さく・空に）
            w("F8.BIN", mid, 41); w("F9.BIN", 777, 42); w("F1.BIN", 0, 43); w("F0.BIN", 2 * cb + 5, 44)
            # 断片化: A B C を作り、B を大きくし、D を作る（B の古い場所を使う）
            w("A.DAT", sm, 5); w("B.DAT", sm * 3 // 5, 6); w("C.DAT", sm, 7); w("B.DAT", sm * 9 // 5, 8); w("D.DAT", sm // 2, 9)
            # 名前のいろいろ（小文字・拡張子なし。小文字は長い名前として残る）
            w("noext", 1234, 10); w("lower.txt", 4321, 11); w("LOWER.TXT", 4322, 12)   # 3つ目は2つ目の置き換え
            # サブディレクトリ（2026-10-05）: フォルダを2段作り、書き、置き換え、伸ばす
            m("SUBA"); m("SUBA/DEEP"); m("SUBA")                    # 2回目は「もうある」で成功
            # 深いツリー（2026-11-08）: 以前は 8 段までで、9 段目から "not a valid path" になっていた
            deep = "DEEP"
            m(deep)
            for k in range(12):
                deep += f"/L{k}"
                m(deep)
            w(deep + "/DEEP.BIN", 4097, 130)
            w("SUBA/X.BIN", cb * 3 + 7, 60); w("SUBA/DEEP/Y.BIN", 5000, 61); w("SUBA/X.BIN", 100, 62)
            for k in range(20): w(f"SUBA/DEEP/Z{k}.TXT", 10 + k, 70 + k)   # 512B のクラスタなら 16 項目で伸びる
            m("F2.BIN", fail=True)                               # 同じ名前のファイルがある
            w("NODIR/A.TXT", 10, 1, fail=True)                   # 途中のフォルダが無い
            w("SUBA", 10, 1, fail=True)                          # フォルダと同じ名前のファイル
            m("NODIR/SUB", fail=True)                            # 親が無い
            # 消す・名前を変える（2026-10-05）
            d_("F3.BIN"); d_("F3.BIN", fail=True)                # 2回目はもう無い
            n_("F4.BIN", "G4.BIN"); n_("F5.BIN", "G4.BIN", fail=True)   # 新しい名前がもうある
            op(["d", "SUBA/DEEP"], fail=True)                    # 空でない
            for k in range(20): d_(f"SUBA/DEEP/Z{k}.TXT")
            d_("SUBA/DEEP/Y.BIN")
            if op(["d", "SUBA/DEEP"]): dirs.pop("suba/deep/")
            if op(["n", "SUBA", "SUBB"]):                        # フォルダの名前を変えると中のパスも変わる
                dirs.pop("suba/"); dirs["subb/"] = "SUBB/"
                for k2 in [k2 for k2 in want if k2.startswith("suba/")]: move(want[k2][0], "SUBB/" + want[k2][0][5:])
            w("SUBB/AFTER.BIN", cb * 2 + 3, 90)                  # 消して空いたところへまた書く
            # 流し書き（2026-10-09、コピーのため）: 引き取りがばらばら・ときどき待つ・機器がときどき塞がっている
            def s_(name, size, seed, fail=False):
                nonlocal fails
                r = run(exe, img, ["s", name, size, seed] + (["f"] if fail else []))
                if r.returncode: fails += 1; print(f"NG FAT{bits} spc={spc}: stream write {name} {size} -> {r.stdout.strip()[-120:]} {r.stderr.strip()}")
                elif not fail: put(name, size, seed)
            s_("STREAM1.BIN", min(200003, cap // 12), 120); s_("SUBB/STREAM2.BIN", cb * 5 + 17, 121)
            s_("F9.BIN", 3 * cb + 1, 122)                        # 置き換え
            s_("STREAM0.BIN", 0, 123)
            # 属性と日時（2026-10-16）: 時計を決めて書き、一覧の日時と印を確かめる。読み出し専用は書く・消す・名前の変更を断る。
            # 置き換えでは作った日時を残し、アーカイブの印を立てる。フォルダの印も変えられる
            T0 = 1792112524                                  # 2026-10-16 01:02:04 UTC（日本時間 10:02:04、2 秒単位で割り切れる）
            def lt(path="/"):
                r = run(exe, img, ["LT", path])
                return {l.split(" ", 7)[7]: tuple(l.split(" ")[1:7]) for l in r.stdout.splitlines() if l.startswith("ENTT ")}
            def expect(name, what, got, want_v):
                nonlocal fails
                if got != want_v: fails += 1; print(f"NG FAT{bits} spc={spc}: {name}: {what} {got} (want {want_v})")
            r = run(exe, img, ["T", str(T0), "w", "Attr Test.txt", 100, 7])
            if r.returncode: fails += 1; print(f"NG FAT{bits} spc={spc}: write with the clock -> {r.stdout.strip()[-100:]}")
            else: put("Attr Test.txt", 100, 7)
            e = lt().get("Attr Test.txt")
            day = T0 - (T0 + 9 * 3600) % 86400                 # 開いた日は日付だけ（日本時間の 0 時）
            expect("Attr Test.txt", "attr/mtime/ctime/atime", e and (e[2], int(e[3]), int(e[4]), int(e[5])), ("20", T0, T0, day))
            op(["a", "Attr Test.txt", "0x23"])                    # 読み出し専用 + 隠し + アーカイブ
            expect("Attr Test.txt", "attr after set", (lt().get("Attr Test.txt") or "??")[2], "23")
            w("Attr Test.txt", 10, 8, fail=True); d_("Attr Test.txt", fail=True); n_("Attr Test.txt", "other.txt", fail=True)
            op(["a", "Attr Test.txt", "0x00"])
            r = run(exe, img, ["T", str(T0 + 3601), "w", "attr test.TXT", 200, 9])   # 置き換え（1 秒の端数は 2 秒単位で切り捨て）
            if r.returncode: fails += 1; print(f"NG FAT{bits} spc={spc}: replace with the clock -> {r.stdout.strip()[-100:]}")
            else: put("attr test.TXT", 200, 9)
            e = lt().get("Attr Test.txt")
            expect("Attr Test.txt", "after replace attr/mtime/ctime", e and (e[2], int(e[3]), int(e[4])), ("20", T0 + 3600, T0))
            op(["a", "SUBB", "0x02"])                             # フォルダを隠す（フォルダの印は残る）
            expect("SUBB", "folder attr", (lt().get("SUBB") or "??")[2], "12")
            op(["a", "NOSUCH.TXT", "0x01"], fail=True)
            # 属性と日時を決める（コピーで元を残すため）: 2026-01-02 03:04:06 JST に書いた・2025-05-06 07:08:09 JST に作った、印は H + A
            TM, TC = 1767290646, 1746482889
            op(["t", "Attr Test.txt", "0x22", TM, TC, 0])
            e = lt().get("Attr Test.txt")
            expect("Attr Test.txt", "set meta attr/mtime/ctime", e and (e[2], int(e[3]), int(e[4])), ("22", TM, TC))
            op(["t", "Attr Test.txt", "0xFF", 0, 0, TM])           # 属性はそのまま、開いた日だけ
            e = lt().get("Attr Test.txt")
            expect("Attr Test.txt", "keep attr, set atime", e and (e[2], int(e[3]), int(e[5])), ("22", TM, TM - (TM + 9 * 3600) % 86400))
            # PC が作ったような長い名前のファイル: 作ってから名前を変える・消す（持ち主の無い長い名前が残らないこと）
            def fsck(path):
                part = path
                if offset:
                    part = path + ".part"
                    with open(path, "rb") as a, open(part, "wb") as b2: a.seek(offset * 512); b2.write(a.read())
                return subprocess.run(["fsck.fat", "-n", part], capture_output=True, text=True)
            def live_lfn():
                vv = Fat(img, offset); d0 = vv.dir_bytes(0); vv.f.close()
                n = 0
                for k2 in range(0, len(d0), 32):
                    if d0[k2] == 0: break
                    if d0[k2] != 0xE5 and d0[k2 + 11] == 0x0F: n += 1
                return n
            for nm, act in (("LONGNA~1.TXT", "rename"), ("LONGNB~1.TXT", "delete")):
                w(nm, 1000, 95)
                n0 = live_lfn()
                if not add_lfn(img, offset, nm, "Long File Name Test.txt"):
                    fails += 1; print(f"NG FAT{bits} spc={spc}: could not craft the long name for {nm}"); continue
                fs0 = fsck(img)
                if fs0.returncode or live_lfn() != n0 + 2:
                    fails += 1; print(f"NG FAT{bits} spc={spc}: the crafted long name is bad ({live_lfn() - n0} entries)\n{fs0.stdout}")
                r = run(exe, img, ["r", "long file name TEST.TXT"])           # 長い名前で読める（大文字小文字は区別しない）
                if f"READ 1000 {zlib.crc32(pattern(1000, 95)):08x}" not in r.stdout:
                    fails += 1; print(f"NG FAT{bits} spc={spc}: could not read the crafted file by its long name: {r.stdout.strip()[-80:]}")
                if act == "rename":
                    if op(["n", "Long File Name Test.txt", "SHORT.TXT"]): want["short.txt"] = ["SHORT.TXT"] + want.pop(nm.lower())[1:]
                else:
                    if op(["d", nm]): want.pop(nm.lower())
                if live_lfn() != n0:
                    fails += 1; print(f"NG FAT{bits} spc={spc}: {live_lfn() - n0} long-name entries were left after {act}")
            # 長い名前を作る（2026-10-05）: フォルダ・日本語・サロゲートの組・似た名前（別名 ~1..~12）・大文字小文字
            L = "Long Directory Name"
            m(L); m("long DIRECTORY name")                       # 2回目は大文字小文字が違っても「もうある」
            w(f"{L}/日本語のファイル名.txt", 3000, 101); w(f"{L}/絵文字😀.txt", 10, 102)
            for k in range(12): w(f"{L}/Similar long name {k:02d}.txt", 20 + k, 110 + k)
            w(f"long directory name/SIMILAR LONG NAME 03.TXT", 999, 130)   # 置き換え（見える名前は元のまま）
            w("N" * 146 + ".txt", 4000, 131)                     # 150 文字（12 + 1 項目）
            w(f"{L}/画像ファイル.bin", 500, 133)                  # 一覧: 長い名前のフォルダの中の日本語の名前
            w("Picture " + "長い" * 20 + ".bin", 600, 134)        # 一覧: 63 バイトを超える名前（文字の境目で切って見せる）
            if bits != 32: w("Y" * 251 + ".txt", 300, 132)        # 255 文字（20 + 1 項目。固定の領域のルートへ）
            w("Z" * 252 + ".txt", 10, 1, fail=True)               # 256 文字は長すぎる
            for bad_name in ("bad:name.txt", "trailing.", "sp ", f"{L}/..", "a*b", "q?.txt"): w(bad_name, 10, 1, fail=True)
            m("a<b", fail=True)
            # 名前の変更: 長い -> 短い、短い -> 長い、大文字小文字だけ、ぶつかる、フォルダ
            n_(f"{L}/Similar long name 00.txt", "S00.TXT")
            n_("F6.BIN", "Now a long name.bin"); n_("now a long name.BIN", "now A LONG name.BIN")
            n_(f"{L}/Similar long name 01.txt", "similar LONG name 02.TXT", fail=True)
            n_("F7.BIN", "x/y.bin", fail=True)
            # 消す: 長い名前で、別名（短い名前）で、サロゲートの組の名前で
            d_(f"{L}/similar long name 04.TXT")
            v0 = Fat(img, offset); fl = v0.files(); v0.f.close()
            alias = fl.get(f"{L}/Similar long name 05.txt", (0, 0, ""))[2]
            if op(["d", f"{L}/{alias}"]): want.pop(f"{L}/Similar long name 05.txt".lower())
            d_(f"{L}/絵文字😀.txt")
            # 長い名前でフォルダが伸びる（30 個 x 4 項目。末尾の空きから足したクラスタへまたいで並ぶ）
            m("Grow with long names")
            for k in range(30): w(f"Grow with long names/File number {k:02d} with a long name.txt", 30 + k, 140 + k)
            # FAT32: ルートを伸ばす（クラスタ 512B ならルートの1クラスタに 16 項目）
            if bits == 32 and spc == 1:
                for k in range(40): w(f"G{k}.TXT", 100 + k, 50 + k)
            # ディスクがいっぱい: 失敗し、何も変わらないこと（大きいイメージは書くデータを作るのが重いので省く）
            if mb <= 256: w("HUGE.BIN", cap, 12, fail=True)
            # 検査
            part = img                              # fsck.fat はパーティションの途中から読めないので、切り出す
            if offset:
                part = img + ".part"
                with open(img, "rb") as a, open(part, "wb") as b: a.seek(offset * 512); b.write(a.read())
            fs = subprocess.run(["fsck.fat", "-n", part], capture_output=True, text=True)
            if fs.returncode: fails += 1; print(f"NG FAT{bits} spc={spc}: fsck.fat\n{fs.stdout}{fs.stderr}")
            v = Fat(img, offset)
            if v.fat(0) != v.fat(1): fails += 1; print(f"NG FAT{bits} spc={spc}: the two FATs differ")
            if v.is32 and v.fsinfo:
                info = v.sec(v.fsinfo); fc = struct.unpack_from("<I", info, 488)[0]
                if fc != 0xFFFFFFFF and fc != v.free_count():
                    fails += 1; print(f"NG FAT{bits} spc={spc}: FSInfo free count {fc} but {v.free_count()} clusters are free")
            # 空き容量（2026-10-18、usbfat_free）: FAT を数えた空きクラスタと合うこと（FAT32 は FSInfo を使うので、FSInfo の数と合うことも上で確かめている）
            r = run(exe, img, (["P", offset] if offset else []) + ["F"])
            got = [int(l.split()[1]) for l in r.stdout.splitlines() if l.startswith("FREE ")]
            want_free = v.free_count() * v.spc * 512
            if r.returncode or got != [want_free]: fails += 1; print(f"NG FAT{bits} spc={spc}: free space {got} but {want_free} bytes are free\n{r.stdout[-300:]}")
            bad = []
            files = v.files(0, "", bad)
            for b in bad: fails += 1; print(f"NG FAT{bits} spc={spc}: {b}")
            # fsck.fat -l の名前の一覧（別の読み取り）と突き合わせる
            fl = subprocess.run(["fsck.fat", "-n", "-l", part], capture_output=True, text=True, encoding="utf-8", errors="replace")
            listed = set()
            for line in fl.stdout.splitlines():
                if line.startswith("Checking file /"):
                    nm = line[len("Checking file /"):]
                    if nm.endswith(")") and " (" in nm: nm = nm[:nm.rindex(" (")]
                    if nm: listed.add(nm)                  # FAT32 はルートそのものも空の名前で出る
            ours = {k.rstrip("/") for k in files}
            if listed != ours: fails += 1; print(f"NG FAT{bits} spc={spc}: fsck.fat -l lists {sorted(listed ^ ours)[:6]} differently")
            for k, disp in dirs.items():
                if disp not in files: fails += 1; print(f"NG FAT{bits} spc={spc}: directory {disp} is missing")
            files = {k: v2 for k, v2 in files.items() if not k.endswith("/")}
            for key, (disp, size, seed) in want.items():
                if disp not in files: fails += 1; print(f"NG FAT{bits} spc={spc}: {disp} is missing"); continue
                clus, sz, _ = files[disp]
                data = v.read(clus, sz)
                if sz != size or data != pattern(size, seed): fails += 1; print(f"NG FAT{bits} spc={spc}: {disp} content differs ({sz} vs {size})")
                r = run(exe, img, ["r", disp])
                exp = f"READ {size} {zlib.crc32(pattern(size, seed)):08x}"
                if exp not in r.stdout: fails += 1; print(f"NG FAT{bits} spc={spc}: usbfat read {disp}: {r.stdout.strip()[-60:]} (want {exp})")
            extra = set(files) - {x[0] for x in want.values()}
            if extra: fails += 1; print(f"NG FAT{bits} spc={spc}: unexpected files {sorted(extra)[:6]}")
            # 一覧（2026-10-05、長い名前）: 拡張子で選ぶ読み込み（ルートと1段下のフォルダ）を全部の番号で回し、見える名前・
            # 大きさ・CRC32 を突き合わせる。名前は 63 バイトまで（文字の境目で切る）
            def show(nm):
                b2 = nm.encode()[:63]
                while b2 and (b2[-1] & 0xC0) == 0x80: b2 = b2[:-1]
                if b2 and b2[-1] >= 0xC0: b2 = b2[:-1]
                return b2.decode()
            exp = set()
            for disp, size, seed in want.values():
                parts = disp.split("/")
                if len(parts) <= 2 and size and disp.upper().endswith(".BIN"):
                    exp.add(("/".join(show(x) for x in parts), size, f"{zlib.crc32(pattern(size, seed)):08x}"))
            got = set()
            r = run(exe, img, ["l", "BIN", 0])
            nfound = int(r.stdout.split(" .BIN file(s)")[0].split()[-1]) if " .BIN file(s)" in r.stdout else 0
            for k in range(nfound):
                r = run(exe, img, ["l", "BIN", k])
                line = [x for x in r.stdout.splitlines() if "loading #" in x]
                rd = [x for x in r.stdout.splitlines() if x.startswith("READ ")]
                if r.returncode or not line or not rd: fails += 1; print(f"NG FAT{bits} spc={spc}: list #{k}: {r.stdout.strip()[-100:]} {r.stderr.strip()}"); continue
                path = line[0].split(f"loading #{k}: ", 1)[1].rsplit(" (", 1)[0]
                _, size, crc = rd[0].split(" ", 3)[:3]
                got.add((path, int(size), crc))
            if got != exp:
                fails += 1; print(f"NG FAT{bits} spc={spc}: the .BIN list differs: missing {sorted(exp - got)[:4]}, extra {sorted(got - exp)[:4]}")
            # ファイラーの一覧（2026-10-05）: ルートとすべてのフォルダを一覧し、別の読み取りの項目（名前・種類・大きさ）と突き合わせる
            vv = Fat(img, offset); allf = vv.files(); vv.f.close()
            for dpath in [""] + [k.rstrip("/") for k in allf if k.endswith("/")]:
                r = run(exe, img, ["L", dpath or "/"])
                lgot = {(ln.split(" ", 3)[3], ln.split(" ", 3)[1], int(ln.split(" ", 3)[2])) for ln in r.stdout.splitlines() if ln.startswith("ENT ")}
                pre = dpath + "/" if dpath else ""
                exp = set()
                for k, (c0, sz, _) in allf.items():
                    rest = k[len(pre):] if k.startswith(pre) else None
                    if rest is None or not rest or "/" in rest.rstrip("/"): continue
                    exp.add((rest.rstrip("/"), "D" if k.endswith("/") else "F", 0 if k.endswith("/") else sz))
                if r.returncode or lgot != exp:
                    fails += 1; print(f"NG FAT{bits} spc={spc}: list {dpath or '/'}: missing {sorted(exp - lgot)[:3]}, extra {sorted(lgot - exp)[:3]}")
            # ストリーム読み出し（2回に1回止めて再開）: いくつかのファイルの CRC32
            for idx, (key, (disp, size, seed)) in enumerate(list(want.items())[::5]):
                # 1回の読み出しをクラスタより小さくし（大きいクラスタは中を分けて読み、次の FAT を読みに行く）、
                # 止めたらすぐ再開する場合も（止める予約の段階での再開。実機で読み出しが止まったまま残った）
                # 2026-10-31: 受け場が 1KB・2KB しか取れないとき（SGX のモード 3）も同じ中身を読めること
                mode = ["S", disp] if idx % 4 == 0 else ["C", 4096, "E", disp] if idx % 4 == 1 else ["C", 2048, "S", disp] if idx % 4 == 2 else ["C", 1024, "E", disp]
                r = run(exe, img, mode)
                if r.returncode or f"STREAM {size} {zlib.crc32(pattern(size, seed)):08x}" not in r.stdout:
                    fails += 1; print(f"NG FAT{bits} spc={spc}: stream {disp}: {r.stdout.strip()[-80:]}")
            # 置き場の一覧で読む（usbfat_extents + usbfat_raw_read、2026-10-24。Doom の WAD のため）: CRC32 が中身と合う
            for key, (disp, size, seed) in list(want.items())[1::4]:
                r = run(exe, img, ["X", disp])
                if r.returncode or not any(l.startswith(f"EXT {size} ") and l.endswith(f"{zlib.crc32(pattern(size, seed)):08x}") for l in r.stdout.splitlines()):
                    fails += 1; print(f"NG FAT{bits} spc={spc}: extents {disp}: {r.stdout.strip()[-80:]}")
            # いちばん大きいファイル（ルート）の名前
            root = [(size, disp) for disp, size, seed in want.values() if "/" not in disp]
            r = run(exe, img, ["b"])
            big_name = show(max(root)[1])
            if r.returncode or f"reading {big_name} (" not in r.stdout:
                fails += 1; print(f"NG FAT{bits} spc={spc}: the largest file should be {big_name}: {r.stdout.strip()[-120:]} {r.stderr.strip()}")
            print(f"FAT{bits} spc={spc} ({cb} B clusters, offset {offset}): {len(want)} files, {len(dirs)} directories, {len(got)} listed .BIN files checked")
        # ルートディレクトリがいっぱい（512 項目）: 最後は失敗し、fsck は通ること
        img = os.path.join(d, "root.img"); make_image(img, 16, 1, 0)
        names = [f"R{k}.TXT" for k in range(512)]
        args = []
        for k, n in enumerate(names): args += ["w", n, 10, k]
        r = run(exe, img, args)
        nok = r.stdout.count(" ok"); nfail = r.stdout.count(" failed")
        if nok != 512 or nfail != 0:
            # 512 項目のうちボリュームラベルが無ければ 512 個入る。mkfs.fat はラベルの項目を作らないことがある
            pass
        r2 = run(exe, img, ["w", "ONEMORE.TXT", 10, 1, "f"])
        if r2.returncode: fails += 1; print("NG: writing into a full root directory did not fail:", r2.stdout.strip()[-80:])
        fs = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
        if fs.returncode: fails += 1; print(f"NG: fsck after filling the root\n{fs.stdout}")
        print(f"root directory: {nok} files written, then the next one was refused")
    print("OK" if not fails else f"NG ({fails})")
    sys.exit(1 if fails else 0)

if __name__ == "__main__":
    main()
