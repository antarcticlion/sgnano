"""ホスト試験の gcc の呼び出しを、ファイルごとに並べて・控えつきで行う（2026-12-18）。

sgcc を ASan + UBSan で 1 回に組むと 10 分を超え、それを試しごとにくり返していた。
run(["gcc", 引数..., 元の .c..., "-o", 出力]) は subprocess.run と同じ結果の形を返す。
控えは ~/.cache/sgnano_hostcc（SGNANO_HOSTCC_CACHE で変更）。鍵は引数と、その .c が読む
すべてのファイルの中身（gcc -MM で求める）なので、ヘッダや .inc を直せば組み直す。"""
import concurrent.futures as cf
import fcntl
import hashlib
import os
import subprocess
import threading

CACHE = os.environ.get("SGNANO_HOSTCC_CACHE",
                       os.path.expanduser("~/.cache/sgnano_hostcc"))


def _call(cmd):
    return subprocess.run(cmd, capture_output=True, text=True)


def _key(flags, src):
    r = _call([flags[0], *flags[1:], "-MM", "-MT", "x", src])
    if r.returncode != 0:
        return None, r
    # -I は読んだファイルの並びに表れるので鍵に入れない（試しごとに違っていた）
    ff = sorted(f for f in flags if not f.startswith("-I"))
    h = hashlib.md5(("\0".join(ff) + "\0" + src).encode())
    for p in r.stdout.replace("\\\n", " ").split()[1:]:
        with open(p, "rb") as f:
            h.update(p.encode() + b"\0" + f.read())
    return h.hexdigest(), r


def _compile(flags, src):
    k, r = _key(flags, src)
    if k is None:
        return None, r
    obj = os.path.join(CACHE, k + ".o")
    # 試しを並べて始めると同じものを何本も組むので、先に来た 1 つだけが組み、ほかは待つ
    with open(os.path.join(CACHE, "lock." + k[:2]), "w") as lk:
        fcntl.flock(lk, fcntl.LOCK_EX)
        if os.path.exists(obj):
            os.utime(obj)
            return obj, None
        tmp = "%s.%d.%d.o" % (obj[:-2], os.getpid(), threading.get_ident())
        r = _call([*flags, "-c", src, "-o", tmp])
        if r.returncode != 0:
            return None, r
        os.replace(tmp, obj)
        return obj, r


def _trim(keep=300):
    """古い控えを消す（新しいほうから keep 個を残す）"""
    fs = [os.path.join(CACHE, f) for f in os.listdir(CACHE) if f.endswith(".o")]
    for f in sorted(fs, key=os.path.getmtime, reverse=True)[keep:]:
        try:
            os.remove(f)
        except OSError:
            pass


def run(cmd, **_):
    os.makedirs(CACHE, exist_ok=True)
    i = cmd.index("-o")
    out = cmd[i + 1]
    rest = cmd[:i] + cmd[i + 2:]
    srcs = [a for a in rest[1:] if a.endswith(".c") and not a.startswith("-")]
    libs = [a for a in rest[1:] if a.startswith("-l")]
    flags = [a for a in rest if a not in srcs and a not in libs]
    # 変数の追跡は大きな関数で時間を食うだけで、試しには要らない
    flags.append("-fno-var-tracking")
    with cf.ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as ex:
        res = list(ex.map(lambda s: _compile(flags, s), srcs))
    for obj, r in res:
        if obj is None:
            return r
    r = _call([*flags, *[o for o, _ in res], *libs, "-o", out])
    _trim()
    return r


if __name__ == "__main__":
    import sys
    q = run(sys.argv[1:])
    sys.stderr.write(q.stderr)
    sys.exit(q.returncode)
