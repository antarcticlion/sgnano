# TrueType の見本（2026-12-02、ユーザー指示）。apps/ttfdemo（SGX）・
# samples/ruby/ttfdemo.rb・samples/basic/ttfdemo.bas と同じ絵。
# 画面モード 2。3 枚: 1 インストールしたフォント、2 大きさ・飾り・IVS、
# 3 アンチエイリアスの見本（40px の斎藤・渡辺の異体字）。
# フォントはファイラーのメニュー「フォントをインストール」で入れたもの。
# ラベルも同じ TTF で描く（ROM に替えると TTF を手放し、大きいフォントを読み直すため）。
M = Machine()
fb = M.fb

def c(r, g, b):
    return fb.rgb(r, g, b)

ITEMS = [
    ("ipag.ttf", "IPA Gothic", "日本語 あア漢 Ag"),
    ("ipam.ttf", "IPA Mincho", "日本語 あア漢 Ag"),
    ("ipagp.ttf", "IPA Gothic P", "日本語 あア漢 Ag"),
    ("ipamp.ttf", "IPA Mincho P", "日本語 あア漢 Ag"),
    ("ipaexg.ttf", "IPAex Gothic", "日本語 あア漢 Ag"),
    ("ipaexm.ttf", "IPAex Mincho", "日本語 あア漢 Ag"),
    ("ipamjm.ttf", "IPAmj Mincho", "侮 高 齋 あ"),
    ("NotoSansJP-Regular.ttf", "Noto Sans JP", "日本語 あア漢 Ag"),
    ("NotoSansJP-Bold.ttf", "Noto Sans JP Bold", "日本語 あア漢 Ag"),
    ("NotoSansMono-Regular.ttf", "Noto Sans Mono", "Ag 123 []{}"),
]

IVS_ROWS = [
    ("斎 U+658E", [("斎", "base"), ("斎󠄂", "E0102")]),
    ("藤 U+85E4", [("藤", "base"), ("藤󠄃", "E0103"), ("藤󠄄", "E0104"), ("藤󠄅", "E0105"), ("藤󠄆", "E0106")]),
    ("渡 U+6E21", [("渡", "base")]),
    ("辺 U+8FBA", [("辺", "base"), ("辺󠄂", "E0102")]),
    ("齋 U+9F4B", [("齋", "base"), ("齋󠄃", "E0103"), ("齋󠄄", "E0104"), ("齋󠄅", "E0105"), ("齋󠄆", "E0106")]),
    ("邊 U+908A", [("邊", "base"), ("邊󠄉", "E0109"), ("邊󠄊", "E010A"), ("邊󠄋", "E010B"), ("邊󠄌", "E010C"), ("邊󠄍", "E010D")]),
]

def rom(x, y, h, weight, s, color):
    fb.font(M.FONT_ROM, h, weight).text_color(color).bk(M.BK_TRANSPARENT)
    fb.text_out(x, y, s)

def clear(aa=False):
    fb.reset_drawing()
    fb.aa(aa)  # 1・2 枚目は AA 無し、3・4 枚目だけ AA（2026-12-02、ユーザー指示）
    fb.clear(c(31, 31, 31))

def status(s):
    # フォントの読み込み待ちを下に出す（止まって見えないように。2026-12-02）
    fb.brush(c(31, 31, 31)).pen(c(31, 31, 31), 1)
    fb.rectangle(8, 408, 308, 430)
    if s:
        rom(12, 412, 14, M.FW_NORMAL, s, c(12, 12, 12))

def title(s):
    rom(16, 8, 24, M.FW_BOLD, s, c(0, 0, 0))
    rom(240, 436, 14, M.FW_NORMAL, "any key: next   ESC: quit", c(8, 8, 8))

def page_fonts():
    clear()
    title("1. installed fonts (TrueType)")
    for i, (file, label, sample) in enumerate(ITEMS):
        y = 44 + i * 37
        status("loading %s ..." % file)
        try:
            fb.font_file(file, 14); fb.text_color(c(8, 8, 8)).text_out(12, y + 6, label)
            fb.font_file(file, 24); fb.text_color(c(0, 0, 0)).text_out(176, y, sample)
        except OSError:
            rom(12, y + 6, 14, M.FW_NORMAL, label, c(8, 8, 8))
            rom(176, y + 4, 14, M.FW_NORMAL, "(not installed)", c(18, 0, 0))
    status(None)

def pick_ja():
    for f in ("ipamjm.ttf", "NotoSansJP-Regular.ttf", "ipag.ttf", "ipaexg.ttf"):
        try:
            fb.font_file(f, 16)
            return f
        except OSError:
            pass
    return None

def page_sizes():
    clear()
    title("2. sizes, styles and IVS")
    font = pick_ja()
    if font is None:
        rom(20, 60, 20, M.FW_NORMAL, "No TrueType font is installed.", c(31, 20, 20))
        rom(20, 90, 20, M.FW_NORMAL, "Install one from the filer menu.", c(31, 20, 20))
        return
    y = 44
    for h in (16, 24, 32, 48):
        fb.font_file(font, 14); fb.text_color(c(12, 12, 12)).text_out(560, y + h // 3, "%d px" % h)
        fb.font_file(font, h); fb.text_color(c(0, 0, 0)).text_out(16, y, "日本語 Ag 123")
        y += h + 10
    y = 250
    fb.font_file(font, 14); fb.text_color(c(8, 8, 8)).text_out(12, y, "bold")
    fb.font_file(font, 28, M.FW_BOLD); fb.text_color(c(12, 8, 0)).text_out(90, y, "日本語 Ag")
    y += 34
    fb.font_file(font, 14); fb.text_color(c(8, 8, 8)).text_out(12, y, "italic")
    fb.font_file(font, 28, M.FW_NORMAL, M.FF_ITALIC); fb.text_color(c(0, 10, 12)).text_out(90, y, "日本語 Ag")
    y += 34
    fb.font_file(font, 14); fb.text_color(c(8, 8, 8)).text_out(12, y, "underline")
    fb.font_file(font, 28, M.FW_NORMAL, M.FF_UNDERLINE); fb.text_color(c(0, 0, 0)).text_out(120, y, "日本語 Ag")
    fb.font_file(font, 14); fb.text_color(c(8, 8, 8)).text_out(12, 356, "IVS: 侮 (U+4FAE)  /  侮 + U+FE00")
    try:
        fb.font_file("ipamjm.ttf", 56); fb.text_color(c(12, 8, 0)).text_out(40, 378, "侮")
        fb.text_out(220, 378, "侮︀")
    except OSError:
        pass

def page_ivs():
    clear(True)
    title("3. anti-aliasing and IVS (40 px)")
    try:
        fb.font_file("ipamjm.ttf", 40)
    except OSError as e:
        rom(20, 60, 20, M.FW_NORMAL, "Install IPAmj Mincho (ipamjm.ttf).", c(31, 20, 20))
        rom(20, 92, 14, M.FW_NORMAL, str(e), c(18, 0, 0))
        return
    for i, (label, vars) in enumerate(IVS_ROWS):
        y = 44 + i * 60
        fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)).text_out(12, y + 8, label)
        for k, (txt, sel) in enumerate(vars):
            x = 140 + k * 82
            fb.font_file("ipamjm.ttf", 14); fb.text_color(c(12, 12, 12)).text_out(x + 4, y + 44, sel)
            fb.font_file("ipamjm.ttf", 40); fb.text_color(c(0, 0, 0)).text_out(x, y, txt)

def page_gj():
    clear(True)
    title("4. GJ Mincho (additional chars)")
    try:
        fb.font_file("ipamjm.ttf", 14)
    except OSError as e:
        rom(20, 60, 20, M.FW_NORMAL, "Install IPAmj Mincho (ipamjm.ttf).", c(18, 0, 0))
        rom(20, 90, 14, M.FW_NORMAL, str(e), c(18, 0, 0))
        return
    fb.text_color(c(8, 8, 8)).text_out(12, 68, "IPAmj base")
    fb.font_file("ipamjm.ttf", 40); fb.text_color(c(0, 0, 0)).text_out(180, 60, "日高齋侮")
    fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)).text_out(12, 168, "GJ (PUP)")
    fb.font_file("ipamjm.ttf", 40); fb.text_color(c(0, 0, 0)).text_out(180, 160, "􀀀􀀁􀀂􀀃")
    fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)).text_out(12, 270, "Fonts.cfg: fallback=A:/Fonts/acgjm.ttf")
    fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)).text_out(12, 318, "base (IPAmj) -> GJ (PUP), verified 716")
    # PUP は str の chr() では作れない（MicroPython が UCS-2 のとき）。
    # fb.text_out は bytes も UTF-8 として受けるので、そのまま渡す。
    pairs = [("中", b"\xf4\x80\x80\x87", "GJ000008"),
             ("丈", b"\xf4\x80\x9e\xbe", "GJ009176"),
             ("人", b"\xf4\x80\xb8\xa6", "GJ009178")]
    for i, (base, pup, gj) in enumerate(pairs):
        x = 20 + i * 200
        fb.font_file("ipamjm.ttf", 32); fb.text_color(c(0, 0, 0)); fb.text_out(x, 340, base)
        fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)); fb.text_out(x, 390, gj)
        fb.font_file("ipamjm.ttf", 32); fb.text_color(c(0, 0, 0)); fb.text_out(x + 80, 340, pup)

def page_styles():
    clear(True)
    title("5. alpha, outline and shadow")
    fb.brush(c(0, 24, 0)).pen(c(0, 24, 0), 1)
    fb.rectangle(0, 36, 320, 250)
    fb.brush(c(24, 0, 0)).pen(c(24, 0, 0), 1)
    fb.rectangle(320, 36, 640, 250)
    rows = [(255, 255, "100%"), (128, 255, "50%"), (255, 64, "edge 25%"), (128, 64, "50%/25%")]
    for i, (body, aa, label) in enumerate(rows):
        y = 44 + i * 50
        fb.text_alpha(255, 255)
        fb.font_file("ipamjm.ttf", 14); fb.text_color(c(31, 31, 31)); fb.text_out(8, y + 12, label)
        fb.font_file("ipamjm.ttf", 40); fb.text_alpha(body, aa); fb.text_color(c(0, 0, 0))
        fb.text_out(70, y, "日本語"); fb.text_out(390, y, "日本語")
    fb.text_alpha(255, 255)
    fb.font_file("ipamjm.ttf", 48)
    fb.text_outline(c(31, 0, 0), 2); fb.text_color(c(0, 0, 0)); fb.text_out(40, 270, "日本語")
    fb.text_outline(c(0, 0, 31), 4); fb.text_color(c(0, 0, 0)); fb.text_out(240, 270, "日本語")
    fb.text_outline(c(0, 0, 0), 2); fb.text_color(c(31, 31, 0)); fb.text_out(440, 270, "日本語")
    fb.text_outline(0, 0)
    fb.font_file("ipamjm.ttf", 40); fb.text_color(c(0, 0, 0))
    fb.text_shadow(c(0, 0, 0), 4, 4, 128); fb.text_out(40, 330, "日本語")
    fb.text_shadow(c(31, 0, 0), -3, 3, 255); fb.text_out(240, 330, "日本語")
    fb.text_shadow(c(0, 0, 31), 5, 5, 200); fb.text_out(440, 330, "日本語")
    fb.text_shadow(0, 0, 0, 0)

def page_texture():
    clear(True)
    title("6. texture")
    try:
        img = M.Image.load("tex.png")
    except OSError:
        rom(20, 60, 20, M.FW_NORMAL, "Put tex.png in S:/testapp.", c(31, 20, 20))
        return
    rows = [(100, 0, 40, "scale 100%  angle 0"), (140, 30, 170, "scale 140%  angle 30"),
            (70, 0, 300, "scale 70%  angle 0")]
    for scale, angle, y, label in rows:
        fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)); fb.text_out(360, y + 20, label)
        fb.font_file("ipamjm.ttf", 72); fb.text_color(c(0, 0, 0))
        fb.text_texture(img, scale, angle); fb.text_out(40, y, "日本語")
    fb.text_texture(M.Image(_id=0))
    img.free()
    try:
        aimg = M.Image.load("tex_alpha.png")
    except OSError:
        aimg = None
    if aimg is not None:
        fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)); fb.text_out(360, 410, "PNG alpha 100%")
        fb.font_file("ipamjm.ttf", 40); fb.text_color(c(0, 0, 0))
        fb.text_texture(aimg, 100, 0); fb.text_out(40, 390, "日本語")
        fb.text_texture(M.Image(_id=0))
        aimg.free()

def page_combined():
    clear(True)
    title("7. combined")
    try:
        img = M.Image.load("tex.png")
    except OSError:
        rom(20, 60, 20, M.FW_NORMAL, "Put tex.png in S:/testapp.", c(31, 20, 20))
        return
    fb.font_file("ipamjm.ttf", 72); fb.text_color(c(0, 0, 0))
    fb.text_alpha(200, 255); fb.text_outline(c(31, 0, 0), 3); fb.text_shadow(c(0, 0, 0), 5, 5, 128)
    fb.text_texture(img, 100, 0); fb.text_out(40, 50, "日本語")
    fb.text_texture(M.Image(_id=0)); fb.text_alpha(255, 255); fb.text_outline(0, 0); fb.text_shadow(0, 0, 0, 0)
    fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)); fb.text_out(380, 70, "texture + alpha 200 + outline + shadow")
    fb.font_file("ipamjm.ttf", 72); fb.text_color(c(0, 0, 0))
    fb.text_alpha(140, 64); fb.text_outline(c(0, 0, 31), 2); fb.text_shadow(c(31, 0, 0), -4, 4, 255)
    fb.text_texture(img, 140, 30); fb.text_out(40, 170, "日本語")
    fb.text_texture(M.Image(_id=0)); fb.text_alpha(255, 255); fb.text_outline(0, 0); fb.text_shadow(0, 0, 0, 0)
    fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)); fb.text_out(380, 190, "texture 140%/30 deg + alpha 140")
    fb.font_file("ipamjm.ttf", 72); fb.text_color(c(0, 0, 0))
    fb.text_texture(M.Image(_id=0)); fb.text_alpha(255, 255); fb.text_outline(c(31, 31, 0), 2); fb.text_shadow(c(0, 0, 31), 6, 6, 255)
    fb.text_out(40, 290, "日本語")
    fb.text_alpha(255, 255); fb.text_outline(0, 0); fb.text_shadow(0, 0, 0, 0)
    fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)); fb.text_out(380, 310, "solid + outline + shadow")
    fb.text_outline(0, 0); fb.text_shadow(0, 0, 0, 0)
    img.free()

def page_rotate():
    clear(True)
    title("8. rotation")
    try:
        img = M.Image.load("tex.png")
    except OSError:
        img = None
    rows = [(0, "0 deg (0)", False), (20, "30 deg (20)", True),
            (40, "60 deg (40)", False), (60, "90 deg (60)", False)]
    for i, (a, label, tex) in enumerate(rows):
        y = 32 + i * 88
        if tex and img is not None:
            label = "30 deg + texture"
        fb.font_file("ipamjm.ttf", 32); fb.text_color(c(0, 0, 0))
        fb.text_outline(c(31, 0, 0), 1); fb.text_shadow(c(0, 0, 0), 3, 3, 128)
        if tex and img is not None:
            fb.text_texture(img, 100, 0)
        fb.text_rotate(a); fb.text_out(40, y, "日本語")
        if tex and img is not None:
            fb.text_texture(M.Image(_id=0))
        fb.text_outline(0, 0); fb.text_shadow(0, 0, 0, 0); fb.text_rotate(0)
        fb.font_file("ipamjm.ttf", 14); fb.text_color(c(8, 8, 8)); fb.text_out(300, y + 10, label)
    if img is not None:
        img.free()

M.mode = 4
page_fonts()
if M.wait_key() != 0x1B:
    page_sizes()
    if M.wait_key() != 0x1B:
        M.mode = 2
        fb = M.fb
        page_ivs()
        if M.wait_key() != 0x1B:
            page_gj()
            if M.wait_key() != 0x1B:
                page_styles()
                if M.wait_key() != 0x1B:
                    page_texture()
                    if M.wait_key() != 0x1B:
                        page_combined()
                        if M.wait_key() != 0x1B:
                            page_rotate()
                            M.wait_key()
M.mode = 1
