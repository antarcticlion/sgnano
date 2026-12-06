# 最初の 40px 読み込みが失敗する件の再現（2026-12-03）。
# 10 個のフォントを 14/24px で開き、IPAmj をいろいろな大きさで開いてから、
# モード 2 で IPAmj の 40px を開く。失敗すると UART に
# `[gfx] font open ... rc=...` が出る（ファームの診断ログ）。
# 実機: RBRUN S:/testapp/fontload_repro.rb（約 20 秒。最後に 5 秒休む）。
# 2026-12-03 に 10 回試して失敗 0。25 秒で終わらない回が交互にあったが、
# 最初のフォント読みが遅いだけで、失敗ではなかった。
M = Machine
fb = M.fb
ITEMS = ["ipag.ttf", "ipam.ttf", "ipagp.ttf", "ipamp.ttf", "ipaexg.ttf",
         "ipaexm.ttf", "ipamjm.ttf", "NotoSansJP-Regular.ttf",
         "NotoSansJP-Bold.ttf", "NotoSansMono-Regular.ttf"]

M.mode = 4
fb = M.fb
fb.reset_drawing
fb.clear(M.fb.rgb(31, 31, 31))
ITEMS.each do |f|
  begin
    fb.font_file(f, 14)
    fb.font_file(f, 24)
  rescue StandardError
  end
end
[16, 24, 32, 48].each { |h| (fb.font_file("ipamjm.ttf", h) rescue nil) }
(fb.font_file("ipamjm.ttf", 28, M::FW_BOLD) rescue nil)
(fb.font_file("ipamjm.ttf", 28, M::FW_NORMAL, M::FF_ITALIC) rescue nil)
(fb.font_file("ipamjm.ttf", 56) rescue nil)

M.mode = 2
fb = M.fb
fb.reset_drawing
fb.clear(M.fb.rgb(31, 31, 31))
msg = "ok"
begin
  fb.font_file("ipamjm.ttf", 40)
rescue => e
  msg = e.message
end
fb.font(M::FONT_ROM, 14).text_color(0).bk(M::BK_TRANSPARENT)
fb.text_out(16, 80, msg)
sleep 5
