# sgnano

**sgnano**（エスジーナノ）は、RP2350B のチップ 1 つで作る、昔ながらの操作感を持つパーソナルコンピュータです。
アナログ RGB の画面、PT8211 の 4 声ウェーブテーブル音源「Zack」、USB キーボード・マウス・ストレージを備え、
電源を入れるとファイラーが立ち上がり、その場で mruby・MicroPython・SG BASIC のプログラムを書いて走らせられます。

> いまは **α版** です。最新は **α4 正式版 `alpha4-2026.12`**（pre-release）です。
> ファームウェアのバイナリ（UF2）に加え、**ファームウェアのソースコード（MIT）も公開しています**（組み方は [`docs/BUILDING.md`](docs/BUILDING.md)）。
> SGX の ABI は **5.x を凍結**しています（追加のみ、現在は **5.51**）。文書も順次更新します。

![起動バナー](images/boot_banner.jpg)

*起動バナー。星は [`sgnano_remote`](https://github.com/antarcticlion/sgnano_remote) のアイコンです。*

## sgcore（ヘッドレス構成）

**sgcore** は、sgnano から画面・音・MIDI を省き、2 コア完全 SMP（[`M33BEATOS`](https://github.com/antarcticlion/M33BEATOS) SMP）とシリアルコンソールに特化したヘッドレス版ファームウェアです。市販の RP2350A / RP2350B / RP2354 ボード単体でそのまま動き、シリアル端末上のシェル（`sgsh`）・ZMODEM ファイル転送・3 言語（mruby / MicroPython / SG BASIC）・外部実行ファイル（SGX ABI 5.51）・書庫 6 形式・USB ストレージ（FAT/exFAT/NTFS）・空き GPIO / PIO0〜2・[`mculink`](https://github.com/antarcticlion/mculink)・`Startup.cfg` 自動起動を利用できます。

- **4 種類の UF2 を配布**: 3 言語入りの通常版（ファーム枠 2.5 MB、RP2350A / RP2350B）と、SGX 専用の言語無し軽量版（ファーム枠 1.0 MB・実測 564 KB、RP2350A / RP2350B。**内蔵 2 MB フラッシュの RP2354 でも `S:` 1.0 MB を確保可能**）。
- **PSRAM なし（SRAM 単体）にも対応**: PSRAM の CS ピンはファームを分けず `sgcore.cfg`（`psram` コマンド）で指定します。PSRAM 非搭載ボードでもそのまま起動し、通常版（空き 278 KB 連続）・言語無し版（空き 297 KB 連続）ともに実用的に動作します。
- 詳しくは [`docs/sgcore_manual.md`](docs/sgcore_manual.md)（[PDF 版](docs/sgcore_manual.pdf)）を参照してください。

![sgcore の動作例（RP2350A ボード単体＋デバッグプローブ）](images/sgcore_board.jpg)

*`sgcore` の実機動作例。PSRAM 非搭載の市販 RP2350A ボード単体とデバッグプローブ（UART / SWD）だけの最小構成で、2 コア SMP シェル・3 言語・SGX が動作します。*

## sgnano_remote（PC 側管理・シリアルコンソールアプリ）

[**`sgnano_remote`**](https://github.com/antarcticlion/sgnano_remote) は、`sgnano` および `sgcore` を PC（Windows 10/11 x64・Linux）から UART 経由で操作するための Qt6 デスクトップアプリです。

- **2 タブ統合 UI**: 2 画面のリモートファイラー（内蔵 ZMODEM・4 MB 超ファイルの自動分割/結合・`S:` 検査修復）と、**VT220 基準 + EmbFont16 実機互換アトリビュート描画のシリアルコンソール**を 1 ウィンドウ内でタブ切り替えできます。
- ポートの自動ハンドオフ機能により、ファイラーでのファイル転送とシリアルコンソールでのシェル操作をポート競合なくシームレスに行き来できます。

## ダウンロードと書き込み

**最新は α4 正式版 [alpha4-2026.12](https://github.com/antarcticlion/sgnano/releases/tag/alpha4-2026.12)（pre-release）です。**
α3 の最初の版は [alpha3-2026.12](https://github.com/antarcticlion/sgnano/releases/tag/alpha3-2026.12)、パッチ 2 は [alpha3-2026.12.2](https://github.com/antarcticlion/sgnano/releases/tag/alpha3-2026.12.2) です。配布物は [Releases](https://github.com/antarcticlion/sgnano/releases) にあります。

| 何を入れるか | ファイル |
|---|---|
| **α4 本流 `sgnano` ファームだけ**（S: とフォントは残る） | [ファーム UF2](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgnano-alpha4-2026.12-firmware.uf2) |
| **ヘッドレス `sgcore` 通常版**（3 言語あり・2.5 MB 枠） | [RP2350A UF2](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgcore-alpha4-2026.12-rp2350a.uf2)・[RP2350B UF2](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgcore-alpha4-2026.12-rp2350b.uf2) |
| **ヘッドレス `sgcore` 言語無し軽量版**（SGX 専用・1.0 MB 枠・RP2354 対応） | [RP2350A UF2](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgcore-alpha4-2026.12-nolang-rp2350a.uf2)・[RP2350B UF2](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgcore-alpha4-2026.12-nolang-rp2350b.uf2) |
| **外部ツール・TUI**（`sgcc`・`sgas`・`make`・`iconv`・`bat`・`btop`・`cursesdemo`、外部ドライブの `bin/` 用） | [bin zip](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgnano-alpha4-2026.12-bin.zip) |
| **文書・SDK（zip）**（ABI 5.51、`sgcore_manual.pdf`・詳細解説を含む） | [文書](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgnano-alpha4-2026.12-docs.zip)・[SDK](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/sgnano-alpha4-2026.12-sdk.zip) |
| **ハッシュ・マニフェスト** | [SHA256SUMS](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/SHA256SUMS)・[manifest.json](https://github.com/antarcticlion/sgnano/releases/download/alpha4-2026.12/manifest.json) |
| **初回 `sgnano` 導入用（α3 一式＋S: 更新）**（S: 初期化あり） | [全体 UF2（α3）](https://github.com/antarcticlion/sgnano/releases/download/alpha3-2026.12/sgnano-alpha3-2026.12-full.uf2) → [S: 更新（12.1）](https://github.com/antarcticlion/sgnano/releases/download/alpha3-2026.12.1/sgnano-alpha3-2026.12.1-s-update.zip) → [S: 更新（12.2）](https://github.com/antarcticlion/sgnano/releases/download/alpha3-2026.12.2/sgnano-alpha3-2026.12.2-s-update.zip) → 上の α4 ファーム UF2 |
| **テストアプリ一式・見本・IME 辞書** | [testapp zip](https://github.com/antarcticlion/sgnano/releases/download/alpha3-2026.12.2/sgnano-alpha3-2026.12.2-testapp.zip)・[見本（α3）](https://github.com/antarcticlion/sgnano/releases/download/alpha3-2026.12/sgnano-alpha3-2026.12-samples.zip)・[IME 辞書](https://github.com/antarcticlion/sgnano/releases/download/alpha1-2026.11/sgnano-alpha1-2026.11-ime-dict.zip) |

1. **本流 `sgnano` を初回導入するとき**は、BOOTSEL を押しながら USB を PC につなぎ、出てきた `RPI-RP2` に **α3 の全体 UF2** をコピーします（**S: は初期化されます**。設定やファイルは先に USB メモリへ控えてください）。続いて外部ドライブから `alpha3-2026.12.1` → `alpha3-2026.12.2` の S: 更新（`install.rb`）を順に適用し、最後に **α4 のファーム UF2** を書き込みます。
2. **本流 `sgnano` を α3 パッチ 2 から α4 へ更新するとき**は、**α4 のファーム UF2** を書き込むだけで完了します（S: の設定・ファイル・フォント ROM はそのまま残ります）。外部ツール（`sgcc`・`sgas`・`make`・`iconv`・`bat`・`btop`・`cursesdemo`）は **bin zip** を外部ドライブのルート（`A:/bin/` 等）へ展開してください。
3. **ヘッドレス `sgcore` を書き込むとき**は、ボードのチップと用途に合わせて **4 種の `sgcore` UF2**（RP2350A / RP2350B の通常版 2.5 MB 枠または言語無し軽量版 1.0 MB 枠）のいずれかを `RPI-RP2` へコピーします。初回起動時に残余フラッシュ全体が自動で `S:`（FAT12）にフォーマットされます。PSRAM 搭載ボードではシリアルシェルで `psram gp0`（WeAct 等）または `psram gp47`（Waveshare 等）を実行して `reboot` してください（詳しくは [`docs/sgcore_manual.md`](docs/sgcore_manual.md)）。
4. 本流 `sgnano` で日本語の漢字変換を使うには **IME の辞書**が要ります。USB ドライブのルートに `SgnanoIME/` ごと置いてください（S: の 4MB には入りません）。
5. Fumit のレイアウト・PDF と TrueType の見本には **IPA のフォント**が要ります（配布物には入っていません）。USB メモリに置き、ファイラーのコンテキストメニュー「フォントをインストール」で入れてください。
6. フォント ROM は α1〜α4 で同じ（EmbFont16 v2.0）です。v1 の ROM では文字が出ません。

SHA-256 は各 Release の `SHA256SUMS` にあります。

### 外部から取ってくるファイル

配布物には入れていない（ライセンスや大きさのため）ファイルです。使う機能に合わせて、各自で入手して USB メモリに置いてください。

| ファイル | 使うもの | 入手先 |
|---|---|---|
| **IPA フォント**（`ipag.ttf`・`ipam.ttf`） | Fumit のコード部分、TrueType の見本（`Fonts.cfg` の `ipa_gothic` / `ipa_mincho`） | [IPA フォントのダウンロード](https://moji.or.jp/ipafont/ipafontdownload/)（文字情報技術促進協議会） |
| **IPAmj明朝**（`ipamjm.ttf`） | Fumit の本文・PDF 書き出し（`ipa_mj`） | [IPAmj明朝フォント](https://moji.or.jp/mojikiban/font/)（文字情報技術促進協議会） |
| **追加文字行政事務標準明朝**（`acgjm.ttf`、任意） | Fumit の文字一覧で GJ の字を描く予備フォント（`fallback=`） | [デジタル庁「地方公共団体情報システムにおける文字の標準化」](https://www.digital.go.jp/policies/local_governments/character-specification) |
| **Noto Sans JP など**（任意） | TrueType / OpenType の見本を別のフォントで試すとき | [Google Fonts](https://fonts.google.com/noto/specimen/Noto+Sans+JP) |
| **MuseScore_General.sf2** | MIDI → VGM の変換 `smf2vgm`（各ドライブの `SoundFonts/`） | [MuseScore のサウンドフォント](https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/)（MIT） |
| **HVSC の `Songlengths.md5`**（任意） | SID プレイヤーの曲の長さ | [High Voltage SID Collection](https://www.hvsc.c64.org/) |
| **Freedoom の WAD** | Doom（別リポジトリ [`sgnano_doomgeneric`](https://github.com/antarcticlion/sgnano_doomgeneric)） | [Freedoom](https://freedoom.github.io/) |

フォントはファイラーのコンテキストメニュー「フォントをインストール」で入れます（詳しくは [`docs/fonts_gfx_image_guide.md`](docs/fonts_gfx_image_guide.md)）。


## このリポジトリにあるもの

| フォルダ | 中身 |
|---|---|
| `src/`・`sgcore/`・`boards/`・`ld/`・`patches/`・`third_party/`・`tools/` | 本流 `sgnano` およびヘッドレス `sgcore` ファームウェアのソースコードとビルド一式（組み方は [`docs/BUILDING.md`](docs/BUILDING.md)） |
| `docs/` | `sgcore` マニュアル、`sgnano` システム詳細解説、3 言語のコーディングガイド、SGX の ABI（5.51）、`Machine` の対応表、CPU 別ガイド・`sgcc`/`sgas` マニュアル、実装仕様書（`docs/design/`）、ビルド手順、開発の記録（`docs/notes/`） |
| `samples/` | mruby・MicroPython・SG BASIC の見本（3 言語で同じものがそろったテスト用アプリ、ベンチマーク、デモ） |
| `sdk/sgx/` | C で外部実行ファイル（`.sgx`）を組むための SDK（SGX ABI 5.51。5.x は後方互換の追加のみ） |
| `apps/` | SGX の見本（`hello`）と CPU の計測 `cpubench`（α2 から。alpha2-2026.11.2 から 1 コア + 2 コア）。Doom と wav2mp3 のソースは別のリポジトリ（`sgnano_doomgeneric`・`sgnano_wav2mp3`） |
| `hardware/` | C ボードのガーバーと KiCad のプロジェクト（回路図・基板、α2 から） |
| `resources/bench/` | cpubench の負荷の曲（VGZ・MP3、CC BY-SA 4.0） |
| `LICENSES/` | ファームウェアと SGX に入っている外部の部品のライセンス文 |

## ハードウェア

- **CPU**: WeAct Studio RP2350B Core Board（Cortex-M33 x 2、302.4MHz で動かす）
- **メモリ**: SRAM 520KB、PSRAM 8MB、フラッシュ 16MB
- **画面**: R・G・B 各 5 ビットの R-2R ラダー DAC。15kHz / 24kHz / 31kHz の 12 通りのタイミング
- **音**: PT8211 x 4（1 チップに 1 声）。オペアンプで混ぜ、カットオフ 150kHz の LPF を通してラインアウトへ
- **入出力**: USB ホスト（フルスピード）、DIN MIDI、GPIO 8 本（PIO2 をユーザーに開放）、ADC

基板（C ボード、100 x 100mm）のガーバーと組み立てガイドは `hardware/c_board/` にあります。手はんだを前提にした高密度の実装です。

- [組み立てガイド（Markdown）](hardware/c_board/ASSEMBLY.md) / [PDF（26 ページ）](hardware/c_board/ASSEMBLY.pdf)
- [部品表（BOM）](hardware/c_board/C_BOARD_BOM.csv) / [配置（1 部品ごと）](hardware/c_board/C_BOARD_PLACEMENT.csv)

![C ボード](images/c_board.jpg)

*C ボード（100 x 100mm）。RP2350B の Core Board、PT8211 x 4、DIN MIDI、VGA の DAC、GPIO のヘッダ。*

## ソフトウェア

電源を入れると起動バナーのあとファイラーが立ち上がります。そこから 3 つの言語（mruby・MicroPython・SG BASIC）のプログラム、シェル、
C で組んだ外部実行ファイル（SGX）、PDF ビュアーやワープロなどのアプリを走らせます。全部の機能は下の「機能一覧」にあります。

## 画面の写真

実機の画面です（640x480。将棋・jumps・時計・CD は写真）。ほかにも `images/` にあります。

| | |
|---|---|
| ![ファイラー](images/filer.jpg)<br>**ファイラー**。PC-98 の FD に倣った 2 列の一覧。 | ![表示の言語](images/languages.jpg)<br>**表示の言語は 62**。欧州 34 言語を含みます。 |
| ![画面モード 3](images/mode3.jpg)<br>**画面モード 3**。テキスト + ローレゾ + CLUT8 の FB。 | ![画面モード 7](images/mode7.jpg)<br>**画面モード 7**。320x200x256 のプラズマとテキスト 25 行。 |
| ![jumps](images/jumps.jpg)<br>**jumps**（SGX の見本）。横スクロールのゲーム。 | ![フォント](images/fontdemo.jpg)<br>**フォントは 57,404 字**。色・線・回転・倍角を 1 画面で。 |
| ![将棋](images/shogi.jpg)<br>**将棋**（mruby の見本）。 | ![SGCALC](images/sgcalc.jpg)<br>**SGCALC**。mruby / MicroPython / SG BASIC のマクロ。 |
| ![CD のスペクトログラム](images/cd.jpg)<br>**CD のスペクトログラム**。44.1kHz ステレオ、128x128 を 2 面。 | ![時計](images/clock.jpg)<br>**時計**（F11）。NTP で合わせた日本時間。 |
| ![シェル](images/shell.jpg)<br>**シェル sgsh**。csh のサブセット、組み込みコマンド 70 個。 | ![About](images/about.jpg)<br>**About**（F1 のあと → を 5 回）。ビルド ID・ABI・フォント・言語数。 |

## α4（alpha4-2026.12）で変わったこと

本流 `sgnano`・`sgcore` RP2350B + PSRAM + USB MSC・`sgcore` RP2350A（PSRAM なし）の **3 台実機体制** で検証した正式版です。詳細は [α4 のリリースノート](https://github.com/antarcticlion/sgnano/releases/tag/alpha4-2026.12) を参照してください。

- **ヘッドレス・フル SMP 構成 `sgcore` の正式投入（4 種 UF2）**: 通常版（3 言語・2.5 MB 枠、RP2350A/B）＋言語無し軽量版（SGX 専用・1.0 MB 枠、RP2350A/B・RP2354 対応）。PSRAM CS は `sgcore.cfg` で統合設定でき、PSRAM なし（SRAM 単体）環境でも実機動作します
- **SGX ABI 5.48〜5.51**: C 標準関数・ヒープのファーム統合、複数 PIO 選択、MCU 間リンク層 **`MCULink`**（3 言語＋SGX 結合）を追加
- **mruby プレリュード事前コンパイル**: `rbfile_prelude` / `rbsocket_prelude` を `mrbc -B` で事前コンパイルし、起動高速化とヒープ消費削減を実現（SRAM 単体 RP2350A でも `.rb` ソース実行＋`File.write`/`File.read` が動作）
- **開発ツール・TUI 強化**: `sgcc` の最適化オプション（`-O0`/`-O1`/`-Os`）、`iconv.sgx` / SDK 移植、`sgcore` 上での全 5 CPU（M33/x86/6502/Z80/68000）コンパイル＋`S:/bin/comrun.sgx` 実行確認、`btop` 両コア負荷グラフ・端末サイズ追従、`less`/`bat`/`cursesdemo` 改善
- **新規・更新ドキュメント**: [`docs/sgcore_manual.md`](docs/sgcore_manual.md)（[PDF](docs/sgcore_manual.pdf)）、[`docs/sgnano_architecture_guide.md`](docs/sgnano_architecture_guide.md)（[PDF](docs/sgnano_architecture_guide.pdf)）、[`docs/sgx_abi.md`](docs/sgx_abi.md)（ABI 5.51）

## α3（alpha3-2026.12）で変わったこと

α2（パッチ 3 まで）から約 245 のコミットです。RC1 のあとに全機能の試し（壊れた入力・境界・異常系の「意地悪テスト」を含む）を回し、見つかった不具合を直して本番としてまとめました。α3 からファームウェアのソースコードも公開しています（[`docs/BUILDING.md`](docs/BUILDING.md)）。詳しくは Release のリリースノートを見てください。

- **PDF ビュアー**（`S:/bin/pdfview.sgx`）: 暗号つき・埋め込みの TrueType / CFF / CID のフォント・画像・図形。718 頁の本を 0.39 秒で開きます。ファイラーで `.pdf` を Enter
- **日本語ワープロ Fumit**（`S:/bin/fumit.sgx`）: Scrivener に倣う scene と binder、ルビ、**縦書き**、PDF の書き出し（選べるベクタの文字）
- **TrueType / OpenType のフォント**: 外部のファイルから、IVS（異体字）・アンチエイリアス・縁取り・影・テクスチャ・回転。行政事務標準文字（GJ）
- **画像**: WebP・BMP の読み、**EXIF**（向きの自動補正・GPS）、PNG / JPEG / GIF / TIFF / WebP / BMP の**書き出し**、回転・反転・切り抜き・拡大縮小
- **画面**: ローレゾ面の **BG 4 面**、**SNES の Mode 7 風のアフィン面**（画面モード 8・9）、**オブジェクトの回転・拡大縮小**、モード 6 の 31kHz 256x224。起動バナーもモード 8 に
- **USB**: TinyUSB を上流のマスターへ。深いハブの先のパッド、USB-LAN の DHCP、CD・FDD・MO・MIDI
- 2 回のコードの監査で見つけた不具合の直し、コーディングルールの一括適用、cppcheck の警告 0
- **SGX ABI は 5.20 → 5.36**。どれも表の末尾に足しただけで、**5.20 以前のプログラムはそのまま動きます**
- 配布物は**全体の UF2**（ファーム + S: + フォント ROM）・ファームだけ・S: とフォントの 3 つです

## α3 パッチ 2（alpha3-2026.12.2）で増えたこと

α3 パッチ 1 以降の変更をまとめたパッチです。**ファームウェアの UF2 と S: の更新**を配ります（全体 UF2 とフォント ROM は α3 のまま）。

- **CPU エミュレーション実行環境 `comrun`**: x86（MS-DOS `.COM`）・6502/65C02（CP/M-65）・Z80（CP/M-80）・68000（フラット・Human68k `.X`・CP/M-68K `.68K`・OS-9/68K）をシェルから実行。`cpuguess` で CPU を判別
- **自前 C99 コンパイラ `sgcc`**: Cortex-M33 `.sgx` に加え x86 / 6502 / Z80 / 68000 向けの出力に対応（C99 標準ヘッダ 24 本の全関数・マクロ、構造体・共用体の値渡し、c-testsuite 220/220、ELF オブジェクトリンク `-c`/`-T`/`-Map`/`-d`、`-T` リンカースクリプト）。**アセンブラ `sgas`** も x86 / 6502 / Z80 / 68000 に対応
- **ファイラー実行**: `.COM`・`.X`・`.68K`・`.OS9` を comrun で実行し、終了後は実行時間を残してキー待ち。`.CSH` は `sgsh` のスクリプトとして実行。テキストのまま終わる外部 `.SGX` も端末と実行時間を残します（68K フラット `.BIN` はシェルの `comrun` で実行）
- **シェルと道具**: 54 本の POSIX シェルユーティリティ、`awk`・`sed`・`diff`・`df`・`find`・`grep`・`less`・`man`、`make`、`btop`・`bat`・`vdiff`・`cursesdemo`、ファイラーの逆アセンブラ（M33 / x86 / 6502 / Z80 / 68000）
- **testapp は A: で使う**: testapp は S: に格納せず、別アーカイブ（上の testapp zip）を A: などの外部ドライブのルートへ展開して `A:/testapp/` で使います
- **`sgcc`・`sgas`・`make` は外部ストレージの `bin/` へ**: 別アーカイブ（上の bin zip）を A: などの外部ドライブのルートへ展開して `A:/bin/` に置きます（`comrun` は S:/bin に含みます）。`sgsh` の既定 PATH は `S:/bin;S:/sbin;A:/bin` なので、シェルやファイラーから `sgcc`・`sgas`・`make` と名前だけで実行できます
- **文書**: CPU 別プログラミングガイド 4 本＋共通ガイド（[共通](docs/comrun_guide.md)・[x86](docs/comrun_x86_guide.md)・[6502](docs/comrun_6502_guide.md)・[Z80](docs/comrun_z80_guide.md)・[68000](docs/comrun_68000_guide.md)）、[`sgcc` マニュアル](docs/sgcc_manual.md)・[`sgas` マニュアル](docs/sgas_manual.md)（Markdown と PDF）、マニュアルページ（英語・日本語 102 ページ、`S:/man`）
- **SGX ABI 5.47**（5.43〜5.47 の追加）。古い `5.x` のプログラムはそのまま動きます
- 詳細は [α3 パッチ 2 のリリースノート](https://github.com/antarcticlion/sgnano/releases/tag/alpha3-2026.12.2) と [`docs/KNOWN_LIMITATIONS.md`](docs/KNOWN_LIMITATIONS.md) 第 12 章へ

## 機能一覧（α4）

RP2350B の 1 チップ（Cortex-M33 x 2、SRAM 520KB）に、PSRAM 8MB とフラッシュ 16MB を足しただけの機械に入っているものです。
ファームウェアだけで、OS・画面・音・USB・ファイルシステム・ネットワーク・3 つの言語・シェル・アプリまでを持ちます。

### 土台

| 項目 | 中身 |
|---|---|
| CPU | Cortex-M33 x 2 を **302.4 MHz** で。倍精度は RP2350 の DCP |
| 2 つのコアの分担 | **Core 0** = 画面のライン割り込みと描画・音の DMA（ベアメタル）。**Core 1** = 自作の RTOS **M33BEATOS**（32 段の優先度、ミューテックス・セマフォ・待ち行列、POSIX に倣うシグナル、タスクごとの浮動小数点と DCP の保存、スタックあふれの検出） |
| Core 0 のサブタスク | 描画の合間の空き時間で、プログラムが Core 0 にも計算のタスクを起こせる（最大 4 本） |
| メモリ | SRAM は 1 つのアリーナで開く・閉じる（テキスト面・ローレゾ面・音の受け場）。**常駐していたコードも使うときだけ SRAM に載せる**（パッド・マウス・光学ドライブ・ISO9660・音のドライバー）。PSRAM はキャッシュの窓とアリーナ、断片化を詰めるコンパクション |
| システムのドライブ **S:** | 内蔵フラッシュの 4MB を FAT12 に。設定・プログラム・見本・言語の書庫。消せないシステムのフォルダ、デフラグ（Win95 風の画面つき）、エラー検査と修復 |
| 時計 | NTP（LAN）で合わせ、15 分ごとに S: へ残す（電池の RTC が無いので）。フラッシュを消さずに書き足す |
| 丈夫さ | ウォッチドッグ。止まったとき・panic・HardFault・RTOS の誤りの記録を次の起動で出す。USB の出来事の記録 |

### 画面

| 項目 | 中身 |
|---|---|
| 出力 | R・G・B 各 5 ビットの R-2R ラダー DAC。**31kHz / 24kHz / 15kHz の 12 通りのタイミング**（640x480・640x400・320x240・320x200・256x224・256x192） |
| 画面モード 0〜9 | 0 表示なし / 1 テキスト / 2 テキスト + RGB555 の FB / 3 テキスト + ローレゾ + CLUT8 の FB / 4 テキスト + ローレゾ + CLUT4 の FB / 5 テキスト + ローレゾ / 6 ローレゾだけ（320 幅・256 幅のネイティブ、31kHz の 256x224 も）/ 7 テキスト + 320x200x256 のビットマップ / **8・9 ローレゾ + SNES の Mode 7 風のアフィン面** |
| テキスト面 | 80x30（24kHz は 80x25）、**Unicode 57,404 字**（EmbFont16）、PC-98 の 16 色。**32 ビットの属性**: 色反転・ブリンク・アンダー / 取り消し / アッパー / 左 / 右の線・ボールド・回転 0/90/180/270・縦倍角・横倍角 |
| フレームバッファ | 640x480 を 4 ページ（PSRAM）。RGB555・CLUT8・CLUT4。表示と書き込みのページを別々に選べる。要らないときは PSRAM へ返す |
| ローレゾ面 | 320x240、**BG 4 面** + **オブジェクト 128 個**（優先度 5 段、**中央を軸に回転・拡大縮小**）、16 ビットのマップ、パレット 16 本、ラスタオペレーションリスト（ラインごとの背景色・パレット・スクロール） |
| Mode 7 風のアフィン面 | BG0〜3 のどれか 1 面を、走査線ごとの 2x2 の行列で回転・拡大・遠近にする。ラップ・透明・塗りつぶしの外側 |
| 合成 | FB → ローレゾ → テキスト → マウスカーソルの順に、2 つのコアがラインのペアを取り合って描く。合成の熱い所は M33 のアセンブラ |
| 画面の写し | Alt+PrintScreen で、合成した画面（FB・ローレゾ・テキスト・カーソル）をそのまま PNG に |

### 描画（GDI に倣う）

- 線・3 次ベジェ・弧・長方形・角丸・楕円・多角形（穴あき）・扇形・弓形。ペン（幅・破線・端・つなぎ目）・ブラシ（ハッチ）・ROP・切り抜き
- **パス**: 2 次・3 次ベジェ、変換行列、nonzero / even-odd、アンチエイリアス
- BitBlt・StretchBlt・DIB。描く先は FB・ビットマップ・PSRAM の画像
- **TrueType / OpenType**（外部のファイルから。IPA 約 6MB・Noto CJK 約 20MB も字ごとに読む。TTC の書体の選択、**IVS**（異体字）、アンチエイリアス、
  **不透明度・縁取り・影・テクスチャ・回転**）、フォント ROM と 8x8 の字、TextOut・ExtTextOut・DrawText
- **画像**: 読み PNG・JPEG・GIF・TIFF・**WebP**・**BMP**（EXIF の向きを自動で直す）、**書き出し** PNG・JPEG・GIF・TIFF・WebP（可逆も）・BMP、
  **EXIF**（撮影の情報と GPS）、**変形**（回転・反転・切り抜き・拡大縮小）

### 音

| 項目 | 中身 |
|---|---|
| 音源「Zack」 | PT8211 x 4（1 チップに 1 声）。32 サンプルのウェーブテーブル・8 ビットの PCM・乱数のノイズ、SID の形のエンベロープ |
| シーケンサー | SMF 0・1 と SGT（自前のトラッカーの形式）。BGM 1 本 + 効果音 2 本。GM の音色をウェーブテーブルに、ドラムはノイズで |
| 音楽の再生 | **MP3・OGG・WAV**（96kHz / 24 ビットまで）、**VGM / VGZ**: YM2151・YM2203・YM2608・YM2610 / B・YM2612（2 台）・YM3526・YM3812・YMF262・AY-3-8910・YM2149・SN76489・NES APU・MSM5205・OKIM6258・OKIM6295・SegaPCM・C140・C352・K051649・K054539・HuC6280・FDS・RF5C68 / RF5C164 |
| 音のドライバー | FM 音源・MP3 の復号・PCM の音源を、**曲が使うものだけ空いた SRAM に載せる**動的モジュール（足りなければフラッシュの版で鳴らす） |
| 書き出し | VGM / VGZ → **96kHz / 24 ビットの WAV**、WAV / VGM → MP3（`wav2mp3`）、MIDI + サウンドフォント → VGM（`smf2vgm`）、C64 の SID → WAV / MP3 |
| 音楽 CD | 44.1kHz で鳴らしながら、L / R の **スペクトログラム**（256 点 FFT）を流す |
| 入力 | ADC の 96kHz の連続取り込み、内蔵の温度センサ |
| MIDI | **DIN MIDI**（31250 baud）と **USB MIDI ホスト** |

### USB・ストレージ・ネットワーク

| 項目 | 中身 |
|---|---|
| USB ホスト | フルスピード、**ハブ 3 段・4 台まで**。キーボード（NKRO、21 通りの配列）・マウス・**ペンタブレット**（ワコム）・**ゲームパッド**（Switch Pro 互換・DS3・F310）・USB メモリ・HDD・**FDD**・**LS-120**・**MO**（2048 バイトのセクタ）・**光学ドライブ**（データ CD・音楽 CD）・SD カードリーダー・**LAN アダプタ**（RTL8153・ASIX AX88179）・**USB MIDI** |
| ファイルシステム | **FAT12 / 16 / 32・exFAT・NTFS**（読み書き。フォルダの作成・名前の変更・属性と日時）・**ISO9660**（読み）。MBR / GPT の区画ごとにドライブ文字。**ドライブ文字の固定**（VID:PID とシリアルで） |
| 圧縮と書庫 | **gzip・zlib・bzip2・xz・lzma・7z・zip・tar**（作る・中を見る・展開する。PC の 7-Zip の既定の形も） |
| ネットワーク | lwIP の **DHCP・DNS・NTP・TCP**、**TLS 1.2**（Mbed TLS、証明書の確かめ）。mruby の `TCPSocket` / `SSLSocket`、MicroPython の `socket`、SGX から |
| PC とのやりとり | **ZMODEM**（UART）、UART の**遠隔コマンド**（ファイル・実行・画面の写し・状態。PC の道具 [`sgnano_remote`](https://github.com/antarcticlion/sgnano_remote)） |

### ファイラー

- PC-98 の **FD** に倣った 2 列の一覧と、**FD の並びのファンクションキー**（修飾キーごとに 8 通り）
- コピー・移動（**フォルダごと再帰的に**、行き先は木から選ぶ、プログレスバー）・削除・名前の変更・属性・新規作成・分割と結合（4MB ずつ）
- ビュアー: **テキスト**（UTF-8 / Shift_JIS の自動判別、less 風）・**16 進**・PNG / JPEG などの**画像**・**PDF**・書庫の中身
- **テキストエディタ**（MIFES 風、1MB まで、**C / Ruby / Python / BASIC の色分け**）
- **コンテキストメニュー**（メニューキー。拡張子ごとに設定できる）、拡張子と起動するプログラムの対応表
- 内蔵のプレイヤー（SMF / SGT・VGM / VGZ・音楽 CD）、**時計**（NTP、アナログ時計）、USB の端点の一覧、モニタの EDID、ライセンスとクレジット
- **表示の言語 62**（欧州 34 言語を含む）、IME（日本語・English・한국어）、キーボードの配列 21 通り

### 日本語

- **IME**: ローマ字 → かな → **連文節のカナ漢字変換**（打ちながら文節に区切る・文節の伸び縮み・予測・学習・2 文節をつないだ語の学習・ユーザー辞書）、
  候補は打った場所のすぐ下の窓。ファイラー・エディタ・シェル・REPL・アプリ（SGX）から同じ IME を使える
- **フォント ROM** に 57,404 字。**行政事務標準文字（GJ）**の 9,420 字を TrueType の IPAmj明朝で（確定 716 字の一覧のアプリつき）
- 半角ひらがな（私用領域）

### 言語とシェル

| 項目 | 中身 |
|---|---|
| **mruby 4.0.0** | 正規表現（Onigmo）・`Set`・`Method`・`ObjectSpace`・`eval`・`binding`・`Data`・`JSON`・`Enumerator::Lazy`・`Bigint`・`Rational`・`Complex`・`require`。CRuby に近い `File` / `Dir` / `IO`、`Time`、REPL、`.mrb` へのコンパイル |
| **MicroPython 1.29.0** | 倍精度（DCP）、`json` `io` `os` `hashlib` `binascii` `heapq` `cmath` `random` `framebuf` `socket` `fft`、`open()`・`import`、REPL |
| **SG BASIC** | Microsoft BASIC に倣う。字句は flex・構文は bison、`.sgb` へのコンパイル |
| `Machine`（3 言語で同じ） | 画面モード・FB とビットマップの描画・ローレゾ（BG・オブジェクト・Mode 7・ラスタ）・テキストの属性と位置・キー・マウス・パッド・タブレット・音とシーケンサーと音楽・ファイル・画像・フォント・書庫・**GPIO**・**PIO**（本流は PIO2、`sgcore` は PIO0〜2 をユーザー開放）・**MCULink**・ADC・MIDI・時刻 |
| **シェル sgsh** | **csh のサブセット**（変数・環境変数・`if` / `while` / `foreach` / `switch` / `goto`・別名・履歴・補完・`*?[]`）。**VT220 の上位互換の端末**、組み込みのコマンド 70 個（圧縮と書庫を含む）、リダイレクトとパイプ（**言語のプログラムを並列のパイプに**）、**OS/2 風のジョブ制御**（`start`・`detach`・`fg`・`bg`・`suspend`・`ends`・Ctrl-Z。同じ言語のプログラムを何本も同時に） |

### 外部実行ファイル（SGX）

- C（C++ も）で組んだ `.sgx` を PSRAM（`sgcore` の SRAM 単体モードでは SRAM）に読み込み、RTOS のタスクとして走らせる。**再配置できる**ので何本でも同時に（最大 8 本・24 タスク）
- ファームの機能を関数の表で使う（**SGX ABI 5.51**。5.x は追加だけで、古いプログラムもそのまま動く）: 画面・描画・ローレゾ・テキスト・入力・音・音楽・
  ファイル・好きな位置から読む口・ブロックストア・タスクと同期・**Core 0 のタスク**・ほかのプログラムの spawn・ソケットと TLS・FFT・圧縮・IME・フォント・画像・C 標準関数とヒープ共有・`iconv`・GPIO / 複数 PIO / MCULink / ADC / MIDI
- オーバーレイ、FB のページを作業場に借りる口、倍精度は DCP。**SDK は `sdk/sgx/`**（MIT）

### アプリ

| アプリ | 中身 |
|---|---|
| **PDF ビュアー** | 暗号（RC4・AES-128）・埋め込みの TrueType / CFF / CID のフォント・画像・図形。718 頁の本を 0.39 秒で開き、頁は要るときに読む |
| **Fumit**（日本語ワープロ） | Scrivener に倣う。scene と binder、Markdown の簡易レイアウト、太字・斜体・コード・**ルビ**、**縦書き**（縦中横）、文字一覧、**PDF の書き出し**（選べるベクタの文字・フォントのサブセット） |
| **SGCALC**（表計算） | 数式・書式・グラフ。**mruby / MicroPython / SG BASIC のマクロ** |
| **SGNO TRACKER** | 4 トラックのトラッカー。SMF の読み込み |
| **開発ツール・エミュレータ** | 自前 C99 コンパイラ `sgcc`（M33 / x86 / 6502 / Z80 / 68000、`-O0`/`-O1`/`-Os`）・アセンブラ `sgas`・`make`・`iconv`・5 CPU 実行環境 `comrun`（`cpuguess`） |
| **TUI・道具** | `btop`（両コア負荷グラフ）・`bat`・`vdiff`・`less`・`man`・`defrag`・`enfrag`（S:）・`mem`・`ps`・`more`・`cpubench`（Dhrystone・Linpack を画面と音の負荷の下で、1 コア / 2 コア） |
| プレイヤーと変換 | `mplay`（MP3 / OGG / WAV）・`vgmplay`・`sidplay`（C64 の SID）・`smf2vgm`・`wav2mp3` |
| 見本 | 画面モード 0〜9 のテスト用アプリを **4 つの言語（Ruby・Python・BASIC・C）でそろえたもの**、jumps（横スクロールのゲーム）、将棋、TrueType のデモ、オブジェクトの回転のデモ、BG 4 面のデモ |
| 別のリポジトリ | **Doom**（`DOOM.SGX`、Freedoom、BGM は OPL2）・**POV-Ray 3.7** |

## sgnano magazine

α版を外の読者向けに紹介する読み物です。

- [第 1 号　ワンチップに「パソコン」を取り戻せ](docs/magazine/01_alpha_review.md)（2026-11-14、[誌面の PDF](docs/magazine/01_alpha_review.pdf)）
- [第 2 号　α版、出荷前夜](docs/magazine/02_alpha1_preview.md)（2026-11-17、[誌面の PDF](docs/magazine/02_alpha1_preview.pdf)）
- [第 3 号　α2、使ってみた](docs/magazine/03_alpha2_review.md)（2026-11-21、[誌面の PDF](docs/magazine/03_alpha2_review.pdf)）

## CPU の計測（cpubench、alpha2-2026.11.2）

参考値として、α2 パッチ 2（`alpha2-2026.11.2`）での実測値を載せています。


[`apps/cpubench`](apps/cpubench/) で、画面モードと音楽の負荷の下で Dhrystone 2.1 と Linpack（n = 100）を測った結果です
（clk_sys 302.4 MHz、1 つ 5 秒、データとスタックは SRAM。2026-11-28、alpha2-2026.11.2）。かっこの中は α2（2026-11-21）の値です。

**1 コア（Core 1）**

| 画面 | 音楽 | DMIPS | 単精度 MFLOPS | 倍精度 MFLOPS | 曲の負荷 |
|---|---|---:|---:|---:|---:|
| モード 0（表示なし） | なし | 419.8（410.9） | 60.50（59.61） | 7.23（7.13） | 0% |
| モード 0 | MP3 | **350.9**（263.3） | **50.41**（39.24） | n/a（4.60） | **12%**（31%） |
| モード 0 | VGM（YM2151 + C352） | 147.9（155.0） | 24.27（24.94） | **2.73**（n/a） | 60%（57%） |
| モード 2（テキスト + RGB555 の FB） | なし | 116.2（116.8） | 16.86（16.95） | 2.00（2.02） | 0% |
| モード 2 | MP3 | **72.6**（2.2） | **10.60**（0.49） | n/a（0.00） | **21%**（111%） |
| モード 5（テキスト + ローレゾ） | なし | 416.1（410.6） | 59.97（59.56） | 7.18（7.15） | 0% |
| モード 6（ローレゾだけ） | MP3 | **347.4**（264.3） | n/a（39.41） | n/a | **12%**（31%） |
| モード 7（テキスト + 320x200 のビットマップ） | なし | **417.9**（358.1） | **60.32**（52.12） | n/a（6.55） | 0% |

**2 コア（Core 1 + Core 0 のサブタスク）**

| 画面 | 音楽 | DMIPS | 単精度 MFLOPS |
|---|---|---:|---:|
| モード 0 | なし | 669.4 | 105.61 |
| モード 6 | なし | 517.1 | 78.49 |
| モード 7 | なし | 611.1 | n/a |

- MP3 の復号が SRAM に載るモジュールになり、MP3 を鳴らしながらの計算が大きく伸びました（FB を出すモード 2 で 2.2 → 72.6 DMIPS）。
- 画面の乱れ（fifo_stall）は、全部の組み合わせで 0 でした（α2 では FB のモードで 2〜38）。
- n/a は、SRAM に必要な連続した空きが無くて測れなかった組み合わせです。MP3 の復号が SRAM を使うぶん、MP3 を鳴らしながらの倍精度は測れなくなりました。
  2 コアの倍精度は 163KB の連続した SRAM が要るので測れません。
- FB を出すモードでは、画面の取得がメモリの帯域を使うぶん遅くなります。

**サウンドフォント（SF2）は入っていません。** ファームの SMF 再生は内蔵の音源（4 声のウェーブテーブル）で鳴るので要りません。
`smf2vgm.sgx`（MIDI → VGM / VGZ）を使うときだけ、[MuseScore_General.sf2](https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/MuseScore_General.sf2)（約 83MB、MIT）を落として、
USB メモリの `<ドライブ>:/SoundFonts/` に置いてください（S: の 4MB には入りません）。`.sf3` は読みません。
変換した VGM / VGZ を配るときは、MuseScore General の著作権表示と MIT の許諾文を添えてください。

## 文書

入口は [`docs/README.md`](docs/README.md) です。

- **詳細設計**: ファームウェアのソースから Doxygen で作った HTML です（`doxygen Doxyfile.public` で作り直せます）。
- **開発の記録**: [`docs/notes/`](docs/notes/) に、分野ごとの調査・実測・判断の経緯があります（個人の情報にかかわる所は除いています）。
- **内部の文書について**: ソースのコメントやノートには、内部の仕様（`SPEC_*.md`）・計画（`PLAN_*.md`）・申し送り（`HANDOFF_*.md`）・
  開発の手引き（`CLAUDE.md`）を指す箇所があります。これらは公開していない内部の文書です。コメントは開発の経緯の記録として、そのまま残しています。

## 関連プロジェクト

### このプロジェクトのリポジトリ

| リポジトリ | 中身 | ライセンス |
|---|---|---|
| [`antarcticlion/sgnano`](https://github.com/antarcticlion/sgnano) | このリポジトリ。本流 `sgnano` および `sgcore` のソースコード・バイナリ（UF2）・文書・見本・SGX の SDK・基板データ | ファームウェアソース・SDK と見本は MIT、バイナリは無償配布、文書は CC BY-SA 4.0、基板は CERN-OHL-P-2.0 |
| [`antarcticlion/EmbFont16`](https://github.com/antarcticlion/EmbFont16) | フォント ROM の形式・ビルダー（v2.0、57,404 字） | MIT（字形は GNU Unifont などのライセンス） |
| [`antarcticlion/sgnano_remote`](https://github.com/antarcticlion/sgnano_remote) | PC からファイルを管理・シリアル操作する道具（v0.2.0。**デバッグプローブ等の UART が必須**。2 画面ファイラー＋ZMODEM＋VT220/EmbFont16 シリアルコンソールタブ。`sgnano` / `sgcore` 両対応。起動バナーの星はこのアイコン） | MIT |
| [`antarcticlion/M33BEATOS`](https://github.com/antarcticlion/M33BEATOS) | RP2350（Cortex-M33）専用のリアルタイム OS（1 コア / 2 コア SMP、tickless、遅延 FP/DCP 保存、QMI 関所。`sgcore` の SMP カーネルとして採用） | MIT |
| [`antarcticlion/mculink`](https://github.com/antarcticlion/mculink) | MCU 同士を片方向 SPI×2 / PIO でつなぐ非同期全二重リンク層 C11 ライブラリ（X1〜X16・DVP8。`sgnano` / `sgcore` の ABI 5.51 `MCULink` で採用） | MIT |
| [`antarcticlion/sgnano_doomgeneric`](https://github.com/antarcticlion/sgnano_doomgeneric) | Doom（`DOOM.SGX`。doomgeneric と Freedoom） | GPL-2.0 |
| [`antarcticlion/sgnano_wav2mp3`](https://github.com/antarcticlion/sgnano_wav2mp3) | VGM / VGZ を WAV / MP3 に書き出す `wav2mp3.sgx`（LAME） | LGPL-2.0-or-later |
| [`antarcticlion/sgnano_povray`](https://github.com/antarcticlion/sgnano_povray) | POV-Ray 3.7 の `povray.sgx`（ファームにリンクしない独立した SGX） | AGPL-3.0-or-later |

### 使っている外部のソフトウェア

| 部品 | 使い道 | ライセンス | 上流 |
|---|---|---|---|
| mruby 4.0.0 | Ruby | MIT | <https://github.com/mruby/mruby> |
| MicroPython 1.29.0 | Python | MIT | <https://github.com/micropython/micropython> |
| doomgeneric | Doom の本体 | GPL-2.0 | <https://github.com/ozkl/doomgeneric> |
| LAME 3.100 | MP3 の符号化（`wav2mp3`） | LGPL-2.0-or-later | <https://lame.sourceforge.io/> |
| Raspberry Pi Pico SDK 2.2.0 | 土台の SDK | BSD-3-Clause | <https://github.com/raspberrypi/pico-sdk> |
| TinyUSB | USB ホスト | MIT | <https://github.com/hathach/tinyusb> |
| lwIP 2.2 | TCP/IP | BSD-3-Clause | <https://savannah.nongnu.org/projects/lwip/> |
| Mbed TLS 3.6.2 | TLS 1.2・SHA | Apache-2.0 | <https://github.com/Mbed-TLS/mbedtls> |
| ymfm | VGM の FM 音源 | BSD-3-Clause | <https://github.com/aaronsgiles/ymfm> |
| libvgm | VGM の PCM 音源 | BSD-3-Clause | <https://github.com/ValleyBell/libvgm> |
| minimp3 | MP3 の解読 | CC0-1.0 | <https://github.com/lieff/minimp3> |
| stb_vorbis / stb_image / stb_image_write / stb_truetype | OGG の解読、PNG / JPEG / GIF / BMP の解読と書き出し、TrueType | MIT / Public Domain | <https://github.com/nothings/stb> |
| libwebp 1.5.0 | WebP の読みと書き出し | BSD-3-Clause（と特許の許諾） | <https://github.com/webmproject/libwebp> |
| MJ文字情報一覧表・登記統一文字縮退マップ（IPA / 文字情報技術促進協議会）、行政事務標準文字の文字図形一覧表（デジタル庁）から作った GJ 基底字の照合データ | Fumit の文字一覧・`gjlist`（S: のプログラム） | CC BY-SA 2.1 JP | <https://moji.or.jp/mojikiban/> |
| miniz | gzip（VGZ）の展開 | MIT | <https://github.com/richgel999/miniz> |
| libbzip2 1.0.8 | bzip2 | BSD 系 | <https://sourceware.org/bzip2/> |
| LZMA SDK 26.06 | LZMA・xz・7z | Public Domain | <https://7-zip.org/sdk.html> |
| Onigmo 6.2.0 | Ruby の正規表現 | BSD-2-Clause | <https://github.com/k-takata/Onigmo> |
| GNU Unifont | フォントの字形 | SIL OFL 1.1 | <https://unifoundry.com/unifont/> |
| Unicode のデータ（Unihan） | IME の倉頡の表 | Unicode License V3 | <https://www.unicode.org/license.txt> |

全部の一覧とライセンス文は [`LICENSES/README.md`](LICENSES/README.md) にあります。

## 免責事項

sgnano（ファームウェア・SDK・見本・文書・基板のデータを含む）は**「現状のまま」**提供します。
明示か黙示かを問わず、商品性・特定の目的への適合性・権利を侵害していないことを含め、いかなる保証もしません。
sgnano を使ったこと、または使えなかったことによって生じたいかなる損害（データの消失、機器の故障、
ほかの機器・媒体への損害を含む）についても、作者は責任を負いません。

- α版です。ファイルの書き込みを伴う操作の前には、大切なデータのバックアップを取ってください。
- 基板の製作・改造・電源の扱いは、ご自身の責任で行ってください。
- 不具合の報告は歓迎しますが、対応や修正を約束するものではありません。

## ライセンス

詳しくは [`LICENSE`](LICENSE) を見てください。本体のファイラーで表示しているライセンスとクレジットと同じ内容も、そこに載せています。

- ファームウェアは**フリーソフトウェア**（無償で使える。バイナリの配布）として公開しており、α3 からファームウェアのソースコード（MIT License）も公開しています（組み方は [`docs/BUILDING.md`](docs/BUILDING.md)）。
- ファームウェアに入っている外部の部品のライセンス文は `LICENSES/` にあります。一覧は [`LICENSES/README.md`](LICENSES/README.md)。
- Doom（GPL-2.0）と wav2mp3（LGPL-2.0-or-later、LAME）のソースとビルドの手順は、別のリポジトリ [`sgnano_doomgeneric`](https://github.com/antarcticlion/sgnano_doomgeneric) と [`sgnano_wav2mp3`](https://github.com/antarcticlion/sgnano_wav2mp3) にあります。
- `samples/` の見本のプログラムは **MIT** です（`samples/LICENSE`。`neon_c/` も MIT）。`samples/sound/WTF4CH.mid` は **CC0** です（`samples/sound/LICENSE`）。
- `sdk/sgx/` は **MIT**、`apps/hello` は **CC0**、`docs/` は **CC BY-SA 4.0**、`hardware/`（ガーバー）は **CERN-OHL-P-2.0** です（それぞれのフォルダの `LICENSE`）。

---

Copyright (c) 2026 antarcticlion（南極獅子）。詳しくは [`LICENSE`](LICENSE) を見てください。
