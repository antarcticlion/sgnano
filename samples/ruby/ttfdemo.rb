# TrueType の見本（2026-12-02、ユーザー指示）。apps/ttfdemo（SGX）・
# samples/python/ttfdemo.py・samples/basic/ttfdemo.bas と同じ絵。
# 画面モード 2。3 枚: 1 インストールしたフォント、2 大きさ・飾り・IVS、
# 3 アンチエイリアスの見本（40px の斎藤・渡辺の異体字）。
# フォントはファイラーのメニュー「フォントをインストール」で入れたもの。
# ラベルも同じ TTF で描く（ROM に替えると TTF を手放し、大きいフォントを読み直すため）。
M = Machine
fb = M.fb
def c(r, g, b) = M.fb.rgb(r, g, b)

ITEMS = [
  ["ipag.ttf", "IPA Gothic", "日本語 あア漢 Ag"],
  ["ipam.ttf", "IPA Mincho", "日本語 あア漢 Ag"],
  ["ipagp.ttf", "IPA Gothic P", "日本語 あア漢 Ag"],
  ["ipamp.ttf", "IPA Mincho P", "日本語 あア漢 Ag"],
  ["ipaexg.ttf", "IPAex Gothic", "日本語 あア漢 Ag"],
  ["ipaexm.ttf", "IPAex Mincho", "日本語 あア漢 Ag"],
  ["ipamjm.ttf", "IPAmj Mincho", "侮 高 齋 あ"],
  ["NotoSansJP-Regular.ttf", "Noto Sans JP", "日本語 あア漢 Ag"],
  ["NotoSansJP-Bold.ttf", "Noto Sans JP Bold", "日本語 あア漢 Ag"],
  ["NotoSansMono-Regular.ttf", "Noto Sans Mono", "Ag 123 []{}"],
]

IVS_ROWS = [
  ["斎 U+658E", [["斎", "base"], ["斎󠄂", "E0102"]]],
  ["藤 U+85E4", [["藤", "base"], ["藤󠄃", "E0103"], ["藤󠄄", "E0104"], ["藤󠄅", "E0105"], ["藤󠄆", "E0106"]]],
  ["渡 U+6E21", [["渡", "base"]]],
  ["辺 U+8FBA", [["辺", "base"], ["辺󠄂", "E0102"]]],
  ["齋 U+9F4B", [["齋", "base"], ["齋󠄃", "E0103"], ["齋󠄄", "E0104"], ["齋󠄅", "E0105"], ["齋󠄆", "E0106"]]],
  ["邊 U+908A", [["邊", "base"], ["邊󠄉", "E0109"], ["邊󠄊", "E010A"], ["邊󠄋", "E010B"], ["邊󠄌", "E010C"], ["邊󠄍", "E010D"]]],
]

def rom(fb, x, y, h, weight, s, color)
  fb.font(M::FONT_ROM, h, weight).text_color(color).bk(M::BK_TRANSPARENT)
  fb.text_out(x, y, s)
end

def clear(fb, aa = false)
  fb.reset_drawing
  fb.aa(aa) # 1・2 枚目は AA 無し、3・4 枚目だけ AA（2026-12-02、ユーザー指示）
  fb.clear(c(31, 31, 31))
end

def status(fb, s)
  # フォントの読み込み待ちを下に出す（止まって見えないように。2026-12-02）
  fb.brush(c(31, 31, 31)).pen(c(31, 31, 31), 1)
  fb.rectangle(8, 408, 308, 430)
  rom(fb, 12, 412, 14, M::FW_NORMAL, s, c(12, 12, 12)) if s
end

def title(fb, s)
  rom(fb, 16, 8, 24, M::FW_BOLD, s, c(0, 0, 0))
  rom(fb, 240, 436, 14, M::FW_NORMAL, "any key: next   ESC: quit", c(8, 8, 8))
end

def page_fonts(fb)
  clear(fb)
  title(fb, "1. installed fonts (TrueType)")
  ITEMS.each_with_index do |(file, label, sample), i|
    y = 44 + i * 37
    status(fb, "loading #{file} ...")
    begin
      fb.font_file(file, 14).text_color(c(8, 8, 8)).text_out(12, y + 6, label)
      fb.font_file(file, 24).text_color(c(0, 0, 0)).text_out(176, y, sample)
    rescue StandardError
      rom(fb, 12, y + 6, 14, M::FW_NORMAL, label, c(8, 8, 8))
      rom(fb, 176, y + 4, 14, M::FW_NORMAL, "(not installed)", c(18, 0, 0))
    end
  end
  status(fb, nil)
end

def pick_ja(fb)
  ["ipamjm.ttf", "NotoSansJP-Regular.ttf", "ipag.ttf", "ipaexg.ttf"].find do |f|
    begin
      fb.font_file(f, 16)
      true
    rescue StandardError
      false
    end
  end
end

def page_sizes(fb)
  clear(fb)
  title(fb, "2. sizes, styles and IVS")
  font = pick_ja(fb)
  if font.nil?
    rom(fb, 20, 60, 20, M::FW_NORMAL, "No TrueType font is installed.", c(31, 20, 20))
    rom(fb, 20, 90, 20, M::FW_NORMAL, "Install one from the filer menu.", c(31, 20, 20))
    return
  end
  y = 44
  [16, 24, 32, 48].each do |h|
    fb.font_file(font, 14).text_color(c(12, 12, 12)).text_out(560, y + h / 3, "#{h} px")
    fb.font_file(font, h).text_color(c(0, 0, 0)).text_out(16, y, "日本語 Ag 123")
    y += h + 10
  end
  y = 250
  fb.font_file(font, 14).text_color(c(8, 8, 8)).text_out(12, y, "bold")
  fb.font_file(font, 28, M::FW_BOLD).text_color(c(12, 8, 0)).text_out(90, y, "日本語 Ag")
  y += 34
  fb.font_file(font, 14).text_color(c(8, 8, 8)).text_out(12, y, "italic")
  fb.font_file(font, 28, M::FW_NORMAL, M::FF_ITALIC).text_color(c(0, 10, 12)).text_out(90, y, "日本語 Ag")
  y += 34
  fb.font_file(font, 14).text_color(c(8, 8, 8)).text_out(12, y, "underline")
  fb.font_file(font, 28, M::FW_NORMAL, M::FF_UNDERLINE).text_color(c(0, 0, 0)).text_out(120, y, "日本語 Ag")
  fb.font_file(font, 14).text_color(c(8, 8, 8)).text_out(12, 356, "IVS: 侮 (U+4FAE)  /  侮 + U+FE00")
  begin
    fb.font_file("ipamjm.ttf", 56).text_color(c(12, 8, 0)).text_out(40, 378, "侮")
    fb.text_out(220, 378, "侮︀")
  rescue StandardError
  end
end

def page_ivs(fb)
  clear(fb, true)
  title(fb, "3. anti-aliasing and IVS (40 px)")
  begin
    fb.font_file("ipamjm.ttf", 40)
  rescue StandardError => e
    rom(fb, 20, 60, 20, M::FW_NORMAL, "Install IPAmj Mincho (ipamjm.ttf).", c(31, 20, 20))
    rom(fb, 20, 92, 14, M::FW_NORMAL, e.message, c(18, 0, 0))
    return
  end
  IVS_ROWS.each_with_index do |(label, vars), i|
    y = 44 + i * 60
    fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(12, y + 8, label)
    vars.each_with_index do |(txt, sel), k|
      x = 140 + k * 82
      fb.font_file("ipamjm.ttf", 14).text_color(c(12, 12, 12)).text_out(x + 4, y + 44, sel)
      fb.font_file("ipamjm.ttf", 40).text_color(c(0, 0, 0)).text_out(x, y, txt)
    end
  end
end

def page_gj(fb)
  clear(fb, true)
  title(fb, "4. GJ Mincho (additional chars)")
  begin
    fb.font_file("ipamjm.ttf", 14)
  rescue StandardError
    rom(fb, 20, 60, 20, M::FW_NORMAL, "Install IPAmj Mincho (ipamjm.ttf).", c(18, 0, 0))
    return
  end
  fb.text_color(c(8, 8, 8)).text_out(12, 68, "IPAmj base")
  fb.font_file("ipamjm.ttf", 40).text_color(c(0, 0, 0)).text_out(180, 60, "日高齋侮")
  fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(12, 168, "GJ (PUP)")
  fb.font_file("ipamjm.ttf", 40).text_color(c(0, 0, 0)).text_out(180, 160, "􀀀􀀁􀀂􀀃")
  fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(12, 270, "Fonts.cfg: fallback=A:/Fonts/acgjm.ttf")
  fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(12, 318, "base (IPAmj) -> GJ (PUP), verified 716")
  [["中", "\u{100007}", "GJ000008"], ["丈", "\u{1007BE}", "GJ009176"],
   ["人", "\u{100E26}", "GJ009178"]].each_with_index do |(base, pup, gj), i|
    x = 20 + i * 200
    fb.font_file("ipamjm.ttf", 32).text_color(c(0, 0, 0)).text_out(x, 340, base)
    fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(x, 390, gj)
    fb.font_file("ipamjm.ttf", 32).text_color(c(0, 0, 0)).text_out(x + 80, 340, pup)
  end
end

def page_styles(fb)
  clear(fb, true)
  title(fb, "5. alpha, outline and shadow")
  # 透明の見本（緑と赤の帯の上）
  fb.brush(c(0, 24, 0)).pen(c(0, 24, 0), 1)
  fb.rectangle(0, 36, 320, 250)
  fb.brush(c(24, 0, 0)).pen(c(24, 0, 0), 1)
  fb.rectangle(320, 36, 640, 250)
  [[255, 255, "100%"], [128, 255, "50%"], [255, 64, "edge 25%"], [128, 64, "50%/25%"]].each_with_index do |(body, aa, label), i|
    y = 44 + i * 50
    fb.text_alpha(255, 255)
    fb.font_file("ipamjm.ttf", 14).text_color(c(31, 31, 31)).text_out(8, y + 12, label)
    fb.font_file("ipamjm.ttf", 40).text_alpha(body, aa).text_color(c(0, 0, 0))
    fb.text_out(70, y, "日本語")
    fb.text_out(390, y, "日本語")
  end
  fb.text_alpha(255, 255)
  # 縁取り（色と太さ）
  fb.font_file("ipamjm.ttf", 48)
  fb.text_outline(c(31, 0, 0), 2).text_color(c(0, 0, 0)).text_out(40, 270, "日本語")
  fb.text_outline(c(0, 0, 31), 4).text_color(c(0, 0, 0)).text_out(240, 270, "日本語")
  fb.text_outline(c(0, 0, 0), 2).text_color(c(31, 31, 0)).text_out(440, 270, "日本語")
  fb.text_outline(0, 0)
  # 影（向き・距離・色・強さ）
  fb.font_file("ipamjm.ttf", 40).text_color(c(0, 0, 0))
  fb.text_shadow(c(0, 0, 0), 4, 4, 128).text_out(40, 330, "日本語")
  fb.text_shadow(c(31, 0, 0), -3, 3, 255).text_out(240, 330, "日本語")
  fb.text_shadow(c(0, 0, 31), 5, 5, 200).text_out(440, 330, "日本語")
  fb.text_shadow(0, 0, 0, 0)
end

def page_texture(fb)
  clear(fb, true)
  title(fb, "6. texture")
  begin
    img = M::Image.load("tex.png")
  rescue StandardError
    rom(fb, 20, 60, 20, M::FW_NORMAL, "Put tex.png in S:/testapp.", c(31, 20, 20))
    return
  end
  fb.bk(M::BK_TRANSPARENT)
  [[100, 0, 40, "scale 100%  angle 0"],
   [140, 30, 170, "scale 140%  angle 30"],
   [70, 0, 300, "scale 70%  angle 0"]].each do |scale, angle, y, label|
    fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(360, y + 20, label)
    fb.font_file("ipamjm.ttf", 72).text_color(c(0, 0, 0))
    fb.text_texture(img, scale, angle).text_out(40, y, "日本語")
  end
  fb.text_texture(nil)
  img.free
  begin
    aimg = M::Image.load("tex_alpha.png")
  rescue StandardError
    aimg = nil
  end
  if aimg
    fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(360, 410, "PNG alpha 100%")
    fb.font_file("ipamjm.ttf", 40).text_color(c(0, 0, 0))
    fb.text_texture(aimg, 100, 0).text_out(40, 390, "日本語")
    fb.text_texture(nil)
    aimg.free
  end
end

def page_combined(fb)
  clear(fb, true)
  title(fb, "7. combined")
  begin
    img = M::Image.load("tex.png")
  rescue StandardError
    rom(fb, 20, 60, 20, M::FW_NORMAL, "Put tex.png in S:/testapp.", c(31, 20, 20))
    return
  end
  fb.bk(M::BK_TRANSPARENT)
  fb.font_file("ipamjm.ttf", 72).text_color(c(0, 0, 0))
  # テクスチャ + 透明度 + 縁取り + 影
  fb.text_alpha(200, 255)
  fb.text_outline(c(31, 0, 0), 3)
  fb.text_shadow(c(0, 0, 0), 5, 5, 128)
  fb.text_texture(img, 100, 0).text_out(40, 50, "日本語")
  fb.text_texture(nil)
  fb.text_alpha(255, 255)
  fb.text_outline(0, 0)
  fb.text_shadow(0, 0, 0, 0)
  fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(380, 70, "texture + alpha 200 + outline + shadow")
  fb.font_file("ipamjm.ttf", 72).text_color(c(0, 0, 0))
  fb.text_alpha(140, 64)
  fb.text_outline(c(0, 0, 31), 2)
  fb.text_shadow(c(31, 0, 0), -4, 4, 255)
  fb.text_texture(img, 140, 30).text_out(40, 170, "日本語")
  fb.text_texture(nil)
  fb.text_alpha(255, 255)
  fb.text_outline(0, 0)
  fb.text_shadow(0, 0, 0, 0)
  fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(380, 190, "texture 140%/30 deg + alpha 140")
  fb.font_file("ipamjm.ttf", 72).text_color(c(0, 0, 0))
  fb.text_texture(nil)
  fb.text_alpha(255, 255)
  fb.text_outline(c(31, 31, 0), 2)
  fb.text_shadow(c(0, 0, 31), 6, 6, 255)
  fb.text_out(40, 290, "日本語")
  fb.text_alpha(255, 255)
  fb.text_outline(0, 0)
  fb.text_shadow(0, 0, 0, 0)
  fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(380, 310, "solid + outline + shadow")
  fb.text_outline(0, 0)
  fb.text_shadow(0, 0, 0, 0)
  img.free
end

def page_rotate(fb)
  clear(fb, true)
  title(fb, "8. rotation")
  begin
    img = M::Image.load("tex.png")
  rescue StandardError
    img = nil
  end
  fb.font_file("ipamjm.ttf", 32).text_color(c(0, 0, 0))
  fb.text_outline(c(31, 0, 0), 1)
  fb.text_shadow(c(0, 0, 0), 3, 3, 128)
  [[0, "0 deg (0)", false], [20, "30 deg (20)", true],
   [40, "60 deg (40)", false], [60, "90 deg (60)", false]].each_with_index do |(a, label, tex), i|
    y = 32 + i * 88
    label = "30 deg + texture" if tex && img
    fb.text_texture(img, 100, 0) if tex && img
    fb.text_rotate(a)
    fb.text_out(40, y, "日本語")
    fb.text_texture(nil) if tex && img
    fb.text_outline(0, 0)
    fb.text_shadow(0, 0, 0, 0)
    fb.text_rotate(0)
    fb.font_file("ipamjm.ttf", 14).text_color(c(8, 8, 8)).text_out(300, y + 10, label)
    fb.font_file("ipamjm.ttf", 32).text_color(c(0, 0, 0))
    fb.text_outline(c(31, 0, 0), 1)
    fb.text_shadow(c(0, 0, 0), 3, 3, 128)
  end
  fb.text_outline(0, 0)
  fb.text_shadow(0, 0, 0, 0)
  fb.text_rotate(0)
  img.free if img
end

M.mode = 4
page_fonts(fb)
if M.wait_key != 0x1B
  page_sizes(fb)
  if M.wait_key != 0x1B
    M.mode = 2
    fb = M.fb
    page_ivs(fb)
    if M.wait_key != 0x1B
      page_gj(fb)
      if M.wait_key != 0x1B
        page_styles(fb)
        if M.wait_key != 0x1B
          page_texture(fb)
          if M.wait_key != 0x1B
            page_combined(fb)
            if M.wait_key != 0x1B
              page_rotate(fb)
              M.wait_key
            end
          end
        end
      end
    end
  end
end
M.mode = 1
