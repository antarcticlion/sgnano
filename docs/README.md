# sgnano ドキュメントの入口

このディレクトリは、ファームウェアの**現在の状態**・**仕様**・**調査の記録**を分けて置いています。
「いまどうなっているか」を探すときは `../CLAUDE.md`、理由や実測値を探すときは `notes/` を読んでください。

## 一覧

| 文書 | 中身 | いつ更新するか |
|---|---|---|
| [`../AGENTS.md`](../AGENTS.md) | エージェントの作法（記録の残し方・コミット・必ず守る決まり・実機の操作） | 作法が変わったとき |
| [`../CLAUDE.md`](../CLAUDE.md) | 現在の状態・決まりごと・ビルド/書き込み/試験の手順・積み残し | 状態や方針が変わったとき。結論だけを書く |
| [`notes/`](notes/) | 分野ごとの調査記録（日付つきの追記） | 現象・実測・対処を記録するとき |
| [`data/`](data/) | GJ（追加文字行政事務標準文字）の基底字の照合データと出所（2026-12-03） | 照合データを更新したとき |
| [`DEVELOPMENT.md`](DEVELOPMENT.md) | 現在の状態・設計の決まり・用語（公開用） | 開発ガイドを更新したとき |
| [`../firmware_codingrule.md`](../firmware_codingrule.md) | ファームウェア（C）のコーディングルール（2026-11-30 制定、α3。適用は一括適用から。自動チェックは `scripts/check_style.py`） | 規約を変えたとき |
| [`multitask_architecture.md`](multitask_architecture.md) | RTOS（M33BEATOS）・Core 0 サブタスク・メモリ管理・3 言語複数インスタンス・シェルジョブ制御・ファイラー起動との違いの総合解説 | アーキテクチャ・RTOS・ジョブ制御・メモリ管理を変えたとき |
| [`sgnano_architecture_guide.md`](sgnano_architecture_guide.md)（PDF も） | sgnano 詳細解説（ハードウェア・デュアルコア・映像・音源・ストレージ・IME・SGX/3言語・ネットワーク・sgcore のシステム全容） | 全体アーキテクチャや主要仕様が変わったとき |
| [`sgcore_manual.md`](sgcore_manual.md)（PDF も） | ヘッドレス構成 `sgcore` ユーザーマニュアル（RP2350A/B 2 種・`sgcore.cfg` による PSRAM CS 切替・`Startup.cfg` 自動起動・メモリ構成・シリアルコンソール・`sgsh`・3 言語 SMP・USB MSC・GPIO/PIO0〜2/MCULINK） | `sgcore` の仕様・コマンド・設定が変わったとき |
| [`job_control.md`](job_control.md)（PDF も） | ジョブ管理の詳細: シェルのジョブ表・状態遷移・2 段の停止・RTOS のシグナル・ジョブ制御コマンドの全仕様・関連する SGX ABI | ジョブ制御・シグナル・SGX のプログラム管理を変えたとき |
| [`fumit_pdfview_guide.md`](fumit_pdfview_guide.md)（PDF も） | 日本語ワープロ Fumit ＆ PDF ビュアー（`pdfview`）ユーザーガイド（操作キー・書式・縦書き・縦中横・PDF 書き出し・対応 PDF 機能と制限） | Fumit や `pdfview` の仕様を変えたとき |
| [`../apps/pc98emu/README.md`](../apps/pc98emu/README.md) | PC-9801SX エミュレータ（`pc98emu`）の仕様・ペリフェラル/I-O ポート対応・出所・制限・ドキュメント整備案 | 98 エミュの対応範囲や仕様を変えたとき |
| [`fonts_gfx_image_guide.md`](fonts_gfx_image_guide.md)（PDF も） | TrueType フォント導入（`Fonts.cfg` / `.ivs`）・文字装飾/回転（ABI 5.24〜5.29）・PDF サブセット（5.33）・画像 6 形式/EXIF/変形（5.36）ガイド | フォント・文字装飾・画像 API を変えたとき |
| [`lowres_extended_guide.md`](lowres_extended_guide.md)（PDF も） | ローレゾ拡張（BG 4 面・Mode 7 アフィン・OBJ 回転/拡縮・31kHz 256×224）開発ガイド（SGX＋3 言語） | ローレゾ画面仕様を変えたとき |
| [`sgx_ime_guide.md`](sgx_ime_guide.md)（PDF も） | SGX アプリ向け IME 組み込みガイド（ABI 5.9 / 5.30 / 5.35、文節ハイライト・小窓/大窓の自前描画パターン） | SGX の IME API を変えたとき |
| [`getting_started_filer_guide.md`](getting_started_filer_guide.md)（PDF も） | はじめての SGNANO ＆ ファイラー操作ガイド（UF2 導入・ドライブ文字・キー一覧・書庫/分割/ZMODEM・設定ファイル・トラブルシュート） | ファイラー操作や導入手順を変えたとき |
| [`apps_suite_guide.md`](apps_suite_guide.md)（PDF も） | 内蔵・同梱アプリ ユーザーガイド（SGCALC＋3 言語マクロ・SGNO TRACKER・音楽/CD・`sidplay`・`smf2vgm`） | 内蔵・同梱アプリの仕様を変えたとき |
| [`sgx_app_dev_guide.md`](sgx_app_dev_guide.md)（PDF も） | SGX（C / C++）アプリ開発入門ガイド（`sdk/sgx` 構成・ビルド・メモリ配置・協調停止・`run_context`・Core 0 サブタスク） | SGX SDK やビルド手順を変えたとき |
| [`comrun_guide.md`](comrun_guide.md)（PDF も） | CPU エミュレーション実行環境 comrun の共通プログラミングガイド（実行形式・起動・入出力・グラフィックブリッジ・共通ベンチマーク・制限） | comrun やエミュレーション環境の仕様を変えたとき |
| [`comrun_x86_guide.md`](comrun_x86_guide.md)・[`comrun_6502_guide.md`](comrun_6502_guide.md)・[`comrun_z80_guide.md`](comrun_z80_guide.md)・[`comrun_68000_guide.md`](comrun_68000_guide.md)（PDF も） | CPU 別プログラミングガイド（x86 MS-DOS .COM・6502/65C02 CP/M-65・Z80 CP/M-80・68000 の 4 形式） | 各 CPU 向け sgcc/sgas や comrun の仕様を変えたとき |
| [`sgcc_manual.md`](sgcc_manual.md)（PDF も） | 自前 C99 コンパイラ sgcc のマニュアル（全ターゲット・オプション・C99 機能・標準ヘッダ・ランタイム・リンカースクリプト・制限） | sgcc の仕様や対応 CPU を変えたとき |
| [`sgas_manual.md`](sgas_manual.md)（PDF も） | 自前アセンブラ sgas のマニュアル（m33-sgx / x86 / 6502 / Z80 / 68000、DCP マクロ、命令・ディレクティブ・制限） | sgas の仕様や対応 CPU を変えたとき |
| [`hardware_io_guide.md`](hardware_io_guide.md)（PDF も） | ハードウェア制御ガイド（C ボードの GPIO・PIO2・ADC・内蔵温度・DIN/USB MIDI。F ボードとバックパック I2C は TBD） | GPIO / PIO2 / ADC / MIDI 仕様を変えたとき |
| [`lesson_mruby_45min.md`](lesson_mruby_45min.md)（PDF も） | 小学生向け mruby 45 分授業教材「ほしキャッチゲーム」（Scratch 経験者向け・先生向け進行ガイド付き） | 教材を更新したとき |
| [`design/`](design/) | 実装の仕様書（公開用、2026-12-19）: [RTOS](design/rtos.md)・[メモリ](design/memory.md)・[映像](design/video.md)・[プリミティブ描画](design/gfx.md)・[サウンド](design/sound.md)・[Ruby](design/ruby.md)・[Ruby のファイル操作](design/ruby_file.md)・[Ruby の Machine](design/ruby_machine.md)・[シェル](design/shell.md)。`mainpage.md` は Doxygen の表紙 | その部分の作りを変えたとき |
| [`machine_api.md`](machine_api.md) | mruby / MicroPython / SG BASIC の `Machine` 対応表 | API を足したとき |
| [`sgx_abi.md`](sgx_abi.md) | SGX（外部実行ファイル）の ABI | ABI を変えたとき |
| [`remote_commands.md`](remote_commands.md)（PDF も） | UART の遠隔コマンド（人・AI エージェント・試験の道具が実機を操作するための参照） | 遠隔コマンドを足した・変えたとき（`src/filer/sgremote_work.c`） |
| [`TEST_PLAN_2026-10-31.md`](TEST_PLAN_2026-10-31.md) | 実機試験の計画 | 試験を足したとき |
| [`release/`](release/) | リリースエンジニアリングの方針・計画・成果物・チェックリスト・ライセンス | リリース準備を進めたとき |
| `../SPEC_*.md` | m33beatos・sound・mruby・rubyfile・rubymachine・vram_alloc・shell_lang・lowres_2core・gfx（FB のプリミティブ描画）・sidplay（C64 の SID、α3）・x1emu（X1turbo の真似、α3 以降）・dynload（常駐コードの動的ロード、案、2026-11-28）の仕様（【訂正 2026-11-27】gfx・sidplay・x1emu・lowres_2core を足した）。**【追記 2026-12-03】lowres_bg4・lowres_m7・lowres_obj_xform を足した** | 仕様を変えたとき |
| `../PLAN_*.md` | lowres 2core・shell 言語統合・audio_click（左チャンネルのプチプチ、2026-11-07 済み）の段取り | 計画を進めたとき |
| [`board_c_plan.md`](board_c_plan.md) | C ボード対応の調査と改修の計画（2026-11-10、第 1・2 段は実装済み） | C ボードの対応を進めたとき |
| [`board_swap.md`](board_swap.md) | ボードの入れ替えの準備（2026-11-10） | ボードを入れ替えるとき |
| [`backpack.md`](backpack.md) | バックパックの I2C（2026-12-01、予定。F: GP46/47、C: GP32/33） | バックパックのピン・ドライバを決めたとき |
| [`board_pinmap.md`](board_pinmap.md) | F ボード / C ボードのピンマップ予定（2026-12-01） | ピンの割り付けを変えたとき |
| [`vgm_spectrum_plan.md`](vgm_spectrum_plan.md) | VGM / VGZ プレイヤーとスペクトログラムの改修計画（2026-11-10） | プレイヤーを直したとき |
| `sgnano_ruby_guide.md` / `sgnano_python_guide.md` / `sgnano_basic_guide.md` | 書く人向けの言語ガイド（PDF あり） | 言語機能を変えたとき |

## ソースの地図

| ディレクトリ | 役割 | 主な入口 |
|---|---|---|
| `src/app/` | 起動バナー・クラッシュ記録・状態表示・キー | `main.c` から |
| `src/video/` | VGA タイミング、2 コア描画、テキスト、ローレゾ、ビットマップ | `video/vga.h`、`video/screen.h` |
| `src/gfx/` | FB のプリミティブ描画（GDI 風・パス・画像・文字）、TrueType / OpenType、PDF 用のサブセット（2026-12-04 追記） | `gfx/gfx.h`、`SPEC_gfx.md` |
| `src/audio/` | PT8211 音源、発音マネージャ、SMF/SGT シーケンサー、ADC | `audio/audio.h`、`audio/sndmgr.h` |
| `src/gpio/` | GPIO（SIO）と PIO2 のユーザー向けの口（SM・命令メモリ・FIFO） | `gpio/userio.h` |
| `src/backpack/` | バックパックの I2C（2026-12-01、予定） | `backpack/backpack.h`、`docs/backpack.md` |
| `src/midi/` | DIN MIDI（UART1）と USB MIDI ホスト | `midi/midi.h`、`midi/midi_usb_host.h` |
| `src/filer/` | ファイラー本体、一覧、ビューア、エディタ、設定、言語、IME、ZMODEM | `filer/filer.h` |
| `src/fs/` | exFAT・NTFS の読み書き（FAT は `input/usbfat.c`） | `fs/fsvol.h` |
| `src/input/` | USB ホスト（HID・MSC・ハブ）、FAT、ISO9660、UART、遠隔コマンド | `input/usbhost.c`、`input/sgremote.h` |
| `src/storage/` | システムドライブ S:（内蔵フラッシュの FAT12） | `storage/sysdisk.h` |
| `src/mem/` | SRAM アリーナ・PSRAM アリーナ・コンパクション | `mem/vmem.h`、`mem/appmem.h` |
| `src/rtos/` | M33BEATOS（core1 の RTOS） | `rtos/m33beatos.h` |
| `src/core0/` | Core 0 サブタスク実行基盤（`c0task`、ABI 5.19） | `core0/c0task.h` |
| `src/ruby/` | mruby の組み込み、ファイル API、Machine、端末、時計 | `ruby/rbrun.h` |
| `src/python/` | MicroPython のポート、Machine、socket、FFT | `python/pyrun.h` |
| `src/basic/` | SG BASIC（MIT、上流は `UPSTREAM.md`） | `basic/include/sgbasic/` |
| `src/shell/` | sgsh（csh のサブセット）、端末、言語コマンド | `shell/sh_main.c` |
| `src/sgx/` | SGX（外部実行ファイル）の読み込みと API | `sgx/sgx.h` |
| `src/net/` | lwIP・CDC-ECM・TCP/TLS・NTP | `net/netif.h` |
| `src/image/` | PNG の解読と表示 | `image/png.h` |
| `src/dsp/` | FFT（アセンブラ含む） | `dsp/fft_f32.h` |

## 記録

| 変えたいもの | まず見る場所 | 記録するノート |
|---|---|---|
| USB の列挙・HID・ハブ・MSC | `src/input/usb*.c`、`src/input/usbhost_internal.h` | `notes/usb.md` |
| USB メモリ・FDD・光学・CD | `src/input/usbfat.c`、`usbufi.c`、`usbmsc.c`、`usbata.c`、`isofs.c` | `notes/storage.md` |
| exFAT・NTFS | `src/fs/` | `notes/storage.md` |
| 画面モード・タイミング・描画 | `src/video/` | `notes/video.md` |
| テキスト・属性・IME | `src/video/text.c`、`src/filer/ime.c`、`fstr.c` | `notes/video.md`、`notes/system.md` |
| 音源・シーケンサー | `src/audio/` | `notes/audio.md` |
| ADC（単発・96kHz 取り込み） | `src/audio/adcin.c` | `notes/audio.md`、`machine_api.md`、`sgx_abi.md` §5.27 |
| ファイラーのキー・一覧・コピー | `src/filer/filer.c`、`fio.c`、`fcopy.c`、`ftree.c` | `notes/system.md` |
| フォント（ROM・TrueType・予備） | `src/gfx/gfx_ttf.c`、`gfx_sys.c`、`src/video/font.c` | `notes/fonts.md` |
| Fumit（ワープロ） | `apps/fumit/` | `notes/fumit.md` |
| 起動の順序・バナー | `src/main.c`、`src/app/banner_job.c` | `notes/startup.md` |
| SRAM のコンパクション | `src/mem/vmem.c` | `notes/sram_compaction.md` |
| 言語（Ruby/Python/BASIC） | `src/ruby/`、`src/python/`、`src/basic/` | `notes/mruby` は `SPEC_mruby.md`、`notes/micropython.md` |
| シェル | `src/shell/` | `notes/system.md`、`SPEC_shell_lang.md` |
| 文字コード変換（iconv） | `sdk/sgx/sgx_iconv.c`、`sdk/sgx/include/iconv.h`、`apps/iconv/`、`scripts/gen_iconv_tables.py` | `notes/iconv.md` |
| SGX | `src/sgx/`、`sdk/sgx/`、`apps/` | `sgx_abi.md`、`notes/system.md`、`notes/iconv.md` |
| GPIO / PIO2 / MIDI | `src/gpio/`、`src/midi/`、`src/tusb_config.h` | `machine_api.md`、`sgx_abi.md` §5.25〜5.26、`notes/audio.md`、`notes/usb.md` |
| RTOS・タスク | `src/rtos/` | `SPEC_m33beatos.md`、`notes/system.md` |
| メモリ（SRAM/PSRAM） | `src/mem/`、`src/psram/` | `notes/devenv.md`、`SPEC_vram_alloc.md` |
| ネットワーク | `src/net/` | `notes/system.md` |
| ビルド・書き込み・試験 | `scripts/`、`CMakeLists.txt` | `notes/devenv.md` |

## 書き方の決まり

1. **現在の状態は `CLAUDE.md` にだけ書く。** 調査の経緯・実測値・失敗した案は `notes/` に書く。
2. **ノートは追記式。** 分野ごとのファイルの末尾に `## YYYY-MM-DD 見出し` を足す。古い記述を消さず、
   訂正するときは【訂正】、【追記】を付ける（`CLAUDE.md` の冒頭にも同じ決まりがある）。
3. **仕様は `SPEC_*.md`。** 実装の意図と API の約束を書き、日付つきの経緯はノートへ。
4. **PDF は Markdown から作る。** `python3 scripts/md2pdf.py <md> <pdf>`。手で PDF を編集しない。
5. **試験を伴う変更は、変更した分野のノートに「どう確かめたか」を残す。**
   ホストは `scripts/test_all.sh`、HDD 接続の起動は `scripts/test_launch.py`。
6. **コメントは「なぜ・なぜそうしないか・どの前提か」を書く。** コードを読めば分かる「何をしているか」は
   短くてよいが、タイミング・SRAM/PSRAM の制約・USB の回避策・過去に踏んだ不具合は必ず残す。

## よく使う手順

```sh
scripts/build.sh                 # build/sgnano.elf
scripts/flash_swd.sh             # SWD で書き込み（--reset / --rescue / --attach）
scripts/flash_chunks.sh          # 一括消去が止まるときの 128KB ずつ書き込み
scripts/console.sh               # UART のログとキー入力
scripts/test_all.sh              # ホスト試験
python3 scripts/test_launch.py   # HDD 接続で S:/testapp のテストを起動
python3 scripts/testapp_dev.py extract   # S:/testapp の書庫を実機で展開（clean で片づけ）
python3 scripts/md2pdf.py docs/sgnano_ruby_guide.md docs/sgnano_ruby_guide.pdf
```

ビルド構成・書き込みの作法・ウォッチドッグ・QSPI の復旧などは `../CLAUDE.md` の
「ビルド・書き込み・実機の操作」と `notes/devenv.md` を参照。
