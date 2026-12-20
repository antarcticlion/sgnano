#!/usr/bin/env python3
"""ファームに組み込んだソフトウェアのライセンスの文を C の表にする（2026-11-08、ファイラーの Shift+F7 の「ソフトウェア」の節）。
   python3 scripts/make_license_sw.py   -> src/filer/flicense_sw.inc
各ライブラリの LICENSE（無ければソースの頭書き）からそのまま写す。ライブラリを足したら SW に足して作り直す。"""
import os, re, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SA = os.environ.get('SGNANO_AUDIO_DIR', os.path.join(ROOT, 'src', 'sgnano-audio'))   # 2026-11-17 から本体の中

def read(p): return open(p, encoding='utf-8').read()

def stb_vorbis_mit():
    s = read(os.path.join(SA, 'third_party/stb/stb_vorbis.c'))
    a = s.index('ALTERNATIVE A - MIT License'); b = s.index('ALTERNATIVE B', a)
    body = s[a:b].strip().strip('-').strip()
    return ('This software is available under 2 licenses (MIT or public domain, Unlicense);\n'
            'sgnano uses it under the MIT License.\n\n' + body)

def minimp3_note():
    s = read(os.path.join(SA, 'third_party/minimp3/minimp3.h'))
    m = re.search(r'/\*(.*?)\*/', s, re.S)
    return '\n'.join(l.strip() for l in m.group(1).strip().splitlines())

PICO = os.environ.get('PICO_SDK_PATH', os.path.expanduser('~/pico-sdk'))
IME = os.environ.get('SGNANOIME_DIR', os.path.join(ROOT, 'src', 'sgnanoime'))   # 2026-11-17 から本体の中
REMOTE = os.environ.get('SGNANO_REMOTE_DIR', os.path.join(ROOT, '..', 'sgnano_remote'))
EUF = os.environ.get('EMBFONT16_DIR', os.environ.get('EMBUNIFONT_DIR', os.path.join(ROOT, '..', 'EmbFont16')))   # 旧名 EmbUniFont（2026-11-16）

def onigmo_copying():
    import tarfile
    with tarfile.open(os.path.join(ROOT, 'third_party/mruby-onig-regexp/onigmo-6.2.0.tar.gz')) as t:
        m = next(x for x in t.getmembers() if x.name.endswith('/COPYING'))
        return t.extractfile(m).read().decode('utf-8')

def onig_regexp_mit():
    # 上流（mattn/mruby-onig-regexp）は LICENSE を持たず、README と mrbgem.rake に MIT・作者 mattn とある（2026-11-15）
    return ('mruby-onig-regexp is released under the MIT License (README.md and mrbgem.rake of the upstream:\n'
            'spec.license = \'MIT\', author Yasuhiro Matsumoto a.k.a. mattn).\n\n'
            'Copyright (c) Yasuhiro Matsumoto (mattn)\n\n' + MIT_BODY)

MIT_BODY = (
    'Permission is hereby granted, free of charge, to any person obtaining a copy\n'
    'of this software and associated documentation files (the "Software"), to deal\n'
    'in the Software without restriction, including without limitation the rights\n'
    'to use, copy, modify, merge, publish, distribute, sublicense, and/or sell\n'
    'copies of the Software, and to permit persons to whom the Software is\n'
    'furnished to do so, subject to the following conditions:\n\n'
    'The above copyright notice and this permission notice shall be included in all\n'
    'copies or substantial portions of the Software.\n\n'
    'THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n'
    'IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n'
    'FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE\n'
    'AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER\n'
    'LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,\n'
    'OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE\n'
    'SOFTWARE.\n')

def ofl_full():
    # EmbFont16 が配っている Unifont の表記（著作権の年・人・OFL の全文）があればそれを使う（2026-11-16）
    lic = os.path.join(EUF, 'assets', 'licenses', 'LICENSE_UNIFONT')
    if os.path.exists(lic):
        return 'GNU Unifont (glyphs in the font ROM)\n' + read(lic)
    s = read(os.path.join(ROOT, 'docs/fonts/OFL.txt'))
    body = s[s.index('SIL OPEN FONT LICENSE'):]
    return ('GNU Unifont (glyphs in the font ROM)\nCopyright (C) 1998-2025 Roman Czyborra, Paul Hardy, et al.\n\n'
            'This Font Software is licensed under the SIL Open Font License, Version 1.1.\n\n'
            '-----------------------------------------------------------\n' + body)

def newlib_notice():
    s = read('/usr/share/doc/libnewlib-arm-none-eabi/copyright')
    return s[s.index('The newlib subdirectory is a collection'):]

def sgbasic():
    return read(os.path.join(ROOT, 'src/basic/LICENSE')).rstrip() + '\n\n' + read(os.path.join(ROOT, 'src/basic/LICENSE-MICROSOFT'))

# (名前, 何に使っているか, ライセンスの名前, 文)
# sgnano-audio は載せない（2026-11-08 ユーザー判断）: ファームに残るのはつなぎ（sgn_codec.c・sgn_common.c）だけで、sgnano と同じ作者のもの。
# ymfm 由来の部分の表示は ymfm の項目で満たす
def lzma_sdk():
    t = read(os.path.join(ROOT, 'third_party/lzma/DOC/lzma-sdk.txt'))
    a = t.index('LZMA SDK is written and placed'); b = t.index('LZMA SDK Contents')
    return 'LZMA SDK 26.06 (https://www.7-zip.org/sdk.html)\n\n' + t[a:b].strip()

SW = [
    # 【2026-11-15】ファームに組み込んだ部品を全部（ユーザー指示: 必要なライセンス表記はファームにも LICENSE ファイルにもすべて）
    ('Raspberry Pi Pico SDK', 'hardware support, boot, runtime', 'BSD 3-Clause', lambda: read(os.path.join(PICO, 'LICENSE.TXT'))),
    ('CMSIS (in the Pico SDK)', 'Cortex-M33 core headers', 'Apache 2.0', lambda: read(os.path.join(PICO, 'src/rp2_common/cmsis/stub/CMSIS/LICENSE.txt'))),
    ('TinyUSB', 'USB host', 'MIT', lambda: read(os.path.join(PICO, 'lib/tinyusb/LICENSE'))),
    ('lwIP', 'TCP/IP (LAN)', 'BSD 3-Clause', lambda: read(os.path.join(PICO, 'lib/lwip/COPYING'))),
    ('Mbed TLS', 'TLS 1.2, SHA (sockets, hashlib)', 'Apache 2.0', lambda: read(os.path.join(PICO, 'lib/mbedtls/LICENSE'))),
    ('newlib', 'C library (libc, libm)', 'BSD-like (several licenses)', newlib_notice),
    ('mruby', 'Ruby (mruby 4.0.0 and its bundled mrbgems)', 'MIT', lambda: read(os.path.join(ROOT, 'build_mruby/mruby-4.0.0/LICENSE'))),
    ('mrubyc', 'TLSF allocator used by the Ruby VM (also used by the default mruby build)', 'BSD 3-Clause', lambda: read(os.path.join(ROOT, 'third_party/mrubyc/LICENSE'))),
    ('mruby-compiler2', 'Ruby bytecode compiler (when SGNANO_RUBY_VM=mrubyc)', 'MIT', lambda: read(os.path.join(ROOT, 'third_party/mruby-compiler2/LICENSE'))),
    ('prism', 'Ruby parser for mruby-compiler2 (when SGNANO_RUBY_VM=mrubyc)', 'MIT', lambda: read(os.path.join(ROOT, 'third_party/prism/LICENSE.md'))),
    ('mruby-json', 'Ruby JSON', 'MIT', lambda: read(os.path.join(ROOT, 'third_party/mruby-json/LICENSE'))),
    ('mruby-onig-regexp', 'Ruby Regexp', 'MIT', onig_regexp_mit),
    ('Onigmo', 'regular expression engine', 'BSD 2-Clause', onigmo_copying),
    ('MicroPython', 'Python', 'MIT', lambda: read(os.path.join(ROOT, 'third_party/micropython/LICENSE'))),
    ('SG BASIC', 'BASIC (includes Microsoft BASIC for 6502)', 'MIT', sgbasic),
    ('stb_image, stb_image_write, stb_truetype', 'PNG / JPEG / GIF / BMP decoder, PNG / JPEG / BMP encoder, TrueType / OpenType rasterizer', 'MIT / public domain', lambda: read(os.path.join(ROOT, 'third_party/stb/LICENSE'))),
    ('sgnanoime', 'input method (Japanese / English / Korean / Chinese)', 'BSD 2-Clause', lambda: read(os.path.join(IME, 'LICENSE'))),
    ('Unicode Character Database (Unihan)', 'Cangjie table in sgnanoime', 'Unicode License V3', lambda: read(os.path.join(IME, 'license/UNICODE-LICENSE.txt'))),
    ('EmbFont16', 'font ROM format and tools (formerly EmbUniFont)', 'MIT', lambda: read(os.path.join(EUF, 'LICENSE'))),
    ('GNU Unifont', 'glyphs in the font ROM', 'SIL Open Font License 1.1', ofl_full),
    ('ymfm', 'YM2203 / YM2151 / YM2149 / YM2612 / YM2610 / YM2608 / OPL (VGM player)', 'BSD 3-Clause', lambda: read(os.path.join(ROOT, 'third_party/ymfm/LICENSE'))),
    ('Tetorica OPNA rhythm sounds', 'YM2608 ADPCM-A rhythm ROM (VGM player)', 'BSD 3-Clause', lambda: read(os.path.join(ROOT, 'third_party/opna-rhythm/LICENSE'))),
    ('libvgm', 'MSM5205 ADPCM / C140 / C352 / FDS / HuC6280 / K051649 / K054539 / OKIM6295 (VGM player)', 'BSD 3-Clause', lambda: read(os.path.join(ROOT, 'third_party/libvgm/LICENSE'))),
    ('miniz (tinfl, tdefl)', 'deflate / zlib / gzip / ZIP (and .vgz)', 'MIT', lambda: read(os.path.join(ROOT, 'third_party/miniz/LICENSE'))),
    # 2026-11-17: 圧縮と書庫（src/archive/）
    ('libbzip2', 'bzip2 compression (.bz2, ZIP method 12)', 'bzip2 license (BSD-like)', lambda: read(os.path.join(ROOT, 'third_party/bzip2/LICENSE'))),
    ('LZMA SDK', 'LZMA / LZMA2 / xz / 7z', 'public domain', lzma_sdk),
    ('stb_vorbis', 'Ogg Vorbis decoder', 'MIT / public domain', stb_vorbis_mit),
    # 2026-12-05: 画像の WebP（src/gfx/gfx_webp.c）
    ('libwebp', 'WebP decoder and encoder', 'BSD 3-Clause (and the Google patent grant)',
     lambda: read(os.path.join(ROOT, 'third_party/libwebp/COPYING')) + '\n\n' + read(os.path.join(ROOT, 'third_party/libwebp/PATENTS'))),
    ('minimp3', 'MP3 decoder', 'CC0 1.0 (public domain)', minimp3_note),
    # 【2026-11-16 ユーザー指示】起動バナーの星のオブジェクトは、サブプロジェクト sgnano_remote のアイコンの絵
    # （resources/icons/sgnano_remote_{64,32,16}.png）を回したもの（scripts/make_banner_objs.py -> src/app/banner_objs.inc）
    ('sgnano_remote', 'star icon artwork for the boot banner objects', 'MIT', lambda: read(os.path.join(REMOTE, 'LICENSE'))),
    # 2026-12-18: FreeBSD libc iconv（Citrus Project 由来。A:/bin/iconv.sgx・SGX SDK・sgcc 内蔵 <iconv.h>）
    ('FreeBSD libc iconv (Citrus Project)', 'character encoding conversion (iconv command, SGX SDK library, sgcc built-in <iconv.h>)', 'BSD-2-Clause / BSD-3-Clause',
     lambda: read(os.path.join(ROOT, 'sdk/sgx/ICONV_LICENSES.txt'))),
]

def c_str(t):
    out = []
    for line in t.replace('\r', '').rstrip().split('\n'):
        out.append('    "' + line.replace('\\', '\\\\').replace('"', '\\"') + '\\n"')
    return '\n'.join(out)

def main():
    lines = ['// 作られたファイル: scripts/make_license_sw.py が各ライブラリの LICENSE から作る。手で直さない',
             'typedef struct { const char *name, *use, *license, *text; } sw_license_t;',
             'static const sw_license_t __in_flash("flicense") SW_LICENSES[] = {']
    for name, use, lic, f in SW:
        t = f().strip()
        if not t: sys.exit('empty license text: ' + name)
        lines.append('  { "%s", "%s", "%s",\n%s },' % (name, use, lic, c_str(t)))
    lines.append('};')
    open(os.path.join(ROOT, 'src/filer/flicense_sw.inc'), 'w').write('\n'.join(lines) + '\n')
    print('src/filer/flicense_sw.inc: %d libraries' % len(SW))

main()
