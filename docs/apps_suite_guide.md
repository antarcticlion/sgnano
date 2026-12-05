# SGNANO 内蔵・同梱アプリ ユーザーガイド（SGCALC / SGNO TRACKER / 音楽・CD・SID）

対象: sgnano α3 ファームウェア（SGCALC R02.004、SGNO TRACKER、`sidplay.sgx`、`smf2vgm.sgx`、`vgmplay.sgx`、`mplay.sgx`、音楽 CD） / 作成日: 2026-12-05

本書は、sgnano に内蔵・同梱されている主要アプリケーション（表計算 **SGCALC**、シーケンサー **SGNO TRACKER**、および **音楽・CD・SID プレイヤー＆変換ツール群**）の操作方法と仕様をまとめたガイドです。日本語ワープロ Fumit と PDF ビュアーは [fumit_pdfview_guide.md](fumit_pdfview_guide.md) を参照してください。

---

## 1. 表計算 SGCALC（R02.004）

SGCALC は画面モード 3（80×30 テキスト＋CLUT8 グラフ描画）で動作する本格的な表計算ソフトです。最大 **8,192 行 × 256 列（A〜IV）**、読込上限 8 MB、ODS / FODS / CSV に対応し、さらに **mruby / MicroPython / SG BASIC の 3 言語マクロ**をシート上から直接実行できます。

### 1.1 起動と対応書式

- **起動方法**: ファイラーで **`F12`**、`.ods` / `.fods` / `.csv` ファイルで `Enter`、または `sgcalc.sgx` を実行。
- **対応書式**:
  - `.ods`（ZIP + ODF XML、数式・列幅・行高・16 色を保持。読込は deflate 対応、書出は無圧縮）
  - `.fods` / `.xml`（フラット ODF）
  - `.csv` / `.tsv` / `.txt`（読込時は区切り自動判定、書出は UTF-8 BOM 付き CRLF）

### 1.2 主要キー操作

| キー | 動作 |
|---|---|
| 矢印 / `Shift+矢印` / `PgUp` / `PgDn` / `Home` / `End` / `Tab` | セル移動・範囲選択・ページ移動（`Ctrl+Home`/`End` で先頭／末尾） |
| `F5` / `Ctrl+G` | セル番地へジャンプ |
| `Enter` / `F2` / `Del` | セル編集開始 / 消去 |
| `Ctrl+C` (`F3`) / `Ctrl+V` (`F4`) / `Ctrl+X` | コピー / 貼り付け / 切り取り |
| `F6` / `F8` / `F7` | 文字色 / 背景色 / 列幅・行高の自動調整 |
| `F9` | シート全体を再計算 |
| `F10` / `Shift+F10` | グラフメニュー（`Line` / `Bar` / `Mixed` / `Pie`） / グラフ範囲指定 |
| `F11` (`Ctrl+S`) / `Shift+F11` | 保存 / 名前を付けて保存 |
| `Ctrl+O` / `Ctrl+N` / `/` (`F12`) | 開く / 新規作成 / メニューバー |
| `Ctrl+Q` / `Alt+F12` | SGCALC 終了（`Esc` はキャンセルのみで終了しない、`Shift+Esc` で強制停止） |

**対応関数（29 種）**:
- 集計: `SUM`, `AVERAGE`, `MIN`, `MAX`, `COUNT`, `COUNTA`, `PRODUCT`
- 数値: `ABS`, `SQRT`, `INT`, `ROUND`, `MOD`, `POWER`, `CEILING`, `FLOOR`
- 論理: `IF`, `AND`, `OR`, `NOT`, `IFERROR`
- 文字列・定数: `LEN`, `LEFT`, `RIGHT`, `MID`, `UPPER`, `LOWER`, `TRIM`, `CONCATENATE`, `PI`
- グラフ埋め込み: セルに `#!graph line A1:C10` のように記述して `F10` を押すと直接グラフを描画できます（最大 8 系列・64 分類）。

### 1.3 3 言語マクロ（`Sheet` オブジェクト、ABI 5.10）

文字列セルの先頭を **`#!ruby`**（`#!mruby`） / **`#!python`**（`#!micropython`） / **`#!basic`**（`#!sgbasic`） にするとマクロ見出しになります。同じ列の下のセルを 1 行ずつ連結し、空セル・次の `#!`・`#!end` で終端します（上限 32 KB・512 行、`=` で始まる行は先頭に `'` を付けます）。開いただけでは自動実行されず、メニュー **`Macro > Run current` / `Run selection` / `Run all`** から実行します（実行中は `Esc` で中断、`Last error` で直近エラーを確認）。

| 操作 | mruby | MicroPython | SG BASIC |
|---|---|---|---|
| セルを読む | `Sheet["A1"]` / `Sheet.cell("A1")` | `Sheet["A1"]` / `Sheet.cell("A1")` | `Sheet.Cell("A1")` |
| セルへ書く（`=` は数式） | `Sheet["A1"] = v` / `Sheet.set("A1", v)` | `Sheet["A1"] = v` / `Sheet.set("A1", v)` | `Sheet.Set "A1", v` |
| 数式を書く / 生入力取得 | `Sheet.set_formula` / `Sheet.formula` | `Sheet.set_formula` / `Sheet.formula` | `Sheet.SetFormula` / `Sheet.Formula` |
| 消去 / 空判定 | `Sheet.clear("A1")` / `.nil?` | `Sheet.clear("A1")` / `is None` | `Sheet.Clear` / `Sheet.IsEmpty` |
| 使用範囲 | `Sheet.bounds` (`[r0,c0,r1,c1]`) | `Sheet.bounds()` (tuple) | `Sheet.FirstRow`..`LastCol` |
| 番地名変換 / 再計算 | `Sheet.ref(r, c)` / `Sheet.recalc` | `Sheet.ref(r, c)` / `Sheet.recalc()` | `Sheet.Ref(r, c)` / `Sheet.Recalc` |

---

## 2. シーケンサー SGNO TRACKER（ファーム内蔵）

SGNO TRACKER は PT8211 ウェーブテーブル音源向けの **4 チャンネル** トラッカーです。

- **起動方法**: ファイラーで **`Shift+F11`**、または `.sgt` / `.smf` / `.mid` のコンテキストメニューから起動。
- **仕様**: 4 チャンネル、64 行/パターン、最大 64 パターン、最大 128 オーダー、BPM 32〜255（既定 120）、Speed 1〜31（既定 6）、Undo 40 段。独自バイナリ `.SGT`（最大約 82 KB）および標準 MIDI `.MID` / `.SMF`（最大 1 MB）の双方向読込・書出に対応。
- **プリセット音色（9 種、0〜8 番）**: `SINE PAD`, `TRIANGLE`, `SAW LEAD`, `SQUARE`, `PULSE 25`, `ORGAN`, `BASS`, `BELL`, `NOISE`（ドラム用）。

### 主要キー操作とエフェクト

| 機能 | キー操作 |
|---|---|
| 再生・停止 | `F5` 現在オーダーから曲再生、`F6` パターン再生、`F7`/`Ctrl+C` 停止、`Space` 再生/停止、`F11` 再生追従 |
| 画面・ファイル | `F1` ヘルプ（2 頁）、`F2` 曲設定、`F3` 音色一覧（`Space` 試聴・`Enter` 選択）、`F4` 別名保存、`Ctrl+S` 保存、`Ctrl+O` 開く、`Ctrl+N` 新規、`F12` 終了 |
| 編集・入力 | `F8` 編集モード切替、`F9`/`F10` オクターブ上下、ピアノ鍵盤（下段 `Z..M`・上段 `Q..U`）、`1` ノートオフ、`0`/`Del` 消去、`Ctrl+Z` Undo |
| オーダー操作 | `[` / `]` 前後移動、`{` / `}` 挿入・削除、`-` / `+` パターン番号変更 |
| エフェクト（16 進） | `Axy` 音量スライド、`Cxx` ノートカット、`Dxx` 音量設定 (`00..7F`)、`Fxx` Speed (`<20`) / BPM (`>=20`)、`Hxy` アルペジオ、`Pxx`/`Qxx` ピッチスライド上下 |

---

## 3. 音楽・CD・SID プレイヤー＆変換ツール群

### 3.1 ファイラーから再生できる音楽形式と操作

| 形式 | 再生方法・実体 | 主なキー操作 |
|---|---|---|
| **VGM / VGZ** | ファイラー内蔵 `fvgm`（`Enter`） / `S:/bin/vgmplay.sgx` | `Space` 一時停止、`+`/`-` 音量、`m` `Music.cfg` 再読込、`Esc`/`q` 終了。`Ctrl+Alt+F8` で 96 kHz/24 bit WAV 書出（`vgmplay.sgx -wav` も可） |
| **MP3 / OGG / WAV** | `S:/bin/mplay.sgx`（`FileTypes.cfg` 連携） | `Space` 一時停止、`←`/`→` シーク、`F1` 凡例、`Esc` 終了（引数 `-loop` 対応） |
| **SMF / MID / SGT** | ファイラー内蔵 `fsmf`（最大 1 MB） | `Space` 一時停止、`q`/`Esc` 終了 |
| **音楽 CD** | CD ドライブのトラックを `Enter`（モード 7 スペクトログラム、44.1 kHz・256 点 Hann FFT・L/R 各 128×128） | `Enter`/`Space`/`Esc`/`q` 停止、`r` 周波数レンジ切替（`1/1` 22 kHz → `1/2` 11 kHz → `1/4` 5.5 kHz）、`F1` 凡例表示 |

### 3.2 C64 SID プレイヤー（`S:/bin/sidplay.sgx`）

Commodore 64 の `.sid` ファイルを実機エミュレーション再生し、WAV / MP3 へ書き出せます（HVSC の `Songlengths.md5` があれば MD5 で曲長を自動参照、無ければ既定 180 秒＋フェード 3 秒）。

- **再生中のキー操作**: `Space` 一時停止、`←`/`→`（`<`/`>`）前後のサブソング、`1`/`2`/`3` ボイス 1〜3 ミュート、`+`/`-` 音量（0〜200%）、`m` チップ切替（6581 ↔ 8580）、`Esc`/`q` 終了。
- **WAV / MP3 書出（`S:` への出力不可）**: コンテキストメニューまたはシェルから実行します。`-wav` は既定 **96 kHz / 24 bit**（`-a` で全曲連番）、`-mp3` は一時 WAV 生成後に `S:/bin/wav2mp3.sgx` をサブタスク起動して既定 **320 kbps** の MP3 を出力します。

```
# sidplay command-line examples
sidplay.sgx song.sid
sidplay.sgx -wav -a --rate 96000 --bits 24 song.sid
sidplay.sgx -mp3 -s 1 --bitrate 320 song.sid A:/out.mp3
```

### 3.3 MIDI → VGM 変換（`S:/bin/smf2vgm.sgx`）

標準 MIDI（`.mid` / `.smf`）を SoundFont（`.sf2`）を使って PCM 音源チップ向け VGM / VGZ へ変換します。ファイラーのコンテキストメニューからも実行できます。

```
# smf2vgm command-line examples
smf2vgm.sgx song.mid                      # outputs song.vgz (default c352)
smf2vgm.sgx song.mid out.vgz --chip segapcm --compact --loop
```

- **チップ選択 (`--chip`)**: `c352`（既定）, `c140`, `segapcm`, `auto`（14 声以下で `segapcm`）, `ym2151`。
- **SoundFont (`--sf2`)**: 最大 4 個指定可能。省略時は各ドライブの `SoundFonts/` から `MuseScore_General_Full.sf2` 優先で自動探索します。既定オプションは `S:/SystemSettings/smf2vgm.cfg` に記述でき、変換中は `Esc` で中断できます。
