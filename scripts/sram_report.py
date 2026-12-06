#!/usr/bin/env python3
"""リンカの .map を読んで、SRAM / フラッシュの使用量を機能別に集計する。

  python3 scripts/sram_report.py [build/sgnano.elf.map] [-o build/reports/sram.md]

出力は Markdown。docx が要るときは pandoc に通す（scripts/make_docs.sh）。
集計の単位は「機能」= ソースの置き場所（src/video, src/audio, ... / pico-sdk / TinyUSB）。
"""
import re, sys, os, argparse
from collections import defaultdict

# RAM と フラッシュの区別は VMA で行う（RP2350）
RAM_BASE, RAM_END = 0x20000000, 0x20080000      # 512KB 本体（SCRATCH_X/Y は別枠）
SCRATCH_BASE      = 0x20080000                  # 4KB x2。core0/core1 のスタック
FLASH_BASE        = 0x10000000
FLASH_USABLE      = 8 * 1024 * 1024             # 16MB のうち末尾 4MB はフォント ROM（EmbFont16）、その手前 4MB はシステムのドライブ S:（2026-11-02、src/storage/sysdisk.h）

# 機能の割り当て。上から順に最初に当たったものを使う
GROUPS = [
    ('src/video/lowres',  'ローレゾ面'),
    ('src/video/text',    'テキスト面'),
    ('src/video/font',    'フォント ROM 読み出し'),
    ('src/video/fonts/',  'ローレゾ用フォント'),
    ('src/video/vga',     '映像：表示経路'),
    ('src/video/render',  '映像：描画'),
    ('src/video/video',   '映像：フレーム進行'),
    ('src/video/',        '映像：その他'),
    ('src/audio/',        '音源'),
    ('src/input/usbkbd',  'USB：キーボード・共通'),
    ('src/input/usbmouse','USB：マウス'),
    ('src/input/usbpad',  'USB：ゲームパッド'),
    ('src/input/usbmsc',  'USB：ストレージ・FAT'),
    ('src/input/usbfat',  'USB：ストレージ・FAT'),
    ('src/input/usbpart', 'USB：ストレージ・FAT'),
    ('src/input/usbata',  'USB：ストレージ・FAT'),
    ('src/input/isofs',   'USB：ISO9660'),
    ('src/input/usbufi',  'USB：光学/フロッピー'),
    ('src/input/usbiso',  'USB：ISO9660'),
    ('src/input/usblog',  'USB：診断ログ'),
    ('src/input/usbhost', 'USB：ホストの土台'),
    ('src/input/usbhw',   'USB：ホストの土台'),
    ('src/input/usbwatch','USB：ホストの土台'),
    ('src/input/usbfix',  'USB：ホストの土台'),
    ('src/input/usbdiag', 'USB：ホストの土台'),
    ('src/input/',        'USB：その他'),
    ('src/fs/',           'ファイルシステム（exFAT・NTFS）'),
    ('src/filer/',        'ファイラー'),
    ('src/net/',          'ネットワーク（LAN）'),
    ('lib/lwip',          'lwIP'),
    ('src/image/',        'PNG'),
    ('src/mem/',          'メモリ（アリーナ）'),
    ('src/psram/',        'PSRAM'),
    ('src/main.c',        'アプリ本体'),
    ('src/app/',          'アプリ本体'),
    ('lib/tinyusb',       'TinyUSB'),
    ('pico-sdk',          'pico-sdk'),
]

def group_of(obj):
    p = obj.replace('\\', '/')
    for key, name in GROUPS:
        if key in p:
            return name
    if 'arm-none-eabi' in p or 'crt' in p:
        return 'ランタイム（libc 等）'
    return 'その他'

# 「 .bss.name  0xADDR  0xSIZE  path.o」（名前が長いと次行に落ちる）
RE_ONE  = re.compile(r'^\s(\.[\w.$*+-]+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)\s*$')
RE_NAME = re.compile(r'^\s(\.[\w.$*+-]+)\s*$')
RE_CONT = re.compile(r'^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)\s*$')

def parse(path):
    """(セクション名, VMA, サイズ, オブジェクト) を返す。

    【重要】.map の冒頭には "Discarded input sections"（リンクされなかったもの）が
    サイズつきで並ぶ。ここを拾うと実体の倍近い値になる。
    "Linker script and memory map" 以降・"Cross Reference Table" 以前だけを読む。
    """
    out, pend, live, osec = [], None, False, '?'
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.rstrip('\n')
        if line.startswith('Linker script and memory map'):
            live = True; continue
        if line.startswith('Cross Reference Table'):
            break
        if not live:
            continue
        m = re.match(r'^(\.[\w.$*+-]+)', line)      # 桁0から始まる行 = 出力セクション
        if m:
            osec = m.group(1)
        m = RE_ONE.match(line)
        if m:
            pend = None
            out.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4), osec))
            continue
        m = RE_NAME.match(line)
        if m and not line.startswith(' *'):
            pend = m.group(1)
            continue
        if pend:
            m = RE_CONT.match(line)
            if m:
                out.append((pend, int(m.group(1), 16), int(m.group(2), 16), m.group(3), osec))
            pend = None
    return out

def effective_sizes(items):
    """.map に書かれたサイズではなく、**次のエントリまでのアドレス差**で実寸を出す。

    【なぜ必要か・2026-09-27】`.rodata.str1.4` のような **マージされる文字列セクション**は、
    .map に「マージ前の大きさ」が載る。素直に足すと二重に数える。
    実際 GCC 14 のビルドで `.rodata` を 50,079 B と報告したが、
    ELF の `.data` は 33,496 B しかなかった（`(size before relaxing)` が並ぶのが目印）。
    連続する2件が**同じアドレス**に載っていたら、前者はマージで消えている。
    """
    out = []
    by_osec = defaultdict(list)
    for it in items:
        by_osec[it[4]].append(it)
    for _osec, lst in by_osec.items():
        lst.sort(key=lambda t: (t[1], -t[2]))
        for i, (sec, vma, size, obj, osec) in enumerate(lst):
            nxt = lst[i + 1][1] if i + 1 < len(lst) else vma + size
            eff = min(size, max(0, nxt - vma))
            out.append((sec, vma, eff, obj, osec))
    return out


def kind_of(sec, vma, osec):
    if not (RAM_BASE <= vma < RAM_END or FLASH_BASE <= vma < FLASH_BASE + 0x1000000):
        return None
    if not RAM_BASE <= vma < RAM_END:
        return 'flash'
    # 種別は **出力セクション** で決める（入力名だけでは出力先が分からない）。
    # ただし copy_to_ram では .rodata が出力 .data に入るので、そこだけ入力名で分ける。
    # .rodata は __in_flash へ移せる候補なので数えておきたい。
    if osec == '.bss':  return 'bss'
    if osec == '.text': return 'text'
    if osec == '.data': return 'rodata' if sec.startswith('.rodata') else 'data'
    return 'other'

def fmt(n):
    return f'{n:,}'

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('mapfile', nargs='?', default='build/sgnano.elf.map')
    ap.add_argument('-o', '--out', default=None)
    ap.add_argument('--top', type=int, default=25, help='大きい確保を何件出すか')
    ap.add_argument('--warn-bytes', type=int, default=0, help='残量がこれを下回ったら警告')
    ap.add_argument('--fail-bytes', type=int, default=-1, help='残量がこれを下回ったら異常終了')
    ap.add_argument('--quiet', action='store_true', help='要約1行だけ出す')
    a = ap.parse_args()

    raw = parse(a.mapfile)
    flash_end = 0                                   # 書き込む像の終わり（__flash_binary_end）
    for line in open(a.mapfile, encoding='utf-8', errors='replace'):
        m = re.search(r'0x([0-9a-f]+)\s+PROVIDE \(__flash_binary_end = \.\)', line)
        if m: flash_end = int(m.group(1), 16); break
    if flash_end and flash_end - FLASH_BASE > FLASH_USABLE:   # 像がシステムのドライブ S:（0x00800000〜。2026-11-02 に 0x00A00000 から移した）に重なる（2026-10-24）
        print(f'[flash] ERROR: the image ends at 0x{flash_end - FLASH_BASE:08x}, over the system drive S: at 0x{FLASH_USABLE:08x}', file=sys.stderr)
        sys.exit(1)
    by_osec_sorted = []
    _g = defaultdict(list)
    for it in raw:
        if it[2]:
            _g[it[4]].append(it)
    for k, v in _g.items():
        v.sort(key=lambda t: (t[1], -t[2]))
        by_osec_sorted.append((k, v))
    items = effective_sizes(raw)
    per   = defaultdict(lambda: defaultdict(int))      # 機能 -> 種別 -> バイト
    named = []                                         # (サイズ, 変数名, 種別, 機能)
    total = defaultdict(int)
    # VGM の合成のオーバーレイ（.music_ovl、2026-11-13）: 番地は SRAM だが、ふだんはアリーナに貸している。使用量に数えず別に出す
    ovl_size = sum(size for sec, vma, size, _o, osec in items if osec in ('.music_ovl', '.music_ovl_opl'))
    for sec, vma, size, obj, osec in items:
        if size == 0 or osec in ('.music_ovl', '.music_ovl_opl', '.music_ovl_mp3'):
            continue
        k = kind_of(sec, vma, osec)
        if k is None:
            continue
        g = group_of(obj)
        per[g][k] += size
        total[k]  += size
        if k in ('bss', 'data', 'rodata') and sec.count('.') >= 2:
            named.append((size, sec.split('.', 2)[2], k, g))

    # 【重要】合計は「セクションの足し算」ではなく **配置の末端** で見る。
    # 足し算では整列のすき間が漏れ、実際より空いているように見える。
    ram_top = max((vma + size for sec, vma, size, _, _o in items
                   if size and RAM_BASE <= vma < RAM_END and _o not in ('.music_ovl', '.music_ovl_opl', '.music_ovl_mp3', '.heap')), default=RAM_BASE)   # .heap もアリーナの中
    ram_used  = ram_top - RAM_BASE
    ram_total = 512 * 1024
    named.sort(reverse=True)

    L = []
    L.append('# SRAM / フラッシュ使用量')
    L.append('')
    L.append(f'`{a.mapfile}` より生成。RAM 領域は 512KB（スクラッチ 4KB x2 は別枠）。')
    L.append('')
    L.append('## 合計')
    L.append('')
    L.append('| 区分 | サイズ | 割合 |')
    L.append('|---|---:|---:|')
    for k, label in [('text', '.text（RAM 実行）'), ('rodata', '.rodata（RAM 常駐。__in_flash の候補）'),
                     ('data', '.data（書き換えるもの）'), ('bss', '.bss'), ('other', 'その他（ベクタ等）')]:
        L.append(f'| {label} | {fmt(total[k])} B | {total[k] * 100.0 / ram_total:.1f}% |')
    L.append(f'| （整列のすき間） | {fmt(ram_used - sum(total[k] for k in ("text","rodata","data","bss","other")))} B | ― |')
    L.append(f'| **RAM 合計（配置の末端）** | **{fmt(ram_used)} B** | **{ram_used * 100.0 / ram_total:.1f}%** |')
    L.append(f'| RAM 残り | {fmt(ram_total - ram_used)} B | {(ram_total - ram_used) * 100.0 / ram_total:.1f}% |')
    if ovl_size:
        L.append(f'| （うち VGM の合成のオーバーレイ。曲を鳴らす間だけ使い、ふだんはアリーナに貸せる） | {fmt(ovl_size)} B | ― |')
    L.append(f'| フラッシュ（.rodata 等） | {fmt(total["flash"])} B | ― |')
    # フラッシュの像（2026-10-10）: 書き込む像の大きさ（__flash_binary_end）と、使える大きさ（16MB から末尾のフォント ROM 4MB を除く）
    if flash_end:
        img = flash_end - FLASH_BASE
        L.append('')
        L.append('| フラッシュ | サイズ | 割合 |')
        L.append('|---|---:|---:|')
        L.append(f'| 書き込む像（`__flash_binary_end`。SRAM へ写すコード・データも含む） | {fmt(img)} B | {img * 100.0 / FLASH_USABLE:.1f}% |')
        L.append(f'| 使える大きさ（16MB - フォント ROM 4MB - S: 4MB） | {fmt(FLASH_USABLE)} B | ― |')
        L.append(f'| 残り | {fmt(FLASH_USABLE - img)} B | {(FLASH_USABLE - img) * 100.0 / FLASH_USABLE:.1f}% |')
    L.append('')
    L.append('## 機能別')
    L.append('')
    L.append('| 機能 | .text | .rodata | .data | .bss | RAM 計 | フラッシュ |')
    L.append('|---|---:|---:|---:|---:|---:|---:|')
    ramk = ('text', 'rodata', 'data', 'bss', 'other')
    rows = sorted(per.items(), key=lambda kv: -sum(kv[1][k] for k in ramk))
    for g, d in rows:
        s = sum(d[k] for k in ramk)
        if s == 0 and d['flash'] == 0:
            continue
        L.append(f'| {g} | {fmt(d["text"])} | {fmt(d["rodata"])} | {fmt(d["data"])} | '
                 f'{fmt(d["bss"])} | **{fmt(s)}** | {fmt(d["flash"])} |')
    L.append('')
    L.append(f'## 大きい確保（上位 {a.top} 件）')
    L.append('')
    L.append('| 変数 | 区分 | サイズ | 機能 |')
    L.append('|---|---|---:|---|')
    for size, name, k, g in named[:a.top]:
        L.append(f'| `{name}` | {k} | {fmt(size)} B | {g} |')
    L.append('')

    # ---- 整列のすき間（T6 で痛い目を見たので出す）----
    # **2のべき乗で整列を要求する配列（DMA のリング等）は、手前の増減で最大その値ぶん
    # 詰め物が入る。** 実際 8192 整列の `stream_buf` のせいで、数バイトの追加で
    # 5KB 足りなくなった。どこで何バイト捨てているかを見えるようにする。
    # 出力セクションの境目に入る詰め物を出す（ここが本体。`. = ALIGN()` は .map に
    # 明示のエントリを残さないので、セクションの先頭と前の終端の差で見るしかない）
    spans = []
    for osec, lst in by_osec_sorted:
        ram = [x for x in lst if RAM_BASE <= x[1] < RAM_END]
        if ram:
            spans.append((min(x[1] for x in ram), max(x[1] + x[2] for x in ram), osec))
    spans.sort()
    gaps = []
    for i in range(len(spans) - 1):
        gap = spans[i + 1][0] - spans[i][1]
        if gap > 0:
            gaps.append((gap, spans[i + 1][2], spans[i + 1][0]))
    gaps.sort(reverse=True)
    if gaps:
        L.append('## 整列のすき間（出力セクションの境目）')
        L.append('')
        L.append('**2のべき乗で整列を要求する配列（DMA のリング等）が先頭にあると、'
                 '手前が数バイト増えるだけでその値ぶん詰め物が入る。**')
        L.append('実際 8192 整列の `stream_buf` のせいで、数バイトの追加で 5KB 足りなくなった。')
        L.append('')
        L.append('| 捨てているバイト | この区分の手前 | 置かれた番地 |')
        L.append('|---:|---|---|')
        for gap, nm, ad in gaps[:6]:
            L.append(f'| {fmt(gap)} B | `{nm}` | 0x{ad:08x} |')
        L.append('')

    # __in_flash の候補（copy_to_ram では .rodata も RAM に載るため）
    L.append('## `__in_flash` の候補（RAM 常駐の .rodata）')
    L.append('')
    L.append(f'`copy_to_ram` ビルドでは `.rodata` も RAM に載る。合計 **{fmt(total["rodata"])} B**。')
    L.append('`__in_flash("名前")` を付けると `.flashdata*` になり、フラッシュに残る。')
    L.append('')
    L.append('**注意:** フラッシュを読むと XIP が動く。表示中に PSRAM の取得 DMA と QMI を'
             '奪い合うので、**ホットパス（描画・割り込み・音源の補充）から参照されるものは移さないこと。**')
    L.append('')
    L.append('| 機能 | .rodata | 中身の見当 |')
    L.append('|---|---:|---|')
    ro = sorted(((d['rodata'], g) for g, d in per.items() if d['rodata']), reverse=True)
    for size, g in ro:
        hint = 'ログの文字列リテラル（`*.str1.4`）が主' if size > 900 else '―'
        L.append(f'| {g} | {fmt(size)} B | {hint} |')
    L.append('')
    big_ro = [(sz, n, g) for sz, n, k, g in named if k == 'rodata'][:15]
    if big_ro:
        L.append('| 大きい .rodata | サイズ | 機能 |')
        L.append('|---|---:|---|')
        for sz, n, g in big_ro:
            L.append(f'| `{n}` | {fmt(sz)} B | {g} |')
        L.append('')

    text = '\n'.join(L) + '\n'
    free = ram_total - ram_used
    if a.quiet and not a.out:
        print(f'[sram] {fmt(ram_used)} / {fmt(ram_total)} B used, {fmt(free)} B free (= the vmem arena, handed out at run time; see [mem]; '
              f'{fmt(ovl_size)} B of it is the music overlay, lent while no VGM plays) '
              f'(.text {fmt(total["text"])}  .rodata {fmt(total["rodata"])}  '
              f'.data {fmt(total["data"])}  .bss {fmt(total["bss"])})')
        _check(free, a)
        return
    if a.out:
        os.makedirs(os.path.dirname(a.out) or '.', exist_ok=True)
        open(a.out, 'w', encoding='utf-8').write(text)
        print(f'wrote {a.out}')
    else:
        sys.stdout.write(text)
    # CMake から使えるよう、残量を最後の行に機械可読で出す
    print(f'SRAM_FREE_BYTES={free}', file=sys.stderr)
    _check(free, a)


def _check(free, a):
    if a.fail_bytes >= 0 and free < a.fail_bytes:
        print(f'[sram] ERROR: SRAM の残りが {fmt(free)} B しかない'
              f'（下限 {fmt(a.fail_bytes)} B）', file=sys.stderr)
        sys.exit(1)
    if a.warn_bytes > 0 and free < a.warn_bytes:
        print(f'[sram] WARNING: SRAM の残りが {fmt(free)} B '
              f'（目安 {fmt(a.warn_bytes)} B を下回っている）', file=sys.stderr)

if __name__ == '__main__':
    main()
