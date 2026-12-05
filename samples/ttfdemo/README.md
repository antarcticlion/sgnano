# ttfdemo の素材

`tex.png` は TrueType の見本（`samples/ruby/ttfdemo.rb`・`samples/python/ttfdemo.py`・
`samples/basic/ttfdemo.bas`・`apps/ttfdemo/ttfdemo.c`）の 6〜8 ページで使う
32×32 のテクスチャ。`tex_alpha.png` は同じ 32×32 の RGBA で、6 ページ目の
「PNG alpha 100%」の行とホスト試験 `ttf_texture_png` に使う（α=0 の所は背景が透ける）。

デモは**実行したフォルダの `tex.png`** を読む。4 本のデモと一緒に
`S:/testapp` へ置く。置き忘れると 6・7 ページに「Put tex.png in S:/testapp.」と出る
（8 ページはテクスチャなしで回転だけを描く）。

ライセンス: `samples/` と同じ MIT（単純な試し用の模様）。
