#!/usr/bin/env python3
# SRAM に置かれているが、フラッシュへ移しても動く場面が変わらない関数を洗い出す（2026-10-17、SRAM の最適化のため）。
#   python3 scripts/find_sram_movable.py [build/sgnano.elf]
# 「移してよい」とみなすのは:
#   - SRAM（0x20000000〜）にある関数で、
#   - 直接の呼び手（bl / b.w、ベニヤを通すものも）がすべてフラッシュ（0x10000000〜）の関数、
#     つまりフラッシュのコードが動いてよい場面（起動時・アプリ時間・FB を隠しているとき）でしか動かない、
#   - 番地を取られていない（どのセクションにも「番地 + 1」の語が無い = 関数ポインタ・割り込みの表から呼ばれない）
# 呼び手が無い（番地も取られていない）関数は、どこからも呼ばれないとみなして別に出す。
# 呼び手の呼び手まではたどらない（呼び手が SRAM の関数なら、その SRAM の関数が熱い経路かどうかは分からないので残す）。
# 出てきたものは候補にすぎない。__not_in_flash_func の印の付いたもの（熱い経路の台帳）は除く。移すかどうかは人が決める
import re, struct, subprocess, sys
from collections import defaultdict

ELF = sys.argv[1] if len(sys.argv) > 1 else "build/sgnano.elf"
NM = "arm-none-eabi-nm"
OBJDUMP = "arm-none-eabi-objdump"


def is_ram(a): return 0x20000000 <= a < 0x20082000


def is_flash(a): return 0x10000000 <= a < 0x11000000


# 関数の表（番地・大きさ・名前）
funcs = []
for l in subprocess.run([NM, "-S", "--defined-only", ELF], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 4 and p[2] in "tTwW":
        funcs.append((int(p[0], 16), int(p[1], 16), p[3]))
funcs.sort()
starts = [f[0] for f in funcs]


def owner(a):
    import bisect
    i = bisect.bisect_right(starts, a) - 1
    if i >= 0 and funcs[i][0] <= a < funcs[i][0] + max(funcs[i][1], 2):
        return funcs[i]
    return None


# 直接の呼び出し（bl / b.w / b）
dis = subprocess.run([OBJDUMP, "-d", "--no-show-raw-insn", ELF], capture_output=True, text=True).stdout
call_re = re.compile(r"^\s*([0-9a-f]+):\s+(bl|blx|b[a-z]{0,2}(?:\.w|\.n)?|cbn?z)\s+(?:r\d+, )?([0-9a-f]+)\s+<([^>]+)>")   # 呼び出しと、条件つき・cbz の分岐も（関数の外へ飛ぶ末尾の呼び出し）
callers = defaultdict(set)                 # 呼ばれる関数の番地 -> 呼び手の番地
veneer_target = {}                         # ベニヤの番地 -> 本当の行き先の名前
cur_name = None
cur_addr = 0
vname_re = re.compile(r"^([0-9a-f]+) <(.+)>:$")
lines = dis.splitlines()
for i, l in enumerate(lines):
    m = vname_re.match(l)
    if m:
        cur_addr = int(m.group(1), 16); cur_name = m.group(2)
        continue
    m = call_re.match(l)
    if m:
        at = int(m.group(1), 16)
        tgt = int(m.group(3), 16)
        callers[tgt].add(at)
# ベニヤ（__xxx_veneer）: 中の「ldr pc」や「b」で行き先を決める。名前から本体を引く
name2addr = {}
for a, s, n in funcs:
    name2addr.setdefault(n, a)
for a, s, n in funcs:
    if n.endswith("_veneer") and n.startswith("__"):
        real = n[2:-len("_veneer")]
        if real in name2addr:
            veneer_target[a] = name2addr[real]
# ベニヤを通る呼び出しは、ベニヤの呼び手を本体の呼び手に足す（ベニヤの置き場ではなく呼び手の置き場で見る）
for va, real in veneer_target.items():
    for c in callers.get(va, ()):
        callers[real].add(c)

# 番地を取られている関数: 全部のセクションの 4 バイトの語に「番地 | 1」があるか
sec = subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", "--only-section=.data", ELF, "/dev/null"], capture_output=True)
taken = set()
hdr = subprocess.run(["arm-none-eabi-readelf", "-S", "-W", ELF], capture_output=True, text=True).stdout
raw = open(ELF, "rb").read()
want = {}
for a, s, n in funcs:
    want[(a | 1)] = a
for l in hdr.splitlines():
    m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+\S+\s+(\S*)", l)
    if not m or m.group(2) not in ("PROGBITS",) or "A" not in m.group(6):   # 読み込まれるセクションだけ（デバッグ情報は除く）
        continue
    off = int(m.group(4), 16); size = int(m.group(5), 16)
    blob = raw[off:off + size]
    for k in range(0, len(blob) - 3, 2):     # 2 バイト刻み（Thumb の文字の池は 4 バイト整列だが念のため）
        v = struct.unpack_from("<I", blob, k)[0]
        if v in want:
            taken.add(want[v])

# __not_in_flash_func の台帳（check_sram_funcs.py と同じく、.time_critical 由来）は除く
crit = set()
for l in subprocess.run([OBJDUMP, "-h", "-w", ELF], capture_output=True, text=True).stdout.splitlines():
    pass
mapf = ELF + ".map"
try:
    mp = open(mapf, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r"\.time_critical\.(\S+)", mp):
        crit.add(m.group(1))
except OSError:
    pass

# ずっと動く根（ここから呼ばれる関数は、フラッシュから呼ばれていても移さない）。割り込みの口・core1 の入口は番地を取られているので別に効く
HOT_ROOTS = {"app_loop", "loop_once", "app_yield", "core1_entry"}
hot_names = crit | HOT_ROOTS
ram = {a: (s, n) for a, s, n in funcs if is_ram(a) and s > 0 and not n.endswith("_veneer")}
owners_of = {}
for a in ram:
    own = {owner(c) for c in callers.get(a, set())}
    owners_of[a] = {o for o in own if o and o[0] != a}
COLD_ROOTS = {"main", "app_time"}      # 起動時だけ動く根（crt0 が番地で呼ぶので「番地を取られている」になる）と、アプリ時間だけに呼ぶ根
movable_set = {a for a, (sz, n) in ram.items() if n in COLD_ROOTS}
changed = True
while changed:                                         # 呼び手がすべて「フラッシュ」か「移せる」なら移せる、を広げる
    changed = False
    for a, (sz, n) in ram.items():
        if a in movable_set or a in taken or n in hot_names:
            continue
        own = owners_of[a]
        if not own:
            continue
        if all(is_flash(o[0]) or o[0] in movable_set for o in own):
            movable_set.add(a); changed = True
movable, unused = [], []
for a, (sz, n) in ram.items():
    if a in movable_set:
        movable.append((sz, n, sorted({o[2] for o in owners_of[a]})[:4]))
    elif a not in taken and not owners_of[a] and not callers.get(a) and n not in hot_names:
        unused.append((sz, n))
movable.sort(reverse=True)
unused.sort(reverse=True)
tot = sum(m[0] for m in movable)
print("# SRAM の関数で、呼び手がすべてフラッシュか移せる関数・番地を取られていないもの: %d 個、計 %d B" % (len(movable), tot))
for sz, n, who in movable[:150]:
    print("%6d  %-40s <- %s" % (sz, n, ", ".join(who)))
print("\n# 呼び手も番地の参照も見つからないもの（データの記号・インラインの残りなど。念のため）: %d 個、計 %d B" % (len(unused), sum(u[0] for u in unused)))
for sz, n in unused[:30]:
    print("%6d  %s" % (sz, n))
