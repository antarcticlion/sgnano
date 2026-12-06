"""text.c の全角ペア(UCS-32)の扱いと、ライン合成のセル/ニブル対応を、同じ手順で再現して検証する。
   使い方: python3 scripts/test_text.py （EmbFont16Uni.uf2 が必要）"""
import struct, os, sys

BASE = os.path.join(os.path.dirname(__file__), '..')
uf2 = os.path.join(BASE, 'EmbFont16Uni.uf2')
if not os.path.exists(uf2):
    print('EmbFont16Uni.uf2 がありません'); sys.exit(1)

rom = bytearray()
with open(uf2, 'rb') as f:
    while True:
        b = f.read(512)
        if len(b) < 512: break
        _, _, _, _, n, _, _, _ = struct.unpack('<8I', b[:32])
        rom += b[32:32+n]

def get_glyph(cp):
    """font.c の font_get_glyph と同じ手順"""
    if cp > 0x3FFFF: return None
    off, bid, lv, _ = struct.unpack('<IHBB', rom[0x2000 + (cp >> 8) * 8:][:8])
    if off == 0xFFFFFFFF: return None
    rec = 0x8000 + off + (cp & 0xFF) * 36
    if not rom[rec]: return None
    half = rom[rec + 1] != 0
    start, lines = lv & 0x0F, (lv >> 4) + 1
    rows = [0] * 16
    for k in range(lines):
        if start + k >= 16: break
        rows[start + k] = (rom[rec + 4 + k*2] << 8) | rom[rec + 5 + k*2]
    return half, rows

TATTR_RIGHT = 0x0100

def put(vch, vat, col, row, cp, attr):
    """text.c の text_put と同じ手順。戻り値は進んだセル数"""
    g = get_glyph(cp)
    half = True if g is None else g[0]
    vch[row][col] = cp & 0xFFFF
    vat[row][col] = attr & ~TATTR_RIGHT
    if half: return 1
    if col + 1 >= 80: return 1
    vch[row][col+1] = cp >> 16
    vat[row][col+1] = attr | TATTR_RIGHT
    return 2

def expand(vch, vat, r, c):
    """text.c の expand_cell と同じ手順。8x16 の1bppを返す"""
    a = vat[r][c]
    if a & TATTR_RIGHT:
        if c == 0: return [0]*16
        cp = vch[r][c-1] | (vch[r][c] << 16); right = True
    else:
        pair = (c + 1 < 80) and (vat[r][c+1] & TATTR_RIGHT)
        cp = vch[r][c] | ((vch[r][c+1] << 16) if pair else 0); right = False
    if not cp: return [0]*16
    g = get_glyph(cp)
    if g is None: return [0]*16
    half, rows = g
    if half and right: return [0]*16
    return [(row & 0xFF) if right else (row >> 8) for row in rows]

vch = [[0]*80 for _ in range(30)]
vat = [[0]*80 for _ in range(30)]

tests = [('A', 0x41), ('あ', 0x3042), ('漢', 0x6F22), ('ｱ', 0xFF71), ('U+201A2', 0x201A2)]
col = 0
placed = []
for name, cp in tests:
    n = put(vch, vat, col, 0, cp, 0)
    placed.append((name, cp, col, n))
    col += n + 1                      # 1セルあけて並べる

print('配置:', [(n, 'col=%d 幅=%d' % (c, w)) for n, cp, c, w in placed])
print()
for gy in range(16):
    line = ''
    for c in range(col):
        bits = expand(vch, vat, 0, c)[gy]
        line += ''.join('#' if bits & (0x80 >> b) else '.' for b in range(8))
    print('  ' + line)
print()
# 全角が2セルに正しく分割されているか（左右を結合すると元のグリフに一致するか）
ok = True
for name, cp, c, w in placed:
    g = get_glyph(cp)
    if g is None or g[0]: continue           # 半角は対象外
    for gy in range(16):
        l = expand(vch, vat, 0, c)[gy]
        r = expand(vch, vat, 0, c+1)[gy]
        if ((l << 8) | r) != g[1][gy]: ok = False
print('全角の左右分割:', 'OK（結合すると元のグリフと一致）' if ok else 'NG')
