#!/usr/bin/env python3
"""PDF ビュアーの表（apps/pdfview/pdf_tables.inc）を fontTools から作る（2026-12-05）。

CFF の標準の字名 391、StandardEncoding / WinAnsiEncoding / MacRomanEncoding の 256 の字名、
字名から Unicode への対応（AGL のうち、表に出る名前と Latin-1・記号の範囲）。
"""
import sys
from fontTools.cffLib import cffStandardStrings
from fontTools.encodings.StandardEncoding import StandardEncoding as cffStandardEncoding
from fontTools import agl

out = sys.argv[1] if len(sys.argv) > 1 else 'apps/pdfview/pdf_tables.inc'
std = list(cffStandardStrings)
stdenc = [n if n != '.notdef' else None for n in cffStandardEncoding]
win = [None] * 256
for c in range(256):
    try:
        u = bytes([c]).decode('cp1252')
    except UnicodeDecodeError:
        continue
    if c < 32:
        continue
    win[c] = agl.UV2AGL.get(ord(u))
# PDF の WinAnsi の決まり: 0x7F 以降の空き・0xA0 は space / 0xAD は hyphen
win[0xA0] = 'space'
win[0xAD] = 'hyphen'
mac = [None] * 256
for c in range(32, 256):
    try:
        u = bytes([c]).decode('mac_roman')
    except UnicodeDecodeError:
        continue
    mac[c] = agl.UV2AGL.get(ord(u))
names = set(std) | {n for n in stdenc + win + mac if n}
pairs = sorted((n, agl.AGL2UV[n]) for n in names if n in agl.AGL2UV)


def cstr(s):
    return 'NULL' if s is None else '"%s"' % s


with open(out, 'w') as f:
    f.write('// 自動生成: scripts/gen_pdf_tables.py（fontTools %s）。手で直さない\n'
            % __import__('fontTools').version)
    f.write('static const char *const cff_std_names[%d] = {\n' % len(std))
    for i in range(0, len(std), 6):
        f.write('    ' + ', '.join(cstr(s) for s in std[i:i + 6]) + ',\n')
    f.write('};\n')
    for nm, arr in (('enc_standard', stdenc), ('enc_winansi', win),
                    ('enc_macroman', mac)):
        f.write('static const char *const %s[256] = {\n' % nm)
        for i in range(0, 256, 8):
            f.write('    ' + ', '.join(cstr(s) for s in arr[i:i + 8]) + ',\n')
        f.write('};\n')
    f.write('typedef struct { const char *name; uint16_t uni; } agl_ent_t;\n')
    f.write('static const agl_ent_t agl_table[%d] = {\n' % len(pairs))
    for n, u in pairs:
        f.write('    {"%s", 0x%04X},\n' % (n, u))
    f.write('};\n')
print(out, len(std), len(pairs))
