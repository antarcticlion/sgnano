# Ruby の Machine クラス

画面・入力・機械の口をまとめた `Machine` の、実装の仕様です（`src/ruby/rbmach.h`・`src/ruby/mrb/rbmachine_*.c`）。
対象は α4 の開発版です（2026-12-19）。

メソッドの一覧は「Machine の対応表」にあります。MicroPython と SG BASIC も、同じ名前の口を持ちます。

## 1. 組み立て

| 層 | 役目 |
|---|---|
| `mrb/rbmachine_*.c` | Ruby のクラスとメソッド。引数を調べて下へ渡す |
| `rbmach.h` の `rbm_*` | 機械への口。実機は `rbrun.c`、ホストの試験は別の実装 |
| `rbdraw.h`・`rbdraw_px.h` | `pset` や `blit` の中身。画素の形式ごとに作る |

| ファイル | 持つもの |
|---|---|
| `rbmachine_mrb.c` | 画面モード・キー・テキスト・状態の Hash・パッド |
| `rbmachine_fb_mrb.c`・`rbmachine_bitmap_mrb.c` | `Machine.fb`・`Machine.bitmap` |
| `rbmachine_lowres_mrb.c` | `Machine.lowres`（アフィン面も） |
| `rbmachine_gfx_mrb.c` | 線・図形・パス・画像・文字（`gfx.md`） |
| `rbmachine_io_mrb.c` | GPIO・PIO2・ADC・MIDI・音楽 |
| `rbarchive_mrb.c`・`rbipc_mrb.c`・`rbsound_mrb.c`・`rbsocket_mrb.c` | 書庫・共有メモリなど・`Sound`・ソケット |

## 2. いつ効くか

| 操作 | 効く時 |
|---|---|
| フレームバッファ・ビットマップへの描画 | すぐ。表示中のページなら、描く途中も見える |
| パレット（FB・ローレゾ） | すぐ |
| ローレゾのパターンとマップ | すぐ |
| オブジェクト・スクロール・面の表示 | 次のアプリ時間にまとめて |
| 画面モード・表示ページ・表示の入り切り | アプリのタスクがアプリ時間に行い、終わるまで待つ |
| テキスト | 端末の写しに書き、アプリ時間に変わった行だけ出す |

オブジェクトとスクロールは影に書くので、途中の状態が 1 フレームだけ見えることはありません。
まとめて動かしたら `Machine.vsync` で次のフレームを待ちます。

## 3. 画面モード

`Machine.mode = n` で 0〜9 を選びます。中身は `video.md` の 2 章のとおりです。

- 走り始めはモード 1 です。終わると、モードと表示は走る前に戻ります。
- フレームバッファの画素は、モード 2 が RGB555、3 が 256 色、4 が 16 色です。モード 0・1・5・6 では、隠れたページに RGB555 で描きます。
- ページは 4 枚です。`display_page` と `write_page` を別にすれば、裏で描いて切り替えられます。

### ローレゾ面の大きさ

ローレゾのモードに入るとき、SRAM の空きに合わせて大きさを決めます。
パターンを 128・96・64・32KB の順に、それぞれパレットを 64・32・16・8・5 本の順に試し、入った組み合わせで開きます。
実際の大きさは `lowres.tiles` と `lowres.palettes` で読みます。決め打ちにしないでください。

BG は既定で 2 面です。`Machine.lowres_planes = n`（1〜4）のあとにモードを選ぶと、面の数を変えられます。

## 4. テキスト

端末は 80 桁 × 28 行です（モード 7 と 24kHz では行が減ります）。1 セルは「字のコードと 32 ビットの属性」です。

- `puts` は ANSI のエスケープ列（色・太字・反転・点滅・下線・カーソル・消去）を解釈します。
- `Machine.text_put` と `text_attr_at` は、位置を決めて書きます。回転・倍角・枠の線も使えます。
- 字の無いセルは透けて、後ろの絵が見えます。
- 29 行目は、走っている・止めた・終わった、を出す状態の行です。

## 5. 入力

- キーは環（256 個）に入ります。`key` は待たず、`wait_key` は待ちます。ESC は実行を止めるので届きません。
- `key_down?` は、USB キーボードで押し続けているかを返します。UART のキーは対象外です。
- パッドは `vsync` ごとに写しを取ります。`pad_pressed?` と `pad_released?` は、前の写しとの差です。
- 番号は Logitech F310 の D モードに合わせてあります。ほかのパッドも、分かるものは直して渡します。

## 6. 状態の Hash

`video_info`・`core_stat`・`tasks`・`sys_info`・`heap_info`・`mouse`・`tablet`・`pad`・`storage` は、読むだけの Hash を返します。
SRAM の変数を写すだけなので、動いているものを止めません。`Machine.core_id` は、Ruby ではいつも 1 です。

## 7. フレームバッファを表示したまま描く

PSRAM とフラッシュの線は 1 組で、表示の取得と Ruby が分け合います。取得の間、Ruby のタスクは止まります（`rtos.md` の関所）。
そのため、計算も描画もモード 1 より遅くなります。

速くする方法は 3 つあります。

1. 1 点ずつでなく、`fill_rect`・`blit`・`put_block` でまとめて書く。
2. 計算の間は `Machine.fb_visible = false` で隠す。
3. 動きのあるものは、SRAM にあるローレゾ面（モード 5・6）かビットマップ（モード 7）に出す。

長い描画は、行の区切りで ESC を確かめます。

## 8. 口を足すとき

1. `rbmach.h` に `rbm_*` を足し、実機とホストの両方に中身を書きます。
2. Ruby・MicroPython・SG BASIC の 3 つに、同じ名前で足します。
3. `docs/machine_api.md` と `samples/machine_api/` の 3 本に足し、3 言語の出力が同じになることを確かめます。

可変長の引数は `mrb_get_args` の `*` で受けず、`mrb_get_argv` で読みます。呼ぶたびに配列を作らないためです。

## 9. 試験

`scripts/test_mruby.py` が、`machine.rb`・`blit.rb`・`textattr.rb`・`mode3.rb`・`mode456.rb`・`padcheck.rb`・`gfx.rb` などをホストで走らせます。
描いた画素は `pget` で、セルは `text_get` で読み返して確かめます。実機では `samples/machine_api/` を使います。
