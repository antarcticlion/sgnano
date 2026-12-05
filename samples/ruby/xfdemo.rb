# BG4 + M7 + オブジェクト変形のデモ（2026-12-03、SGX ABI 5.31/5.32）
# 画面モード 8。BG3 = 空、BG2 = 山、BG1 = 雲、BG0 = M7 の 3D 遠近法の床、
# その上に 16x16 の星のオブジェクト（それぞれ中央を軸に回転・拡大）。+/- で 0〜16 個。
#
# キー: b = M7 のアフィン面を BG0→BG1→BG2→BG3、d = 停止/再開、o = wrap/transparent、
#       +/- = オブジェクトの数を増減、q/ESC = 終了
M = Machine
M.lowres_planes = 4
M.mode = 8
lr = M.lowres

# ---- タイル ----
# 0: グリッドの線（色 1）。透過はタイル 512（範囲外 = 全画素透過の速い道）を使う
lr.pattern(0, Array.new(64) { 1 })
# 2..5: 16x16 の星（十字 + 向きが見える点）。背景は透過（128）
star = Array.new(256, 128)
16.times { |y|
  16.times { |x|
    star[y * 16 + x] = 1 if (x - 8).abs <= 1 || (y - 8).abs <= 1
  }
}
star[12 * 16 + 12] = 2
lr.pattern(2, star)
# 6: 空（色 1。白い星 2 を少し）
sky = Array.new(64, 1)
[11, 37, 46].each { |p| sky[p] = 2 }
lr.pattern(6, sky)
# 7: 山（色 1）
lr.pattern(7, [1] * 64)
# 8: 雲（色 1）
lr.pattern(8, [1] * 64)

# ---- パレット ----
lr.palette(0, 0, 0, 0, 0)
lr.palette(0, 1, 0, 200, 220)   # 床 シアン
lr.palette(0, 2, 30, 90, 220)   # 床 青
lr.palette(1, 0, 0, 0, 0)
lr.palette(1, 1, 40, 60, 200)   # 空 藍
lr.palette(1, 2, 255, 255, 255) # 星 白
lr.palette(2, 1, 110, 50, 200)  # 山 紫
lr.palette(2, 2, 200, 150, 255) # 山 明るい紫
lr.palette(3, 1, 245, 250, 255) # 雲 白
lr.palette(4, 0, 0, 0, 0)
lr.palette(4, 1, 255, 220, 48)  # 星オブジェクト 黄
lr.palette(4, 2, 255, 120, 60)  # 星オブジェクト 橙

# ---- マップ ----
# BG0: 上半分透過、下半分は太いグリッド（升の内側は透過で BG1〜3 が見える）
cell = 8
line = 2
64.times { |ty|
  64.times { |tx|
    t = 512
    t = 0 if ty >= 30 && (tx % cell < line || ty % cell < line)
    lr.map(0, tx, ty, t, 0)
  }
}
# BG1: 雲（ところどころ）
64.times { |ty|
  64.times { |tx|
    on = ty >= 3 && ty <= 6 && ((tx + ty * 3) % 11) < 4
    lr.map(1, tx, ty, on ? 8 : 512, 3)
  }
}
# BG2: 山（上は透過）
64.times { |tx|
  top = 28 + (tx * 7) % 5
  64.times { |ty|
    lr.map(2, tx, ty, ty > top ? 7 : 512, 2)
  }
}
# BG3: 空（全面）
64.times { |ty|
  64.times { |tx| lr.map(3, tx, ty, 6, 1) }
}

# ---- オブジェクト ----
# 16 個ぶんをあらかじめ作っておき、+/- で n（0〜16）個だけ見せる
n = 3
16.times { |i| lr.obj(i, 160, 100, 2, 16, 16, 4, 4) } # 16x16 星、パレット 4、優先度 4
(n...16).each { |i| lr.obj_hide(i) }
lr.obj_visible = true

M.text_clear
M.text_put(1, 0, "XFDEMO(RB) BG4+M7  b:plane d:pause o:over +/-:obj q:quit", M.tattr(15, 0, M::TEXT_BG_TRANSPARENT))

plane = 0
pause = false
over = 0
lr.m7_plane = 0
lr.m7_over = over
angle = 0.0
px = 256.0
py = 260.0
frame = 0

loop do
  k = M.key || -1
  break if k == 113 || k == 27
  if k == 98
    plane = (plane + 1) % 4
    lr.m7_plane = plane
  end
  if k == 100; pause = !pause; end
  if k == 111
    over = 1 - over
    lr.m7_over = over
  end
  if (k == 43 || k == 61 || k == 59) && n < 16 # + = ; : オブジェクトを増やす
    n += 1
  end
  if (k == 45 || k == 95) && n > 0 # - _ : オブジェクトを減らす
    n -= 1
    (n...16).each { |i| lr.obj_hide(i) }
  end

  unless pause
    frame += 1
    angle += 0.002
    px -= Math.sin(angle) * 1.2
    py += Math.cos(angle) * 1.2
  end

  # M7: 3D 遠近法の床（走査線ごと）
  ca = Math.cos(angle)
  sa = Math.sin(angle)
  240.times do |l|
    if l < 64
      lr.m7_line(l, 0, 0, 0, 0)
    else
      z = (48.0 * 140.0) / (l - 56)
      step = z / 140.0
      du = ca * step
      dv = sa * step
      u0 = (px - sa * z) - du * 160.0
      v0 = (py + ca * z) - dv * 160.0
      lr.m7_line(l, (u0 * 256.0).to_i, (v0 * 256.0).to_i, (du * 256.0).to_i, (dv * 256.0).to_i)
    end
  end
  lr.m7_commit

  # 星: 軌道 + 回転 + 拡大（n 個を円周に等間隔）
  n.times do |i|
    ph = i * 6.2831853 / n + frame * 0.018
    x = 160 + (105.0 * Math.cos(ph)).to_i - 8
    y = 120 + (60.0 * Math.sin(ph * 1.3)).to_i - 8
    rot = (frame * 2 + i * 19) % 240
    scale = (7282.0 * Math.sin(frame * 0.02 + i * 0.7)).to_i
    lr.obj(i, x, y, 2, 16, 16, 4, 4, false, false, rot, scale)
  end

  M.text_put(1, 1, format("plane=BG%d %s over=%s obj=%d/16", plane, pause ? "STOP" : "RUN", over == 1 ? "trans" : "wrap", n), M.tattr(11, 0, M::TEXT_BG_TRANSPARENT))
  M.vsync
end
