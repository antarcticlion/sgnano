# PC-9801SX エミュレータ（pc98emu）

- 対象: **PC-9801SX 互換**（386SX / EGC 16色 / YM2608B・YM2203 / 自前 HLE BIOS）
- 状態: **プレビュー版（とりあえず動くだけのもの・α3 パッチ 1 同梱）**（2026-12-13）。
  ホストで FreeDOS(98) 2HD/1.44MB、実機で FreeDOS(98) 2HD、MASL/森ベンチ、PMD 4.8s + FMDSP 0.85b を確認済み。
  **Windows 3.1 はまだまともに動かない**（開発中で、プログラムマネージャまで出ることはあるが使える状態ではない。使えるのは DOS まで）。
  OS・ROM・ディスクイメージは同梱していないため、利用者が用意する必要がある。
- 詳細な経緯・実測値: `docs/notes/devenv.md` の 2026-12-06 の節。
- この文書は「いま何が動いて、何が動かないか」と、**ドキュメント整備のおすすめ**を
  まとめたもの。仕様が変わったら更新する。

---

## 1. 使い方

### ビルド

```sh
ninja -C build pc98emu
```

`build/sgx/pc98emu.sgx` ができる。

### 実機へ置く

```sh
python3 scripts/zm.py put --remote-dir 'A:/pc98emu' build/sgx/pc98emu.sgx
```

### 起動

```text
RBRUN A:/pc98emu/pc98emu.sgx A:/pc98emu/fd98_2hd.img
RBRUN A:/pc98emu/pc98emu.sgx -26k A:/pc98emu/fd98_144.img
```

- 引数: `[-26k|-86] <FD イメージ>`。既定は `-86`（YM2608B）。
- `-26k` は YM2203（PC-9801-26K）モード。
- 終了: `F12` または `RSTOP`。
- 実機の配備例: `A:/pc98emu/` に `pc98emu.sgx`、`fd98_2hd.img`（1.25MB 2HD）、
  `fd98_144.img`（1.44MB）、`fd98_mori.img`（MASL/森ベンチ）、
  `fd98_pmd.img`（PMD/FMDSP）。

---

## 2. 構成

| ファイル | 役割 |
|---|---|
| `pc98.h` / `pc98.c` | マシン全体、メモリマップ、PIC/PIT/PPI/キーボード、A20、BIOS トラップ、IPL、高速実行エンジン |
| `egc.c` | テキスト VRAM、グラフィック 4 プレーン、GRCG、EGC、パレット、GDC ステータス |
| `opna.c` | YM2608B/YM2203 のレジスタ、タイマー、IRQ12、PC-9801-86 PCM FIFO、簡易ミキサ |
| `opna_synth.c` | NP2kai 由来（MIT）の YM2608B/YM2203 合成、Core 0 非同期 |
| `bios98.c` | 96KB の自前 HLE BIOS（IPL、INT 18h/1Bh/1Ch/1Fh） |
| `jis_tbl.c` | JIS X 0208（94×94）→ Unicode BMP の変換表 |
| `pc98emu.c` | SGX フロントエンド（画面、入力、音声ストリーム、ディスク接続） |

- CPU: `apps/lib/cpu/cpu386.c`（386SX、24bit、リアル/プロテクト、2 段ページング、A20）
- RAM: 1.5MB（640KB + 拡張 512KB）
- VRAM: テキスト 16KB、グラフィック 256KB（2 バンク × 4 プレーン × 32KB）
- BIOS: `E8000..FFFFF` の 96KB（実機 ROM は使わない）
- 音源: `opna_synth.c`（NP2kai 由来、MIT ライセンス、`LICENSE.NP2kai`）＋ Tetorica リズム ROM（BSD-3）
- SGX ABI: 5.40（`task_create_core0`、`stream_*`、`vimg`、`file_select`、`fb_acquire_ex` など）

---

## 3. ペリフェラル対応表

| ペリフェラル | 状態 | 実装範囲 |
|---|---|---|
| 386SX CPU | ○ | リアル/プロテクト、2 段ページング、24bit、A20。FPU なし、周期精度なし |
| 8259A PIC ×2 | ○ | ICW/OCW1/OCW3、IRR/ISR 読み出し、非特定/特定 EOI、優先度（PC-98 はスレーブが IRQ7）。ポーリング・特殊マスクはなし |
| 8253 PIT | △ | Ch0〜2。Ch0 のみ IRQ0。読み出しは近似（真のラッチ/リードバックなし） |
| 8255 PPI | △ | `0x31` SW2、`0x33` Port B、`0x35` Port C、`0x37` ビット操作。Port A/モード設定なし |
| 8251 キーボード | △ | `0x41` データ / `0x43` ステータスの読みのみ。コマンド書き込みなし |
| uPD7220 GDC | △ | **ステータス読みのみ**。コマンド/パラメータ/データポートなし |
| EGC | △ | 4 プレーンアクセス、ROP、マスク、FGC/BGC、パターンラッチ。**SFT/LENG は未使用**、読み出し・ブロック転送なし |
| GRCG | ○ | `0x7C` モード / `0x7E` タイル。TDW/RMW/TCR 読み |
| テキスト VRAM | △ | 80×25/20、3bit 色、反転、下線、カーソル。ブリンク・縦線・シークレットなし |
| グラフィック VRAM | ○ | 640×400×16色（4 プレーン、2 バンク）と PEGC 256色（640×480、パックト/プレーン、2 画面）。16bit 色なし |
| マウス | △（スタブ） | `0x7FD9`/`0x7FDD`/`0x7FDF`/`0xBFDB` と IRQ13 タイマーのみ。**移動・ボタン入力なし** |
| YM2608B / YM2203 | ○ | ymfm で FM 6ch/3ch、SSG 3ch、リズム 6ch、ADPCM-A。**ADPCM-B なし** |
| PC-9801-86 PCM | ○ | 32KB FIFO、8 段の周波数、8/16bit、L/R、音量、IRQ12 しきい値 |
| FDD | △ | BIOS INT 1Bh 経由の 1 ドライブのみ。**FDC ハードウェアポートなし** |
| HDD | △（コアのみ） | `pc98_attach_drive` は HD0/HD1 に対応するが、フロントエンド未接続 |
| CD-ROM | × | なし |
| シリアル | × | なし |
| プリンタ | × | INT 1Ah は「プリンタなし」を返すだけ |
| RTC | △ | INT 1Ch AH=0 の HLE のみ。**チップなし**、フロントエンドは時刻コールバック未設定（既定 2026-12-06 17:30） |
| DMA | × | なし。ディスク転送は CPU コピー |
| ジョイスティック/MIDI/ネット | × | なし |
| ビープ | △ | PPI Port C bit3 の状態だけ。音は出ない |

---

## 4. I/O ポート対応表

未実装ポートは **読み = `0xFF`、書き = 無視**。

### PIC / PIT / PPI / キーボード

| ポート | 読み | 書き | 備考 |
|---|---|---|---|
| `0x00`,`0x02` | PIC マスタ IRR/IMR | ICW/OCW1/EOI | ベクタ基底 `0x08` |
| `0x08`,`0x0A` | PIC スレーブ IRR/IMR | 同上 | ベクタ基底 `0x10`、マスタ IRQ7 にカスケード |
| `0x31` | PPI SW2 = `0x63` | — | 80桁/25行/GDC 2.5MHz 固定 |
| `0x33` | PPI Port B = `0x80` | — | 固定 |
| `0x35` | PPI Port C | PPI Port C | bit3 = ビープ状態 |
| `0x37` | — | PPI ビットセット/リセット | Port C |
| `0x41` | キーボード 8251 データ（最終スキャン） | — | 読みで RX レディをクリア |
| `0x43` | キーボード 8251 ステータス | — | `0x85 | RXレディ` |
| `0x71`,`0x73`,`0x75` | PIT Ch0/1/2 データ | PIT リロード | 読みは近似 |
| `0x77` | — | PIT 制御 | Ch0〜2 |

### A20 / GDC / ビデオ / GRCG / EGC

| ポート | 読み | 書き | 備考 |
|---|---|---|---|
| `0xF2` | A20 状態（0=有効, 1=無効） | A20 有効 | — |
| `0xF6` | `0x02`=有効 / `0x03`=無効 | `0x02` 有効 / `0x03` 無効 | — |
| `0x60` | GDC ステータス | — | bit5 は読みごとにトグルする近似 VSYNC |
| `0x64` | — | VSYNC IRQ2 を 1 回武装 | 次の VSYNC で IRQ2 |
| `0x68` | ステータス | モード FF1 | `0x00/0x01` ATR、`0x02/0x03` カラー/モノクロ、`0x04/0x05` 80/40桁、`0x08/0x09` 奇数ラスタ、`0x0E/0x0F` 表示 OFF/ON |
| `0x6A` | — | モード FF2 | `0x00/0x01` アナログ、`0x04/0x05` EGC OFF/ON、`0x20/0x21` PEGC 16/256色、`0x40/0x41` CRT/プラズマ、`0x68/0x69` 2/1 画面（400/480ライン既定）、`0x82〜0x85` GDC クロック |
| `0x7C` | — | GRCG モード | bit7=有効、bit6=RMW、下位=プレーン |
| `0x7E` | — | GRCG タイル | 4 バイトを順に |
| `0xA0` | GDC ステータス | グラフィック表示 ON/OFF | `0x0D`/`0x0C`。**GDC コマンドではない** |
| `0xA1` | — | CG コード上位 | — |
| `0xA2` | — | グラフィック表示 ON/OFF | `0xA0` と同じ |
| `0xA3` | — | CG コード下位 | — |
| `0xA4` | 表示バンク | 表示バンク 0/1 | 2画面モードのみ |
| `0xA5` | — | CG ライン | — |
| `0xA6` | 描画バンク | 描画バンク 0/1 | 2画面モードのみ |
| `0xA8` | — | パレット番号 0〜15 | — |
| `0xA9` | CGROM パターン = `0x00` | — | 簡易 |
| `0xAA` | — | パレット G（4bit / PEGC 256色では 8bit） | — |
| `0xAC` | — | パレット R（4bit / PEGC 256色では 8bit） | — |
| `0xAE` | — | パレット B（4bit） | — |
| `0x4A0`〜`0x4AF` | `0xFF` | EGC レジスタ（16bit、8bit 下位/上位） | Access/FGBG/OPE/FGC/Mask/BGC/SFT/LENG |

### PEGC（PC-9821 の 256色）

| 範囲 / ポート | 読み | 書き | 備考 |
|---|---|---|---|
| `0x6A` | — | `0x20/0x21` PEGC 16/256色、`0x68/0x69` 2/1 画面 | `0x21` で `0xE0000` の I/O と 256色モードが有効 |
| `0xA4` / `0xA6` | — | 表示/描画ページ 0/1 | 2 画面モードのみ |
| `0xA8/0xAA/0xAC/0xAE` | パレット読み返し | 番号/G/R/B（8bit） | PEGC 256色 |
| `0x9A0` | 各種ステータス | 読み出し選択 | `00h`=未使用、`01h`=200ライン色/モノ、`02h`=奇数ラスタ、`03h`=表示（0=ON / 1=OFF、`0x68` の `0x0E/0x0F` に合わせる）、`04h`=アナログ、`05h`=CRT/プラズマ、`06h`=0x44/0x45（PC-9821Ap 系のハイレゾ）、`07h`=EGC、`08h`=F/F プロテクト、`09h`=GDC 5MHz、`0Ah`=256色、`0Dh`=1画面、`1Eh/1Fh`=PC-9821 の不明ステータス |
| `0x9A2` | DPMS | 同左 | DPMS コントロール（保持のみ、PC-9821） |
| `0x9A8` | 走査線 | 0=400 / 1=480 ライン | `0x6A` の 0x68/0x69 でも既定を設定 |
| `0xA8000..0xAFFFF` | VRAM 窓 A | VRAM 窓 A | パックト: `E0004` の 32KB バンク / プレーン: ページ 0 の 16bit ROP アクセス |
| `0xB0000..0xB7FFF` | VRAM 窓 B | VRAM 窓 B | パックト: `E0006` の 32KB バンク / プレーン: ページ 1 |
| `0xE0000..0xE7FFF` | PEGC レジスタ | PEGC レジスタ | `E0004/E0006` バンク、`E0100` パックト/プレーン、`E0102` リニア FB、`E0104` プレーンマスク、`E0108` ROP、`E010C` ピクセルマスク、`E0110` 長さ、`E0112/13` シフト、`E0114/18` 色、`E0120..` パターン |
| `0xF00000..0xF7FFFF` | リニア FB | リニア FB | `E0102=1` で 512KB。2 画面は 256KB×2、1 画面は 640×480 の 300KB + オフスクリーン。`FFF00000..FFF7FFFF` の別名も 24bit マスクで同じ |
| `0x43B` | 16MB 空間制御 | 同左 | bit2=1 で通常メモリ、0 でシステム（PEGC のリニア FB） |

- `E0100` の bit0 は **0 = パックトピクセル、1 = プレーン**。
- パックトピクセルは 1 バイト/ピクセル。リニア FB と 32KB バンク窓で読み書きする。
- プレーンは 16bit = 16 ピクセルとして、`E0104` のプレーンマスク、`E0108` の
  PEGC ROP、`E010C` のピクセルマスク、`E0114/E0118` の色、`E0120..` のパターンで
  パックト VRAM を読み書きする（Windows 3.1 の PEGC ドライバが既定で使うモード）。
- `E0108` の bit15 でパターンの形式を選ぶ。0 = 8 プレーン x 32 ピクセル、
  1 = 1 パレット x 32 ピクセル。`E0120..E013F` の生データから 32 ピクセルの
  パターンを作る。
- **ブロック転送**: `E0110` の長さ（12bit + 1）、`E0112` の読みシフト、
  `E0113` の書きシフト、`E0108` bit8 の CPU データ / VRAM-to-VRAM を実装。
  VRAM-to-VRAM は読みでシフトバッファ（64 ピクセル）を満たし、書きで使う。
- **`E010A`**: `1` のとき `AP and D and C1`（AP=`E0104`、C1=`E0114`）を出力する
  実装。意味の実機確認は未実施。
- **表示 OFF/ON**: `0x68` の `0x0E` でテキスト面を隠し、パレットを黒にして
  全画面を消す。`0x0F` で戻し、テキストとグラフィックを描き直す。VRAM は
  触らないので、消している間にゲストが描いた内容も戻したときにそのまま出る。
  目視用に `PEGCTEST 5`（表示 OFF のままキー待ち）がある。
- **試し**: `scripts/test_pegc.py` が FreeDOS(98) 上で `PEGCTEST.COM` を走らせ、
  パックト 2画面 / プレーン 2画面 / パックト 1画面の画面を PPM で確かめる。
  さらに `PEGCTEST 4` で表示レジスタ 43 項目を読み返し、`PEGCREG.TXT` を
  照らし合わせる（2026-12-08: **62/62**）。`tools/pegctest/` を参照。
- **実機**: RP2350B の sgnano（α4、A: exFAT）で `RBRUN` から FreeDOS(98) を
  起動し、`PEGCTEST 4` の **43/43** を確認（2026-12-08）。`pc98emu_pegreg.sgx`
  は 179,508 B、終了 `code 0`（52.197 秒）。PSRAM の都合で framebuffer は
  2 ページだけだったが、PEGC のページ 0/1 は使えた。表示 OFF の目視用
  `PEGCTEST 5` も実機で 19.605 秒動かして `code 0`（画面の黒化は目視未確認）。
- **対象**: ノーマル PC-9801 / PC-9821。**PC-H98・LT・ハンディ（98NOTE など）は対象外**。
  H98 専用の `0x6A` の `0x62/0x63`、`0x9A4`、`0x9A6`、`0x9A0` の H98 ステータス
  （`0Bh`、`0Eh`〜`1Dh`）は実装せず、読み出すと 0 を返す。
- **`0x9A0` の `03h`**: 資料の `0x9A0` 表は `0x0E`=表示 ON / `0x0F`=表示 OFF と
  書いてあるが、`0x68` 表の `0x0E`=全画面非表示 / `0x0F`=表示可と食い違う。
  ここでは `0x68` 表に合わせ、`0x0E` で OFF、`0x0F` で ON とし、`0x9A0` の
  bit 0 は 0=ON / 1=OFF とした（レジスタの読み返しは実機で確認、画面が
  実際に黒くなることは目視未確認）。
- **参考**: Web Technology の `UNDOCUMENTED 9801/9821 Vol.2` の
  `io_disp.txt`（`0x68`/`0x6A`/`0x9A0`/`0xA4`/`0xA6`）、`io_mem.txt`（`0xF00000` と
  `0x43B`）を参照した。

### マウス / 音源 / BIOS トラップ

| ポート | 読み | 書き | 備考 |
|---|---|---|---|
| `0x7FD9` | `0xE0`（ボタン未押下） | — | マウス入力なし |
| `0x7FDD` | マウス Port C | マウス Port C | bit4=0 で IRQ13 許可 |
| `0x7FDF` | — | マウス Port C ビット操作 | — |
| `0xBFDB` | — | マウス周期 | 0=120 / 1=60 / 2=30 / 3=15 Hz |
| `0x188` | OPNA ステータス | OPNA アドレス下位 | — |
| `0x18A` | OPNA データ / ID | OPNA データ下位 | `addr=0xFF` で OPNA/OPN ID |
| `0x18C` | OPNA ステータス（マスク時 `0xFF`） | OPNA アドレス上位 | — |
| `0x18E` | OPNA データ上位（マスク時 `0xFF`） | OPNA データ上位 | — |
| `0xA460` | 86 ボード ID（`0x40`/`0x00`） | ID/拡張レジスタ制御 | bit0=0 で `0x18C/0x18E` をマスク |
| `0xA466` | PCM FIFO 状態（FULL/EMPTY/LR） | PCM 音量（8 系統） | — |
| `0xA468` | PCM 制御 + IRQ フラグ | PCM 制御 | bit4=0 で IRQ クリア、bit3=FIFO リセット |
| `0xA46A` | DAC 形式 | IRQ しきい値 / DAC 形式 | IRQ 有効時は `(val+1)*128` バイト |
| `0xA46C` | `0x00` | PCM FIFO 書き込み | 32KB FIFO |
| `0xF0` | — | HLE BIOS トラップ | `CS=F800` かつ `EIP=1002..1401` のときだけ |

**注意:** 実機の GDC は `0xA0/0xA2` がコマンド/データですが、このエミュレータでは
**グラフィック表示 ON/OFF** に使っている。GDC を直接プログラムするソフトは動かない。

---

## 5. HLE BIOS の範囲

| 割り込み | 実装 |
|---|---|
| `INT 19h` | IPL。FDD の先頭セクタを 1024B なら `1FC0:0000`、512B なら `1FE0:0000` へロード |
| `INT 18h` | キー入力/先読み/シフト/初期化/センス、CRT モード設定/取得、テキスト ON/OFF、カーソル ON/OFF/位置、テキスト VRAM クリア、グラフィック ON/OFF（AH=00〜04, 0A〜0D, 11〜13, 16, 40, 41） |
| `INT 1Bh` | ディスク初期化/再較正/センス/読み/書き。FD は 1 始まり、HD は 0 始まり。1024B/512B、書き込み禁止対応。HD の AH=84h 幾何情報あり |
| `INT 1Ch` | AH=00h で RTC 6 バイト BCD。フロントエンドは時刻コールバック未設定で、既定値 2026-12-06 17:30 |
| `INT 1Ah` | プリンタ。常に「プリンタなし」（AH=1） |
| `INT 1Fh` | AH=90h の拡張メモリブロック転送（XMS 用）。A20 を一時的に有効化 |
| IRQ EOI | IRQ0/1 は `F800:1900`/`F800:1910` のスタブが `OUT 00h,20h` で EOI。IRQ12 は HLE が ISR をクリア。IRQ2/13 はゲストの EOI に任せる |
| その他 | 全 256 ベクタが `OUT 0xF0, AL; IRET` に飛ぶが、上記以外は実質何もしない |

- `INT 1Bh`/`INT 1Ch`/`INT 1Fh` のゲストメモリは**リニア**で読み書きする
  （ページング中の PTE Dirty が落ちないようにするため。pcemu の Windows 3.1
  修正から取り込んだ）。

**未実装の BIOS:** `INT 1Dh`（CRT）、`INT 1Eh`（FDD）、`INT 17h`（プリンタ）、
PC/AT の `INT 10h/13h/15h/16h`、POST/セットアップ、ビープ、メモリテスト。

---

## 6. メモリマップ

| 範囲 | 内容 |
|---|---|
| `00000..9FFFF` | RAM 640KB |
| `A0000..A3FFF` | テキスト VRAM 16KB（文字 8KB + 属性 8KB） |
| `A8000..BFFFF` | グラフィック B/R/G プレーン（各 32KB） |
| `E0000..E7FFF` | グラフィック I プレーン（32KB） |
| `E8000..FFFFF` | HLE BIOS 96KB |
| `100000..17FFFF` | 拡張 RAM 512KB（フロントエンドは合計 1.5MB） |
| `FE8000..FFFFFF` | リセット時の BIOS エイリアス |

- GVRAM は **2 バンク × 128KB**。`0xA4` 表示バンク、`0xA6` 描画バンク。
- テキストは JIS X 0208（94×94 = 8,836 字）→ Unicode 変換。半角カナあり。
  **JIS X 0212/0213、外字はなし**（不明字は `□`）。
- テキスト属性は 3bit 色・反転・下線のみ。ブリンク、縦線、シークレットはなし。

---

## 7. 記憶装置

- **FDD のみ**。フロントエンドは 1 ドライブ（FD0）を `0x90`（2HD 1024B/sector）
  または `0x30`（1.44MB 512B/sector）で接続。
- 対応形式: **RAW（.img/.hdm）、FDI、NFD R0/R1、D88、DIM**。D88 は読み取り専用。
- サイズ上限 3MB。FreeDOS(98) の 1.25MB 2HD と 1.44MB で起動確認。
- **FDC/HDD のハードウェア I/O ポートは未実装**。ディスクは BIOS `INT 1Bh` 経由のみ。
- コアは HD0/HD1 の読み書き口を持つが、フロントエンドは HDD イメージを接続していない。
- **書き込みはメモリ上だけ**で、イメージファイルへ書き戻しません（終了で消える）。
- CD-ROM、SASI/IDE/SCSI の直接制御はなし。

---

## 8. 入力

- キーボードのみ。PC-98 スキャンコード + ASCII をキューへ。
- ホストからの対応: ASCII 0x01〜0x7F、矢印、F1〜F10。**F12 で終了**。
- **Shift/Ctrl/Alt/カナ/GRPH は未対応**（`kbd_shift` は常に 0）。キーリリースもなし。
- ASCII の多くは汎用スキャンコード `0x1D` になるため、スキャンコードを直接読むソフトには不十分。
- マウスは **移動・ボタン入力なし**。IRQ13 のタイマーとポートのスタブのみ
  （FMDSP のようなタイマー待ちソフトは動く）。
- ジョイスティック、パッド、シリアルマウス、タブレットはなし。

---

## 9. 音源

- **YM2608B（OPNA）/ YM2203（OPN）** を `ymfm` で駆動。
  - OPNA: FM 6ch、SSG 3ch、リズム 6ch（ADPCM-A）、タイマー A/B、IRQ12。
  - OPN: FM 3ch、SSG 3ch。
  - **ADPCM-B は未実装**。
- **PC-9801-86 PCM FIFO**: 32KB、44.1k/33.075k/22.05k/16.538k/11.025k/8.269k/5.513k/4.134k Hz、
  8/16bit、L/R、8 系統音量、IRQ12 しきい値。
- 出力は **32,000Hz ステレオ**。Core 0 の ymfm サブタスクで非同期合成。
- ymfm が使えないときは `opna.c` の簡易 SSG/FM ミキサにフォールバック
  （ADPCM/リズムなし）。
- **ビープ音は出ない**（PPI bit3 の状態だけ）。CD-DA、MIDI、ジョイスティックはなし。

---

## 10. 画面

- テキスト: 80×25 / 80×20、16KB VRAM、カーソル、反転、下線、3bit 色。
- グラフィック: 640×400、4 プレーン（B/R/G/I）、16 色アナログパレット、2 バンク。
- GRCG: TDW / RMW / TCR 読み。
- EGC: 4 プレーンアクセス、ROP、マスク、FGC/BGC、パターンラッチ。
  **SFT/LENG は保存のみで未使用**、EGC レジスタ読み出し・ライン/ブロック転送なし。
- フロントエンドは **sgnano モード 4（640×480 CLUT4）** に 640×400 を描き、
  テキスト面を重ねる。2 ページのハードウェアフリップ。
- **GDC コマンド（スクロール、ズーム、分割、ハードウェアカーソル）は未実装**。
  テキスト/グラフィックはメモリマップドで描く。
- 256 色、640×480 グラフィック、16bit 色はなし。

---

## 11. 検証状況

- `python3 scripts/test_pc98emu.py` → **12 pass, 0 fail**。
- ホスト: FreeDOS(98) 2HD の起動、`ver`、`dir`、JIS 漢字表示、MASL/森ベンチ、
  PMD 4.8s + FMDSP 0.85b。
- 実機 RP2350B: FreeDOS(98)、MASL/森ベンチ、PMD/FMDSP の画面・キー・
  音声ストリーム開始まで確認。表示統計 `underrun=0, recover=0, late_lines=0`。
- ノートでは、実機モニタでの JIS 漢字/EGC の目視と、スピーカーでの実音確認は
  「未確認」扱い。
- 詳細: `docs/notes/devenv.md` の 2026-12-06 の節、`scripts/host_cpu/test_pc98emu.c`、
  `scripts/host_cpu/run_pc98.c`。

---

## 12. 出所・ライセンス

- **NP2kai からの移植・由来のコードを含む**（2026-12-13 に EGC を確かめて書き直し、2026-12-15 に音源合成の範囲を追記した）:
  - `egc.c` の EGC のシフト・ブロック転送（`egcshift`・`egcsftb_*`・`egcsftw_*`・`bytemask_u0/u1/d0/d1`）は、
    NP2kai（<https://github.com/AZO234/NP2kai>、**MIT**、Copyright (c) 2017 AZO。元は Neko Project II、作者 yui 氏）の
    `mem/memegc.c` を移植したもの。関数・表・状態の組の形は元と同じ（書き方だけ直した）。
  - `egc.c` の 16 ビットの読み書き（`egc_write_word`・`pc98_egc_word_rd`）も、同じファイルの `egc_writeword` /
    `egc_readword` の流れを移植したもの。
  - `opna_synth.c` の YM2608B/YM2203 音源合成部（FM 4 オペレータ 6ch/3ch、SSG 3ch、ADPCM-A リズム 6ch、
    音源レジスタの解釈、エンベロープ・音色・ADPCM の計算）も NP2kai 由来。
    - 対象: `fm_op_t`・`fm_ch_t`・`rhy_ch_t`、`k_qsin256`・`k_exp64`・`k_eg_inc`・`k_ssg_vol`・
      `k_adpcm_step`・`k_adpcm_adj`・`k_rhy_start`・`k_rhy_end` の各表、`sin1024`・`atten_gain`・
      `fm_update_steps`・`ssg_update_step`・`synth_reset`・`synth_apply_write`・`fm_step_eg`・`op_eval`・
      `rhy_clock_one`・`synth_render`。
    - NP2kai のコードをそのまま写したものではなく、NP2kai の OPNA/OPN 音源（`sound/fmgen/` と `sound/opna.c`）を
      元に、sgnano 向けに C11・22.05kHz・SRAM 完結へ書き直したもの（関数名・構造は独自）。
    - 残りは sgnano 固有: `synth_reg_ev_t`、`pc98_synth_t` のキュー・非同期制御（`reg_q`・`pcm_q`・
      `target_samp` など）、`synth_mark_activity`・`synth_drain_regq_upto`、`synth_cb_write` から
      `pc98_synth_worker_step` までの SGX/Core 0 用ラッパー。現在の行番号では、おおよそ 21〜755 行が合成部
      （うち `synth_mark_activity`・`synth_drain_regq_upto` はキュー管理）、756〜986 行がラッパー。
  - 許諾の文は `LICENSE.NP2kai`。配る物（ソース・`.sgx` の説明）にこの表示を付ける。NP2kai の中の GPL の部品
    （FPU の `fpemul_dosbox.c`、OPL3 の MAME 由来の部分）は使っていない。
- **ほかは sgnano 用の実装**。pc98emu のほかのファイルに、NP2/NP2kai・DOSBox-X・86Box/PCem・MAME・QEMU-pc98・
  Anex86/T98-Next に特有の識別子は見つかっていない（名前で探した範囲。2026-12-13）。
  - 自前 HLE BIOS（`OUT 0xF0` トラップ、`F800:1000`）は、実機 BIOS ROM を使う
    有名エミュレータとは別方式。
  - `pc98_run_fast`、SGX フロントエンド、Core 0 の OPNA 非同期合成（`opna_synth.c` の後半のラッパー）は
    このプロジェクト固有。
- **外部由来の部品（明記済み）**:
  - `third_party/ymfm/`: Aaron Giles、**BSD-3-Clause**。
  - `src/audio/music/ym2608_rhythm_rom.h`: **Tetorica OPNA rhythm sounds**、
    BSD-3。ヤマハ ROM ではなく合成代替。生成は
    `scripts/embed_ym2608_rhythm.py`。
- **未確認のデータ**:
  - `apps/pc98emu/jis_tbl.c` は JIS X 0208 → Unicode の表だが、**出所・生成
    スクリプト・ライセンスの記載がない**。値は仕様由来だが、公開前には
    「Unicode の `JIS0208.TXT` から生成した」等の記録を付けるか、生成スクリプトを
    作り直すこと。
  - PCM86 の音量・周波数表はハードウェア仕様由来の小さな表。生成元の記録はない。
- **GPL/LGPL は使っていない**（プロジェクトの方針）。`ymfm` / Tetorica ROM は
  BSD-3、NP2kai の EGC・音源合成は MIT で互換。実機 BIOS ROM も同梱していない。
- **注意**: 2026-12-06 時点で `apps/pc98emu/` には別作業の未コミット変更
  （テキスト dirty-row 最適化）がある。出所監査はタグを打ったコミットで行うこと。

---

## 13. ドキュメント整備のおすすめ（すべて）

優先度の高い順。この README は 1 を満たす。

1. **この README**（仕様・対応表・制限・出所）を維持する。
   - 変更したら「状態」「対応表」「制限」を直す。
2. **`PROVENANCE.md` を分ける**（または §12 を独立）。
   - 独自実装であること、参考にしたハードウェア資料、外部部品とライセンス、
     JIS 表の生成元、公開前の類似チェックの結果を書く。
3. **`jis_tbl.c` の生成元を明記**し、`scripts/gen_pc98_jis.py` を置く。
   - Unicode の `JIS0208.TXT` など再配布可能な元から生成する。
   - 生成物の SHA-256 と生成コマンドをヘッダに書く。
4. **`COMPATIBILITY.md`（対応ソフト一覧）**を作る。
   - FreeDOS(98)、MASL/森ベンチ、PMD/FMDSP、その他試したソフトの
     バージョン・イメージ・結果（起動/表示/音/キー）・既知の問題。
5. **`TESTING.md`（試験手順）**を作る。
   - ホスト: `scripts/test_pc98emu.py`、`scripts/host_cpu/run_pc98.c`、
     イメージの入手元と SHA-256。
   - 実機: 配備、`RBRUN`、F12、`RSTAT`、`COUNTS`、`SHOT` の手順。
   - 期待するログ（`underrun=0`、`recover=0` など）。
6. **I/O ポート表を独立した `IO_MAP.md` にする**（表が大きくなったら）。
   - 読み/書き/未実装（`0xFF`/無視）を明記。
   - GDC の `0xA0/0xA2` がコマンドではないことを目立たせる。
7. **`CHANGELOG.md` / バージョン**を付ける。
   - `pc98emu.sgx` のビルド ID、対応 ABI、主な変更（HLE BIOS、JIS、EGC、
     ymfm、PCM86、MASL、PMD/FMDSP）。
8. **`docs/README.md` と `docs/notes/README.md` からリンク**する。
   - 入口から「98 エミュの仕様」に辿れるようにする。
9. **`TODO.txt` に残りを積む**。
   - マウス入力、キーボードのスキャンコード/Shift、FDC/HDD のハードウェア
     ポート、GDC コマンド、EGC の SFT/LENG、ADPCM-B、
     FDD のファイル書き戻し、対応ソフトの追加試験、PEGC のブロック転送/シフト。
10. **公開前の監査チェックリスト**を作る。
    - 実機 BIOS/ROM を同梱していないこと。
    - GPL/LGPL のコード・表・ROM がないこと。
    - `ymfm` / Tetorica の BSD-3 表記。
    - JIS 表の出所。
    - 有名エミュレータとの類似チェック（識別子・コメント・定数表）。
11. **ハードウェア参考資料の一覧**を作る。
    - PC-98 の I/O マップ、BIOS 呼び出し、EGC/GDC、OPNA/PCM86 の資料。
    - 参照したページ・書籍・URL を残す。
12. **メモリ/PSRAM の予算**を書く。
    - RAM 1.5MB、TVRAM 16KB、GVRAM 256KB、FB 2 ページ、音声リング、
      ymfm の作業場。OOM 時の症状と対処。
13. **ABI/依存の一覧**を書く。
    - SGX ABI 5.40（`task_create_core0`、`stream_*`、`vimg`、`file_select`、`fb_acquire_ex` など）。
    - `third_party/ymfm`、Tetorica ROM、`src/storage/vimg_fmt`。
14. **既知の制限と回避策**をユーザー向けに書く。
    - GDC 直接操作、FDC/HDD 直接操作、マウス移動、Shift/Ctrl、256色、
      ADPCM-B、ビープ、FDD 書き込み。
15. **スクリーンショット/ログの置き場**を決める（任意）。
    - `docs/notes/devenv.md` の画像名（`scr_*.png`）を参照する。

---

## 14. 参考

- `docs/notes/devenv.md` の 2026-12-06 の節（実装・実測・実機の記録）
- `docs/notes/storage.md`（`vimg_fmt` の FDD/CD 形式）
- `scripts/test_pc98emu.py`、`scripts/host_cpu/test_pc98emu.c`
- `scripts/host_cpu/run_pc98.c`
- `third_party/ymfm/LICENSE`、`third_party/opna-rhythm/`
- `src/audio/music/ym2608_rhythm_rom.h`、`scripts/embed_ym2608_rhythm.py`
