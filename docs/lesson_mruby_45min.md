# SGNANO でつくろう！mruby 45 分プログラミング教室「ほしキャッチゲーム」

対象: 小学校高学年（Scratch などでプログラミングを経験したことがある生徒） / 所要時間: 45 分 / 作成日: 2026-12-05

この教材では、**sgnano** と **mruby（エムルビー）** を使って、キーボードで動かして落ちてくる「ほし」を集めるミニゲームを 45 分で完成させます。ブロックの代わりに「ことば（コード）」で書くプログラミングに挑戦しよう！

---

## 1. きょうのゴールと 45 分のながれ

**きょうのゴール**: 左右の矢印キーでバーを動かして、落ちてくる「ほし」をキャッチすると**音が鳴ってスコアがふえるゲーム**を完成させて、じぶんなりに改造する！

| 時間 | ステップ | やること |
|---|---|---|
| 0〜5 分 | ウォーミングアップ | Scratch のブロックと mruby の書き方をくらべる |
| 5〜10 分 | ステップ 1 | ファイラーで `star.rb` を作り、はじめての実行 |
| 10〜20 分 | ステップ 2 | 画面に夜空・バー・ほしを描く（ざひょうと色） |
| 20〜30 分 | ステップ 3 | 矢印キーでバーを動かし、ほしを上から落とす |
| 30〜40 分 | ステップ 4 | あたり判定・スコア・効果音・30 秒タイマーを入れて完成！ |
| 40〜45 分 | ステップ 5 | 改造チャレンジ（スピードアップ・色変え・2 つ目のほし） |

---

## 2. ウォーミングアップ（5 分）: Scratch と mruby をくらべよう

みんなが知っているブロックと、mruby の書き方はとてもよく似ています。

| やりたいこと | Scratch のブロック | mruby の書き方 |
|---|---|---|
| はこ（変数）に数字を入れる | `x を 300 にする` | `x = 300` |
| 数字をふやす | `x を 8 ずつ変える` | `x = x + 8` |
| ずっとくりかえす | `ずっと` | `while true` ... `end` |
| もし〜なら | `もし <...> なら` | `if ...` ... `end` |
| ランダムな数（0〜599） | `0 から 599 までの乱数` | `rand(600)` |
| 画面のざひょう | まんなかが `(0, 0)` | **左上が `(0, 0)`、右下が `(639, 479)`** |

**だいじなちがい**: sgnano の画面は横 640 ドット、たて 480 ドットです。**左上が `(0, 0)`** で、右にいくほど `x` がふえ、**下にいくほど `y` がふえます**。

---

## 3. ステップ 1（5 分）: プログラムを作って動かそう

1. ファイラーの画面で **`N`** キーを押して、新しいファイル名 **`star.rb`** を入れて `Enter`。
2. `star.rb` にカーソルを合わせて **`E`** キーでエディタを開きます。
3. 次の 1 行を書いて、**`Ctrl+S`** で保存し、**`Esc`** でエディタを閉じます。

```ruby
puts "Hello SGNANO!"
```

4. ファイラーで `star.rb` を選んで **`Enter`** を押してみよう！画面に `Hello SGNANO!` と出たら大成功です。
5. **覚えておこう**: 動いているプログラムを途中で止めたいときは、いつでも **`Esc`** キーを押せば止まります。

---

## 4. ステップ 2（10 分）: 夜空・バー・ほしを描こう

`star.rb` を **`E`** で開き、さっきの 1 行を消して次を打ってみましょう。`#` から右はメモ（コメント）なので打たなくても動きます。

```ruby
Machine.mode = 2
Machine.text_visible = false
fb = Machine.fb

bg   = Machine.rgb(10, 15, 45)
bar  = Machine.rgb(0, 220, 255)
star = Machine.rgb(255, 230, 0)

fb.clear(bg)
fb.pen(bar).brush(bar).rectangle(280, 430, 360, 446)
fb.pen(star).brush(star).ellipse(305, 80, 335, 110)

Machine.wait_key
```

**ここがポイント**:
- `Machine.rgb(赤, 緑, 青)` は 0〜255 の 3 つの数字で色を作ります（`(255, 230, 0)` はあざやかな黄色）。
- `rectangle(左, 上, 右, 下)` でしかく（バー）、`ellipse(左, 上, 右, 下)` でまる（ほし）を描きます。
- **`Ctrl+S`** → **`Esc`** → **`Enter`** で実行して、夜空に青いバーと黄色いほしが出たら成功！（何かキーを押すと終わります）

---

## 5. ステップ 3（10 分）: 矢印キーで動かして、ほしを落とそう

こんどは `while true` で「ずっとくりかえす」動きを入れます。バーの横の位置を `px`、ほしの位置を `(sx, sy)` という変数にします。裏のページに描いてから表に切り替える（ダブルバッファ）と、画面がちらつきません！

```ruby
Machine.mode = 2
Machine.text_visible = false
fb = Machine.fb

bg   = Machine.rgb(10, 15, 45)
bar  = Machine.rgb(0, 220, 255)
star = Machine.rgb(255, 230, 0)

px = 280
sx = rand(580) + 30
sy = 20
pg = 0

while true
  if Machine.key_down?(Machine::KEY_LEFT)
    px = px - 12
  end
  if Machine.key_down?(Machine::KEY_RIGHT)
    px = px + 12
  end
  if px < 0
    px = 0
  end
  if px > 560
    px = 560
  end

  sy = sy + 8
  if sy > 480
    sy = 0
    sx = rand(580) + 30
  end

  pg = 1 - pg
  Machine.write_page = pg
  fb.clear(bg)
  fb.pen(bar).brush(bar).rectangle(px, 430, px + 80, 446)
  fb.pen(star).brush(star).ellipse(sx - 15, sy - 15, sx + 15, sy + 15)
  Machine.display_page = pg
end
```

**動かしてみよう**: 左右の矢印キーでバーが動き、ほしが上から落ちてくれば成功！止めるときは **`Esc`** を押します。

---

## 6. ステップ 4（10 分）: あたり判定・音・スコアで完成！

最後に、バーとほしがぶつかったときの「あたり判定」、キャッチしたときの「ピコン！」という効果音、そしてスコアと 30 秒タイマーを足してゲームを完成させましょう。

```ruby
Machine.mode = 2
Machine.text_visible = false
fb = Machine.fb

bg    = Machine.rgb(10, 15, 45)
bar   = Machine.rgb(0, 220, 255)
star  = Machine.rgb(255, 230, 0)
white = Machine.rgb(255, 255, 255)

Sound.wave(0, Sound::SQUARE)
Sound.adsr(0, 0, 25, 0, 20)

px = 280
sx = rand(580) + 30
sy = 20
score = 0
pg = 0
t0 = Machine.ms

while true
  left_ms = 30000 - (Machine.ms - t0)
  if left_ms <= 0
    break
  end

  if Machine.key_down?(Machine::KEY_LEFT)
    px = px - 14
  end
  if Machine.key_down?(Machine::KEY_RIGHT)
    px = px + 14
  end
  px = 0 if px < 0
  px = 560 if px > 560

  sy = sy + 9
  if sy >= 415 && sy <= 450 && sx >= px - 10 && sx <= px + 90
    score = score + 1
    Sound.note_on(0, 72 + (score % 8) * 2, 100)
    sy = 0
    sx = rand(580) + 30
  end
  if sy > 480
    sy = 0
    sx = rand(580) + 30
  end

  pg = 1 - pg
  Machine.write_page = pg
  fb.clear(bg)
  fb.pen(bar).brush(bar).rectangle(px, 430, px + 80, 446)
  fb.pen(star).brush(star).ellipse(sx - 15, sy - 15, sx + 15, sy + 15)
  fb.text_color(white)
  fb.text_out(16, 12, "SCORE: #{score}   TIME: #{left_ms / 1000}")
  Machine.display_page = pg
end

Sound.note_on(0, 60, 100)
fb.text_out(220, 220, "FINISH! SCORE: #{score}")
Machine.display_page = pg
Machine.wait_key
```

**動かしてみよう！**: 30 秒で何個ほしをキャッチできるかな？取るたびに音の高さが変わるよ！

---

## 7. ステップ 5（5 分）: じぶんだけの改造チャレンジ！

完成したら、好きなところを 1 つ以上いじってオリジナルゲームにしてみよう。

- **初級（いろ・はやさ）**: `bg`・`bar`・`star` の `rgb` の数字を変えて昼の空や赤いほしにする。`px - 14` や `sy + 9` の数字を変えてスピード調整！
- **中級（むずかしくする）**: スコアがふえるほど落ちる速さを速くする → `sy = sy + 9` を **`sy = sy + 8 + score / 2`** に変えてみよう！
- **中級（バーを短くする）**: バーの幅 `80` を `50` にして超むずかしモードに挑戦！
- **上級（ばくだん追加）**: 赤いまる `(bx, by)` をもう 1 つ落として、ぶつかったら `score = score - 3` と低い音 `Sound.note_on(0, 48, 110)` を鳴らしてみよう！

---

## 8. 先生向け進行ガイド・よくあるエラー解決表

### 事前準備（授業前）
- USB キーボードを各 sgnano へ接続しておく（`Machine.key_down?` は USB キーボード専用）。
- 作業用ドライブ（USB メモリ `A:` など）に空のフォルダを作っておくと、生徒ごとのファイルが混ざらない。
- ステップ 3・4 の打ち込み時間が足りない生徒向けに、完成版 `star_ans.rb` を用意しておき、途中からコピーして改造に集中できるようにすると全員が達成感を得られる。

### よくあるエラーと声かけのポイント

| 画面に出たエラー・症状 | よくある原因 | 直し方 |
|---|---|---|
| `SyntaxError`（文法エラー） | `if` や `while` に対応する **`end` の数が足りない**、全角スペースや全角カッコが入っている | `if` / `while` の数と `end` の数を指で数える。半角英数モード（ステータス `"A"`）を確認 |
| `NameError`（名前エラー） | `Machine` を `machine` と小文字で書いた、`score` を `scroe` と打ち間違えた | 大文字・小文字とつづりを確認する |
| プログラムが止まらない | `while true` の中でキーが効かない | **`Esc`** キーでいつでも安全に強制終了できることを伝える |
| 矢印キーでバーが動かない | `KEY_LEFT` のつづりミス、またはキーボード未認識 | ファイラーで `F10` → `U` で USB 再列挙、またはコードの `Machine::KEY_LEFT` を確認 |
| 音が出ない | スピーカー未接続・音量 0・`Sound.wave` の行が抜けている | 配線と `Sound.wave(0, Sound::SQUARE)` の 2 行を確認 |
