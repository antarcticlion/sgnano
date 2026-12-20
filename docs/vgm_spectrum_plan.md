# VGM / VGZ プレイヤー 1 I2S 統合＋スペクトログラム改修計画（2026-11-10）

## 0. ゴールと前提

- VGM / VGZ の出力を、現在の「チップごとに最大 4 本の PT8211 ポート」から **ステレオ 1 本（I2S 1 チャンネル）** に統合する。
- 音楽 CD と同じ **128x128 のスペクトログラムを左右 2 つ**（x=16 / 176、y=48、色は青→緑→赤）表示する。
- 対象は次の 2 つ。**本命は内蔵プレイヤー**（2026-11-10 ユーザー決定）。
  1. **内蔵 `src/filer/fvgm.c`**（ファイラーで `.vgm` / `.vgz` を Enter したときの本命。CD と同じ全画面モード 7）
  2. **外部 `apps/vgmplay/vgmplay.c` の `play_fw`**（ファームの音楽の口で鳴らす既定経路。内蔵のあとで同じ画面にする）
- `-local` は比較・デバッグ用に 4 ポートのまま残す（2026-11-10 ユーザー決定）。
- 既存の ABI 4.9（`music_tap` / `bm_wrap_clear` / `bm_wrap_set`）で足りる。**新しい ABI は足さない**。
- 負荷の見積もり: 統合はほぼ 0（むしろ微減）、スペクトログラムが **+8〜10 ポイント（1 コア）**。最重量の 74% から 82〜84% を想定。
- スペクトログラムの既定は **60Hz**（16.7ms）。30Hz は重い曲用のフォールバックとして残す。
- 合算後の音量は **固定ゲイン**で合わせる（動的な自動正規化はしない）。

## 1. 現状の構造

| 場所 | いまの動き |
|---|---|
| `src/audio/music/music.c` | VGM を開くと `vgm_outputs()` で最大 4 ポートを決め、`produce()` が `vgm_render_multi()` でポートごとに作る。`music_tap()` は `M->buf[0]`（ポート 0）だけを残す |
| `src/audio/music/vgm_engine.c` | `render_block()` がチップごとに `mix[port]` へ `scale_add` し、最後にポートごとに `clamp16`。`vgm_render()` は既に全チップを 1 本に混ぜる（WAV 書き出しで使用） |
| `src/filer/fvgm.c` | テキストの窓。`music_info.voices` と `music_voice_chip()` を表示。読み込みは専用タスク、再生中は `fvgm_app_time()` が 4 回/秒で更新 |
| `apps/vgmplay/vgmplay.c` | `play_fw` はテキスト。`-local` はアプリ内エンジンで最大 4 ポート、`-bench` は `vgm_render_multi()` で 20 秒ぶん作る |
| `src/filer/fcdviz.c` / `fcdviz_task.c` | CD のスペクトログラム。256 点 FFT×2 を 60Hz、SRAM 作業場。列は `bm8_wrap_set` で循環。実測 `underrun=0`・`late_lines=0`・列間隔最大 16.691ms |
| `src/audio/music/vgm_wav.c` | `vgm_render()`（1 本に混ぜる）を使う。WAV 書き出しは今回変更しない |

## 2. 設計

### 2.1 ファームのミックス（1 ポート化）

- `music.c` の VGM 初期化を次のように変える。
  - `M->nport = 1`
  - `M->voice_chips[0] = vgm_info()->chips`（全チップのビット OR）
  - `M->info.voices = 1`
- `produce()` の VGM 分岐を `vgm_render(M->buf[0], frames)` に変える（既存関数で 1 本に混ざる）。
- `music_voice_chip(0)` は全チップのビットを返す。VGMPLAY の `voices_say()` は複数ビットを並べて出せるのでそのまま動く。内蔵 `fvgm.c` の `voices_line()` は `chip_one()` が 1 つしか返さないため、複数ビットを並べる表示に直す。
- `music_tap()` は変更不要。1 ポートになった時点で、port 0 のタップが全チップのミックスになる。**これがスペクトログラム対応の前提**。
- 4 ポート経路は `-local` と `-bench` のために残す。`vgm_render_multi()` は消さない。

### 2.2 追加するエンジン関数（任意だが推奨）

`vgm_render()` は `vgm_render_multi()` で最大 4 本の `tmp[]` に作ってから合算するため、一時バッファとメモリ転送が増える。次のどちらかにする。

- **A（最小変更）**: そのまま `vgm_render()` を使う。追加コストは 4 ポート時で数 % 未満。
- **B（推奨）**: `vgm_render_mixed(int16_t *stereo, unsigned frames)` を追加し、`render_block()` の足し込み先を最初から 1 本の `mix[0]` にする。`clamp16` も 1 回で済み、4 ポート時の最終変換・ストリーム書き込みが減る。既存の `vgm_render()` は B を呼ぶ形にしてもよい。

見積もりでは、統合そのものは **−0.5〜−1.5%**（4 ポートの clamp・パック・リング書き込みが 1 回になるため）。B ならさらに確実。

### 2.3 内蔵 `fvgm` のスペクトログラム（本命）

CD の実装を再利用する。

1. **画面モード**: `fvgm_open()` で、一覧の置き場と compose を返してからモード 7 へ。ビットマップは VGM エンジンの SRAM を守るため **PSRAM を優先**（`bm8_set_prefer_psram(true)`）。読み込み中もモード 7 のテキストで「読み込んでいます...」を出す。
2. **タップの一般化**: `fcdviz` に「PCM をどこから取るか」の関数ポインタを足す。
   - 既定は従来どおり `usbufi_play_tap()`（CD）。
   - VGM では `music_tap()` を指す。`fcdviz_task` の 60Hz・256 フレーム・FFT・列書き込みはそのまま。
   - `fcdviz_start()` の既存呼び出しは変えない。`fcdviz_set_tap(fn)` を再生前に呼ぶ形にする。
3. **画面**: CD と同じ。上 3 行にタイトル・曲名・操作、下 2 行に時間 / load / underruns / FFT 情報。スペクトログラムは x=16 / 176、y=48、128x128。
4. **終了**: `music_stop()` → `fcdviz_stop()` → `bm8_enable(false)` → 元の画面モードへ → 一覧を読み直す。CD の `cd_mode7_stop()` と同じ順序。
5. **キー**: Space / + / - / m / ESC / q は現状維持。L/R の表示だけ追加。
6. **失敗時**: モード 7 が取れない、`fcdviz` のタスクが作れない場合は、今のテキスト窓に戻して再生を続ける（音を止めない）。

`fcdviz` は CD の音声（`usbufi`）に依存しているので、一般化のときは **CD の既定動作を変えない**こと。関数ポインタが NULL なら `usbufi_play_tap` を使う。

### 2.4 外部 `VGMPLAY.SGX` のスペクトログラム

`play_fw` を mplay と同じモード 7 にする。

- 画面は mplay の 128x128×2 をそのまま使う。VGM は 44.1kHz 固定なので **256 点 FFT**（mplay の 96kHz/512 点より軽い）。
- `music_tap()` は統合後 port 0 で全チップのミックスを返す。
- `-local` は今の 4 ポート・テキストのまま残す（デバッグ用）。`-bench` は `multi` と `mixed` の両方を測れるようにし、統合の前後比較を出す。
- mplay のスペクトログラムコードは、まず **コピー**して vgmplay を仕上げる（mplay の実機確認を壊さない）。両方が安定したら `sdk/sgx/sgx_spectrum.[ch]` に共通化する。共通化する場合も mplay の見た目・列間隔は変えない。

### 2.5 30Hz フォールバック

- 既定は CD と同じ **60Hz**（16.7ms。2026-11-10 ユーザー決定）。
- 実測で FFT が +10 ポイントを超える、または underrun が出る場合に備え、列を 30Hz に落とす設定を用意する。
  - 第 1 案: `S:/SystemSettings/Music.cfg` に `vgm_spectrum_hz=60|30`（VGM だけ）。
  - 第 2 案: VGMPLAY のキー（例: `v`）で 60/30 を切り替え、表示に出す。
- 30Hz にすると FFT 負荷は約半分（+4〜5 ポイント）。既定は 60Hz のまま。

### 2.6 音量・クリップ（固定ゲイン）

- 現在の `G_OPN` / `G_OPM` / `G_SN` などは「ポートを分けた状態」で聴感を合わせている。1 本に合算すると、同時に鳴るチップの合計ピークが最大 4 倍になり得る。
- **動的な自動正規化はしない**。`Music.cfg` に `vgm_gain=0..100` を足し、合算後の全チップに同じ固定ゲインを掛ける（2026-11-10 ユーザー決定）。
- 既定値は暫定 **80**（約 −2dB）。Power Drift 4 曲目・Out Run・Darius・Sonic で合算前後のピークを測り、クリップしない範囲で最終値を決める。値を変えても CPU 負荷は変わらない。
- チップごとの `G_*` は今の値のまま。固定ゲインはそのあとのマスター段に置く（チップ間のバランスを崩さない）。
- 最終手段は従来どおり `clamp16`（固定ゲインで余裕を取るので、通常は到達しない想定）。

## 3. 変更ファイル（予定）

| ファイル | 変更 |
|---|---|
| `src/audio/music/music.c` | VGM を 1 ポート化、`produce` を `vgm_render` / `vgm_render_mixed` に、ログ・`info.voices` を追随 |
| `src/audio/music/vgm_engine.c` / `.h` | `vgm_render_mixed()`（案 B の場合）。`vgm_render()` は残す |
| `src/filer/fcdviz.c` / `.h` | タップ関数ポインタ（既定 `usbufi_play_tap`）、VGM 用の設定口 |
| `src/filer/fcdviz_task.c` | 設定されたタップを呼ぶ。ログの名前を CD/VGM で分ける |
| `src/filer/fvgm.c` / `.h` | モード 7 への出入り、スペクトログラム、`voices_line` の複数チップ表示、終了時の一覧復帰 |
| `src/filer/filer.c` | `fvgm` のモード 7 中のキー・再描画・一覧復帰の扱い（CD と同じ経路を確認） |
| `apps/vgmplay/vgmplay.c` | `play_fw` のモード 7 スペクトログラム、`-bench` の multi/mixed 比較 |
| `docs/notes/audio.md` | 実装結果と実測値 |
| `docs/sgx_abi.md` | VGM の `voices` が 1、`music_voice_chip(0)` が複数ビットになる旨（ABI 番号は 4.9 のまま） |
| `docs/notes/video.md` | VGM のスペクトログラム（fcdviz の共用）を追記 |

## 4. 実装順

1. **ベースライン測定**（mplay の実機確認が終わってから）
   - 現行ファームで Power Drift 4 曲目・Out Run・Darius・Sonic の `load_pct`、underrun、`produce_max_us` を記録。
2. **エンジン**
   - `vgm_render_mixed`（案 B）を追加。`vgmplay -bench` に mixed を足し、同じ曲で multi と比較。
3. **ファームの 1 ポート化**
   - `music.c` を 1 ポートに。`music_info.voices` / `music_voice_chip` / `music_tap` を確認。
   - 内蔵 `fvgm` と VGMPLAY の表示を追随（まずテキストのまま）。
4. **内蔵 `fvgm` のモード 7**
   - `fcdviz` のタップ一般化 → `fvgm` から `music_tap` を渡す。
   - 画面遷移・終了・一覧復帰を CD と同じ順序で実装。
5. **外部 VGMPLAY のモード 7**
   - `play_fw` に mplay と同じ画面を追加。`-local` は触らない。
6. **実測と調整**
   - FFT 時間、列間隔、underrun、load、聴感、クリップ。
   - 必要なら 30Hz / `vgm_gain` を追加。
7. **回帰**
   - mplay（mp3/ogg/wav、96k/24bit）
   - `music_render_wav`（96kHz/24bit の WAV が今までどおり）
   - `VGMPLAY -local` / `-bench`
   - CD のスペクトログラム（`fcdviz` の既定動作）
   - ABI 4.8 以前のアプリ（`music_info.voices` を 1 で見ても壊れないこと）

## 5. 計測方法

- `music_info.load_pct` は**音楽タスクの生成時間だけ**。FFT はアプリ／filer 側なので、次の値を別に出す。
  - FFT 1 回（左右）の平均・最大 µs
  - 列を足す間隔の平均・最大 µs
  - `music_tap` が返したフレーム数（足りない列の回数）
- 目標:
  - FFT 平均 < 1.5ms / 列（256 点×2、SRAM 作業場）
  - 最大 < 3ms
  - underrun 0（起動直後の 1〜2 回は除く）
  - 音楽タスクの load が統合前 +3 ポイント以内（統合で相殺されるのが理想）
- 比較:
  - `vgmplay -bench` の multi / mixed
  - 60Hz / 30Hz
  - 内蔵 `fvgm` / 外部 VGMPLAY で同じ曲

## 6. リスクと備え

| リスク | 備え |
|---|---|
| 合算でクリップ・音割れ | まず現行ゲインで聴感確認。必要なら `vgm_gain` を追加。CPU 影響なし |
| 内蔵 `fvgm` の画面遷移で一覧・compose の置き場が足りない | CD の `cd_mode7_start/stop` と同じ順序。ビットマップは PSRAM 優先 |
| `fcdviz` の一般化で CD を壊す | タップ関数ポインタの既定を `usbufi_play_tap` にし、CD の呼び出しは変えない。CD の実機回帰を必ず行う |
| VGM エンジンの SRAM がモード 7 に取られる | ビットマップを PSRAM 優先。エンジンの `alloc_fast` が SRAM を取れない場合は PSRAM へ落ちる（負荷増）ので、`vgmplay` ではモード 7 の前にエンジンを開く順序も検討 |
| FFT が PSRAM に落ちて 16ms かかる | `fft_work_get` は SRAM を先に試す。fcdviz の 2KB も SRAM。モード 7 のビットマップだけ PSRAM に逃がす |
| `music_info.voices` が 1 になり、既存の表示・アプリが戸惑う | `music_voice_chip(0)` に全チップのビットを入れ、VGMPLAY は複数名を並べる。docs に明記 |
| 30Hz にするとスクロールが粗い | 既定 60Hz。重い曲だけ 30Hz に落とせる設定を用意 |

## 7. 決定事項（2026-11-10 ユーザー確認済み）

1. **本命は内蔵 `fvgm`**。外部 `VGMPLAY.SGX` は内蔵のあとで同じ画面にする。既定の `.vgm` / `.vgz` 入口は内蔵のまま。
2. スペクトログラムの既定は **60Hz**。30Hz は重い曲用のフォールバック。
3. 合算後の音量は **固定ゲイン**。`Music.cfg` の `vgm_gain`（暫定 80）で調整し、自動正規化はしない。
4. `VGMPLAY -local` は **4 ポートのまま残す**（比較・デバッグ用）。
5. 内蔵 `fvgm` は **CD と同じ全画面モード 7**（128x128 を左右 2 つ、上 3 行・下 2 行のテキスト）。

残る調整項目は `vgm_gain` の最終値だけ（実測で決める）。

## 8. 見積もり

- 統合（エンジン＋music.c＋表示追随）: **0.5〜1 日**
- 内蔵 `fvgm` のモード 7 スペクトログラム: **1〜1.5 日**
- 外部 VGMPLAY のモード 7: **0.5〜1 日**（mplay のコードを流用）
- 実測・調整（クリップ、30Hz、回帰）: **0.5〜1 日**
- 合計: **2.5〜4.5 日**（既存の CD / mplay の実装を流用できる前提）

## 9. 最初にやること（mplay 確認後）

1. 現行 VGM のベースラインを 4 曲で記録する。
2. `vgm_render_mixed` を追加し、`-bench` で multi / mixed を比較する。
3. `music.c` を 1 ポートにし、`music_tap` が全チップを返すことを確認する。
4. 内蔵 `fvgm` をモード 7 にし、CD と同じ `fcdviz` の列が出ることを確認する。
5. 外部 VGMPLAY に同じ画面を付ける。
6. 実測して 60Hz / 30Hz、ゲインを決める。
